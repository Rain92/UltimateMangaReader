#include "suspendmanager.h"

#include <QDebug>
#include <QScopedValueRollback>

#include "device.h"
#include "networkmanager.h"
#include "standbymanager.h"

// from Device::prepareSuspend() to the suspend, as before (and like KOReader)
static const int suspendDelayMs = 2000;
static const int retryIntervalMs = 5 * 60 * 1000;
// after a refusal for a moment: the Kobo's e-ink power chip allows the suspend ~10 s after the last screen update,
// the first attempt comes ~4 s after the screensaver's
static const int quickRetryIntervalMs = 3000;
static const int maxQuickRetries = 4;

SuspendManager::SuspendManager(NetworkManager *networkManager, QObject *parent)
    : QObject(parent),
      networkManager(networkManager),
      state(State::Awake),
      wantAsleep(false),
      goingToSleep(false),
      powerKeyPressCounts(false),
      wifiOffPending(0),
      quickRetries(0),
      inStep(false),
      stepQueued(false),
      stepAgain(false),
      delayTimer(),
      retryTimer()
{
    delayTimer.setSingleShot(true);
    connect(&delayTimer, &QTimer::timeout, this, &SuspendManager::queueStep);

    retryTimer.setSingleShot(true);
    connect(&retryTimer, &QTimer::timeout, this,
            [this]()
            {
                if (state != State::Asleep)
                    return;
                qDebug() << "Suspending again";
                suspendAgain();
            });

    connect(networkManager, &NetworkManager::wifiDisconnectFinished, this,
            [this]()
            {
                // also after a wake up meanwhile: the WiFi off of the next sleep waits for all of them
                if (--wifiOffPending == 0 && state == State::WifiOff)
                {
                    state = State::Preparing;
                    queueStep();
                }
            });
}

SuspendManager::~SuspendManager()
{
    // e.g. the power key held to close the app when it was asleep: the device isn't left in the suspend mode
    if (state != State::Awake)
    {
        qDebug() << "Leaving the sleep mode, the app exits";
        Device::get().resumed();
    }
}

void SuspendManager::requestSuspend(const char *reason)
{
    request(true, reason);
}

void SuspendManager::requestResume(const char *reason)
{
    request(false, reason);
}

const char *SuspendManager::buttonIgnoredBecause(bool asleep) const
{
    if (goingToSleep)
        return "going to sleep";
    if (!asleep && wantAsleep && Device::get().isSleepCoverClosed())
        return "the sleep cover is closed";
    return nullptr;
}

bool SuspendManager::powerKeyPressed()
{
    const char *ignored = buttonIgnoredBecause(!wantAsleep);
    powerKeyPressCounts = !ignored;
    if (ignored)
    {
        // the press woke the device up
        bool again = !goingToSleep && state == State::Asleep;
        qDebug().nospace() << "Power key ignored: " << ignored << (again ? ", suspending again" : "");
        if (again)
            suspendAgain();
    }
    return powerKeyPressCounts;
}

void SuspendManager::powerKeyReleased()
{
    if (!std::exchange(powerKeyPressCounts, false))
        return;
    // e.g. the auto suspend in between
    if (const char *ignored = buttonIgnoredBecause(!wantAsleep))
    {
        qDebug() << "Power key ignored:" << ignored;
        return;
    }
    request(!wantAsleep, "power key");
}

void SuspendManager::sleepCover(bool closed)
{
    if (const char *ignored = buttonIgnoredBecause(closed))
    {
        qDebug() << (closed ? "Sleep cover closed, ignored:" : "Sleep cover opened, ignored:") << ignored;
        return;
    }
    request(closed, closed ? "sleep cover closed" : "sleep cover opened");
}

bool SuspendManager::isSleeping() const
{
    return wantAsleep || state != State::Awake;
}

void SuspendManager::request(bool asleep, const char *reason)
{
    static const char *const stateNames[] = {"awake",           "going to sleep", "switching the WiFi off",
                                             "about to suspend", "waiting to suspend", "asleep"};

    // a wake up that didn't run yet, undone (e.g. by a press that came in together with it): the device is awake
    bool wakeUndone = asleep && !wantAsleep && state == State::Asleep;

    // all of them: they are rare, and the ones that come in during a step are the ones that went wrong before
    qDebug().nospace() << (asleep ? "Sleep" : "Wake") << " requested (" << reason << "), "
                       << stateNames[int(state)] << (asleep == wantAsleep ? ", asked for already" : "")
                       << (wakeUndone ? ", before the wake up ran: suspending again" : "")
                       << (inStep ? ", during a step" : "");
    wantAsleep = asleep;
    // right away: a press that comes in together with this one would undo it
    if (asleep && state == State::Awake)
        goingToSleep = true;
    if (wakeUndone)
        suspendAgain();
    else
        queueStep();
}

// from Asleep, after a failed attempt or a wake up that doesn't wake the app
void SuspendManager::suspendAgain()
{
    retryTimer.stop();
    state = State::Suspending;
    queueStep();
}

void SuspendManager::queueStep()
{
    if (std::exchange(stepQueued, true))
        return;
    QMetaObject::invokeMethod(this, &SuspendManager::step, Qt::QueuedConnection);
}

void SuspendManager::step()
{
    stepQueued = false;
    // run by an event loop inside a step (e.g. in a handler of the signals): after that step
    if (inStep)
    {
        stepAgain = true;
        return;
    }

    {
        QScopedValueRollback<bool> guard(inStep, true);
        takeStep();
    }

    if (std::exchange(stepAgain, false))
        queueStep();
}

void SuspendManager::takeStep()
{
    if (!wantAsleep)
    {
        if (state != State::Awake)
        {
            // (a sleep request in the handlers of resuming() sets goingToSleep again)
            wakeUp();
        }
        else
        {
            // asked to sleep and to wake up before a step ran (not by the buttons)
            goingToSleep = false;
        }
        return;
    }

    switch (state)
    {
        case State::Awake:
            qDebug() << "Going to sleep...";
            state = State::Suspending;
            emit suspending();
            // the WiFi goes off in the next step, after the screensaver is on the screen
            queueStep();
            break;

        case State::Suspending:
            state = State::WifiOff;
            wifiOffPending++;
            // also when it isn't connected: the WiFi might be on without a connection
            networkManager->disconnectWifiAsync();
            break;

        case State::WifiOff:
            break;

        case State::Preparing:
            if (Device::get().prepareSuspend())
            {
                state = State::Waiting;
                delayTimer.start(suspendDelayMs);
            }
            else
            {
                state = State::Asleep;
                goingToSleep = false;
                retryTimer.start(retryIntervalMs);
            }
            break;

        case State::Waiting:
            if (!delayTimer.isActive())
                suspendDevice();
            break;

        case State::Asleep:
            break;
    }
}

void SuspendManager::suspendDevice()
{
    emit enteringSuspend();
    // the events meanwhile (e.g. of a wake up that was cancelled) can have switched it on again
    Device::get().frontlightOff();
    qDebug() << "Suspending the device";

    qint64 start = StandbyManager::bootTimeMs();
    // returns when the device woke up again
    auto result = Device::get().suspend();
    state = State::Asleep;
    goingToSleep = false;

    if (result == Device::SuspendResult::Suspended)
        qDebug() << "The device woke up after" << (StandbyManager::bootTimeMs() - start) / 1000 << "s";

    if (result == Device::SuspendResult::RetrySoon && quickRetries < maxQuickRetries)
    {
        quickRetries++;
        retryTimer.start(quickRetryIntervalMs);
    }
    else
    {
        // the next attempt after it gets its quick retries again
        quickRetries = 0;
        // after a failed suspend, or a wake up that doesn't wake the app (it waits for the power key or the sleep
        // cover)
        retryTimer.start(retryIntervalMs);
    }
}

void SuspendManager::wakeUp()
{
    qDebug() << (state == State::Asleep ? "Waking up..." : "Waking up... (going to sleep was cancelled)");
    delayTimer.stop();
    retryTimer.stop();
    goingToSleep = false;
    quickRetries = 0;
    Device::get().resumed();
    state = State::Awake;
    emit resuming();
}
