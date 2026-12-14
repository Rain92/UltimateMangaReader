#include "ultimatemangareadercore.h"

#include <QSaveFile>

UltimateMangaReaderCore::UltimateMangaReaderCore(QObject* parent)
    : QObject(parent),
      settings(),
      mangaLists(),
      sourceLoadErrors(),
      networkManager(new NetworkManager(this)),
      sourceUpdater(new SourceUpdater(networkManager, CONF.sourcesDir, CONF.installedSourcesDir, this)),
      sources(new SourceRegistry(
          &settings,
          SourceRegistry::loadDirectory(networkManager, sourceUpdater->installBundled(), &sourceLoadErrors), this)),
      repository(new MangaRepository(networkManager, sources, &mangaLists, this)),
      mangaController(new MangaController(networkManager, repository, this)),
      favoritesManager(new FavoritesManager(sources, repository, networkManager, this)),
      mangaChapterDownloadManager(new MangaChapterDownloadManager(networkManager, repository, this)),
      suspendManager(new SuspendManager(networkManager, this)),
      standbyManager(new StandbyManager(&settings, suspendManager, networkManager,
                                        mangaChapterDownloadManager, this)),
      mangaListUpdater(new MangaListUpdater(sources, &mangaLists, &settings, networkManager, standbyManager, this)),
      cpuBoost(new CpuBoost(this)),
      timer(),
      clockAlignTimer(),
      autoSuspendTimer(),
      autoSuspendStart(0),
      currentDay(QDate::currentDate().day()),
      mangaRequests(0)
{
    setupDirectories();
    settings.deserialize();

    // the manga lists are loaded when they are needed
    mangaLists.setOrder(settings.mangaOrder);

    timer.setInterval(CONF.globalTickIntervalSeconds * 1000);
    connect(&timer, &QTimer::timeout, this, &UltimateMangaReaderCore::timerTick);

    clockAlignTimer.setSingleShot(true);
    connect(&clockAlignTimer, &QTimer::timeout, this,
            [this]()
            {
                timer.start();
                timerTick();
            });

    // the favorites list shows the reading progress
    connect(mangaController, &MangaController::currentIndexChanged, favoritesManager,
            [this](const ReadingProgress &progress)
            { favoritesManager->setProgress(mangaController->currentManga.get(), progress); });

    // the chapters of the manga that is open might not be the current ones (without a connection that's no
    // news, also not while it's checked whether the connection is gone)
    connect(repository, &MangaRepository::infoUpdateFailed, this,
            [this](QSharedPointer<MangaInfo> info, const Error &error)
            {
                if (info == mangaController->currentManga && !networkManager->mayBeOffline(error))
                    emit this->error(QString("Couldn't update %1: %2").arg(info->title, error.message));
            });

    // auto suspend
    connect(networkManager, &NetworkManager::activity, this, &UltimateMangaReaderCore::activity);
    connect(mangaController, &MangaController::activity, this, &UltimateMangaReaderCore::activity);

    autoSuspendTimer.setSingleShot(true);
    connect(&autoSuspendTimer, &QTimer::timeout, this, [this]() { suspendManager->requestSuspend("auto suspend"); });

    // the reading progress that is still to be written (MangaController writes it a moment after a page turn)
    connect(suspendManager, &SuspendManager::suspending, this, [] { ReadingProgress::flushPending(); });
    connect(qApp, &QCoreApplication::aboutToQuit, this, [] { ReadingProgress::flushPending(); });

    // standby
    standbyManager->setWakeDeadline([this]() { return msUntilAutoSuspend(); });
    connect(standbyManager, &StandbyManager::resumed, this, &UltimateMangaReaderCore::resumedFromStandby);
    connect(standbyManager, &StandbyManager::resumed, networkManager, &NetworkManager::standbyEnded);

    qApp->installEventFilter(this);
}

UltimateMangaReaderCore::~UltimateMangaReaderCore()
{
    // The children keep pointers to settings and mangaLists, which are destroyed after this, and to each other:
    // they go first, the ones that use others before those. The cpu boost ends before the wait for a running WiFi
    // connect.
    qApp->removeEventFilter(this);
    delete cpuBoost;
    delete mangaListUpdater;
    delete standbyManager;
    delete suspendManager;
    delete mangaChapterDownloadManager;
    delete favoritesManager;
    delete mangaController;
    delete repository;
    delete sources;
    delete sourceUpdater;
    delete networkManager;
}

bool UltimateMangaReaderCore::eventFilter(QObject* obj, QEvent* event)
{
    switch (event->type())
    {
        case QEvent::MouseButtonRelease:
        case QEvent::TouchEnd:
        case QEvent::Wheel:
        case QEvent::KeyRelease:
            // not while it sleeps or goes to sleep (the timer is stopped then), e.g. the release of the power key
            if (autoSuspendTimer.isActive() && !suspendManager->isSleeping())
                restartAutoSuspend();
            break;
        default:
            break;
    }

    return QObject::eventFilter(obj, event);
}

void UltimateMangaReaderCore::enableTimers(bool enabled)
{
    if (enabled == (timer.isActive() || clockAlignTimer.isActive()))
        return;

    if (enabled)
    {
        restartAutoSuspend();
        alignClock();
    }
    else
    {
        autoSuspendTimer.stop();
        clockAlignTimer.stop();
        timer.stop();
    }
}

// Ticks now and restarts the minute tick at the next full minute.
void UltimateMangaReaderCore::alignClock()
{
    timer.stop();
    timerTick();
    QTime now = QTime::currentTime();
    clockAlignTimer.start(1000 * 60 - now.second() * 1000 - now.msec());
}

void UltimateMangaReaderCore::restartAutoSuspend()
{
    autoSuspendStart = StandbyManager::bootTimeMs();
    autoSuspendTimer.start(CONF.autoSuspendIntervalMinutes * 60 * 1000);
}

qint64 UltimateMangaReaderCore::msUntilAutoSuspend() const
{
    if (!autoSuspendTimer.isActive())
        return -1;

    qint64 elapsed = StandbyManager::bootTimeMs() - autoSuspendStart;
    return qMax<qint64>(0, CONF.autoSuspendIntervalMinutes * 60 * 1000 - elapsed);
}

// QTimers stood still while suspended, catch them up with the time that passed.
void UltimateMangaReaderCore::resumedFromStandby()
{
    if (!autoSuspendTimer.isActive())
        return;

    qint64 remaining = msUntilAutoSuspend();
    if (remaining > 0)
    {
        autoSuspendTimer.start(remaining);
        alignClock();
    }
    else
    {
        autoSuspendTimer.stop();
        suspendManager->requestSuspend("auto suspend, after standby");
    }
}

void UltimateMangaReaderCore::activity()
{
    restartAutoSuspend();
    standbyManager->postpone();
}

void UltimateMangaReaderCore::timerTick()
{
    if (currentDay != QDate::currentDate().day())
    {
        currentDay = QDate::currentDate().day();
        favoritesManager->resetUpdatedStatus();
    }

    emit timeTick();
}

void UltimateMangaReaderCore::setCurrentManga(const QString& mangaUrl, const QString& mangatitle)
{
    auto sourceId = sources->current();
    if (sourceId.isEmpty())
        return;

    // the latest choice wins, also over a favorite that was opened meanwhile
    int request = ++mangaRequests;
    auto shownManga = mangaController->currentManga;

    auto res = repository->loadInfo(sourceId, mangaUrl, mangatitle).wait();

    if (request != mangaRequests || mangaController->currentManga != shownManga)
        return;

    if (res.has_value())
        mangaController->setCurrentManga(res.value());
    else
        emit error(res.error().userMessage());
}

// The directories of the manga sources in the cache: also of the ones that aren't loaded (removed ones whose
// favorites were kept, ones that failed to load or wait for an update of the app).
static QFileInfoList sourceCacheDirs()
{
    const QString lists = QDir(CONF.mangaListDir).dirName();
    const QString installed = QDir(CONF.installedSourcesDir).dirName();
    QFileInfoList dirs;
    for (const auto& dir : QDir(CONF.cacheDir).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden))
        // the installed sources have siblings while they are updated (.new, .old, .download)
        if (dir.fileName() != lists && dir.fileName() != installed && !dir.fileName().startsWith(installed + '.'))
            dirs.append(dir);
    return dirs;
}

void UltimateMangaReaderCore::setupDirectories()
{
    if (!QDir(CONF.cacheDir).exists())
        QDir().mkpath(CONF.cacheDir);

    // The cache of another version of the app is laid out differently, its mangas (infos, pages, reading
    // progress) are dropped. The files in the cache directory itself and the manga lists check their format.
    QFile versionFile(CONF.cacheDir + "cacheversion");
    int layoutVersion = versionFile.open(QIODevice::ReadOnly) ? versionFile.readAll().trimmed().toInt() : 0;
    versionFile.close();
    if (layoutVersion != CONF.cacheLayoutVersion)
    {
        qDebug() << "Dropping the cache of layout version" << layoutVersion;
        for (const auto &dir : sourceCacheDirs())
            removeDir(dir.absoluteFilePath());

        QSaveFile file(versionFile.fileName());
        if (!file.open(QIODevice::WriteOnly) || file.write(QByteArray::number(CONF.cacheLayoutVersion)) < 0 ||
            !file.commit())
            qDebug() << "Couldn't write" << file.fileName();
    }

    if (!QDir(CONF.mangaListDir).exists())
        QDir().mkpath(CONF.mangaListDir);

    if (!QDir(CONF.screensaverDir).exists())
        QDir().mkpath(CONF.screensaverDir);
}

Task<Result<>> UltimateMangaReaderCore::updateSources(SourceUpdater::Changes changes, bool keepFavorites)
{
    auto installed = co_await sourceUpdater->install(changes);
    if (!installed)
        co_return Err(installed.error());
    sources->setSources(*installed);

    for (const auto &entry : std::as_const(changes.removed))
    {
        if (keepFavorites && favoritesManager->countOf(entry.id) > 0)
            continue;
        favoritesManager->removeFavoritesOf(entry.id);
        mangaLists.remove(entry.id);
        // its chapter downloads would write into its directory again
        mangaChapterDownloadManager->cancelSource(entry.id);
        // not one of the directories of the app (a source with its id)
        auto dir = CONF.mangasourcedir(entry.id);
        if (QDir(dir) != QDir(CONF.mangaListDir) && QDir(dir) != QDir(CONF.installedSourcesDir))
            removeDir(dir);
    }
    co_return {};
}

void UltimateMangaReaderCore::clearDownloadCache(ClearDownloadCacheLevel level)
{
    switch (level)
    {
        case ClearImages:
            for (const auto& dir : sourceCacheDirs())
            {
                for (auto& info : QDir(dir.absoluteFilePath())
                                      .entryInfoList(QDir::NoDotAndDotDot | QDir::System | QDir::Hidden | QDir::AllDirs))
                    removeDir(info.absoluteFilePath() + "/images");
            }
            break;

        case ClearInfos:
            for (const auto& dir : sourceCacheDirs())
                removeDir(dir.absoluteFilePath(), "progress.dat");

            break;

        case ClearAll:
            for (const auto& dir : sourceCacheDirs())
                removeDir(dir.absoluteFilePath());
            QFile::remove(CONF.cacheDir + "favorites.dat");
            favoritesManager->clearFavorites();
            break;

        case ClearInvalidFavs:
            favoritesManager->clearInvalidFavorites();
            break;

        default:
            break;
    }
    emit downloadCacheCleared(level);
}
