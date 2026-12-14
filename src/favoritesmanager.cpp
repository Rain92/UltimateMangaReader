#include "favoritesmanager.h"

#include <QSaveFile>
#include <QtConcurrent/QtConcurrent>

#include <deque>

#include "cachefile.h"
#include "imageprocessingnative.h"
#include "mangainfo.h"
#include "perftimer.h"
#include "sizes.h"

FavoritesManager::FavoritesManager(SourceRegistry *sources, MangaRepository *repository,
                                   NetworkManager *networkManager, QObject *parent)
    : QObject(parent),
      sources(sources),
      repository(repository),
      networkManager(networkManager),
      entries(),
      infosLoaded(false),
      lastUpdates(),
      updateAfterConnecting(false),
      thumbnailWatcher(),
      thumbnailBatch(),
      queuedThumbnails(),
      thumbnailBatchTimer(),
      thumbnailBatchRunning(false),
      thumbnailPixelRatio(0)
{
    deserialize();

    connect(sources, &SourceRegistry::sourcesChanged, this, &FavoritesManager::sourcesChanged);
    connect(repository, &MangaRepository::infoMoved, this, &FavoritesManager::infoMoved);

    // the checks that failed without a connection are worth repeating right away
    connect(networkManager, &NetworkManager::wifiConnectFinished, this,
            [this](bool connected)
            {
                if (connected)
                    lastUpdates.clear();
                if (updateAfterConnecting)
                {
                    updateAfterConnecting = false;
                    updateInfos();
                }
            });

    connect(&thumbnailWatcher, &QFutureWatcher<QImage>::resultReadyAt, this, &FavoritesManager::thumbnailReady);
    connect(&thumbnailWatcher, &QFutureWatcher<QImage>::finished, this,
            [this]()
            {
                thumbnailBatchRunning = false;
                if (perfLoggingEnabled())
                    qDebug().nospace() << "[perf] thumbnails: " << thumbnailBatch.size() << " in "
                                       << thumbnailBatchTimer.elapsed() << " ms";
                startThumbnailBatch();
            });
}

FavoritesManager::~FavoritesManager()
{
    // the batch keeps running until it is done, without reporting back
    thumbnailWatcher.disconnect(this);
}

void FavoritesManager::deserialize()
{
    QFile file(QString(CONF.cacheDir) + "favorites.dat");
    if (!file.open(QIODevice::ReadOnly))
        return;

    QList<Favorite> favorites;
    QDataStream in(&file);
    bool current = readCacheFileHeader(in, CacheFile::Favorites);
    if (current)
        in >> favorites;
    file.close();

    // the file would be overwritten with the empty list by the next save, it's kept aside
    if (!current || in.status() != QDataStream::Ok)
    {
        auto kept = file.fileName() + (current ? ".damaged" : ".old");
        qDebug() << "Couldn't read the favorites, keeping the file as" << kept;
        QFile::remove(kept);
        QFile::rename(file.fileName(), kept);
        return;
    }

    for (const auto &fav : std::as_const(favorites))
        entries.append(Entry{fav, {}, {}});
}

void FavoritesManager::serialize()
{
    QList<Favorite> favorites;
    for (const auto &entry : std::as_const(entries))
        favorites.append(entry.favorite);

    // the old file stays until the new one is complete
    QSaveFile file(QString(CONF.cacheDir) + "favorites.dat");
    if (!file.open(QIODevice::WriteOnly))
        return;

    QDataStream out(&file);
    writeCacheFileHeader(out, CacheFile::Favorites);
    out << favorites;
    if (out.status() != QDataStream::Ok || !file.commit())
        qDebug() << "Couldn't save the favorites";
}

QString FavoritesManager::sourceName(int i) const
{
    return sources->name(entries[i].favorite.sourceId);
}

int FavoritesManager::indexOf(const Favorite &fav) const
{
    for (int i = 0; i < entries.size(); i++)
        if (entries[i].favorite.sourceId == fav.sourceId &&
            SourceUrls::same(fav.sourceId, entries[i].favorite.mangaUrl, fav.mangaUrl))
            return i;

    return -1;
}

int FavoritesManager::indexOf(const MangaInfo *info) const
{
    return info ? indexOf(Favorite(info->sourceId, info->title, info->url)) : -1;
}

bool FavoritesManager::isFavorite(QSharedPointer<MangaInfo> info) const
{
    return indexOf(info.get()) >= 0;
}

bool FavoritesManager::toggleFavorite(QSharedPointer<MangaInfo> info)
{
    int i = indexOf(info.get());
    if (i >= 0)
    {
        removeAt(i);
        serialize();
        return false;
    }

    Entry entry{Favorite::fromMangaInfo(info.get()), info, {}};
    entry.progress.deserialize(info->sourceId, info->url);
    connectInfo(info);
    entries.prepend(entry);
    serialize();
    emit favoriteInserted(0);

    return true;
}

int FavoritesManager::countOf(const QString &sourceId) const
{
    return int(std::count_if(entries.cbegin(), entries.cend(),
                             [&sourceId](const Entry &entry) { return entry.favorite.sourceId == sourceId; }));
}

void FavoritesManager::removeFavoritesOf(const QString &sourceId)
{
    bool removed = false;
    for (int i = int(entries.size()) - 1; i >= 0; i--)
        if (entries[i].favorite.sourceId == sourceId)
        {
            removeAt(i);
            removed = true;
        }
    if (removed)
        serialize();
}

void FavoritesManager::removeAt(int i)
{
    entries.removeAt(i);
    emit favoriteRemoved(i);
}

void FavoritesManager::moveFavoriteToFront(int i)
{
    if (i <= 0 || i >= entries.count())
        return;

    entries.move(i, 0);
    serialize();
    emit favoriteMoved(i, 0);
}

// The favorites of a disabled source have no info, they come back when it's enabled again. The ones of a source that
// isn't there (removed, or it failed to load) keep the cached one: they can be opened (and unfavorited there).
bool FavoritesManager::hasInfo(const QString &sourceId) const
{
    return sources->isEnabled(sourceId) || !isSourceAvailable(sourceId);
}

bool FavoritesManager::isSourceAvailable(const QString &sourceId) const
{
    return !sources->source(sourceId).isNull();
}

void FavoritesManager::loadEntry(Entry &entry)
{
    const auto &fav = entry.favorite;
    entry.info = nullptr;
    if (hasInfo(fav.sourceId))
        entry.info = repository->cachedInfo(fav.sourceId, fav.mangaUrl, fav.title);
    entry.progress = ReadingProgress(entry.favorite.sourceId, entry.favorite.mangaUrl);
    connectInfo(entry.info);
}

// The favorites of a source that was enabled get their infos, the ones of a disabled source lose them.
void FavoritesManager::sourcesChanged()
{
    if (!infosLoaded)
        return;

    for (int i = 0; i < entries.count(); i++)
    {
        auto &entry = entries[i];
        bool shown = hasInfo(entry.favorite.sourceId);
        if (shown && entry.info.isNull())
        {
            loadEntry(entry);
            // its row has no cover yet, if the list was shown
            if (thumbnailPixelRatio > 0)
                queueThumbnail(i);
        }
        else if (!shown && !entry.info.isNull())
        {
            entry.info->disconnect(this);
            entry.info.reset();
        }
        // also the others: an update of the sources can rename their source, or remove it
        emit favoriteChanged(i);
    }
    startThumbnailBatch();
}

void FavoritesManager::loadInfos()
{
    if (infosLoaded)
        return;

    PerfTimer perf("load favorite infos");
    for (auto &entry : entries)
        loadEntry(entry);
    infosLoaded = true;

    emit favoritesReset();
}

void FavoritesManager::connectInfo(const QSharedPointer<MangaInfo> &info)
{
    if (!info)
        return;

    connect(info.get(), &MangaInfo::updatedSignal, this, &FavoritesManager::infoUpdated, Qt::UniqueConnection);
    connect(info.get(), &MangaInfo::chaptersMoved, this, &FavoritesManager::chaptersMoved, Qt::UniqueConnection);
    connect(info.get(), &MangaInfo::coverLoaded, this, &FavoritesManager::coverLoaded, Qt::UniqueConnection);
}

void FavoritesManager::chaptersMoved()
{
    int i = indexOf(qobject_cast<MangaInfo *>(sender()));
    if (i < 0)
        return;

    // the info located the chapter of the progress again (updatedSignal follows)
    entries[i].progress = ReadingProgress(entries[i].favorite.sourceId, entries[i].favorite.mangaUrl);
}

void FavoritesManager::infoUpdated(bool newChapters)
{
    int i = indexOf(qobject_cast<MangaInfo *>(sender()));
    if (i < 0)
        return;

    if (newChapters && i > 0)
    {
        moveFavoriteToFront(i);
        i = 0;
    }
    emit favoriteChanged(i);
}

void FavoritesManager::infoMoved(QSharedPointer<MangaInfo> info, const QString &oldUrl)
{
    int i = indexOf(Favorite(info->sourceId, info->title, oldUrl));
    if (i < 0)
        return;

    // (the update that found it there counts for the new url)
    auto &entry = entries[i];
    auto lastUpdate = lastUpdates.constFind(entry.favorite.key());
    entry.favorite.mangaUrl = info->url;
    if (lastUpdate != lastUpdates.cend())
        lastUpdates.insert(entry.favorite.key(), *lastUpdate);
    entry.progress = ReadingProgress(info->sourceId, info->url);
    serialize();
    emit favoriteChanged(i);
}

void FavoritesManager::coverLoaded()
{
    int i = indexOf(qobject_cast<MangaInfo *>(sender()));
    if (i < 0 || thumbnailPixelRatio <= 0)
        return;

    queueThumbnail(i);
    startThumbnailBatch();
}

QSharedPointer<MangaInfo> FavoritesManager::requireInfo(int i)
{
    loadInfos();

    if (i < 0 || i >= entries.count())
        return {};

    auto info = entries[i].info;
    if (info && !info->chapters.isEmpty())
        return info;

    // a copy: the download runs an event loop, the favorites can be reordered or removed meanwhile
    const Favorite fav = entries[i].favorite;
    // without its source only what is cached (e.g. to unfavorite it)
    if (info && !isSourceAvailable(fav.sourceId))
        return info;
    if (!sources->isEnabled(fav.sourceId))
        return {};

    auto res = repository->loadInfo(fav.sourceId, fav.mangaUrl, fav.title).wait();
    if (!res.has_value())
    {
        emit error(res.error().userMessage());
        return {};
    }

    info = res.value();
    int now = indexOf(fav);
    if (now >= 0)
    {
        entries[now].info = info;
        connectInfo(info);
        emit favoriteChanged(now);
    }
    return info;
}

// of lastUpdates, like Favorite::key()
static QString updateKey(const MangaInfo &info)
{
    return info.sourceId + '/' + info.url;
}

void FavoritesManager::updateInfos()
{
    loadInfos();

    // the downloads would fail while the WiFi is still connecting (e.g. right after the start), and not be
    // repeated for a while
    if (networkManager->isConnectingWifi())
    {
        updateAfterConnecting = true;
        return;
    }
    // nothing is downloaded offline
    if (networkManager->isOffline())
        return;

    // tab switches would pile up downloads otherwise
    const qint64 minUpdateIntervalMs = 60 * 1000;

    // a copy: an update that is done right away (e.g. a failed request) can reorder the favorites
    QList<QSharedPointer<MangaInfo>> infos;
    for (const auto &entry : std::as_const(entries))
    {
        // the source might have been disabled since the infos were loaded
        const auto &info = entry.info;
        if (!info || !sources->isEnabled(info->sourceId))
            continue;

        // also the ones without chapters (e.g. all of them removed at the source)
        auto &lastUpdate = lastUpdates[updateKey(*info)];
        if (lastUpdate.isValid() && lastUpdate.elapsed() < minUpdateIntervalMs)
            continue;
        lastUpdate.start();

        infos.append(info);
    }

    if (!infos.isEmpty())
        update(infos);
}

Task<> FavoritesManager::update(QList<QSharedPointer<MangaInfo>> infos)
{
    // a few at a time: all at once would be a burst that the sites throttle (MangaDex answers 400), and the answers
    // would be parsed back to back while the list is shown
    const size_t parallel = 3;

    int failed = 0;
    Error firstError;
    std::deque<std::pair<QSharedPointer<MangaInfo>, Task<Result<>>>> running;
    for (qsizetype next = 0; next < infos.size() || !running.empty();)
    {
        if (next < infos.size() && running.size() < parallel)
        {
            // the sources and the favorites can change meanwhile (e.g. an update of the sources removes one)
            const auto &info = infos[next++];
            if (sources->isEnabled(info->sourceId) && indexOf(info.get()) >= 0)
                running.emplace_back(info, repository->updateInfo(info, false));
            continue;
        }

        auto [info, task] = running.front();
        running.pop_front();
        auto result = co_await task;
        if (!result && !result.error().isCancelled())
        {
            // tried again by the next update (e.g. a tab switch), not only after the interval
            lastUpdates.remove(updateKey(*info));
            if (failed++ == 0)
                firstError = result.error();
        }
    }

    // without a connection that's no news (also not while it's checked whether the connection is gone)
    if (failed > 0 && !networkManager->mayBeOffline(firstError))
        emit error(failed == 1 ? "Couldn't update a favorite: " + firstError.message
                               : QString("Couldn't update %1 favorites: %2").arg(failed).arg(firstError.message));
}

void FavoritesManager::resetUpdatedStatus()
{
    for (int i = 0; i < entries.count(); i++)
    {
        auto &info = entries[i].info;
        if (info && info->updated)
        {
            info->updated = false;
            emit favoriteChanged(i);
        }
    }
}

void FavoritesManager::setProgress(const MangaInfo *info, const ReadingProgress &progress)
{
    int i = indexOf(info);
    if (i < 0 || !infosLoaded)
        return;

    entries[i].progress = progress;
    emit favoriteChanged(i);
}

void FavoritesManager::clearFavorites()
{
    entries.clear();
    infosLoaded = true;
    emit favoritesReset();
}

void FavoritesManager::clearInvalidFavorites()
{
    loadInfos();

    // the downloads run event loops, the favorites can be reordered meanwhile: they are found again afterwards
    QList<Favorite> all;
    for (const auto &entry : std::as_const(entries))
        all.append(entry.favorite);

    // the ones that couldn't be checked (no connection, a server error) stay
    int unchecked = 0;
    Error firstError;
    for (const auto &fav : std::as_const(all))
    {
        int i = indexOf(fav);
        if (i < 0)
            continue;
        // the ones of disabled sources have no info, they come back when the source is enabled again. The ones of a
        // source that isn't there can't load.
        bool available = isSourceAvailable(fav.sourceId);
        if (available && !sources->isEnabled(fav.sourceId))
            continue;

        // the infos that aren't cached are downloaded first, only the ones that are gone or have nothing to read
        // (e.g. MangaDex titles whose chapters are all external links) are invalid
        auto info = entries[i].info;
        bool valid = available && info && !info->chapters.isEmpty();
        if (available && !valid)
        {
            if (!networkManager->connected)
            {
                if (unchecked++ == 0)
                    firstError = Error::offline();
                continue;
            }

            auto res = repository->loadInfo(fav.sourceId, fav.mangaUrl, fav.title).wait();
            // the app quits: the rest stays
            if (!res.has_value() && res.error().isCancelled())
                break;

            i = indexOf(fav);
            if (i < 0)
                continue;
            if (res.has_value())
            {
                entries[i].info = res.value();
                connectInfo(entries[i].info);
                valid = !entries[i].info->chapters.isEmpty();
            }
            // (the site says it's gone, the others couldn't be asked)
            else if (!res.error().isGone())
            {
                if (unchecked++ == 0)
                    firstError = res.error();
                continue;
            }
        }

        if (!valid)
        {
            qDebug() << "Removing invalid favorite:" << fav.sourceId << fav.title << fav.mangaUrl;
            removeAt(i);
        }
    }
    serialize();

    if (unchecked > 0)
        emit error(unchecked == 1 ? "Couldn't check a favorite, it was kept: " + firstError.userMessage()
                                  : QString("Couldn't check %1 favorites, they were kept: %2")
                                        .arg(unchecked)
                                        .arg(firstError.userMessage()));
}

// the thumbnail that was made before, null if there is none yet
static QImage readThumbnail(const QString &thumbnailPath)
{
    if (thumbnailPath.isEmpty() || !QFile::exists(thumbnailPath))
        return QImage();

    return loadQImageFast(thumbnailPath);
}

// Runs on a worker thread.
static QImage loadThumbnail(const ThumbnailRequest &request)
{
    QImage image = readThumbnail(request.thumbnailPath);
    if (!image.isNull())
        return image;

    // the cover is still being downloaded, its coverLoaded() signal comes later
    if (request.coverPath.isEmpty() || !QFile::exists(request.coverPath))
        return QImage();

    image = loadQImageFast(request.coverPath);
    if (image.isNull())
        return image;

    int size = qRound(SIZES.favoriteCoverSize * request.pixelRatio);
    image = image.scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation);

    // the list might load it again while it is written
    QSaveFile file(request.thumbnailPath);
    const char *format = request.thumbnailPath.endsWith(".png") ? "PNG" : "JPG";
    if (!file.open(QIODevice::WriteOnly) || !image.save(&file, format) || !file.commit())
        qDebug() << "Failed to save thumbnail:" << request.thumbnailPath;

    return image;
}

void FavoritesManager::loadThumbnails(const QList<int> &indices, qreal pixelRatio)
{
    thumbnailPixelRatio = pixelRatio;
    for (int i : indices)
        queueThumbnail(i);

    startThumbnailBatch();
}

QImage FavoritesManager::cachedThumbnail(int i) const
{
    auto info = entries.value(i).info;
    return info ? readThumbnail(info->coverThumbnailPath()) : QImage();
}

void FavoritesManager::queueThumbnail(int i)
{
    auto info = entries.value(i).info;
    if (!info)
        return;

    ThumbnailRequest request{entries[i].favorite.key(), info->coverPath, info->coverThumbnailPath(),
                             thumbnailPixelRatio};
    if (request.thumbnailPath.isEmpty())
        return;

    auto sameKey = [&request](const ThumbnailRequest &r) { return r.key == request.key; };
    if (std::none_of(queuedThumbnails.begin(), queuedThumbnails.end(), sameKey))
        queuedThumbnails.append(request);
}

void FavoritesManager::startThumbnailBatch()
{
    // not isRunning(): that is false before the last results of the batch were delivered, a new future would
    // drop them
    if (thumbnailBatchRunning || queuedThumbnails.isEmpty())
        return;

    thumbnailBatchRunning = true;
    thumbnailBatchTimer.start();

    thumbnailBatch = queuedThumbnails;
    queuedThumbnails.clear();
    thumbnailWatcher.setFuture(QtConcurrent::mapped(thumbnailBatch, loadThumbnail));
}

void FavoritesManager::thumbnailReady(int index)
{
    if (index < 0 || index >= thumbnailBatch.size())
        return;

    QImage image = thumbnailWatcher.resultAt(index);
    if (!image.isNull())
        emit thumbnailLoaded(thumbnailBatch[index].key, image);
}
