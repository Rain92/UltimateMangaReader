#include "cpuboost.h"

#include <QCoreApplication>
#include <QEvent>

#include "device.h"

// after a release: the page turn (~40 ms boosted) and its paint, the decode of the next page goes on meanwhile; the
// governor raises the clock itself for the rest (the high clock costs ~22 mW more while idle)
static const int afterReleaseMs = 200;
// while pressed, in case the release goes elsewhere (e.g. a popup grabbed it)
static const int whilePressedMs = 3000;

CpuBoost::CpuBoost(QObject *parent) : QObject(parent), timer()
{
    timer.setSingleShot(true);
    connect(&timer, &QTimer::timeout, this, []() { Device::get().setCpuBoost(false); });
    // the timer of the tap that quit doesn't run anymore, the teardown (e.g. the wait for a WiFi connect) would be
    // boosted
    connect(qApp, &QCoreApplication::aboutToQuit, this,
            [this]()
            {
                timer.stop();
                Device::get().setCpuBoost(false);
            });

    qApp->installEventFilter(this);
}

CpuBoost::~CpuBoost()
{
    Device::get().setCpuBoost(false);
}

void CpuBoost::start(int ms)
{
    Device::get().setCpuBoost(true);
    timer.start(ms);
}

bool CpuBoost::eventFilter(QObject *obj, QEvent *event)
{
    switch (event->type())
    {
        case QEvent::MouseButtonPress:
        case QEvent::TouchBegin:
        case QEvent::KeyPress:
            start(whilePressedMs);
            break;
        case QEvent::MouseButtonRelease:
        case QEvent::TouchEnd:
        case QEvent::TouchCancel:
        case QEvent::KeyRelease:
            start(afterReleaseMs);
            break;
        default:
            break;
    }

    return QObject::eventFilter(obj, event);
}
