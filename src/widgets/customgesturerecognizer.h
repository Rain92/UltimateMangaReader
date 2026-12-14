#pragma once

#include <QElapsedTimer>
#include <QGesture>
#include <QGestureRecognizer>
#include <QPointF>

// Swipes and taps from mouse events (synthesized from the touches on a touch screen). The tap recognizer is
// only registered without a touch screen, with one Qt's own recognizer makes the taps from the touches.
class SwipeGestureRecognizer : public QGestureRecognizer
{
    enum State
    {
        NoGesture,
        Started
    };

    static const int MoveThreshold = 50;
    static const int directionChangeThreshold = MoveThreshold / 2;

    QSwipeGesture::SwipeDirection horizontalDirection;
    QSwipeGesture::SwipeDirection verticalDirection;
    QPoint startPosition;
    State state;

public:
    SwipeGestureRecognizer();
    QGesture *create(QObject *) override;
    Result recognize(QGesture *state, QObject *watched, QEvent *event) override;
    void reset(QGesture *state) override;
};

class TapGestureRecognizer : public QGestureRecognizer
{
    QPointF position;
    bool pressed;
    QElapsedTimer timer;
    static const int TIMEOUT = 3000;
    static const int TAPRADIUS = 20;

public:
    TapGestureRecognizer();

    QGesture *create(QObject *) override;
    QGestureRecognizer::Result recognize(QGesture *state, QObject *watched, QEvent *event) override;
    void reset(QGesture *state) override;
};
