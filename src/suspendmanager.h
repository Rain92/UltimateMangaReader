#pragma once

#include <QObject>
#include <QTimer>

class NetworkManager;

// Puts the device to sleep (suspend to RAM) and wakes the app up again. The power key, the sleep cover and the auto
// suspend only ask for a state, the steps towards it run from the event loop, one at a time. A request can come in
// while a step runs, e.g. delivered by Qt in the middle of the screensaver's show or hide (QFbWindow sends the
// queued input then): the next step takes care of it.
//
// The buttons are ignored while going to sleep, from the request until the first suspend attempt is over: a press
// meanwhile would undo it (and the device drops the ones that came in while it was busy, see Device::suspend()). The
// power key doesn't wake the app while the sleep cover is closed (e.g. in a bag), the device goes back to sleep.
class SuspendManager : public QObject
{
    Q_OBJECT

public:
    explicit SuspendManager(NetworkManager *networkManager, QObject *parent = nullptr);
    ~SuspendManager();

    // reason: who asks, for the log (e.g. "auto suspend")
    void requestSuspend(const char *reason);
    void requestResume(const char *reason);

    // The power key: its release wakes up when asleep (or asked to), goes to sleep otherwise. The press tells whether
    // it counts (a release whose press was ignored is ignored too).
    bool powerKeyPressed();
    void powerKeyReleased();
    void sleepCover(bool closed);

    // Going to sleep (or asked to), asleep, or a suspend that failed and is tried again.
    bool isSleeping() const;

signals:
    // The app goes to sleep: the screensaver, the timers and the WiFi go off.
    void suspending();
    // Right before the device suspends, e.g. for timers that would fire right after the wake.
    void enteringSuspend();
    void resuming();

private:
    enum class State
    {
        Awake,
        // suspending() was sent (the screensaver is shown), the next step switches the WiFi off
        Suspending,
        // the WiFi thread switches the WiFi off (after a connect that is still running), wifiDisconnectFinished
        // moves on
        WifiOff,
        // the WiFi is off, the next step calls Device::prepareSuspend()
        Preparing,
        // after Device::prepareSuspend(), the device suspends when delayTimer runs out
        Waiting,
        // the device suspended and woke up again (e.g. the power key, whose release then wakes the app), or the
        // suspend failed: retryTimer suspends it again
        Asleep,
    };

    NetworkManager *networkManager;
    State state;
    // what the requests asked for
    bool wantAsleep;
    // from the request that leads to suspending() until the first suspend attempt is over
    bool goingToSleep;
    bool powerKeyPressCounts;
    // the WiFi offs asked for that didn't finish yet
    int wifiOffPending;
    // the attempts in a row that the device refused for a moment (Device::SuspendResult::RetrySoon)
    int quickRetries;
    bool inStep;
    bool stepQueued;
    // a step was due while a step ran
    bool stepAgain;
    QTimer delayTimer;
    QTimer retryTimer;

    // why a request of a button is ignored now, nullptr if it isn't
    const char *buttonIgnoredBecause(bool asleep) const;
    void request(bool asleep, const char *reason);
    void suspendAgain();
    void queueStep();
    void step();
    void takeStep();
    void suspendDevice();
    void wakeUp();
};
