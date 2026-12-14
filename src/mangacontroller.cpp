#include "mangacontroller.h"

#include <QScopedValueRollback>

#include "downloadimageandrescalejob.h"
#include "perftimer.h"
#include "standbymanager.h"

MangaController::MangaController(NetworkManager *networkManager, MangaRepository *repository, QObject *parent)
    : QObject(parent),
      currentIndex(repository, nullptr, 0, 0),
      networkManager(networkManager),
      repository(repository),
      preloadQueue(networkManager, {}, 1, false),
      preloading(false),
      preloadAgain(false),
      turning(false),
      indexGeneration(0),
      preloadGeneration(0),
      progressTimer(),
      failedDownloads()
{
    progressTimer.setSingleShot(true);
    progressTimer.setInterval(1000);
    QObject::connect(&progressTimer, &QTimer::timeout, this, [] { ReadingProgress::flushPending(); });

    QObject::connect(&preloadQueue, &DownloadQueue::singleDownloadCompleted, this,
                     &MangaController::completedImagePreload);
    QObject::connect(&preloadQueue, &DownloadQueue::singleDownloadFailed, this,
                     [this](const QString &, const QString &path)
                     { failedDownloads.insert(path, StandbyManager::bootTimeMs()); });
    // the pages that failed while it was down are there again (emitted on the WiFi thread)
    QObject::connect(networkManager, &NetworkManager::connectionStatusChanged, this,
                     [this](bool connected)
                     {
                         if (connected)
                             failedDownloads.clear();
                     });
}

MangaController::~MangaController()
{
    ReadingProgress::flushPending();
}

bool MangaController::setCurrentManga(QSharedPointer<MangaInfo> mangaInfo)
{
    cancelAllPreloads();

    if (currentManga)
        QObject::disconnect(currentManga.get(), &MangaInfo::chaptersMoved, this,
                            &MangaController::chaptersMoved);

    currentManga.clear();
    currentManga = mangaInfo;
    currentIndex = MangaIndexTraverser(repository, currentManga, 0, 0);
    indexGeneration++;
    deserializeProgress();

    QObject::connect(currentManga.get(), &MangaInfo::chaptersMoved, this, &MangaController::chaptersMoved);

    emit currentMangaChanged(mangaInfo);

    auto res = assurePagesLoaded();
    // another manga was opened while the page list loaded (event loop), that one is shown
    if (currentManga != mangaInfo)
        return false;
    if (res.has_value())
        res = checkAvailable(currentIndex);
    if (res.has_value())
        currentIndexChangedInternal(false);
    else
        emit error(res.error().userMessage());

    emit activity();
    return res.has_value();
}

void MangaController::chaptersMoved()
{
    // the reading progress has the url of the chapter, it is found again
    indexGeneration++;
    deserializeProgress();
    auto res = assurePagesLoaded();
    if (res.has_value())
        currentIndexChangedInternal(false);
    else
        emit error(res.error().userMessage());
}

Result<> MangaController::assurePagesLoaded()
{
    if (currentManga->chapters.count() == 0)
        return Err(QString("Manga has no chapters."));

    if (currentIndex.chapter >= currentManga->chapters.count() || currentIndex.chapter < 0)
        currentIndex.chapter = qMax(0, currentManga->chapters.count() - 1);

    if (!currentIndex.currentChapter().pagesLoaded)
    {
        auto res = repository->loadPageList(currentManga, currentIndex.chapter).wait();

        if (!res.has_value())
            return res;

        currentManga->serialize();
    }

    if (currentIndex.chapter >= currentManga->chapters.count() || currentIndex.chapter < 0)
        return Err(QString("Chapter number out of bounds."));

    if (currentIndex.page >= currentIndex.currentChapter().pages.count())
        currentIndex.page = 0;

    return {};
}

Result<> MangaController::checkAvailable(const MangaIndex &index) const
{
    if (networkManager->isOffline() && !QFile::exists(currentManga->pagePath(index.chapter, index.page)))
        return Err(Error::offline());
    return {};
}

bool MangaController::setCurrentIndex(const MangaIndex &index)
{
    // it can wait for a page list (event loop): a copy moves, it is taken if the index wasn't replaced meanwhile
    auto manga = currentManga;
    auto generation = indexGeneration;
    MangaIndexTraverser next(currentIndex);
    auto res = next.setChecked(index.chapter, index.page);
    if (currentManga != manga || indexGeneration != generation)
        return false;

    auto available = res.has_value() ? checkAvailable(next) : Result<>();
    if (!res.has_value() || !available.has_value())
    {
        emit error(res.has_value() ? available.error().userMessage() : res.error().userMessage());
        return false;
    }

    // a jump: the preloads of the old place are of no use
    cancelAllPreloads();
    currentIndex = next;
    currentIndexChangedInternal(true);
    return true;
}

bool MangaController::showCurrentPage()
{
    if (!currentManga)
        return false;

    auto manga = currentManga;
    auto res = assurePagesLoaded();
    // another manga was opened while the page list loaded (event loop), that one is shown
    if (currentManga != manga)
        return false;
    if (res.has_value())
        res = checkAvailable(currentIndex);
    if (!res.has_value())
    {
        emit error(res.error().userMessage());
        return false;
    }
    currentIndexChangedInternal(true);
    return true;
}

void MangaController::currentIndexChangedInternal(bool preload)
{
    PerfTimer timer("turn");

    const auto &chapter = currentIndex.currentChapter();
    emit currentIndexChanged({currentIndex, chapter.chapterUrl, static_cast<int>(currentManga->chapters.count()),
                              static_cast<int>(chapter.pages.count())});
    timer.lap("index");

    // before the image, which can wait (event loop): an update of the chapters meanwhile finds the reading
    // progress at this page
    serializeProgress();
    timer.lap("progress");

    // the preloads that wait for the neighbours of the previous page stop
    preloadGeneration++;
    updateCurrentImage();
    timer.lap("image");

    if (preload)
        QTimer::singleShot(50, this, &MangaController::preloadNeighbours);

    emit activity();
}

void MangaController::updateCurrentImage()
{
    auto manga = currentManga;
    MangaIndex index(currentIndex.chapter, currentIndex.page);
    auto isCurrent = [this, manga, index]()
    { return currentManga == manga && currentIndex.chapter == index.chapter && currentIndex.page == index.page; };

    // already downloaded pages don't need an image url (which might need a network request)
    QString path = manga->pagePath(index.chapter, index.page);
    if (QFile::exists(path))
    {
        emit currentImageChanged(path);
        return;
    }

    // the page list and the image can need downloads (an event loop): page turns, chapter updates and another
    // manga can come in between
    auto image = repository->pageImage(manga, index.chapter, index.page).wait();

    // another page turn came in between, it shows its own page
    if (!isCurrent())
        return;

    if (!image.has_value())
    {
        emit currentImageChanged("error");
        emit error(image.error().userMessage());
        return;
    }

    // (the site can have moved the manga meanwhile, its pages are in another directory then)
    path = manga->pagePath(index.chapter, index.page);
    // a running preload of the page is reused
    auto job = repository->downloadImage(manga->sourceId, image.value(), path);
    auto scaledJob = qobject_cast<DownloadScaledImageJob *>(job.get());

    if (job->isCompleted)
    {
        emit currentImageChanged(job->filepath);
        return;
    }

    // Processed, it is being saved: the reader shows it from its cache, which may have missed it (e.g. the
    // page of a chapter download, processed while another manga was open). It is handed out again.
    if (scaledJob && scaledJob->resultImage)
    {
        emit networkManager->downloadedImage(job->filepath, scaledJob->resultImage);
        emit currentImageChanged(job->filepath);
        return;
    }

    if (job->hasFailed())
    {
        emit currentImageChanged("error");
        emit error(job->error.userMessage());
        return;
    }

    // The page is shown when it's processed (it's saved meanwhile), the previous one stays until then. Waiting
    // for it with a timeout showed the error page whenever downloading and processing took longer (the download
    // went on regardless). The network manager keeps the job alive until it finished, the connections end with
    // it.
    DownloadFileJob *pageJob = job.get();
    auto shown = std::make_shared<bool>(false);
    auto show = [this, pageJob, isCurrent, shown]()
    {
        if (!*shown && isCurrent())
            emit currentImageChanged(pageJob->filepath);
        *shown = true;
    };
    if (scaledJob)
        QObject::connect(scaledJob, &DownloadScaledImageJob::imageReady, this, show);
    QObject::connect(pageJob, &DownloadJobBase::completed, this, show);
    QObject::connect(pageJob, &DownloadJobBase::downloadError, this,
                     [this, pageJob, isCurrent, shown]()
                     {
                         failedDownloads.insert(pageJob->filepath, StandbyManager::bootTimeMs());
                         // the page couldn't be saved, it stays until the next page turn
                         if (!*shown && isCurrent())
                         {
                             emit currentImageChanged("error");
                             emit error(pageJob->error.userMessage());
                         }
                     });
}

void MangaController::advanceMangaPage(PageTurnDirection direction)
{
    // the turn can wait for a page list (event loop), a second tap meanwhile would work on the old index
    if (turning)
        return;
    QScopedValueRollback<bool> guard(turning, true);

    // A copy moves, it is taken if the index wasn't replaced meanwhile: another manga was opened, or its chapters
    // moved (the reading progress was found again).
    auto manga = currentManga;
    auto generation = indexGeneration;
    MangaIndexTraverser next(currentIndex);
    auto res = direction == Forward ? next.increment() : next.decrement();
    if (currentManga != manga || indexGeneration != generation)
        return;

    if (res.has_value() && res.value())
    {
        auto available = checkAvailable(next);
        if (!available.has_value())
            res = Err(available.error());
    }
    if (!res.has_value())
    {
        emit error(res.error().userMessage());
        return;
    }

    if (perfLoggingEnabled())
        qDebug() << "[perf] turn to page" << next.chapter << next.page;

    if (res.value())
    {
        currentIndex = next;
        currentIndexChangedInternal(true);
    }
    else
    {
        emit indexMovedOutOfBounds();
    }
}

void MangaController::preloadImage(QSharedPointer<MangaInfo> manga, const MangaIndex &index)
{
    const QString path = manga->pagePath(index.chapter, index.page);
    if (QFile::exists(path))
    {
        emit completedImagePreloadSignal(path);
        return;
    }

    const qint64 skipFailedMs = 2 * 60 * 1000;
    auto failed = failedDownloads.constFind(path);
    if (failed != failedDownloads.constEnd() && StandbyManager::bootTimeMs() - failed.value() < skipFailedMs)
        return;

    auto generation = preloadGeneration;
    auto image = repository->pageImage(manga, index.chapter, index.page).wait();

    // like a failed download it's skipped for a while, the page shows its error when it's opened
    if (!image.has_value())
    {
        if (!image.error().isCancelled())
            failedDownloads.insert(path, StandbyManager::bootTimeMs());
        return;
    }

    // Another page or manga came in between (event loop): the next pass queues the pages it needs (the image
    // stays resolved).
    if (preloadAgain || preloadGeneration != generation || currentManga != manga)
        return;

    // the chapter can have been moved or removed meanwhile (event loop): its pages go elsewhere
    if (path != manga->pagePath(index.chapter, index.page) || QFile::exists(path))
        return;

    // it shows up when the running download is done, a queued one would start over if it failed
    if (networkManager->isDownloading(path))
        return;

    preloadQueue.appendDownload(repository->imageDownload(manga->sourceId, image.value(), path));
}

void MangaController::preloadNeighbours()
{
    // Image urls and page lists can need downloads with event loops: a page turn meanwhile ends the running
    // pass and schedules this again, a pass for the new page follows.
    if (preloading)
    {
        preloadAgain = true;
        return;
    }

    preloading = true;
    do
    {
        preloadAgain = false;
        preloadNeighboursOnce();
    } while (preloadAgain);
    preloading = false;
}

void MangaController::preloadNeighboursOnce()
{
    // the pages queued at the previous page turns (which might be behind by now), a running one goes on
    preloadQueue.clearQueue();

    // page lists and images can need downloads (event loop): another page or manga meanwhile ends the pass
    auto manga = currentManga;
    auto generation = preloadGeneration;
    auto stale = [this, manga, generation]()
    { return preloadAgain || preloadGeneration != generation || currentManga != manga; };

    // The pages ahead first: the one before the first page of a chapter needs the page list of the previous
    // chapter, and is rarely read.
    MangaIndexTraverser forwardindex(currentIndex);
    MangaIndexTraverser backwardindex(currentIndex);
    for (bool isForward : {true, false})
    {
        auto &traverser = isForward ? forwardindex : backwardindex;
        for (int i = 0; i < (isForward ? CONF.forwardPreloads : CONF.backwardPreloads); i++)
        {
            auto res = isForward ? traverser.increment() : traverser.decrement();
            if (stale())
                return;
            // the page shows the error when it's opened (not offline: the reader stays)
            if (!res.has_value() && !networkManager->mayBeOffline(res.error()))
                emit error(res.error().message);
            // the end of the manga, or a page list that didn't load
            if (!res.has_value() || !res.value())
                break;

            preloadImage(manga, traverser);
            if (stale())
                return;
        }
    }
}

void MangaController::cancelAllPreloads()
{
    preloadGeneration++;
    preloadQueue.clearQueue();
    // A running preload isn't cancelled (the page the reader waits for can share its job), it goes on without
    // holding up the next ones: a stalled download takes minutes with its retries.
    preloadQueue.releaseRunning();
}

void MangaController::completedImagePreload(const QString &, const QString &path)
{
    // the preloads of the manga that was open before would push this one's pages out of the reader's cache
    if (currentManga && path.startsWith(CONF.mangaimagesdir(currentManga->sourceId, currentManga->url)))
        emit completedImagePreloadSignal(path);
}

void MangaController::serializeProgress()
{
    const auto &chapter = currentIndex.currentChapter();
    ReadingProgress progress(currentIndex, chapter.chapterUrl, currentManga->chapters.count(),
                             chapter.pages.count());
    progress.serializeLater(currentManga->sourceId, currentManga->url);
    progressTimer.start();
}

void MangaController::deserializeProgress()
{
    ReadingProgress progress(currentManga->sourceId, currentManga->url);
    progress.locate(currentManga->sourceId, currentManga->chapters);
    currentIndex.chapter = progress.index.chapter;
    currentIndex.page = progress.index.page;
}

// The walk of preloadNeighboursOnce(), without loading page lists.
bool MangaController::isNearCurrentPage(const QString &path) const
{
    if (!currentManga)
        return false;
    if (path == currentManga->pagePath(currentIndex.chapter, currentIndex.page))
        return true;

    const auto &chapters = currentManga->chapters;
    auto hasPages = [&chapters](int chapter)
    {
        return chapter >= 0 && chapter < chapters.count() && chapters.at(chapter).pagesLoaded &&
               !chapters.at(chapter).pages.isEmpty();
    };
    if (!hasPages(currentIndex.chapter))
        return false;

    for (bool isForward : {true, false})
    {
        int chapter = currentIndex.chapter;
        int page = currentIndex.page;
        for (int i = 0; i < (isForward ? CONF.forwardPreloads : CONF.backwardPreloads); i++)
        {
            if (isForward && page + 1 < chapters.at(chapter).pages.count())
            {
                page++;
            }
            else if (isForward && hasPages(chapter + 1))
            {
                chapter++;
                page = 0;
            }
            else if (!isForward && page > 0)
            {
                page--;
            }
            else if (!isForward && hasPages(chapter - 1))
            {
                chapter--;
                page = chapters.at(chapter).pages.count() - 1;
            }
            else
            {
                break;
            }

            if (path == currentManga->pagePath(chapter, page))
                return true;
        }
    }
    return false;
}
