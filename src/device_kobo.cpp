#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/klog.h>
#include <unistd.h>

#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QLibraryInfo>
#include <QProcess>
#include <QThread>

#include "device.h"
#include "koboplatformfunctions.h"
#include "stacktrace.h"

// Writes value to a sysfs file. Writing to /sys/power/state only returns after the device woke up again.
static bool writeSysfs(const char *path, const QByteArray &value, int *error = nullptr)
{
    int fd = open(path, O_WRONLY);
    bool ok = fd >= 0 && write(fd, value.constData(), value.size()) == value.size();
    if (error)
        *error = ok ? 0 : errno;
    if (fd >= 0)
        close(fd);
    return ok;
}

// Like writeSysfs(), logs why it failed.
static bool writeSysfsLogged(const char *path, const QByteArray &value)
{
    int error = 0;
    bool ok = writeSysfs(path, value, &error);
    if (!ok)
        qDebug() << "Could not write to" << path << ":" << strerror(error);
    return ok;
}

static QByteArray readSysfs(const char *path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().trimmed() : QByteArray();
}

// Logs the kernel's lines of the last suspend or standby attempt (from its "PM: Syncing filesystems" on): they say
// why it failed, and the WiFi driver's chatter pushes them out of the kernel's log within minutes. Only if error
// differs from the last one logged or 10 minutes passed, a standby is retried every few seconds (e.g. while USB is
// connected).
static void logKernelSuspendLines(int error)
{
    static int lastError = 0;
    static QElapsedTimer lastLogged;
    if (error == lastError && lastLogged.isValid() && lastLogged.elapsed() < 10 * 60 * 1000)
        return;
    lastError = error;
    lastLogged.start();

    // SYSLOG_ACTION_SIZE_BUFFER, SYSLOG_ACTION_READ_ALL
    int size = klogctl(10, nullptr, 0);
    if (size <= 0)
        return;
    QByteArray log(size, Qt::Uninitialized);
    int length = klogctl(3, log.data(), size);
    if (length <= 0)
        return;
    log.truncate(length);

    QList<QByteArray> lines;
    qsizetype start = log.lastIndexOf("PM: Syncing filesystems");
    for (QByteArray line : log.mid(start < 0 ? 0 : log.lastIndexOf('\n', start) + 1).split('\n'))
    {
        // the level, e.g. <6>
        if (line.startsWith('<') && line.indexOf('>') > 0)
            line = line.mid(line.indexOf('>') + 1);
        if (!line.trimmed().isEmpty() && !line.contains("RTL871X") && !line.contains("PMU:"))
            lines.append(line);
    }
    // without an attempt in the log (e.g. refused before it), the latest lines
    lines = lines.mid(qMax(0, int(lines.size()) - (start < 0 ? 15 : 40)));

    qDebug() << "The kernel's log of the failed attempt:";
    for (const auto &line : std::as_const(lines))
        qDebug().noquote() << "  " + QString::fromLocal8Bit(line);
}

static const char *powerStatePath = "/sys/power/state";
static const char *powerStateExtendedPath = "/sys/power/state-extended";
static const char *wakeAlarmPath = "/sys/class/rtc/rtc0/wakealarm";
static const char *minFrequencyPath = "/sys/devices/system/cpu/cpu0/cpufreq/scaling_min_freq";

// The minimum of the governor without a boost (with a newline), the one it had before the first boost. The value is
// kept here for the crash cleanup, which can't allocate.
static char unboostedMinFrequency[16];

// a boost would outlive the app otherwise (only async signal safe calls in here)
static void unboostAfterCrash()
{
    int fd = open(minFrequencyPath, O_WRONLY);
    if (fd < 0)
        return;
    ssize_t r = write(fd, unboostedMinFrequency, strlen(unboostedMinFrequency));
    (void)r;
    close(fd);
}

// The Kobo through its platform plugin. The platform functions do nothing on another platform (e.g. offscreen over
// ssh): it then has no screen size, battery level or frontlight.
class KoboReader : public Device
{
public:
    QSize screenSize() const override
    {
        return onKobo() ? QSize(descriptor().width, descriptor().height) : QSize();
    }
    void setFastRefresh(bool fast) override
    {
        KoboPlatformFunctions::setFullScreenRefreshMode(fast ? WaveForm_A2 : WaveForm_GC16);
    }
    void setDithering(bool enabled) override { KoboPlatformFunctions::enableDithering(enabled, false); }
    bool hasTouchScreen() const override { return true; }
    bool needsVirtualKeyboard() const override { return true; }
    int powerKey() const override { return KoboKey::Key_Power; }
    int sleepCoverKey() const override { return KoboKey::Key_SleepCover; }
    bool isSleepCoverClosed() const override { return KoboPlatformFunctions::isSleepCoverClosed(); }

    Frontlight frontlight() const override
    {
        const auto &settings = descriptor().frontlightSettings;
        return {onKobo() && settings.hasFrontLight, settings.frontlightMin, settings.frontlightMax,
                settings.naturalLightMin, settings.naturalLightMax};
    }
    void setFrontlight(int light, int naturalLight) override
    {
        const auto &settings = descriptor().frontlightSettings;
        if (!settings.hasFrontLight)
            return;

        // the hardware of some devices takes the warmth inverted
        int hardwareNaturalLight =
            settings.naturalLightInverted ? settings.naturalLightMax - naturalLight : naturalLight;
        KoboPlatformFunctions::setFrontlightLevel(light, hardwareNaturalLight);
    }
    void frontlightOff() override { KoboPlatformFunctions::setFrontlightLevel(0, 0); }

    // The governor's minimum is raised to the maximum, which switches right away (in the writing thread). Without
    // the boost it is the minimum it had before (read before the first boost), or the cpu's lowest frequency if that
    // looks like a boost (of an app that was killed).
    void setCpuBoost(bool on) override
    {
        static const QByteArray maximum = readSysfs("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq");
        static const QByteArray minimum = []()
        {
            QByteArray current = readSysfs(minFrequencyPath);
            if (current.toLongLong() > 0 && current.toLongLong() < maximum.toLongLong())
                return current;
            return readSysfs("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_min_freq");
        }();
        if (on == cpuBoosted || minimum.isEmpty() || maximum.isEmpty() ||
            minimum.size() + 2 > qsizetype(sizeof(unboostedMinFrequency)))
            return;

        if (on && !unboostedMinFrequency[0])
        {
            memcpy(unboostedMinFrequency, (minimum + "\n").constData(), minimum.size() + 2);
            setCrashCleanup(unboostAfterCrash);
        }

        if (writeSysfsLogged(minFrequencyPath, (on ? maximum : minimum) + "\n"))
            cpuBoosted = on;
    }

    int batteryLevel() const override { return onKobo() ? KoboPlatformFunctions::getBatteryLevel() : -1; }
    bool isCharging() const override { return KoboPlatformFunctions::isBatteryCharging(); }

    bool prepareSuspend() override
    {
        // the kernel then switches more of the hardware off when it suspends (gSleep_Mode_Suspend)
        return writeSysfsLogged(powerStateExtendedPath, "1\n");
    }
    SuspendResult suspend() override
    {
        QProcess::execute("sync", {});

        // pressed during the sync: the kernel keeps them across the suspend, they would act right after the wake up
        KoboPlatformFunctions::discardPendingKeyEvents();
        // returns when the device woke up again (the press that woke it up is read then), fails e.g. with EBUSY
        // while USB is connected
        int error = 0;
        if (writeSysfs(powerStatePath, "mem\n", &error))
            return SuspendResult::Suspended;
        // pressed during the attempt
        KoboPlatformFunctions::discardPendingKeyEvents();
        qDebug() << "Could not write to" << powerStatePath << ":" << strerror(error);
        logKernelSuspendLines(error);
        // not left in the suspend mode while it's awake (like KOReader), a retry prepares it again
        writeSysfsLogged(powerStateExtendedPath, "0\n");
        // EPERM: in the suspend mode the e-ink power chip refuses while the panel is on and for 9 s after it went off
        // (lk_tps65185.c of Kobo's kernel: 900 ticks for the Aura One's panel), ~10 s after the last screen update
        return error == EPERM ? SuspendResult::RetrySoon : SuspendResult::Failed;
    }
    void resumed() override
    {
        // the app wakes up also if these fail
        writeSysfsLogged(powerStateExtendedPath, "0\n");
        QThread::msleep(100);
        writeSysfsLogged("/sys/devices/virtual/input/input1/neocmd", "a\n");
    }
    bool standbySupported() const override
    {
        QFile states(powerStatePath);
        return states.open(QIODevice::ReadOnly) && states.readAll().contains("standby");
    }
    bool setWakeAlarm(int seconds) override
    {
        writeSysfs(wakeAlarmPath, "0");
        return seconds <= 0 || writeSysfs(wakeAlarmPath, "+" + QByteArray::number(seconds));
    }
    bool standby(QString *errorString) override
    {
        int error = 0;
        bool ok = writeSysfs(powerStatePath, "standby", &error);
        if (!ok)
        {
            logKernelSuspendLines(error);
            if (errorString)
                *errorString = strerror(error);
        }
        return ok;
    }

    void enableWifi() override { KoboPlatformFunctions::enableWiFiConnection(); }
    void disableWifi() override { KoboPlatformFunctions::disableWiFiConnection(); }
    bool testInternetConnection(int timeoutSeconds) override
    {
        return KoboPlatformFunctions::testInternetConnection(timeoutSeconds);
    }
    QString caCertificatesPath() const override
    {
        // deployed with Qt (the launcher sets QTPATH)
        if (qEnvironmentVariableIsSet("QTPATH"))
            return qEnvironmentVariable("QTPATH") + "/lib/ssl_certs";
        return QLibraryInfo::path(QLibraryInfo::PrefixPath) + "/lib/ssl_certs";
    }

private:
    bool cpuBoosted = false;

    // whether the platform plugin is the Kobo's
    bool onKobo() const
    {
        static const bool kobo =
            QGuiApplication::platformFunction(KoboPlatformFunctions::getKoboDeviceDescriptorIdentifier()) != nullptr;
        return kobo;
    }

    // from the platform plugin, once the application exists
    const KoboDeviceDescriptor &descriptor() const
    {
        static const KoboDeviceDescriptor descriptor = KoboPlatformFunctions::getKoboDeviceDescriptor();
        return descriptor;
    }
};

Device &Device::get()
{
    static KoboReader device;
    return device;
}
