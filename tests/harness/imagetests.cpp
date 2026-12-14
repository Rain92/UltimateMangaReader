// The image pipeline: transparent pages end up on white, and an image that would take too much memory is refused,
// not left to Qt's decoders (the fallback, they would need more). Needs no server.
#include <turbojpeg.h>

#include <QBuffer>
#include <QImage>
#include <QPainter>

#include "greyscaleimage.h"
#include "harness.h"
#include "imageprocessingnative.h"

// transparent paper with a black block in the middle
static QImage transparentPage()
{
    QImage page(400, 600, QImage::Format_ARGB32);
    page.fill(Qt::transparent);
    QPainter painter(&page);
    painter.fillRect(100, 200, 200, 200, Qt::black);
    painter.end();
    return page;
}

static QByteArray encoded(const QImage &image, const char *format, int quality)
{
    QByteArray data;
    QBuffer buffer(&data);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format, quality);
    return data;
}

// a 4:4:4 JPEG of one colour
static QByteArray flatJpeg(int width, int height, bool progressive)
{
    tjhandle handle = tj3Init(TJINIT_COMPRESS);
    tj3Set(handle, TJPARAM_QUALITY, 50);
    tj3Set(handle, TJPARAM_SUBSAMP, TJSAMP_444);
    tj3Set(handle, TJPARAM_PROGRESSIVE, progressive);
    QByteArray rgb(qsizetype(width) * height * 3, char(200));
    uchar *jpeg = nullptr;
    size_t size = 0;
    QByteArray result;
    if (tj3Compress8(handle, (const uchar *)rgb.constData(), width, 0, height, TJPF_RGB, &jpeg, &size) == 0)
        result = QByteArray((const char *)jpeg, size);
    tj3Free(jpeg);
    tj3Destroy(handle);
    return result;
}

// The header of a lossless WebP (VP8L) of that size without its image data: what the size checks read.
static QByteArray losslessWebpHeader(int width, int height)
{
    auto le32 = [](quint32 v)
    {
        const char bytes[] = {char(v), char(v >> 8), char(v >> 16), char(v >> 24)};
        return QByteArray(bytes, 4);
    };
    quint32 bits = quint32(width - 1) | quint32(height - 1) << 14;
    return "RIFF" + le32(4 + 8 + 6) + "WEBP" + "VP8L" + le32(5) + char(0x2f) + le32(bits) + char(0);
}

// The headers of a lossy WebP with alpha (VP8X, ALPH compressed losslessly, VP8) of that size without the data.
static QByteArray lossyAlphaWebpHeader(int width, int height)
{
    auto le = [](quint32 v, int bytes)
    {
        QByteArray result;
        for (int i = 0; i < bytes; i++)
            result.append(char(v >> (8 * i)));
        return result;
    };
    QByteArray vp8x = "VP8X" + le(10, 4) + char(0x10) + le(0, 3) + le(width - 1, 3) + le(height - 1, 3);
    QByteArray alph = "ALPH" + le(1, 4) + char(1) + char(0);
    // a key frame that is shown, the start code, the size
    QByteArray vp8 = "VP8 " + le(10, 4) + le(0x10, 3) + "\x9d\x01\x2a" + le(width, 2) + le(height, 2);
    QByteArray body = "WEBP" + vp8x + alph + vp8;
    return "RIFF" + le(body.size(), 4) + body;
}

static int grey(const QImage &image, int x, int y)
{
    return qGray(image.pixel(x, y));
}

int imageTests()
{
    int failures = 0;
    auto check = [&](const char *what, bool ok)
    {
        out << (ok ? "PASS " : "FAIL ") << what << "\n";
        out.flush();
        failures += !ok;
    };
    const QSize screen(1404, 1872);

    // --- transparent pages
    for (bool lossless : {false, true})
    {
        QByteArray webp = encoded(transparentPage(), "webp", lossless ? 100 : 90);
        GreyscaleImage img;
        bool loaded = img.loadFromWebp(webp);
        auto at = [&](int x, int y) { return uchar(img.buffer.at(y * img.width + x)); };
        check(lossless ? "a transparent lossless WebP is decoded natively, its paper white"
                       : "a transparent lossy WebP is decoded natively, its paper white",
              webp.mid(12, 4) == (lossless ? "VP8L" : "VP8X") && loaded && img.size() == QSize(400, 600) &&
                  at(10, 10) >= 250 && at(200, 300) <= 20);

        bool decoded = false;
        QImage page = processImageN(webp, screen, DoublePage90CW, false, false, &decoded);
        check(lossless ? "  and processed as a page (lossless)" : "  and processed as a page (lossy)",
              decoded && !page.isNull() && grey(page, 5, 5) >= 250 &&
                  grey(page, page.width() / 2, page.height() / 2) <= 20);
    }

    // Qt's decoders: GIFs, animated WebPs
    QImage page = processDecodedImage(transparentPage(), screen, DoublePage90CW, false, false);
    check("the Qt path puts transparent paper on white too",
          !page.isNull() && grey(page, 5, 5) >= 250 && grey(page, page.width() / 2, page.height() / 2) <= 20);
    {
        // half transparent black, and opaque red: (77 R + 150 G + 29 B + 128) >> 8 like the luma of the JPEGs
        QImage half(400, 600, QImage::Format_ARGB32), red(400, 600, QImage::Format_RGB32);
        half.fill(qRgba(0, 0, 0, 128));
        red.fill(qRgb(255, 0, 0));
        QImage halfPage = processDecodedImage(half, screen, DoublePage90CW, false, false);
        QImage redPage = processDecodedImage(red, screen, DoublePage90CW, false, false);
        check("  half transparent ink is half as dark, colours take their luma",
              grey(halfPage, 100, 100) == 127 && grey(redPage, 100, 100) == 77);
    }

    // --- the memory of the decoders
    // A progressive JPEG keeps all its coefficients until the last scan, at the full size: 4800 x 4800 at 4:4:4 takes
    // 138 MB, also when it's decoded at 1/4. As a baseline JPEG it's decoded at the reduced size only.
    QByteArray progressive = flatJpeg(4800, 4800, true);
    QByteArray baseline = flatJpeg(4800, 4800, false);
    {
        GreyscaleImage img;
        bool loaded = img.loadFromJpeg(progressive, QSize(1404, 1404));
        bool decoded = false;
        QImage page = processImageN(progressive, screen, DoublePage90CW, false, false, &decoded);
        check("a progressive JPEG that needs too much memory is refused, not left to Qt's decoders",
              !progressive.isEmpty() && !loaded && img.tooLarge && page.isNull() && decoded);

        bool tooLarge = false;
        check("  also as a cover", decodeToQImage(progressive, &tooLarge).isNull() && tooLarge);
    }
    {
        bool decoded = false;
        QImage page = processImageN(baseline, screen, DoublePage90CW, false, false, &decoded);
        check("a baseline JPEG of that size is decoded", !baseline.isEmpty() && decoded && !page.isNull());
    }
    {
        // 5.5 bytes per pixel: 4000 x 4000 takes 88 MB, 5000 x 5000 138 MB
        GreyscaleImage fits, tooLarge;
        fits.loadFromWebp(losslessWebpHeader(4000, 4000));
        tooLarge.loadFromWebp(losslessWebpHeader(5000, 5000));
        check("a lossless WebP counts its 32 bit decode", !fits.tooLarge && tooLarge.tooLarge);
    }
    {
        // 7.5 bytes per pixel: 3500 x 3500 takes 92 MB, 4400 x 4400 145 MB
        GreyscaleImage fits, tooLarge;
        fits.loadFromWebp(lossyAlphaWebpHeader(3500, 3500));
        tooLarge.loadFromWebp(lossyAlphaWebpHeader(4400, 4400));
        check("a lossy WebP with alpha counts the lossless decode of its alpha", !fits.tooLarge && tooLarge.tooLarge);
    }

    return failures;
}
