#pragma once

#include <QObject>

#include "cpuboost.h"
#include "favoritesmanager.h"
#include "mangachapterdownloadmanager.h"
#include "mangacontroller.h"
#include "mangaliststore.h"
#include "mangalistupdater.h"
#include "mangarepository.h"
#include "settings.h"
#include "sourceregistry.h"
#include "sourceupdater.h"
#include "standbymanager.h"
#include "suspendmanager.h"
#include "utils.h"

class UltimateMangaReaderCore : public QObject
{
    Q_OBJECT
public:
    explicit UltimateMangaReaderCore(QObject *parent = nullptr);
    ~UltimateMangaReaderCore() override;

    // before the children, which keep pointers to them
    Settings settings;
    MangaListStore mangaLists;
    // of the sources that couldn't be loaded at the start
    QStringList sourceLoadErrors;

    NetworkManager *networkManager;
    // before the sources: they are loaded from its directory
    SourceUpdater *sourceUpdater;
    SourceRegistry *sources;
    MangaRepository *repository;
    MangaController *mangaController;

    FavoritesManager *favoritesManager;
    MangaChapterDownloadManager *mangaChapterDownloadManager;
    SuspendManager *suspendManager;

    StandbyManager *standbyManager;
    MangaListUpdater *mangaListUpdater;
    CpuBoost *cpuBoost;

public:
    // Opens a manga of the list of the current source.
    void setCurrentManga(const QString &mangaUrl, const QString &mangatitle);

    void clearDownloadCache(ClearDownloadCacheLevel level);

    // Installs the update of the sources (see SourceUpdater::check()) and replaces the sources with the new ones.
    // The removed sources lose their favorites and cache, unless keepFavorites and they have favorites.
    Task<Result<>> updateSources(SourceUpdater::Changes changes, bool keepFavorites);

    void enableTimers(bool enabled);

    void activity();

signals:
    void downloadCacheCleared(ClearDownloadCacheLevel level);

    void error(const QString &error);

    void timeTick();

protected:
    // input restarts the auto suspend
    bool eventFilter(QObject *obj, QEvent *event) override;

private:
    QTimer timer;
    QTimer clockAlignTimer;
    QTimer autoSuspendTimer;
    qint64 autoSuspendStart;
    int currentDay;
    // counts the opened mangas: loading one can take a download, another one may be opened meanwhile
    int mangaRequests;

    void timerTick();
    void alignClock();
    void restartAutoSuspend();
    qint64 msUntilAutoSuspend() const;
    void resumedFromStandby();
    void setupDirectories();
};
