#include "downloadimageandrescalejob.h"

DownloadScaledImageJob::DownloadScaledImageJob(QNetworkAccessManager *networkManager,
                                               ImageProcessor *imageProcessor, const DownloadRequest &request,
                                               const QString &path, QSize screenSize, Settings *settings,
                                               const EncryptionDescriptor &encryption, const QString &appendUrl)
    : DownloadFileJob(networkManager, request, path),
      resultImage(nullptr),
      imageProcessor(imageProcessor),
      screenSize(screenSize),
      settings(settings),
      encryption(encryption),
      processingId(0),
      appendUrl(appendUrl),
      appendReply(),
      appendRetries(0),
      appendRetryTimer(),
      appendRetryHold(),
      pageData()
{
    QObject::connect(imageProcessor, &ImageProcessor::processed, this, &DownloadScaledImageJob::processingDone);
    QObject::connect(imageProcessor, &ImageProcessor::finished, this,
                     &DownloadScaledImageJob::processingFinished);

    appendRetryTimer.setSingleShot(true);
    QObject::connect(&appendRetryTimer, &QTimer::timeout, this,
                     [this]()
                     {
                         appendRetryHold.reset();
                         if (!isFinished())
                             gatedAttempt([this]() { downloadAppendix(); });
                     });
}

DownloadScaledImageJob::~DownloadScaledImageJob()
{
    // the QNetworkAccessManager deletes its replies when it is destroyed first
    if (!managerGuard)
        (void)appendReply.release();
}

QString DownloadScaledImageJob::prepareTarget()
{
    // the image processor saves the page
    QDir().mkpath(QFileInfo(filepath).path());
    return {};
}

void DownloadScaledImageJob::readyRead()
{
    // the data is read when the download finished, it is processed before it's saved
}

void DownloadScaledImageJob::replySucceeded()
{
    pageData = reply->readAll();

    if (!appendUrl.isEmpty())
    {
        downloadAppendix();
        return;
    }

    process({});
}

void DownloadScaledImageJob::resetState()
{
    DownloadFileJob::resetState();
    appendReply.reset();
    appendRetries = 0;
    pageData.clear();
    processingId = 0;
}

void DownloadScaledImageJob::abortRequests()
{
    DownloadFileJob::abortRequests();
    appendRetryTimer.stop();
    appendRetryHold.reset();
    if (appendReply)
    {
        appendReply->disconnect(this);
        appendReply->abort();
    }
}

void DownloadScaledImageJob::downloadAppendix()
{
    appendReply.reset(send(appendUrl));

    QObject::connect(appendReply.get(), &QNetworkReply::finished, this,
                     &DownloadScaledImageJob::appendixFinished);
}

void DownloadScaledImageJob::appendixFinished()
{
    if (isFinished())
        return;

    if (appendReply->error() == QNetworkReply::NoError)
    {
        process(appendReply->readAll());
        return;
    }

    // retried like the page, with retries of its own
    qint64 delay = nextRetryDelay(appendReply.get(), appendRetries);
    if (delay >= 0)
    {
        appendRetries++;
        qDebug() << "Retrying the page appendix in" << delay << "ms:" << appendUrl << appendReply->errorString();
        // no standby until then, it would stop the timer
        appendRetryHold = holdActivity();
        // not right away: this runs in a signal of the reply that downloadAppendix() deletes
        appendRetryTimer.start(int(delay));
        return;
    }

    // Without a complete answer (no connection, a timeout, throttling) the whole page fails: saved without it, a
    // later download wouldn't try again.
    int status = appendReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status < 400 || status == 408 || status == 429)
    {
        auto error = replyError(appendReply.get());
        error.message = "Couldn't download the rest of the page: " + appendReply->errorString();
        finishFailed(error);
        return;
    }

    // some of them are missing at the source (e.g. the permanent 503s of Mangakakalot's CDN), the page is still
    // readable without it
    qDebug() << "Page appendix not loaded, using the page only:" << appendUrl << appendReply->errorString();
    process({});
}

void DownloadScaledImageJob::process(const QByteArray &appendData)
{
    // the image is processed on the image processor's thread, see processingFinished()
    ImageProcessingRequest request;
    request.data = pageData;
    request.appendData = appendData;
    pageData.clear();
    request.filepath = filepath;
    request.screenSize = screenSize;
    request.doublePageMode = settings->doublePageMode;
    request.trim = settings->trimPages;
    request.manhwaMode = settings->manhwaMode;
    request.encryption = encryption;

    processingId = imageProcessor->process(request);
}

void DownloadScaledImageJob::processingDone(quint64 id, const QImage &image)
{
    if (id != processingId || isFinished() || image.isNull())
        return;

    resultImage.reset(new QImage(image));
    emit imageReady();
}

void DownloadScaledImageJob::processingFinished(quint64 id, const QImage &image, bool saved)
{
    if (id != processingId || isFinished())
        return;

    if (image.isNull())
    {
        finishFailed({Error::Failed, "Failed to load or process image.", 0});
        return;
    }
    // the image is fine, the storage isn't (e.g. full)
    if (!saved)
    {
        finishFailed({Error::Storage, "Couldn't save the page (is the storage full?)", 0});
        return;
    }

    if (!resultImage)
        resultImage.reset(new QImage(image));
    finishCompleted();
}
