#pragma once

#include "networkmanager.h"
#include "task.h"

enum DownloadType
{
    DownloadTypeString,
    DownloadTypeScaledImage
};

// See MangaRepository::imageDownload().
struct FileDownloadDescriptor
{
    FileDownloadDescriptor(const ImageLink &image, const QString &path, const ImageRetries &retries = {})
        : image(image), path(path), retries(retries)
    {
    }
    ImageLink image;
    QString path;
    ImageRetries retries;
};

// Runs downloads, a few at a time.
class DownloadQueue : public QObject
{
    Q_OBJECT
public:
    // Downloads texts, lambda gets the ones that completed. headersFor: the headers of the requests. Used by
    // the harness only.
    explicit DownloadQueue(NetworkManager *networkManager, const QList<QString> &urls, int parallelDownloads,
                           std::function<void(QSharedPointer<DownloadBufferJob>)> lambda, bool cancelOnError,
                           int individualTimeout = 30000,
                           std::function<HttpHeaders(const QString &)> headersFor = nullptr);

    // Downloads pages (see NetworkManager::downloadAsScaledImage()).
    explicit DownloadQueue(NetworkManager *networkManager, const QList<FileDownloadDescriptor> &urlAndPaths,
                           int parallelDownloads, bool cancelOnError);

    int totalJobs;
    // finished (completed or failed)
    int completed;
    int errors;
    Error lastError;

    bool cancelOnError;

    void start();
    void appendDownload(const FileDownloadDescriptor &urlAndPaths);
    void appendDownloads(const QList<FileDownloadDescriptor> &urlAndPaths);
    // Drops the downloads that didn't start yet.
    void clearQueue();
    // Lets the running downloads go on without the queue, so that the queued ones start (e.g. after a jump of
    // the reader: its page can share the job of a running preload, which isn't cancelled for that reason).
    // Released downloads aren't counted anymore and don't signal, also not allCompleted. Page downloads go on
    // (the network manager keeps them), text downloads that nothing else keeps stop.
    void releaseRunning();
    void resetJobCount();
    // Waits until all downloads finished. Returns whether all of them completed. Used by the harness only.
    bool awaitCompletion();
    // Downloads are running or waiting to start.
    bool isRunning() const { return !running.isEmpty() || !jobDescriptorQueue.isEmpty(); }
    // the queue stops when it is set (checked when a download finishes), used by the harness only
    void setCancellationToken(bool *token);

signals:
    void singleDownloadCompleted(const QString &url, const QString &path);
    void singleDownloadFailed(const QString &url, const QString &path, const Error &error);
    // when the last download finished (not for a queue without downloads)
    void allCompleted();
    void progress(int completed, int total, int failed);

private:
    NetworkManager *networkManager;

    // A download that runs, with its connections to its job: two downloads can have the same job (pages with
    // the same file), each one only removes its own connections when it finished.
    struct RunningDownload
    {
        QSharedPointer<DownloadJobBase> job;
        QMetaObject::Connection completed;
        QMetaObject::Connection failed;
    };
    QList<std::shared_ptr<RunningDownload>> running;

    DownloadType type;
    int parallelDownloads;
    QQueue<FileDownloadDescriptor> jobDescriptorQueue;
    std::function<void(QSharedPointer<DownloadBufferJob>)> lambda;
    int individualTimeout;
    std::function<HttpHeaders(const QString &)> headersFor;
    bool *cancellationToken;
    bool cancelled;

    void startSingle();
    void downloadFinished(std::shared_ptr<RunningDownload> download, bool success);
};

// co_await queue: waits until its downloads finished, true if all of them completed. Used by the harness
// only.
struct QueueAwaiter
{
    DownloadQueue *queue;
    std::shared_ptr<void> hold;

    bool await_ready() const { return !queue->isRunning(); }
    void await_suspend(std::coroutine_handle<> handle)
    {
        hold = DownloadJobBase::holdActivity();
        resumeOnSignal(QList<DownloadQueue *>{queue}, handle, 0, &DownloadQueue::allCompleted);

    }
    bool await_resume()
    {
        hold.reset();
        return queue->errors == 0;
    }
};

inline QueueAwaiter operator co_await(DownloadQueue &queue)
{
    return {&queue, {}};
}

