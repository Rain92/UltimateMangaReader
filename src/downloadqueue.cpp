#include "downloadqueue.h"

#include "utils.h"

DownloadQueue::DownloadQueue(NetworkManager* networkManager, const QList<QString>& urls,
                             int parallelDownloads,
                             std::function<void(QSharedPointer<DownloadBufferJob>)> lambda,
                             bool cancelOnError, int individualTimeout,
                             std::function<HttpHeaders(const QString&)> headersFor)
    : QObject(),
      totalJobs(urls.count()),
      completed(0),
      errors(0),
      lastError(),
      cancelOnError(cancelOnError),
      networkManager(networkManager),
      running(),
      type(DownloadTypeString),
      parallelDownloads(parallelDownloads),
      jobDescriptorQueue(),
      lambda(lambda),
      individualTimeout(individualTimeout),
      headersFor(headersFor),
      cancellationToken(nullptr),
      cancelled(false)
{
    for (const auto& url : urls)
        jobDescriptorQueue.append(FileDownloadDescriptor({url, {}, {}, {}}, ""));
}

DownloadQueue::DownloadQueue(NetworkManager* networkManager, const QList<FileDownloadDescriptor>& urlAndPaths,
                             int parallelDownloads, bool cancelOnError)
    : QObject(),
      totalJobs(urlAndPaths.count()),
      completed(0),
      errors(0),
      lastError(),
      cancelOnError(cancelOnError),
      networkManager(networkManager),
      running(),
      type(DownloadTypeScaledImage),
      parallelDownloads(parallelDownloads),
      jobDescriptorQueue(),
      lambda(nullptr),
      individualTimeout(-1),
      headersFor(nullptr),
      cancellationToken(nullptr),
      cancelled(false)
{
    this->jobDescriptorQueue.append(urlAndPaths);
}

void DownloadQueue::start()
{
    while (!jobDescriptorQueue.empty() && running.size() < parallelDownloads)
        startSingle();
}

void DownloadQueue::startSingle()
{
    if (jobDescriptorQueue.empty())
        return;

    auto descriptor = jobDescriptorQueue.dequeue();

    QSharedPointer<DownloadJobBase> job;

    if (type == DownloadTypeString)
    {
        DownloadRequest request;
        request.url = descriptor.image.url;
        request.headers = headersFor ? headersFor(descriptor.image.url) : HttpHeaders();
        request.timeout = individualTimeout;
        job = networkManager->download(request);
    }
    else  // if (type == DownloadTypeScaledImage)
        job = networkManager->downloadAsScaledImage(descriptor.image, descriptor.path, descriptor.retries);

    auto download = std::make_shared<RunningDownload>(RunningDownload{job, {}, {}});
    running.append(download);

    // a job that is done already (e.g. the same file was downloaded before) still signals, that may have
    // happened before the connections
    if (job->isFinished())
    {
        QMetaObject::invokeMethod(
            this, [this, download]() { downloadFinished(download, download->job->isCompleted); },
            Qt::QueuedConnection);
        return;
    }

    download->completed = QObject::connect(job.get(), &DownloadJobBase::completed, this,
                                           [this, download]() { downloadFinished(download, true); });
    download->failed = QObject::connect(job.get(), &DownloadJobBase::downloadError, this,
                                        [this, download]() { downloadFinished(download, false); });
}

void DownloadQueue::downloadFinished(std::shared_ptr<RunningDownload> download, bool success)
{
    // released meanwhile (releaseRunning())
    if (!running.removeOne(download))
        return;
    // Qt skips the connections that are removed while the signal is emitted: those of another download of the
    // same job have to stay
    QObject::disconnect(download->completed);
    QObject::disconnect(download->failed);

    const auto& job = download->job;
    auto fileJob = job.dynamicCast<DownloadFileJob>();
    QString path = fileJob ? fileJob->filepath : QString();

    if (success)
    {
        if (lambda != nullptr)
        {
            auto jobS = job.dynamicCast<DownloadBufferJob>();
            if (jobS != nullptr)
                lambda(jobS);
        }
        emit singleDownloadCompleted(job->request.url, path);
    }
    else
    {
        errors++;
        lastError = job->error;
        if (cancelOnError)
            clearQueue();
        emit singleDownloadFailed(job->request.url, path, job->error);
    }

    // counts as one error
    if (!cancelled && cancellationToken != nullptr && *cancellationToken)
    {
        cancelled = true;
        errors++;
        lastError = {Error::Cancelled, "Download cancelled", 0};

        clearQueue();
    }

    completed++;
    emit progress(completed, totalJobs, errors);

    if (running.isEmpty() && jobDescriptorQueue.isEmpty())
        emit allCompleted();
    else
        start();
}

void DownloadQueue::appendDownload(const FileDownloadDescriptor& urlAndPaths)
{
    totalJobs++;

    this->jobDescriptorQueue.append(urlAndPaths);
    start();
}

void DownloadQueue::appendDownloads(const QList<FileDownloadDescriptor>& urlAndPaths)
{
    totalJobs += urlAndPaths.count();

    this->jobDescriptorQueue.append(urlAndPaths);
    start();
}

void DownloadQueue::clearQueue()
{
    int c = jobDescriptorQueue.count();
    jobDescriptorQueue.clear();
    totalJobs -= c;
}

void DownloadQueue::releaseRunning()
{
    for (const auto& download : std::as_const(running))
    {
        QObject::disconnect(download->completed);
        QObject::disconnect(download->failed);
    }
    totalJobs -= int(running.size());
    running.clear();
    start();
}

void DownloadQueue::resetJobCount()
{
    errors = 0;
    totalJobs = 0;
    completed = 0;
    cancelled = false;
}

bool DownloadQueue::awaitCompletion()
{
    // allCompleted was emitted already, or never will be
    auto hold = DownloadJobBase::holdActivity();
    if (isRunning())

        awaitSignal(this, -1, &DownloadQueue::allCompleted);

    return errors == 0;
}

void DownloadQueue::setCancellationToken(bool* token)
{
    cancellationToken = token;
}
