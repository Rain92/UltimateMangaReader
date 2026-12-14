#include "mangarepository.h"

#include "perftimer.h"

MangaRepository::MangaRepository(NetworkManager *networkManager, SourceRegistry *sources, MangaListStore *lists,
                                 QObject *parent)
    : QObject(parent),
      networkManager(networkManager),
      sources(sources),
      lists(lists),
      liveInfos(),
      runningUpdates(),
      moveLookups()
{
    connect(networkManager, &NetworkManager::imageDownloadFailed, this, &MangaRepository::forgetImage);
    connect(sources, &SourceRegistry::sourcesChanged, this, &MangaRepository::rebaseLiveInfos);
}

void MangaRepository::rebaseLiveInfos()
{
    // the urls of an info have one base, the manga's url shows whether it's an old one (or none: the source
    // wasn't loaded)
    for (const auto &weakInfo : std::as_const(liveInfos))
        if (auto info = weakInfo.toStrongRef(); info && SourceUrls::rebased(info->sourceId, info->url) != info->url)
            info->rebaseUrls();
}

Result<QSharedPointer<MangaSourceBase>> MangaRepository::source(const QString &id) const
{
    if (auto source = sources->source(id))
        return source;
    // (the id: it isn't there to give its name)
    return Err(Error::NotFound, QString("The source %1 isn't available.").arg(id));
}

HttpHeaders MangaRepository::requestHeaders(const QString &sourceId, const QString &url) const
{
    auto source = sources->source(sourceId);
    return source ? source->requestHeaders(url) : HttpHeaders();
}

static QString infoKey(const QString &source, const QString &mangaUrl)
{
    return source + '\n' + SourceUrls::relative(source, mangaUrl);
}

QSharedPointer<MangaInfo> MangaRepository::cachedInfo(const QString &sourceId, const QString &mangaUrl,
                                                      const QString &title)
{
    auto key = infoKey(sourceId, mangaUrl);
    if (auto info = liveInfos.value(key).toStrongRef())
        return info;

    QSharedPointer<MangaInfo> info;
    QString path(CONF.mangainfodir(sourceId, mangaUrl) + "mangainfo.dat");
    if (QFile::exists(path))
        info = MangaInfo::deserialize(path);

    // missing, unreadable or of another manga
    if (!info || !SourceUrls::same(sourceId, info->url, mangaUrl) || info->sourceId != sourceId)
    {
        info.reset(new MangaInfo());
        info->sourceId = sourceId;
        info->title = title;
        // (e.g. a favorite that was loaded before the site of the source moved)
        info->url = SourceUrls::rebased(sourceId, mangaUrl);
    }

    // the ones that are gone
    if (liveInfos.size() > 64)
        for (auto it = liveInfos.begin(); it != liveInfos.end();)
            it = it.value().isNull() ? liveInfos.erase(it) : std::next(it);
    liveInfos.insert(key, info.toWeakRef());

    return info;
}

static void setDetails(MangaInfo &info, const MangaDetails &details)
{
    info.author = details.author;
    info.artist = details.artist;
    info.releaseYear = details.releaseYear;
    info.genres = details.genres;
    info.status = details.status;
    info.summary = details.summary;
    // a cover that wasn't found this time stays
    if (!details.coverUrl.isEmpty())
        info.coverUrl = details.coverUrl;
}

// The chapters of the source as the cache file gives them back (see SourceUrls): one with a relative url (starting
// with '/') gets the base, so it's the same chapter in the next update. The current base: the site can have moved
// while the source loaded them (a source update).
static MangaChapterCollection withCurrentBase(const QString &sourceId, MangaChapterCollection chapters)
{
    for (auto &chapter : chapters)
        chapter.chapterUrl = SourceUrls::rebased(sourceId, chapter.chapterUrl);
    return chapters;
}

// What an update can change: the details and the chapters.
static QStringList contents(const MangaInfo &info)
{
    QStringList list{info.author, info.artist, info.releaseYear, info.genres, info.status, info.summary, info.coverUrl};
    for (const auto &ch : std::as_const(info.chapters))
        list << ch.chapterTitle << ch.chapterUrl;
    return list;
}

Task<Result<QSharedPointer<MangaInfo>>> MangaRepository::loadInfo(QString sourceId, QString mangaUrl,
                                                                  QString title, bool update)
{
    // the object other parts of the app may hold already (e.g. the favorites), it is filled in place
    auto info = cachedInfo(sourceId, mangaUrl, title);

    // an info without a cover is fine, some sources have none for some mangas
    if (!info->chapters.isEmpty())
    {
        // (nothing is downloaded offline)
        if (update && !networkManager->isOffline())
            updateInfo(info);

        co_return info;
    }

    // not cached (or nothing to read when it was saved)
    auto source = this->source(sourceId);
    if (!source)
        co_return Err(source.error());
    auto details = co_await (*source)->fetchMangaInfo(info->url, {});
    if (!details)
        co_return Err(details.error());

    // another request can have filled it meanwhile
    if (info->chapters.isEmpty())
    {
        setDetails(*info, *details);
        info->chapters = withCurrentBase(sourceId, details->chapters);
        info->serialize();
        info->updateCompleted({}, true);
        downloadCover(info, details->coverFallbackUrls, true);
    }

    co_return info;
}

Task<Result<>> MangaRepository::updateInfo(QSharedPointer<MangaInfo> info, bool updateCover)
{
    auto running = runningUpdates.find(info.get());
    if (running != runningUpdates.end())
        return running->second;

    auto task = runUpdate(info, updateCover);
    if (!task.isFinished())
    {
        runningUpdates.emplace(info.get(), task);
        task.then([this, key = info.get()](const Result<> &) { runningUpdates.erase(key); });
    }
    return task;
}

Task<Result<>> MangaRepository::runUpdate(QSharedPointer<MangaInfo> info, bool updateCover)
{
    auto source = this->source(info->sourceId);
    // the site of the source moved since the info was loaded: the chapters that are there stay the same
    info->rebaseUrls();
    Result<MangaDetails> details;
    if (source)
    {
        details = co_await (*source)->fetchMangaInfo(info->url, info->chapters);
        // the site can have it at another url now
        if (!details && details.error().isGone())
            details = co_await followMove(info, *source, details.error());
    }
    else
    {
        details = Err(source.error());
    }

    auto merged = details ? merge(info, *details) : Err(details.error());
    if (!merged)
    {
        if (!merged.error().isCancelled())
        {
            qDebug() << "Couldn't update" << info->title << merged.error().message;
            emit infoUpdateFailed(info, merged.error());
        }
        co_return Err(merged.error());
    }

    downloadCover(info, details->coverFallbackUrls, updateCover);
    // The infos of the favorites are updated whenever they are shown, only the ones that changed are written. Also
    // when there's no file (e.g. the infos were cleared).
    if (*merged || !QFile::exists(info->directory() + "mangainfo.dat"))
        info->serialize();

    co_return {};
}

Result<bool> MangaRepository::merge(QSharedPointer<MangaInfo> info, const MangaDetails &details)
{
    // An empty or much shorter list is more likely a broken response (a changed page, a failed request) than
    // the chapters being gone: merging it would delete the downloaded pages of the missing chapters.
    if (!info->chapters.isEmpty() && details.chapters.count() < (info->chapters.count() + 1) / 2)
    {
        qDebug() << "Keeping the chapters of" << info->title << ": the source has only" << details.chapters.count()
                 << "of" << info->chapters.count();
        return Err(Error::Parse, QString("Couldn't load the chapter list of %1.").arg(info->title));
    }

    auto oldContents = contents(*info);
    setDetails(*info, details);
    auto merge = info->chapters.mergeChapters(withCurrentBase(info->sourceId, details.chapters));
    bool changed = contents(*info) != oldContents;

    if (merge.chaptersRemoved)
        removePagesOfRemovedChapters(info);

    info->updateCompleted(merge, changed);

    return changed;
}

Task<Result<>> MangaRepository::loadPageList(QSharedPointer<MangaInfo> info, int chapter)
{
    if (chapter >= info->chapters.count() || chapter < 0)
        co_return Err(QString("Chapter number out of bounds."));

    // the images of the pages are resolved by pageImage()
    if (info->chapters[chapter].pagesLoaded && !info->chapters[chapter].pages.isEmpty())
        co_return {};

    PerfTimer perf("updatePageList");
    const QString chapterUrl = info->chapters[chapter].chapterUrl;
    auto source = this->source(info->sourceId);
    if (!source)
        co_return Err(source.error());
    auto pages = co_await (*source)->fetchPageList(chapterUrl);

    if (!pages)
        co_return Err(pages.error());

    if (pages->isEmpty())
    {
        qDebug() << "Page list empty:" << chapterUrl;
        co_return Err(Error::NotFound, QString("Can't download chapter: pagelist empty."));
    }

    // an update of the chapters can have moved them meanwhile
    chapter = info->chapters.findChapter(info->sourceId, chapterUrl);
    if (chapter < 0)
        co_return Err(Error::NotFound, QString("The chapter isn't there anymore."));
    auto &ch = info->chapters[chapter];

    // Another load of it finished first (e.g. a page turn while a preload loaded it): its resolved images and
    // the pages saved since then stay.
    if (ch.pagesLoaded && !ch.pages.isEmpty())
        co_return {};

    // pages that were downloaded before (e.g. the info was loaded again) might be numbered differently
    removeChapterPages(info, chapterUrl);

    ch.pages.clear();
    for (const auto &link : std::as_const(*pages))
        ch.pages.append({link, {}});
    ch.pagesLoaded = true;

    co_return {};
}

Task<Result<ImageLink>> MangaRepository::pageImage(QSharedPointer<MangaInfo> info, int chapter, int page)
{
    if (chapter < 0 || chapter >= info->chapters.count())
        co_return Err(QString("Chapter number out of bounds."));

    const QString chapterUrl = info->chapters[chapter].chapterUrl;
    if (!info->chapters[chapter].pagesLoaded)
    {
        auto loaded = co_await loadPageList(info, chapter);
        if (!loaded)
            co_return Err(loaded.error());
        info->serialize();
    }

    // page turns, chapter updates and another manga can come in between the downloads: nothing is taken by
    // reference across them, the page is looked up again
    auto findPage = [&info, &chapterUrl, page]() -> MangaPage *
    {
        int c = info->chapters.findChapter(info->sourceId, chapterUrl);
        if (c < 0 || page < 0 || page >= info->chapters[c].pages.count())
            return nullptr;
        return &info->chapters[c].pages[page];
    };

    if (!findPage())
        co_return Err(QString("Page index out of bounds."));

    ImageLink image = findPage()->image;
    if (image.expires > 0 && QDateTime::currentSecsSinceEpoch() >= image.expires)
        image = {};

    if (image.isEmpty())
    {
        const ImageLink link = findPage()->link;
        auto source = this->source(info->sourceId);
        if (!source)
            co_return Err(source.error());
        auto resolved = co_await (*source)->resolveImage(link);
        if (!resolved)
            co_return Err(resolved.error());
        image = *resolved;

        if (auto p = findPage(); p && p->link.url == link.url)
            p->image = image;
    }

    co_return image;
}

FileDownloadDescriptor MangaRepository::imageDownload(const QString &sourceId, const ImageLink &image,
                                                      const QString &path) const
{
    ImageLink request = image;
    request.headers = requestHeaders(sourceId, image.url) + image.headers;
    auto source = sources->source(sourceId);
    return FileDownloadDescriptor(request, path, source ? source->imageRetries : ImageRetries());
}

QSharedPointer<DownloadFileJob> MangaRepository::downloadImage(const QString &sourceId, const ImageLink &image,
                                                               const QString &path)
{
    auto download = imageDownload(sourceId, image, path);
    return networkManager->downloadAsScaledImage(download.image, download.path, download.retries);
}

void MangaRepository::forgetImage(const QString &url)
{
    for (const auto &weakInfo : std::as_const(liveInfos))
    {
        auto info = weakInfo.toStrongRef();
        if (!info)
            continue;

        for (auto &chapter : info->chapters)
            for (auto &page : chapter.pages)
                if (page.image.url == url)
                    page.image = {};
    }
}

static QString defaultCoverPath(const MangaInfo &info)
{
    QString filetype = QFileInfo(QUrl(info.coverUrl).path()).suffix().toLower();
    if (!QStringList({"jpg", "jpeg", "png", "webp", "gif"}).contains(filetype))
        filetype = "jpg";

    return info.directory() + "cover." + filetype;
}

Task<> MangaRepository::downloadCover(QSharedPointer<MangaInfo> info, QStringList fallbackUrls, bool updateCover)
{
    if (info->coverUrl.isEmpty())
        co_return;

    if (info->coverPath.isEmpty())
        info->coverPath = defaultCoverPath(*info);

    if (!updateCover && QFile::exists(info->coverPath))
        co_return;

    // covers rarely change, and every opening of a manga updates its info
    const qint64 coverMaxAgeDays = 7;
    QFileInfo coverFile(info->coverPath);
    bool refresh = coverFile.exists();
    if (refresh && coverFile.lastModified().daysTo(QDateTime::currentDateTime()) < coverMaxAgeDays)
        co_return;

    QStringList urls{info->coverUrl};
    for (const auto &url : std::as_const(fallbackUrls))
        if (!url.isEmpty() && !urls.contains(url))
            urls.append(url);

    for (int i = 0; i < urls.size(); i++)
    {
        if (i > 0)
            qDebug() << "Cover not loaded, trying" << urls[i];

        auto request = DownloadFileJob::defaultRequest(urls[i], requestHeaders(info->sourceId, urls[i]));
        // the cdns of some sources answer with 429 for a few seconds while they fetch an image (Comick)
        request.maxRetries = 4;
        request.maxRetryDelay = 2000;
        auto job = networkManager->downloadAsFile(request, info->coverPath, refresh);
        if (co_await job)
        {
            // the favorites make a new thumbnail when they show it (on a worker thread)
            QFile::remove(info->coverThumbnailPath());
            info->sendCoverLoaded();
            co_return;
        }
        // (it went offline after the info was updated) the next update tries again
        if (job->error.code == Error::Offline)
            co_return;
    }

    // the old one is tried again in a week, not at every opening
    QFile cover(info->coverPath);
    if (cover.open(QIODevice::ReadWrite | QIODevice::ExistingOnly))
        cover.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime);
}

// The page files of a chapter start with the hash of its url.
static QString chapterFilePrefix(const QString &sourceId, const QString &chapterUrl)
{
    return CONF.pagefilename(sourceId, chapterUrl, 0).section('_', 0, 0);
}

static void removePageFiles(QSharedPointer<MangaInfo> info, const std::function<bool(const QString &)> &ofChapter)
{
    QDir dir(CONF.mangaimagesdir(info->sourceId, info->url));
    for (const auto &file : dir.entryInfoList(QDir::NoDotAndDotDot | QDir::Files))
        if (ofChapter(file.fileName().section('_', 0, 0)))
            QFile::remove(file.absoluteFilePath());
}

void MangaRepository::removeChapterPages(QSharedPointer<MangaInfo> info, const QString &chapterUrl)
{
    // most chapters have none, listing the directory takes a while when it has many pages
    if (!QFile::exists(info->pagePath(chapterUrl, 0)))
        return;

    auto prefix = chapterFilePrefix(info->sourceId, chapterUrl);
    removePageFiles(info, [&prefix](const QString &chapter) { return chapter == prefix; });
}

void MangaRepository::removePagesOfRemovedChapters(QSharedPointer<MangaInfo> info)
{
    QSet<QString> prefixes;
    for (const auto &chapter : std::as_const(info->chapters))
        prefixes.insert(chapterFilePrefix(info->sourceId, chapter.chapterUrl));

    removePageFiles(info, [&prefixes](const QString &chapter) { return !prefixes.contains(chapter); });
}

// --- mangas that their site moved to another url

QString MangaRepository::movedUrl(const MangaInfo &info, const QString &baseUrl)
{
    auto key = infoKey(info.sourceId, info.url);
    auto known = moveLookups.constFind(key);
    if (known != moveLookups.cend() && known->listSaved == lists->savedAt(info.sourceId))
        return known->url;

    // the only manga with the title: a list from before the move still has the old url
    QString url = lists->urlOfTitle(info.sourceId, info.title, baseUrl);
    if (SourceUrls::same(info.sourceId, url, info.url))
        url.clear();
    // (reading a list can save it: sorted in the order of the lists)
    moveLookups.insert(key, {lists->savedAt(info.sourceId), url});
    return url;
}

bool MangaRepository::canMoveTo(const MangaInfo &info, const QString &newUrl) const
{
    // The user has the manga at its new url too (e.g. opened from the manga list). While that one is in use it
    // has its own info, and when they read on there its reading progress is the one to keep: the two stay as
    // they are then.
    if (!liveInfos.value(infoKey(info.sourceId, newUrl)).isNull())
        return false;
    // (the old directory is removed after the move)
    if (CONF.mangainfodir(info.sourceId, newUrl) == info.directory())
        return false;
    auto here = ReadingProgress(info.sourceId, info.url).index;
    auto there = ReadingProgress(info.sourceId, newUrl).index;
    if (there.chapter > here.chapter || (there.chapter == here.chapter && there.page > here.page))
        return false;

    // a page that is being downloaded would arrive in the directory that is gone, the next update moves the manga
    return !networkManager->isDownloadingInto(info.directory());
}

// Titles aren't unique at every site: a manga with the title of one that is gone can be another one.
static bool sameAuthor(const MangaInfo &info, const MangaDetails &details)
{
    auto author = info.author.trimmed();
    return !author.isEmpty() && author.compare(details.author.trimmed(), Qt::CaseInsensitive) == 0;
}

// What the user is told about a manga that is gone from its url and stays there. The manga list is what finds it
// again, and the lists are only updated when the user starts it: said unless the list has it and it can't be
// moved there now.
static Error goneError(const Error &gone, const QString &sourceName, bool newerListCanHaveIt)
{
    auto message = QString("%1 no longer has the manga at its address.").arg(sourceName);
    if (newerListCanHaveIt)
        message += QString(" Updating the manga list of %1 may find it again.").arg(sourceName);
    return {gone.code, message, gone.httpStatus};
}

Task<Result<MangaDetails>> MangaRepository::followMove(QSharedPointer<MangaInfo> info,
                                                       QSharedPointer<MangaSourceBase> source, Error gone)
{
    if (!lists)
        co_return Err(gone);
    qDebug() << info->title << "is gone from" << info->url << ":" << gone.message;
    const Error notInList = goneError(gone, source->name, true), notMovedNow = goneError(gone, source->name, false);

    const QString oldUrl = info->url;
    const QString newUrl = movedUrl(*info, source->baseUrl);
    if (newUrl.isEmpty())
        co_return Err(notInList);
    if (!canMoveTo(*info, newUrl))
        co_return Err(notMovedNow);

    // only to a manga that can be read there
    auto details = co_await source->fetchMangaInfo(newUrl, {});
    // (the list is from before it moved again, or it couldn't be asked)
    if (!details)
        co_return Err(details.error().isGone() ? notInList : notMovedNow);
    if (details->chapters.isEmpty())
        co_return Err(notInList);

    if (!sameAuthor(*info, *details))
    {
        qDebug() << "Not moving" << info->title << "to" << newUrl << ": the author there is" << details->author
                 << "instead of" << info->author;
        // not asked again while the list has it
        moveLookups.insert(infoKey(info->sourceId, oldUrl), {lists->savedAt(info->sourceId), QString()});
        co_return Err(notInList);
    }

    // (the download ran an event loop)
    if (!SourceUrls::same(info->sourceId, info->url, oldUrl) || !canMoveTo(*info, newUrl))
        co_return Err(notMovedNow);

    moveInfo(info, SourceUrls::rebased(info->sourceId, newUrl), withCurrentBase(info->sourceId, details->chapters));
    co_return details;
}

// Where the chapters of a manga are that moved from oldUrl to newUrl, by their old urls: at the same place below
// the new url of the manga, else the chapter with the same title (if both sides have one). Without the ones
// that kept their url and the ones that aren't found again.
static QHash<QString, QString> movedChapters(const MangaChapterCollection &old, const MangaChapterCollection &now,
                                             const QString &oldUrl, const QString &newUrl)
{
    QSet<QString> oldUrls, nowUrls;
    for (const auto &chapter : old)
        oldUrls.insert(chapter.chapterUrl);
    for (const auto &chapter : now)
        nowUrls.insert(chapter.chapterUrl);

    QHash<QString, QString> moved;
    QSet<QString> found;
    for (const auto &url : std::as_const(oldUrls))
    {
        if (nowUrls.contains(url) || !url.startsWith(oldUrl))
            continue;
        QString below = newUrl + url.mid(oldUrl.size());
        if (nowUrls.contains(below) && !oldUrls.contains(below))
        {
            moved.insert(url, below);
            found.insert(below);
        }
    }

    // the urls of the remaining chapters, by title
    QHash<QString, QStringList> oldTitles, nowTitles;
    for (const auto &chapter : old)
        if (!nowUrls.contains(chapter.chapterUrl) && !moved.contains(chapter.chapterUrl))
            oldTitles[chapter.chapterTitle].append(chapter.chapterUrl);
    for (const auto &chapter : now)
        if (!oldUrls.contains(chapter.chapterUrl) && !found.contains(chapter.chapterUrl))
            nowTitles[chapter.chapterTitle].append(chapter.chapterUrl);
    for (auto it = oldTitles.cbegin(); it != oldTitles.cend(); ++it)
        if (it->size() == 1 && nowTitles.value(it.key()).size() == 1)
            moved.insert(it->first(), nowTitles.value(it.key()).first());

    return moved;
}

// Moves the files of a manga into the directory of its new url, the pages to the names of their chapters' new
// urls (pagePrefixes, see chapterFilePrefix()). That directory can have files: the manga was opened at the new url
// too. The info stays, it is written anew.
static void moveFiles(const QString &from, const QString &to, const QHash<QString, QString> &pagePrefixes)
{
    const auto files = QDir(from).entryInfoList(QDir::Files | QDir::Hidden);
    const auto pages = QDir(from + "images").entryInfoList(QDir::Files | QDir::Hidden);
    if (!pages.isEmpty())
        QDir().mkpath(to + "images");
    else if (!files.isEmpty())
        QDir().mkpath(to);

    for (const auto &file : files)
    {
        if (file.fileName() == "mangainfo.dat")
            continue;
        QFile::remove(to + file.fileName());
        QFile::rename(file.absoluteFilePath(), to + file.fileName());
    }

    for (const auto &page : pages)
    {
        QString name = page.fileName();
        QString chapter = name.section('_', 0, 0);
        auto moved = pagePrefixes.constFind(chapter);
        if (moved != pagePrefixes.cend())
            name = *moved + name.mid(chapter.size());
        // (one that was downloaded there stays)
        if (!QFile::exists(to + "images/" + name))
            QFile::rename(page.absoluteFilePath(), to + "images/" + name);
    }
}

void MangaRepository::moveInfo(QSharedPointer<MangaInfo> info, const QString &newUrl,
                               const MangaChapterCollection &chapters)
{
    const QString sourceId = info->sourceId, oldUrl = info->url;
    const QString oldDir = info->directory(), newDir = CONF.mangainfodir(sourceId, newUrl);
    qDebug() << "Moving" << info->title << "from" << oldUrl << "to" << newUrl;

    // (the progress of the last page turns is kept by directory until it's written)
    ReadingProgress::flushPending();
    ReadingProgress progress;
    bool hasProgress = progress.deserialize(sourceId, oldUrl);

    const auto chapterUrls = movedChapters(info->chapters, chapters, oldUrl, newUrl);
    QHash<QString, QString> pagePrefixes;
    for (auto it = chapterUrls.cbegin(); it != chapterUrls.cend(); ++it)
        pagePrefixes.insert(chapterFilePrefix(sourceId, it.key()), chapterFilePrefix(sourceId, it.value()));
    moveFiles(oldDir, newDir, pagePrefixes);

    liveInfos.remove(infoKey(sourceId, oldUrl));
    liveInfos.insert(infoKey(sourceId, newUrl), info.toWeakRef());
    info->url = newUrl;
    if (info->coverPath.startsWith(oldDir))
        info->coverPath = newDir + info->coverPath.mid(oldDir.size());

    for (auto &chapter : info->chapters)
    {
        auto moved = chapterUrls.constFind(chapter.chapterUrl);
        if (moved == chapterUrls.cend())
            continue;

        // the pages of the site that the images are resolved from moved with their chapter, or with the manga
        const QString oldChapter = chapter.chapterUrl, newChapter = *moved;
        auto movedPage = [&](const QString &url) -> QString
        {
            if (url.startsWith(oldChapter))
                return newChapter + url.mid(oldChapter.size());
            return url.startsWith(oldUrl) ? newUrl + url.mid(oldUrl.size()) : url;
        };
        chapter.chapterUrl = newChapter;
        for (auto &page : chapter.pages)
        {
            page.link.url = movedPage(page.link.url);
            page.link.appendUrl = movedPage(page.link.appendUrl);
            page.image = {};
        }
    }

    info->serialize();
    if (hasProgress)
    {
        progress.chapterUrl = chapterUrls.value(progress.chapterUrl, progress.chapterUrl);
        progress.serialize(sourceId, newUrl);
    }

    // The favorites follow before the old directory goes: a move that was interrupted until here is done again
    // at the next start, after it the manga is at its new url.
    emit infoMoved(info, oldUrl);
    removeDir(oldDir);
}
