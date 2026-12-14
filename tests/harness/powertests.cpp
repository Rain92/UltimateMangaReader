// Going to sleep and waking up (SuspendManager): the requests of the power key, the sleep cover and the auto suspend,
// also the ones that come in while a step runs (on the Kobo Qt delivers queued input in the middle of a window's show
// or hide, e.g. in the screensaver's close), the buttons that are ignored while going to sleep and while the sleep
// cover is closed, a failed suspend and one that is refused for a moment. With the desktop's device
// (UMR_SUSPEND_FAILS, UMR_SLEEP_COVER_CLOSED), needs no server.
#include <QEventLoop>
#include <QScopedValueRollback>
#include <QTimer>

#include <functional>

#include "harness.h"
#include "networkmanager.h"
#include "suspendmanager.h"

// runs the event loop for ms
static void wait(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

int powerTests()
{
    int failures = 0;
    auto check = [&](const char *what, bool ok)
    {
        out << (ok ? "PASS " : "FAIL ") << what << "\n";
        out.flush();
        failures += !ok;
    };

    NetworkManager nm;
    SuspendManager sm(&nm);

    // the signals of a case
    struct Counts
    {
        int suspending = 0, entering = 0, resuming = 0;
    } c;
    // of all cases: signals sent inside the handler of another one
    int nested = 0;
    bool inHandler = false;
    // runs once inside the next handler of that signal, like input that Qt delivers there
    std::function<void()> inSuspending, inResuming, none;
    auto handler = [&](int *count, std::function<void()> *inside)
    {
        return [&, count, inside]()
        {
            nested += inHandler;
            QScopedValueRollback<bool> guard(inHandler, true);
            (*count)++;
            if (auto action = std::exchange(*inside, nullptr))
                action();
        };
    };
    QObject::connect(&sm, &SuspendManager::suspending, handler(&c.suspending, &inSuspending));
    QObject::connect(&sm, &SuspendManager::enteringSuspend, handler(&c.entering, &none));
    QObject::connect(&sm, &SuspendManager::resuming, handler(&c.resuming, &inResuming));

    auto powerKey = [&]()
    {
        sm.powerKeyPressed();
        sm.powerKeyReleased();
    };
    // the device suspends 2 s after the app went to sleep
    const int settle = 2600;
    auto wakeUp = [&]()
    {
        sm.requestResume("test");
        wait(100);
    };

    sm.requestSuspend("test");
    check("a sleep request: sleeping right away", sm.isSleeping());
    wait(500);
    check("  the app went to sleep, the device doesn't suspend yet", c.suspending == 1 && c.entering == 0);
    wait(settle - 500);
    check("  the device suspended after the delay", c.entering == 1 && sm.isSleeping());
    sm.requestSuspend("test");
    wait(500);
    check("  another sleep request changes nothing", c.suspending == 1 && c.entering == 1 && c.resuming == 0);
    wakeUp();
    check("  a wake request wakes it", c.resuming == 1 && !sm.isSleeping());

    c = {};
    sm.requestSuspend("test");
    wait(500);
    powerKey();
    wait(settle);
    check("the power key while going to sleep is ignored (#167)",
          c.suspending == 1 && c.resuming == 0 && c.entering == 1 && sm.isSleeping());
    powerKey();
    wait(100);
    check("  after the attempt it wakes it", c.resuming == 1 && !sm.isSleeping());

    c = {};
    powerKey();
    powerKey();
    wait(settle);
    check("two power key presses that come in together: the second is ignored, it sleeps",
          c.suspending == 1 && c.resuming == 0 && c.entering == 1 && sm.isSleeping());
    // after the suspend: the device woke up for the first one
    powerKey();
    powerKey();
    wait(settle);
    check("  the same after the suspend: the device suspends again (#175)",
          c.resuming == 0 && c.entering == 2 && sm.isSleeping());
    sm.sleepCover(false);
    sm.sleepCover(true);
    wait(settle);
    check("  the sleep cover opened and closed together: too", c.resuming == 0 && c.entering == 3 && sm.isSleeping());
    wakeUp();

    c = {};
    sm.requestSuspend("test");
    wait(500);
    sm.powerKeyPressed();
    wait(settle);
    sm.powerKeyReleased();
    wait(100);
    check("a release whose press was ignored is ignored", c.resuming == 0 && sm.isSleeping());
    wakeUp();

    c = {};
    sm.requestSuspend("test");
    wait(settle);
    inResuming = [&]() { powerKey(); };
    powerKey();
    wait(500);
    check("a press inside the wake's handlers goes to sleep after them, not inside",
          c.resuming == 1 && c.suspending == 2 && nested == 0);
    powerKey();
    wait(settle);
    check("  a press while that goes to sleep is ignored (#174), the device suspends again",
          c.resuming == 1 && c.entering == 2 && sm.isSleeping());
    wakeUp();

    c = {};
    inSuspending = [&]()
    {
        sm.sleepCover(false);
        sm.sleepCover(true);
    };
    sm.requestSuspend("test");
    wait(settle + 500);
    check("the sleep cover opened and closed while going to sleep: it sleeps (#165)",
          c.suspending == 1 && c.resuming == 0 && c.entering == 1 && sm.isSleeping());
    wakeUp();

    c = {};
    sm.sleepCover(true);
    wait(500);
    sm.sleepCover(false);
    wait(settle);
    check("the sleep cover opened while it waits to suspend: ignored, it sleeps",
          c.suspending == 1 && c.resuming == 0 && c.entering == 1 && sm.isSleeping());
    sm.sleepCover(false);
    wait(100);
    check("  opened after the attempt: it wakes", c.resuming == 1 && !sm.isSleeping());

    c = {};
    sm.requestSuspend("test");
    wait(settle);
    qputenv("UMR_SLEEP_COVER_CLOSED", "1");
    powerKey();
    wait(100);
    check("the power key while the sleep cover is closed doesn't wake it", c.resuming == 0 && sm.isSleeping());
    wait(settle);
    check("  the device suspends again right away", c.entering == 2 && sm.isSleeping());
    qunsetenv("UMR_SLEEP_COVER_CLOSED");
    sm.sleepCover(false);
    wait(100);
    check("  opening the cover wakes it", c.resuming == 1 && !sm.isSleeping());

    qputenv("UMR_SUSPEND_FAILS", "1");
    c = {};
    sm.requestSuspend("test");
    wait(settle);
    check("a failed suspend: it stays asleep", c.entering == 1 && sm.isSleeping());
    wait(settle + 3000);
    check("  no quick retry", c.entering == 1);
    powerKey();
    wait(100);
    check("  the power key wakes it", c.resuming == 1 && !sm.isSleeping());

    qputenv("UMR_SUSPEND_FAILS", "2");
    c = {};
    sm.requestSuspend("test");
    wait(settle);
    check("a suspend refused for a moment: it stays asleep", c.entering == 1 && sm.isSleeping());
    wait(3000 + settle);
    check("  it is tried again after 3 s", c.entering == 2 && c.suspending == 1 && sm.isSleeping());
    qunsetenv("UMR_SUSPEND_FAILS");
    wait(3000 + settle);
    check("  until it works", c.entering == 3);
    wait(3000 + settle);
    check("  then no more attempts", c.entering == 3 && c.resuming == 0 && sm.isSleeping());
    wakeUp();

    qputenv("UMR_SUSPEND_FAILS", "2");
    c = {};
    sm.requestSuspend("test");
    wait(settle + 1500);
    powerKey();
    wait(100);
    check("  the power key between the attempts wakes it", c.resuming == 1 && !sm.isSleeping());
    wait(3000 + settle);
    check("  and they stop", c.entering == 1);
    qunsetenv("UMR_SUSPEND_FAILS");

    check("no signal was sent inside the handler of another one", nested == 0);
    return failures;
}
