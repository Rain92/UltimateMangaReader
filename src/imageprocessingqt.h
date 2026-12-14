#pragma once

#include <QImage>

#include "enums.h"

QSize calcRescaleSize(QSize imgSize, QSize screenSize, bool rot90, bool manhwaMode);

int calcRotationInfo(QSize imgSize, QSize screenSize, DoublePageMode doublePageMode);

QImage processImageQt(const QByteArray &array, QSize screenSize, DoublePageMode doublePageMode, bool trim,
                      bool manhwaMode);
