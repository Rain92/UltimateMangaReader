#include "imageprocessor.h"

#include <QImageReader>

#include "greyscaleimage.h"
#include "imageprocessingnative.h"
#include "imageprocessingqt.h"
#include "perftimer.h"
#include "utils.h"

QImage processDownloadedImage(const ImageProcessingRequest &request)
{
    PerfTimer timer("processImage");

    QByteArray array = request.data;
    QByteArray appendArray = request.appendData;

    if (request.encryption.type == XorEncryption)
    {
        decryptXorInplace(array, request.encryption.key);
        decryptXorInplace(appendArray, request.encryption.key);
        timer.lap("decrypt");
    }

    QImage pimg;

    if (!appendArray.isEmpty())
    {
        pimg = processStitchedImageN(array, appendArray, request.screenSize, request.doublePageMode, request.trim,
                                     request.manhwaMode);
        if (pimg.isNull())
            qDebug() << "Stitching failed, using the first part only:" << request.filepath;
    }

    bool decoded = false;
    if (pimg.isNull() && (isJpeg(array) || isPng(array) || isWebp(array)))
        pimg = processImageN(array, request.screenSize, request.doublePageMode, request.trim, request.manhwaMode,
                             &decoded);

    // Qt's decoders are for what the native ones can't decode, they wouldn't do better with the rest
    if (pimg.isNull() && !decoded)
    {
        qDebug() << "Fast decoding failed, using fallback!";

        pimg = processImageQt(array, request.screenSize, request.doublePageMode, request.trim,
                              request.manhwaMode);
    }

    return pimg;
}

ImageProcessor::ImageProcessor(QObject *parent)
    : QObject(parent), thread(), worker(), nextId(0), pending(0)
{
    thread.setObjectName("imageprocessor");
    worker.moveToThread(&thread);
    thread.start();

    // page turns on the gui thread shouldn't have to wait for preloads
    QMetaObject::invokeMethod(&worker, [] { lowerThreadPriority(); }, Qt::QueuedConnection);

    // Qt's decoders (the fallback, covers) get the limit of the native ones, not Qt's default of 256 MB
    QImageReader::setAllocationLimit(maxDecodeMemoryMB);
}

ImageProcessor::~ImageProcessor()
{
    // The running request finishes first, and so do the ones that were already queued when the worker started its
    // current batch of events (the loop only stops after the batch). The ones posted later are dropped.
    thread.quit();
    thread.wait();
}

quint64 ImageProcessor::process(const ImageProcessingRequest &request)
{
    const quint64 id = ++nextId;
    pending.ref();

    QMetaObject::invokeMethod(
        &worker,
        [this, id, request]
        {
            QImage image;
            bool saved = false;
            try
            {
                image = processDownloadedImage(request);
                // e.g. the page the reader waits for shows up while it is saved
                emit processed(id, image);
                saved = !image.isNull() && saveQImageAsJpeg(image, request.filepath);
                if (!image.isNull() && !saved)
                    qDebug() << "Couldn't save" << request.filepath;
            }
            catch (const std::bad_alloc &)
            {
                // an exception would end the thread's event loop and the app with it. A failure, also after
                // the processing (the page isn't saved).
                image = QImage();
                saved = false;
                qDebug() << "Out of memory processing" << request.filepath;
            }
            emit finished(id, image, saved);
            pending.deref();
        },
        Qt::QueuedConnection);

    return id;
}

bool ImageProcessor::isBusy() const
{
    return pending.loadRelaxed() > 0;
}
