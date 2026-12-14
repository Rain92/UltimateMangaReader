#pragma once

#include <QImage>

#include "downloadfilejob.h"
#include "imageprocessor.h"
#include "settings.h"

// Downloads a page and saves it processed for the screen (see processDownloadedImage()).
class DownloadScaledImageJob : public DownloadFileJob
{
    Q_OBJECT

public:
    DownloadScaledImageJob(QNetworkAccessManager *networkManager, ImageProcessor *imageProcessor,
                           const DownloadRequest &request, const QString &path, QSize screenSize,
                           Settings *settings, const EncryptionDescriptor &encryption = {},
                           const QString &appendUrl = {});
    virtual ~DownloadScaledImageJob();

    // the processed page, when it was downloaded (not when the file was there already)
    QSharedPointer<QImage> resultImage;

signals:
    // The page is processed (resultImage), it is being saved: completed() follows when it's done.
    void imageReady();

protected:
    void resetState() override;
    void abortRequests() override;
    QString prepareTarget() override;
    void readyRead() override;
    void replySucceeded() override;

private:
    ImageProcessor *imageProcessor;
    QSize screenSize;
    Settings *settings;
    EncryptionDescriptor encryption;
    quint64 processingId;

    // the rest of the page, cut off by the source into another image: it is downloaded after the page and
    // stitched below it, without it if it can't be loaded
    QString appendUrl;
    std::unique_ptr<QNetworkReply> appendReply;
    int appendRetries;
    QTimer appendRetryTimer;
    // held while it waits to try the appendix again, see holdActivity()
    std::shared_ptr<void> appendRetryHold;
    QByteArray pageData;

    void downloadAppendix();
    void appendixFinished();
    void process(const QByteArray &appendData);
    void processingDone(quint64 id, const QImage &image);
    void processingFinished(quint64 id, const QImage &image, bool saved);
};
