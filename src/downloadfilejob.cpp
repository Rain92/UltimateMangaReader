#include "downloadfilejob.h"

DownloadFileJob::DownloadFileJob(QNetworkAccessManager *networkManager, const DownloadRequest &request,
                                 const QString &localFilePath, bool overwrite)
    : DownloadJobBase(networkManager, request), filepath(localFilePath), overwrite(overwrite), partFile()
{
}

DownloadRequest DownloadFileJob::defaultRequest(const QString &url, const HttpHeaders &headers)
{
    DownloadRequest request;
    request.url = url;
    request.headers = headers;
    request.timeout = 0;
    request.transferTimeout = 20000;
    request.maxRetries = 2;
    request.retryDelay = 1000;
    return request;
}

void DownloadFileJob::startAttempt()
{
    if (!overwrite && QFile::exists(filepath))
    {
        finishCompleted();
        return;
    }

    QString error = prepareTarget();
    if (!error.isEmpty())
    {
        finishFailed({Error::Storage, error, 0});
        return;
    }

    reply.reset(send(request.url));
    QObject::connect(reply.get(), &QNetworkReply::readyRead, this, &DownloadFileJob::readyRead);
    QObject::connect(reply.get(), &QNetworkReply::finished, this, &DownloadFileJob::replyFinished);
}

QString DownloadFileJob::prepareTarget()
{
    QDir().mkpath(QFileInfo(filepath).path());

    partFile.setFileName(filepath + ".part");
    if (!partFile.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return "Can't create file: " + partFile.errorString();

    return {};
}

void DownloadFileJob::readyRead()
{
    auto data = reply->readAll();
    if (partFile.write(data) != data.size())
        abortWith({Error::Storage, "Can't write file: " + partFile.errorString(), 0});
}

void DownloadFileJob::abortRequests()
{
    DownloadJobBase::abortRequests();
    if (partFile.isOpen())
    {
        partFile.close();
        partFile.remove();
    }
}

void DownloadFileJob::replyFinished()
{
    takeResponse(reply.get());

    if (reply->error() == QNetworkReply::NoError)
    {
        replySucceeded();
        return;
    }

    if (partFile.isOpen())
    {
        partFile.close();
        partFile.remove();
    }

    // Only the last attempt counts as failed, until then the job is handed out to whoever asks for the same
    // file.
    if (!retryLater(reply.get()))
        finishFailed(replyError(reply.get()));
}

void DownloadFileJob::replySucceeded()
{
    // the last data, if there was no readyRead for it
    readyRead();
    if (isFinished())
        return;

    bool flushed = partFile.flush();
    partFile.close();
    if (!flushed || partFile.error() != QFileDevice::NoError)
    {
        QString error = "Can't write file: " + partFile.errorString();
        partFile.remove();
        finishFailed({Error::Storage, error, 0});
        return;
    }

    // another job may have saved it meanwhile (rename doesn't overwrite)
    if (overwrite)
        QFile::remove(filepath);
    if (QFile::exists(filepath))
        partFile.remove();
    else if (!partFile.rename(filepath))
    {
        QString error = "Can't save file: " + partFile.errorString();
        partFile.remove();
        finishFailed({Error::Storage, error, 0});

        return;
    }

    finishCompleted();
}
