#include "greyscaleimage.h"

#include <png.h>
#include <turbojpeg.h>

#include <QDebug>
#include <QFile>
#include <QScopeGuard>
#include <algorithm>
#include <cstring>

#include "imagerotate.h"
#include "perftimer.h"
#include "simdkernels.h"
#include "thirdparty/simdimageresize.h"

#include <webp/decode.h>

#include <QSaveFile>

#define JPEG_MAGIC_NUMBER_0 (char)0xFF
#define JPEG_MAGIC_NUMBER_1 (char)0xD8

#define PNG_MAGIC_NUMBER_0 (char)0x89
#define PNG_MAGIC_NUMBER_1 (char)0x50

bool decodedSizeAllowed(qint64 width, qint64 height, double bytesPerPixel)
{
    // a few times the size of the largest real pages (long strips), small enough for the 512 MB devices
    const qint64 maxPixels = 48 * 1000 * 1000;
    bool allowed = width > 0 && height > 0 && width * height <= maxPixels &&
                   width * height * bytesPerPixel <= maxDecodeMemoryMB * 1024.0 * 1024.0;
    if (!allowed)
        qDebug() << "Image too large to decode:" << width << "x" << height << "at" << bytesPerPixel << "bytes per pixel";
    return allowed;
}

bool isJpeg(const QByteArray &buffer)
{
    return buffer.size() > 2 && buffer.data()[0] == JPEG_MAGIC_NUMBER_0 &&
           buffer.data()[1] == JPEG_MAGIC_NUMBER_1;
}

bool isPng(const QByteArray &buffer)
{
    return buffer.size() > 2 && buffer.data()[0] == PNG_MAGIC_NUMBER_0 &&
           buffer.data()[1] == PNG_MAGIC_NUMBER_1;
}

bool isWebp(const QByteArray &buffer)
{
    return buffer.size() >= 12 && memcmp(buffer.constData(), "RIFF", 4) == 0 &&
           memcmp(buffer.constData() + 8, "WEBP", 4) == 0;
}

bool readWebpSize(const QByteArray &data, QSize &size)
{
    int width = 0, height = 0;
    if (!WebPGetInfo((const uint8_t *)data.constData(), data.size(), &width, &height))
        return false;
    size = QSize(width, height);
    return true;
}

bool readImageSize(const QByteArray &header, QSize &size)
{
    const auto *d = reinterpret_cast<const uchar *>(header.constData());
    const int n = header.size();

    if (isWebp(header))
        return readWebpSize(header, size);

    if (isPng(header))
    {
        // the IHDR chunk comes first
        if (n < 24 || memcmp(d + 12, "IHDR", 4) != 0)
            return false;
        auto be32 = [d](int i) { return int(uint(d[i]) << 24 | d[i + 1] << 16 | d[i + 2] << 8 | d[i + 3]); };
        size = QSize(be32(16), be32(20));
        return size.isValid();
    }

    if (isJpeg(header))
    {
        // the decoder's header parsing wants everything up to the scan, the frame header is enough here
        int i = 2;
        while (i + 9 < n)
        {
            if (d[i] != 0xff)
                return false;
            const uchar marker = d[i + 1];
            if (marker == 0xff)
            {
                i++;
                continue;
            }
            // SOF0-SOF15 except DHT (c4), JPG (c8) and DAC (cc)
            if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc)
            {
                size = QSize(d[i + 7] << 8 | d[i + 8], d[i + 5] << 8 | d[i + 6]);
                return size.isValid();
            }
            i += 2 + (d[i + 2] << 8 | d[i + 3]);
        }
    }

    return false;
}

namespace
{
struct TjHandle
{
    explicit TjHandle(int initType) : handle(tj3Init(initType)) {}
    ~TjHandle()
    {
        if (handle)
            tj3Destroy(handle);
    }
    operator tjhandle() const { return handle; }
    tjhandle handle;
};

// Reads the header and returns the image size, or an invalid size on error (a warning has the size).
QSize jpegHeaderSize(tjhandle handle, const QByteArray &data)
{
    if (tj3DecompressHeader(handle, (const uchar *)data.constData(), data.size()) < 0 &&
        tj3GetErrorCode(handle) != TJERR_WARNING)
        return QSize();

    return QSize(tj3Get(handle, TJPARAM_JPEGWIDTH), tj3Get(handle, TJPARAM_JPEGHEIGHT));
}

// Whether the JPEG whose header was read may be decoded at outSize. A progressive one also keeps the coefficients of
// the whole image until its last scan: 2 bytes per sample of every component, at the full size (also when it's
// decoded smaller).
bool jpegDecodeAllowed(tjhandle handle, QSize jpegSize, QSize outSize)
{
    if (!decodedSizeAllowed(outSize.width(), outSize.height()))
        return false;
    if (tj3Get(handle, TJPARAM_PROGRESSIVE) != 1)
        return true;

    double samplesPerPixel;
    switch (tj3Get(handle, TJPARAM_SUBSAMP))
    {
        case TJSAMP_GRAY:
            samplesPerPixel = 1;
            break;
        case TJSAMP_420:
        case TJSAMP_411:
        case TJSAMP_441:
            samplesPerPixel = 1.5;
            break;
        case TJSAMP_422:
        case TJSAMP_440:
            samplesPerPixel = 2;
            break;
        default:  // 4:4:4, or sampling factors TurboJPEG has no name for
        {
            int colorspace = tj3Get(handle, TJPARAM_COLORSPACE);
            samplesPerPixel = colorspace == TJCS_CMYK || colorspace == TJCS_YCCK ? 4 : 3;
        }
    }
    return decodedSizeAllowed(jpegSize.width(), jpegSize.height(), 2 * samplesPerPixel);
}

// The largest reduction (N/8) the decoder offers that still yields at least minSize.
tjscalingfactor chooseScalingFactor(QSize jpegSize, QSize minSize)
{
    tjscalingfactor best = TJUNSCALED;
    if (!minSize.isValid())
        return best;

    int count = 0;
    tjscalingfactor *factors = tj3GetScalingFactors(&count);
    if (!factors)
        return best;

    double bestRatio = 1.0;
    for (int i = 0; i < count; i++)
    {
        const tjscalingfactor factor = factors[i];
        // Measured on the Cortex-A9: entropy decoding dominates, so a reduced size IDCT only pays off
        // from 1/2 downwards (about 20% for 1/2, more for 3/8 and below). 5/8, 3/4 and 7/8 use the
        // scalar IDCTs with nearly full size output and are slower than a full decode.
        if (factor.num * 2 > factor.denom)
            continue;
        if (TJSCALED(jpegSize.width(), factor) < minSize.width() ||
            TJSCALED(jpegSize.height(), factor) < minSize.height())
            continue;
        double ratio = (double)factor.num / factor.denom;
        if (ratio < bestRatio)
        {
            bestRatio = ratio;
            best = factor;
        }
    }
    return best;
}

// Decodes into dst (height rows of pitch bytes). Data that libjpeg only warns about (e.g. a truncated file) still
// gives the whole image, the part that is missing comes out grey (blocks without their data).
bool decodeJpeg(tjhandle handle, const QByteArray &data, uchar *dst, int pitch, int height)
{
    tj3Set(handle, TJPARAM_FASTDCT, 1);
    tj3Set(handle, TJPARAM_FASTUPSAMPLE, 1);
    // TurboJPEG's own limit for the buffers of progressive JPEGs, above that of jpegDecodeAllowed: for what its
    // estimate doesn't see
    tj3Set(handle, TJPARAM_MAXMEMORY, 2 * maxDecodeMemoryMB);
    memset(dst, 0xff, size_t(pitch) * height);
    if (tj3Decompress8(handle, (const uchar *)data.constData(), data.size(), dst, pitch, TJPF_GRAY) == 0)
        return true;
    if (tj3GetErrorCode(handle) != TJERR_WARNING)
        return false;

    // A fatal error after a warning is reported as a warning too. The rows it skipped stay white: a progressive
    // file decodes nothing then, a baseline one the rows before the error.
    qDebug() << "JPEG warning:" << tj3GetErrorStr(handle);
    return std::any_of(dst, dst + size_t(pitch) * height, [](uchar c) { return c != 0xff; });
}

// White, for transparent parts (libpng would blend them with whatever is in the buffer otherwise).
const png_color pngBackground = {255, 255, 255};

// Puts the luma of a transparent image on white paper, like pngBackground: 255 - (255 - y) * a / 255.
void blendOntoWhite(uchar *luma, const uchar *alpha, int count)
{
    for (int i = 0; i < count; i++)
    {
        int ink = (255 - luma[i]) * alpha[i] + 128;
        luma[i] = uchar(255 - ((ink + (ink >> 8)) >> 8));
    }
}

bool beginPngRead(png_image &image, const QByteArray &data)
{
    memset(&image, 0, (sizeof image));
    image.version = PNG_IMAGE_VERSION;

    if (!png_image_begin_read_from_memory(&image, data.constData(), data.size()))
        return false;

    // 16-bit samples without gamma information are sRGB, like Qt and the browsers take them (libpng would take them
    // for linear and brighten them). Set after the begin, which resets the flags.
    image.flags |= PNG_IMAGE_FLAG_16BIT_sRGB;
    image.format = PNG_FORMAT_GRAY;
    return true;
}
}  // namespace

bool readJpegSize(const QByteArray &data, QSize &size)
{
    TjHandle handle(TJINIT_DECOMPRESS);
    if (!handle)
        return false;

    size = jpegHeaderSize(handle, data);
    return size.isValid();
}

QImage decodeToQImage(const QByteArray &data, bool *tooLarge)
{
    if (tooLarge)
        *tooLarge = false;

    if (isJpeg(data))
    {
        TjHandle handle(TJINIT_DECOMPRESS);
        if (!handle)
            return QImage();

        QSize size = jpegHeaderSize(handle, data);
        if (!size.isValid())
            return QImage();
        if (!jpegDecodeAllowed(handle, size, size))
        {
            if (tooLarge)
                *tooLarge = true;
            return QImage();
        }

        QImage image(size, QImage::Format_Grayscale8);
        if (image.isNull() || !decodeJpeg(handle, data, image.bits(), image.bytesPerLine(), image.height()))
            return QImage();

        return image;
    }
    else if (isPng(data))
    {
        png_image pngImage;
        if (!beginPngRead(pngImage, data))
            return QImage();

        if (!decodedSizeAllowed(pngImage.width, pngImage.height))
        {
            png_image_free(&pngImage);
            if (tooLarge)
                *tooLarge = true;
            return QImage();
        }

        QImage image(pngImage.width, pngImage.height, QImage::Format_Grayscale8);
        if (image.isNull())
        {
            png_image_free(&pngImage);
            return QImage();
        }
        if (!png_image_finish_read(&pngImage, &pngBackground, image.bits(), image.bytesPerLine(), NULL))
            return QImage();

        return image;
    }

    return QImage();
}

bool saveQImageAsJpeg(const QImage &image, const QString &path, int quality)
{
    if (image.format() != QImage::Format_Grayscale8)
        return false;

    PerfTimer timer("saveJpeg");
    TjHandle handle(TJINIT_COMPRESS);
    if (!handle)
        return false;

    tj3Set(handle, TJPARAM_QUALITY, quality);
    tj3Set(handle, TJPARAM_SUBSAMP, TJSAMP_GRAY);
    tj3Set(handle, TJPARAM_FASTDCT, 1);

    uchar *jpegBuf = nullptr; /* Dynamically allocate the JPEG buffer */
    size_t jpegSize = 0;
    // also when it fails, it can have allocated the buffer
    auto bufferGuard = qScopeGuard([&] { tj3Free(jpegBuf); });

    if (tj3Compress8(handle, image.constBits(), image.width(), image.bytesPerLine(), image.height(),
                     TJPF_GRAY, &jpegBuf, &jpegSize) < 0)
        return false;

    timer.lap("encode");

    // the reader takes an existing file for a finished page, it mustn't see one that is still written
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    if (file.write((const char *)jpegBuf, jpegSize) != qint64(jpegSize))
    {
        file.cancelWriting();
        return false;
    }
    timer.lap("write");

    bool committed = file.commit();
    timer.lap("commit");
    return committed;
}

GreyscaleImage::GreyscaleImage() : buffer(), width(0), height(0), tooLarge(false) {}

GreyscaleImage::GreyscaleImage(QSize size, QByteArray &&imageBuffer)
    : buffer(std::move(imageBuffer)), width(size.width()), height(size.height()), tooLarge(false)
{
    Q_ASSERT(buffer.size() == width * height);
}

bool GreyscaleImage::isValid() const
{
    return width > 0 && height > 0 && buffer.size() == width * height;
}

bool GreyscaleImage::isNull() const
{
    return !isValid();
}

QSize GreyscaleImage::size() const
{
    return QSize(width, height);
}

bool GreyscaleImage::loadFromEncoded(const QByteArray &data)
{
    if (isPng(data))
    {
        return loadFromPng(data);
    }
    else if (isJpeg(data))
    {
        return loadFromJpeg(data);
    }
    else if (isWebp(data))
    {
        return loadFromWebp(data);
    }
    else
    {
        return false;
    }
}

bool GreyscaleImage::loadFromJpeg(const QByteArray &data, QSize minSize)
{
    TjHandle handle(TJINIT_DECOMPRESS);
    if (!handle)
        return false;

    QSize jpegSize = jpegHeaderSize(handle, data);
    if (!jpegSize.isValid())
        return false;

    tjscalingfactor factor = chooseScalingFactor(jpegSize, minSize);
    if (tj3SetScalingFactor(handle, factor) < 0)
        return false;

    width = TJSCALED(jpegSize.width(), factor);
    height = TJSCALED(jpegSize.height(), factor);
    tooLarge = !jpegDecodeAllowed(handle, jpegSize, QSize(width, height));
    if (tooLarge)
        return false;

    buffer.resize(width * height);
    return decodeJpeg(handle, data, (uchar *)buffer.data(), width, height);
}

bool GreyscaleImage::loadFromPng(const QByteArray &data)
{
    png_image image;
    if (!beginPngRead(image, data))
        return false;

    tooLarge = !decodedSizeAllowed(image.width, image.height);
    if (tooLarge)
    {
        png_image_free(&image);
        return false;
    }

    width = image.width;
    height = image.height;

    buffer.resize(width * height);

    if (!png_image_finish_read(&image, &pngBackground, buffer.data(), 0, NULL))
        return false;

    return true;
}

static void resizeBilinear(const uchar *src, int srcWidth, int srcHeight, uchar *dst, int dstWidth,
                           int dstHeight, int dstStride)
{
    // Simd interpolates a pixel with its right neighbour, a single column has none (it reads before the row): the
    // column is doubled, which gives the same result
    QByteArray doubled;
    if (srcWidth == 1)
    {
        doubled.resize(qsizetype(srcHeight) * 2);
        uchar *d = (uchar *)doubled.data();
        for (int y = 0; y < srcHeight; y++)
            d[2 * y] = d[2 * y + 1] = src[y];
        src = d;
        srcWidth = 2;
    }

#ifdef __ARM_NEON__
    // the NEON version works on 16 pixels at a time (and asserts that the target has them)
    if (dstWidth >= 16)
    {
        Simd::Neon::ResizeBilinear(src, srcWidth, srcHeight, srcWidth, dst, dstWidth, dstHeight, dstStride, 1);
        return;
    }
#endif
    Simd::Base::ResizeBilinear(src, srcWidth, srcHeight, srcWidth, dst, dstWidth, dstHeight, dstStride, 1);
}

QImage GreyscaleImage::resizeToQImage(QSize newSize) const
{
    QImage image(newSize, QImage::Format_Grayscale8);
    if (image.isNull())
        return image;
    resizeBilinear((const uchar *)buffer.constData(), width, height, image.bits(), image.width(),
                   image.height(), image.bytesPerLine());
    return image;
}

GreyscaleImage GreyscaleImage::rotate(int rotation) const
{
    if (rotation % 90 != 0)
        return GreyscaleImage();

    int rot = ((rotation % 360) + 360) % 360;
    if (rot == 0)
        return *this;

    int nw = rot == 180 ? width : height;
    int nh = rot == 180 ? height : width;

    QByteArray newBuffer(width * height, Qt::Uninitialized);
    rotateBuffer((const uint8_t *)buffer.constData(), width, height, rot, (uint8_t *)newBuffer.data());

    return GreyscaleImage({nw, nh}, std::move(newBuffer));
}

GreyscaleImage GreyscaleImage::crop(QRect rect) const
{
    if (!rect.isValid() || !QRect(0, 0, width, height).contains(rect))
        return *this;

    QByteArray newBuffer;
    newBuffer.resize(rect.width() * rect.height());
    for (int c = 0, p1 = width * rect.y() + rect.x(), p2 = 0; c < rect.height();
         c++, p1 += width, p2 += rect.width())
    {
        std::memcpy(newBuffer.data() + p2, buffer.constData() + p1, rect.width());
    }

    return GreyscaleImage(rect.size(), std::move(newBuffer));
}

bool GreyscaleImage::loadFromWebp(const QByteArray &data)
{
    WebPDecoderConfig config;
    if (!WebPInitDecoderConfig(&config))
        return false;

    const uint8_t *bytes = (const uint8_t *)data.constData();
    if (WebPGetFeatures(bytes, data.size(), &config.input) != VP8_STATUS_OK)
        return false;

    // animated pages are rare, leave them to the generic decoder
    if (config.input.has_animation)
        return false;

    const int outWidth = config.input.width;
    const int outHeight = config.input.height;
    // Y, U and V take 1.5 bytes per pixel, the alpha plane 1 more. A lossy one decodes its alpha into a buffer of its
    // own first (1), and an alpha that is compressed losslessly (the usual) needs the 32 bit pixels of the lossless
    // decoder as well (4). Lossless decodes into 32 bit ARGB first.
    const bool alpha = config.input.has_alpha;
    const bool lossless = config.input.format == 2;
    tooLarge = !decodedSizeAllowed(outWidth, outHeight, 1.5 + (alpha ? (lossless ? 1 : 6) : 0) + (lossless ? 4 : 0));
    if (tooLarge)
        return false;

    // Only the luma plane is wanted (the same BT.601 Y the JPEG path yields), but the chroma planes
    // still need somewhere to go.
    const int uvWidth = (outWidth + 1) / 2;
    const int uvHeight = (outHeight + 1) / 2;
    QByteArray chroma(2 * uvWidth * uvHeight, Qt::Uninitialized);
    QByteArray alphaPlane(alpha ? outWidth * outHeight : 0, Qt::Uninitialized);

    buffer.resize(outWidth * outHeight);

    config.output.colorspace = alpha ? MODE_YUVA : MODE_YUV;
    config.output.is_external_memory = 1;
    config.output.width = outWidth;
    config.output.height = outHeight;
    WebPYUVABuffer &yuv = config.output.u.YUVA;
    yuv.y = (uint8_t *)buffer.data();
    yuv.y_stride = outWidth;
    yuv.y_size = outWidth * outHeight;
    yuv.u = (uint8_t *)chroma.data();
    yuv.u_stride = uvWidth;
    yuv.u_size = uvWidth * uvHeight;
    yuv.v = yuv.u + yuv.u_size;
    yuv.v_stride = uvWidth;
    yuv.v_size = uvWidth * uvHeight;
    if (alpha)
    {
        yuv.a = (uint8_t *)alphaPlane.data();
        yuv.a_stride = outWidth;
        yuv.a_size = alphaPlane.size();
    }

    const VP8StatusCode status = WebPDecode(bytes, data.size(), &config);
    WebPFreeDecBuffer(&config.output);  // no-op for external memory
    if (status != VP8_STATUS_OK)
        return false;

    width = outWidth;
    height = outHeight;
    expandLumaRange((uchar *)buffer.data(), width * height);
    if (alpha)
        blendOntoWhite((uchar *)buffer.data(), (const uchar *)alphaPlane.constData(), width * height);
    return true;
}
