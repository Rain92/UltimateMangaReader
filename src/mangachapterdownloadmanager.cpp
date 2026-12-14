#include "mangachapterdownloadmanager.h"

MangaChapterDownloadManager::MangaChapterDownloadManager(NetworkManager *networkManager,
                                                         MangaRepository *repository, QObject *parent)
    : QObject(parent),
      generation(0),
      running(false),
      downloadJobs(),
      currentGeneration(0),
      currentRemoved(false),
      offlineNotified(false),
      currentFailed(),
      currentImagePaths(),
      failedChapters(),
      networkManager(networkManager),
      repository(repository),
      downloadQueue(networkManager, {}, 2, false)
{
    connect(&downloadQueue, &DownloadQueue::progress, this,
            [this](int c, int t, int e) { emit downloadImagesProgress(c, t, e); });
    connect(&downloadQueue, &DownloadQueue::singleDownloadFailed, this,
            [this](const QString &, const QString &, const Error &e)
            {
                // one that still ran after a cancel (or the removal of its source)
                if (currentGeneration != generation)
                    return;
                // it went offline meanwhile: the rest fails at once
                if (e.code == Error::Offline || this->networkManager->isOffline())
                    notifyOffline();
                else
                    emit error("Couldn't download image: " + e.message);
            });
    connect(&downloadQueue, &DownloadQueue::allCompleted, this,
            &MangaChapterDownloadManager::downloadQueueJobsCompleted);
}

void MangaChapterDownloadManager::cancelDownloads()
{
    // A running runJob() (it waits for page lists) notices it and stops, running stays set until then, or until
    // the image downloads that already run are done.
    generation++;
    downloadJobs.clear();
    downloadQueue.clearQueue();
    failedChapters.clear();
}

void MangaChapterDownloadManager::notifyOffline()
{
    if (!std::exchange(offlineNotified, true))
        emit error(Error::offline().message);
}

void MangaChapterDownloadManager::cancelSource(const QString &sourceId)
{
    auto ofSource = [&sourceId](const MangaChapterRange &range) { return range.mangaInfo->sourceId == sourceId; };
    downloadJobs.removeIf(ofSource);
    failedChapters.removeIf(ofSource);

    // the running job stops like at a cancel, the jobs of the other sources follow
    if (running && currentManga && currentManga->sourceId == sourceId)
    {
        generation++;
        currentRemoved = true;
        downloadQueue.clearQueue();
    }
}

void MangaChapterDownloadManager::downloadQueueJobsCompleted()
{
    // after a cancel the downloads that were still running complete, the others never started
    if (currentGeneration == generation)
        recordFailedChapters();
    emit downloadCompleted(failedChapterCount());
    downloadQueue.resetJobCount();
    running = false;
    processNextJob();
}

void MangaChapterDownloadManager::recordFailedChapters()
{
    // the images that couldn't be downloaded aren't there (the ones that were there already are)
    for (const auto &[chapterUrl, path] : std::as_const(currentImagePaths))
        if (!QFile::exists(path))
            currentFailed.insert(chapterUrl);

    if (!currentFailed.isEmpty())
        failedChapters.append({currentManga, QStringList(currentFailed.begin(), currentFailed.end())});

    currentFailed.clear();
    currentImagePaths.clear();
}

int MangaChapterDownloadManager::failedChapterCount() const
{
    int count = 0;
    for (const auto &failed : failedChapters)
        count += failed.chapterUrls.count();
    return count;
}

void MangaChapterDownloadManager::retryFailedDownloads()
{
    downloadJobs.append(failedChapters);
    failedChapters.clear();

    // nothing to do
    if (downloadJobs.isEmpty() && !running)
    {
        emit downloadCompleted(0);
        return;
    }
    processNextJob();
}

void MangaChapterDownloadManager::processNextJob()
{
    if (downloadJobs.empty() || running)
        return;
    running = true;

    runJob(downloadJobs.dequeue());
}

Task<> MangaChapterDownloadManager::runJob(MangaChapterRange job)
{
    const int jobGeneration = generation;
    auto cancelled = [this, jobGeneration]() { return generation != jobGeneration; };

    auto mangaInfo = job.mangaInfo;
    const QStringList chapterUrls = job.chapterUrls;
    currentGeneration = jobGeneration;
    currentManga = mangaInfo;
    currentRemoved = false;
    offlineNotified = false;
    currentFailed.clear();
    currentImagePaths.clear();

    // An update of the chapters can move or remove them while the page lists and the images load: they are
    // looked up by url after every download.
    auto chapterIndex = [&mangaInfo](const QString &url)
    { return mangaInfo->chapters.findChapter(mangaInfo->sourceId, url); };

    emit downloadStart(mangaInfo->title);

    int pagelistErrors = 0;
    // Offline (also when it goes offline meanwhile) nothing is downloaded: the chapters that need a download are
    // left for a retry, with one message.
    bool notAvailableOffline = false;
    for (int i = 0; i < chapterUrls.count() && !cancelled(); i++)
    {
        const QString &url = chapterUrls[i];
        // 3 trys
        for (int t = 0; t < 3 && !cancelled(); t++)
        {
            // gone with an update of the chapters, there's nothing to download anymore
            int c = chapterIndex(url);
            if (c < 0)
            {
                emit downloadPagelistProgress(i + 1, chapterUrls.count(), pagelistErrors);
                break;
            }

            auto res = co_await repository->loadPageList(mangaInfo, c);
            if (res.has_value())
            {
                emit downloadPagelistProgress(i + 1, chapterUrls.count(), pagelistErrors);
                break;
            }
            // (a source can have put the error of being offline into its own)
            else if (res.error().code == Error::Offline || networkManager->isOffline())
            {
                notAvailableOffline = true;
                currentFailed.insert(url);
                emit downloadPagelistProgress(i + 1, chapterUrls.count(), pagelistErrors);
                break;
            }
            else if (t == 2)
            {
                currentFailed.insert(url);
                pagelistErrors++;
                emit downloadPagelistProgress(i + 1, chapterUrls.count(), pagelistErrors);
                // skip chapters that can't be loaded (e.g. removed from the source) but keep going
                emit error(
                    QString("Couldn't download pagelist for chapter %1: %2").arg(c + 1).arg(res.error().message));
            }
        }
    }
    // its directory is gone with the source
    if (!currentRemoved)
        mangaInfo->serialize();
    int pagesErrors = 0;
    // without a connection the pages would fail one after the other (each with its retries)
    bool offline = false;
    QList<FileDownloadDescriptor> imageDescriptors;
    for (int i = 0; i < chapterUrls.count() && !cancelled(); i++)
    {
        const QString &url = chapterUrls[i];
        if (currentFailed.contains(url))
            continue;

        for (int p = 0; !cancelled(); p++)
        {
            int c = chapterIndex(url);
            if (c < 0 || !mangaInfo->chapters[c].pagesLoaded || p >= mangaInfo->chapters[c].pages.count())
                break;

            // downloaded before: it needs no image (the queue counts it as completed right away)
            auto path = mangaInfo->pagePath(url, p);
            if (QFile::exists(path))
            {
                imageDescriptors.append({mangaInfo->chapters[c].pages[p].link, path});
                currentImagePaths.append({url, path});
                continue;
            }

            if (networkManager->isOffline())
                notAvailableOffline = true;
            // a retry downloads the missing pages
            if (offline || notAvailableOffline)
            {
                currentFailed.insert(url);
                break;
            }

            const QString linkUrl = mangaInfo->chapters[c].pages[p].link.url;
            auto image = co_await repository->pageImage(mangaInfo, c, p);

            c = chapterIndex(url);
            if (c < 0 || p >= mangaInfo->chapters[c].pages.count() ||
                mangaInfo->chapters[c].pages[p].link.url != linkUrl)
                break;

            if (!image.has_value() && (image.error().code == Error::Offline || networkManager->isOffline()))
            {
                notAvailableOffline = true;
                currentFailed.insert(url);
                break;
            }
            if (!image.has_value())
            {
                pagesErrors++;
                // one message per chapter
                if (!currentFailed.contains(url))
                    emit error(QString("Couldn't download page %1 of chapter %2: %3")
                                   .arg(p + 1)
                                   .arg(c + 1)
                                   .arg(image.error().message));
                currentFailed.insert(url);

                // a lost connection leaves the rest of the job for a retry, a single broken page doesn't
                auto code = image.error().code;
                if (code == Error::Network || code == Error::Timeout || !networkManager->connected)
                {
                    offline = true;
                    break;
                }
                continue;
            }

            // the pages of the site were resolved to their images
            if (image->url != linkUrl)
                emit downloadPagesProgress(i + 1, chapterUrls.count(), pagesErrors);

            imageDescriptors.append(repository->imageDownload(mangaInfo->sourceId, *image, path));
            currentImagePaths.append({url, path});
        }
    }

    if (cancelled())
    {
        running = false;
        processNextJob();
        co_return;
    }

    if (notAvailableOffline)
        notifyOffline();

    if (imageDescriptors.isEmpty())
    {
        // the queue never emits allCompleted without jobs
        downloadQueueJobsCompleted();
        co_return;
    }

    downloadQueue.appendDownloads(imageDescriptors);
}

void MangaChapterDownloadManager::downloadMangaChapters(QSharedPointer<MangaInfo> mangaInfo, int fromChapter,
                                                        int toChapterInclusive)
{
    // a new start, the failures of the earlier downloads aren't retried anymore
    if (!running && downloadJobs.isEmpty())
        failedChapters.clear();

    QStringList chapterUrls;
    for (int c = qMax(0, fromChapter); c <= toChapterInclusive && c < mangaInfo->chapters.count(); c++)
        chapterUrls.append(mangaInfo->chapters[c].chapterUrl);
    downloadJobs.append({mangaInfo, chapterUrls});
    processNextJob();
}
