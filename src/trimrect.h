#pragma once

#include <QByteArray>
#include <QRect>

// Bounding box of the non white content (pixels <= 234) of an 8 bit grayscale image, an empty QRect if it is all
// white.
QRect getTrimRect(const QByteArray &buffer, int imgWidth, int imgHeight, int stride);
