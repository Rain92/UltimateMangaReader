#include "imageprocessingnative.h"

#include <QFile>
#include <cmath>

#include "greyscaleimage.h"
#include "imageprocessingqt.h"
#include "perftimer.h"
#include "simdkernels.h"
#include "trimrect.h"

QImage loadQImageFast(const QString &path)
{
    PerfTimer timer("loadQImageFast");

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        qDebug() << "loadQImageFast failed for image:" << path;
        return QImage();
    }

    auto buffer = file.readAll();
    file.close();
    timer.lap("read");

    bool tooLarge = false;
    QImage img = decodeToQImage(buffer, &tooLarge);

    // Qt's decoders for the other formats, not for one that is too large (they need more memory)
    if (img.isNull() && !tooLarge)
        return QImage(path);

    return img;
}

// The size a JPEG is decoded at so that the page isn't upscaled afterwards. It has 10% headroom for trimming: a page
// that is trimmed by more than that can be upscaled a little (a full size decode would be slower).
static QSize minDecodeSize(QSize jpegSize, QSize screenSize, int rot90, bool trim, bool manhwaMode)
{
    QSize rotated = rot90 != 0 ? jpegSize.transposed() : jpegSize;
    QSize target = calcRescaleSize(rotated, screenSize, rot90 != 0, manhwaMode);

    // trimmed pages end up being rescaled by a larger factor, so leave some headroom
    if (trim)
        target = QSize(qRound(target.width() * 1.1), qRound(target.height() * 1.1));

    return rot90 != 0 ? target.transposed() : target;
}

static QImage finishPage(GreyscaleImage &img, int rot90, QSize screenSize, bool trim, bool manhwaMode,
                         PerfTimer &timer);

QImage processImageN(const QByteArray &buffer, QSize screenSize, DoublePageMode doublePageMode, bool trim,
                     bool manhwaMode, bool *decoded)
{
    PerfTimer timer("processImageN");

    if (decoded)
        *decoded = false;

    GreyscaleImage img;
    // one that is too large isn't for Qt's decoders either, they need more memory
    auto failed = [&]()
    {
        if (decoded)
            *decoded = img.tooLarge;
        return QImage();
    };

    int rot90 = 0;

    if (isPng(buffer))
    {
        if (!img.loadFromPng(buffer) || !img.isValid())
            return failed();

        rot90 = calcRotationInfo(img.size(), screenSize, doublePageMode);
    }
    else if (isJpeg(buffer))
    {
        QSize jpegSize;
        if (!readJpegSize(buffer, jpegSize))
            return QImage();

        rot90 = calcRotationInfo(jpegSize, screenSize, doublePageMode);

        // Decode reduced in size right away, the decoder's DCT scaling is cheaper than
        // decoding everything and resizing afterwards.
        QSize minSize = minDecodeSize(jpegSize, screenSize, rot90, trim, manhwaMode);
        if (!img.loadFromJpeg(buffer, minSize) || !img.isValid())
            return failed();
    }
    else if (isWebp(buffer))
    {
        QSize webpSize;
        if (!readWebpSize(buffer, webpSize))
            return QImage();

        rot90 = calcRotationInfo(webpSize, screenSize, doublePageMode);

        if (!img.loadFromWebp(buffer) || !img.isValid())
            return failed();
    }
    else
    {
        return QImage();
    }
    timer.lap("decode");

    if (decoded)
        *decoded = true;

    return finishPage(img, rot90, screenSize, trim, manhwaMode, timer);
}

QImage processStitchedImageN(const QByteArray &top, const QByteArray &bottom, QSize screenSize,
                             DoublePageMode doublePageMode, bool trim, bool manhwaMode)
{
    PerfTimer timer("processStitchedImageN");

    // decoded at full size, the parts only fit together that way
    GreyscaleImage upper, lower;
    if (!upper.loadFromEncoded(top) || !upper.isValid() || !lower.loadFromEncoded(bottom) || !lower.isValid())
        return QImage();

    if (upper.width != lower.width)
    {
        qDebug() << "Can't stitch images of different widths:" << upper.size() << lower.size();
        return QImage();
    }
    if (!decodedSizeAllowed(upper.width, qint64(upper.height) + lower.height))
        return QImage();
    timer.lap("decode");

    // the buffers have no line padding, one below the other is just one after the other
    QSize size(upper.width, upper.height + lower.height);
    upper.buffer.append(lower.buffer);
    GreyscaleImage img(size, std::move(upper.buffer));
    timer.lap("stitch");

    int rot90 = calcRotationInfo(img.size(), screenSize, doublePageMode);
    return finishPage(img, rot90, screenSize, trim, manhwaMode, timer);
}

QImage processDecodedImage(const QImage &decoded, QSize screenSize, DoublePageMode doublePageMode, bool trim,
                           bool manhwaMode)
{
    PerfTimer timer("processDecodedImage");

    if (decoded.isNull())
        return QImage();

    // GreyscaleImage buffers have no line padding
    const int width = decoded.width();
    QByteArray packed(qsizetype(width) * decoded.height(), Qt::Uninitialized);
    if (decoded.format() == QImage::Format_Grayscale8)
    {
        for (int y = 0; y < decoded.height(); y++)
            memcpy(packed.data() + qsizetype(y) * width, decoded.constScanLine(y), width);
    }
    else
    {
        // The luma like the JPEG and WebP decoders give it, transparent parts are paper: on white, like the native
        // decoders do it (the grey would be the one of the colour stored under them, usually black). Not with a
        // QPainter and Qt's conversion to grey: on the device that takes 15 times as long (colour managed), and
        // QPainter paints only 32767 rows on 32 bit.
        QImage argb = decoded;
        if (argb.format() != QImage::Format_ARGB32 && argb.format() != QImage::Format_RGB32)
            argb = decoded.convertToFormat(decoded.hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32);
        if (argb.isNull())
            return QImage();
        for (int y = 0; y < argb.height(); y++)
            argbToGreyOnWhite(argb.constScanLine(y), (uint8_t *)packed.data() + qsizetype(y) * width, width);
    }
    timer.lap("togrey");

    GreyscaleImage img(decoded.size(), std::move(packed));
    int rot90 = calcRotationInfo(img.size(), screenSize, doublePageMode);
    return finishPage(img, rot90, screenSize, trim, manhwaMode, timer);
}

// Rotates, trims and rescales a decoded page: the part of the pipeline all decoders share.
static QImage finishPage(GreyscaleImage &img, int rot90, QSize screenSize, bool trim, bool manhwaMode,
                         PerfTimer &timer)
{
    if (rot90 != 0)
    {
        img = img.rotate(rot90);
        timer.lap("rotate");
    }

    // Long strips (manhwa) are told apart by their shape before trimming: the trimmed content of a page can
    // be a sliver (a gutter line on an empty page), as a strip it would become huge.
    QSize untrimmed = img.size();
    bool strip = manhwaMode && rot90 == 0 &&
                 calcRescaleSize(untrimmed, screenSize, false, true).height() > screenSize.height();

    if (trim)
    {
        auto trimRect = getTrimRect(img.buffer, img.width, img.height, img.width);

        // only margins: content that is a small part of the page isn't zoomed in on
        if (trimRect.isValid() && trimRect.width() * 3 >= img.width && trimRect.height() * 3 >= img.height)
            img = img.crop(trimRect);
        timer.lap("trim");
    }

    auto rescaleSize = calcRescaleSize(img.size(), screenSize, rot90 != 0, strip);

    // JPEG can't be taller than 65535 px, and very long strips would need too much memory
    const int maxHeight = 65500;
    const double maxPixels = 24e6;
    double shrink = qMin(1.0, double(maxHeight) / rescaleSize.height());
    shrink = qMin(shrink, std::sqrt(maxPixels / (double(rescaleSize.width()) * rescaleSize.height())));
    if (shrink < 1.0)
    {
        int width = qMax(16, int(rescaleSize.width() * shrink) & ~3);
        rescaleSize = QSize(width, qMax(1, int(rescaleSize.height() * shrink)));
    }

    QImage retimg = img.resizeToQImage(rescaleSize);
    timer.lap("resize");
    return retimg;
}
