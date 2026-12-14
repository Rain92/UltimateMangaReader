#include <QThread>

#include <atomic>

#include "device.h"

// A desktop for development: a window, connected (UMR_OFFLINE=1: never, to try the offline mode;
// UMR_WIFI_DELAY=<s>: only after the WiFi was switched on, which takes s seconds, like on a Kobo whose WiFi
// is off), no power management (UMR_SUSPEND_FAILS=1: the suspend fails, like on a Kobo with USB connected, 2:
// it is refused for a moment, like right after a screen update; UMR_SLEEP_COVER_CLOSED=1: the sleep cover is
// closed).
class DesktopDevice : public Device
{
public:
    QSize screenSize() const override { return {}; }
    void setFastRefresh(bool) override {}
    void setDithering(bool) override {}
    bool hasTouchScreen() const override { return false; }
    bool needsVirtualKeyboard() const override { return false; }
    int powerKey() const override { return Qt::Key_F1; }
    int sleepCoverKey() const override { return Qt::Key_F2; }
    bool isSleepCoverClosed() const override { return qEnvironmentVariableIntValue("UMR_SLEEP_COVER_CLOSED") != 0; }

    // the sliders work (and are saved), there's nothing to light
    Frontlight frontlight() const override { return {true, 0, 100, 0, 100}; }
    void setFrontlight(int, int) override {}
    void frontlightOff() override {}

    void setCpuBoost(bool) override {}

    int batteryLevel() const override { return 100; }
    bool isCharging() const override { return false; }

    bool prepareSuspend() override { return true; }
    SuspendResult suspend() override
    {
        switch (qEnvironmentVariableIntValue("UMR_SUSPEND_FAILS"))
        {
            case 0:
                return SuspendResult::Suspended;
            case 2:
                return SuspendResult::RetrySoon;
            default:
                return SuspendResult::Failed;
        }
    }
    void resumed() override {}
    bool standbySupported() const override { return false; }
    bool setWakeAlarm(int) override { return false; }
    bool standby(QString *errorString) override
    {
        if (errorString)
            *errorString = "not supported";
        return false;
    }

    void enableWifi() override
    {
        if (!wifiOn)
            QThread::sleep(qEnvironmentVariableIntValue("UMR_WIFI_DELAY"));
        wifiOn = true;
    }
    void disableWifi() override { wifiOn = false; }
    bool testInternetConnection(int) override
    {
        return qEnvironmentVariableIntValue("UMR_OFFLINE") == 0 &&
               (wifiOn || !qEnvironmentVariableIsSet("UMR_WIFI_DELAY"));
    }
    QString caCertificatesPath() const override { return {}; }

private:
    // (on the WiFi thread)
    std::atomic<bool> wifiOn = false;
};

Device &Device::get()
{
    static DesktopDevice device;
    return device;
}
