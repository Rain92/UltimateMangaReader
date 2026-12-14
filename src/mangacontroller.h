#pragma once

#include <QImage>
#include <QTimer>

#include "downloadqueue.h"
#include "enums.h"
#include "mangachapter.h"
#include "mangaindextraverser.h"
#include "mangainfo.h"
#include "mangarepository.h"
#include "readingprogress.h"
#include "result.h"
#include "staticsettings.h"

class MangaController : public QObject
{
    Q_OBJECT

public:
    MangaController(NetworkManager *networkManager, MangaRepository *repository, QObject *parent = nullptr);
    ~MangaController() override;

    QSharedPointer<MangaInfo> currentManga;
    MangaIndexTraverser currentIndex;

    // Returns false if the reader can't show it (e.g. it has no chapters, the page list didn't load, offline its
    // page isn't downloaded).
    bool setCurrentManga(QSharedPointer<MangaInfo> mangaInfo);

    // Returns false if it stays (the error is emitted; offline at a page that isn't downloaded), also without an
    // error when another manga was opened or the chapters moved while it waited for the page list.
    bool setCurrentIndex(const MangaIndex &index);
    void advanceMangaPage(PageTurnDirection direction);
    // Loads the page list of the current chapter if needed and shows the current page (e.g. its open failed).
    // Returns false if it can't (the error is emitted), also without an error when there is no manga or another
    // one was opened while the page list loaded.
    bool showCurrentPage();

    void preloadNeighbours();
    void preloadImage(QSharedPointer<MangaInfo> manga, const MangaIndex &index);

    void cancelAllPreloads();

    // Whether the page file is the current page or one of the neighbours that are preloaded (the pages of a
    // chapter whose page list isn't loaded yet don't count).
    bool isNearCurrentPage(const QString &path) const;

signals:
    void indexMovedOutOfBounds();
    void error(const QString &error);
    void currentMangaChanged(QSharedPointer<MangaInfo> mangaInfo);
    void currentIndexChanged(const ReadingProgress &progress);
    void currentImageChanged(const QString &imagePath);
    // a page next to the current one is on disk (downloaded by a preload, or already before)
    void completedImagePreloadSignal(const QString &path);
    void activity();

private:
    void completedImagePreload(const QString &, const QString &path);
    Result<> assurePagesLoaded();
    // Offline only the downloaded pages can be shown (the others would need a download): the reader stays.
    Result<> checkAvailable(const MangaIndex &index) const;
    void currentIndexChangedInternal(bool preload);
    void chaptersMoved();
    void updateCurrentImage();
    void preloadNeighboursOnce();
    void deserializeProgress();
    void serializeProgress();
    NetworkManager *networkManager;
    MangaRepository *repository;
    DownloadQueue preloadQueue;

    bool preloading;
    bool preloadAgain;
    bool turning;
    // counts the times currentIndex was replaced (another manga, chapters that moved), for the waits that move it
    quint64 indexGeneration;
    // counts the times the preloads became stale (another page, cancelAllPreloads()), for the waits of a pass
    quint64 preloadGeneration;
    // the reading progress is written a moment after the last page turn
    QTimer progressTimer;

    // Pages that are missing on the server (or whose image can't be resolved) would be requested again (with
    // retries) on every page turn and hold up the preloads behind them: they are skipped for a while (also in
    // standby, StandbyManager::bootTimeMs()), until the connection comes back. Opening them still tries.
    QHash<QString, qint64> failedDownloads;
};
