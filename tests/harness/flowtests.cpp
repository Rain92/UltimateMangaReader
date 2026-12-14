// What the app does with a manga, through the core like the gui: open it, turn its pages into the next
// chapter, open it again (its info updates in the background), make it a favorite and update the favorites,
// download a chapter. Then the same without a connection, with what that left in the cache. Against the site,
// not compared with golden output: it checks that each step works.
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QTimer>

#include "fixtures.h"
#include "harness.h"
#include "ultimatemangareadercore.h"

// processes events until done() or the timeout
static bool waitUntil(const std::function<bool()>& done, int timeout)
{
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < timeout)
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 50);
    return done();
}

static int onlineFlow(const QString& source, const QString& title, const QString& url)
{
    int failures = 0;
    auto check = [&](bool ok, const QString& what)
    {
        out << (ok ? "ok   " : "FAIL ") << what << "\n";
        out.flush();
        failures += !ok;
    };

    UltimateMangaReaderCore core;

    core.sources->setSources(harnessSources(core.networkManager, CONF.sourcesDir));
    core.networkManager->setDownloadSettings(QSize(1404, 1872), &core.settings);
    core.networkManager->connected = true;

    QStringList errors;
    auto logError = [&](const QString& e)
    {
        errors << e;
        out << "  error: " << e << "\n";
    };
    QObject::connect(&core, &UltimateMangaReaderCore::error, logError);
    QObject::connect(core.mangaController, &MangaController::error, logError);
    QObject::connect(core.favoritesManager, &FavoritesManager::error, logError);
    QObject::connect(core.mangaChapterDownloadManager, &MangaChapterDownloadManager::error, logError);

    auto sourceId = harnessSourceId(*core.sources, source);
    if (sourceId.isEmpty())
    {
        out << "unknown source " << source << "\n";
        return 1;
    }
    core.sources->setCurrent(sourceId);

    QString shown;
    QObject::connect(core.mangaController, &MangaController::currentImageChanged,
                     [&](const QString& path) { shown = path; });
    // the reader shows a processed page while it is saved
    auto pageShown = [&]()
    { return waitUntil([&]() { return !shown.isEmpty() && QFile::exists(shown); }, 30000); };

    // --- open
    QElapsedTimer t;
    t.start();
    core.setCurrentManga(url, title);
    auto info = core.mangaController->currentManga;
    check(info && info->url == url && info->chapters.size() > 1,
          QString("opened: %1 chapters (%2 ms)").arg(info ? info->chapters.size() : 0).arg(t.elapsed()));
    if (!info || info->chapters.size() < 2)
        return failures;
    check(pageShown(), "first page shown");

    // --- the pages, into the next chapter
    int chapter = core.mangaController->currentIndex.chapter;
    int pages = info->chapters[chapter].pages.size();
    shown.clear();
    core.mangaController->setCurrentIndex({chapter, pages - 1});
    check(pageShown(), QString("last page of chapter %1 shown (%2 pages)").arg(chapter).arg(pages));
    bool forward = chapter + 1 < info->chapters.size();
    shown.clear();
    t.restart();
    core.mangaController->advanceMangaPage(forward ? Forward : Backward);
    bool turned = core.mangaController->currentIndex.chapter == chapter + (forward ? 1 : -1) && pageShown();
    check(turned,
          QString("turned into the %1 chapter (%2 ms)").arg(forward ? "next" : "previous").arg(t.elapsed()));
    for (int i = 0; i < 2; i++)
    {
        shown.clear();
        core.mangaController->advanceMangaPage(Forward);
        check(pageShown(), QString("page %1 shown").arg(core.mangaController->currentIndex.page));
    }

    // the preloads of the neighbours
    int nextPage = core.mangaController->currentIndex.page + 1;
    auto nextPath = info->pagePath(core.mangaController->currentIndex.chapter, nextPage);
    check(nextPage >= info->chapters[core.mangaController->currentIndex.chapter].pages.size() ||
              waitUntil([&]() { return QFile::exists(nextPath); }, 30000),
          "next page preloaded");

    // the update of the info that the app started (updatedSignal only comes when something changed)
    auto updated = [&]()
    {
        if (!core.repository->isUpdating(info.get()))
            return false;
        auto update = core.repository->updateInfo(info, false);
        return waitUntil([&]() { return update.isFinished(); }, 30000) && update.wait().has_value();
    };

    // --- opened again: the cached info, updated in the background
    t.restart();
    core.setCurrentManga(url, title);
    check(core.mangaController->currentManga == info && t.elapsed() < 1000, "opened again from the cache");
    check(updated(), "info updated in the background");

    // --- favorites
    core.favoritesManager->toggleFavorite(info);
    core.favoritesManager->loadInfos();
    core.favoritesManager->updateInfos();
    check(core.favoritesManager->isFavorite(info) && updated(), "favorite updated");

    // --- a chapter download
    int target = (core.mangaController->currentIndex.chapter + 1) % info->chapters.size();
    int failed = -1;
    QObject::connect(core.mangaChapterDownloadManager, &MangaChapterDownloadManager::downloadCompleted,
                     [&](int f) { failed = f; });
    t.restart();
    core.mangaChapterDownloadManager->downloadMangaChapters(info, target, target);
    waitUntil([&]() { return failed >= 0; }, 120000);
    int have = 0, n = info->chapters[target].pages.size();
    for (int p = 0; p < n; p++)
        have += QFile::exists(info->pagePath(target, p));
    check(
        failed == 0 && n > 0 && have == n,
        QString("chapter %1 downloaded: %2/%3 pages (%4 ms)").arg(target).arg(have).arg(n).arg(t.elapsed()));

    // the cover came with the info
    check(waitUntil([&]() { return QFile::exists(info->coverPath); }, 20000), "cover downloaded");

    check(errors.isEmpty(), "no errors");
    waitUntil([]() { return DownloadJobBase::activeReplies() == 0; }, 30000);
    return failures;
}

// The app started again without a connection (its connect failed, like on a Kobo whose WiFi is off), with what
// onlineFlow() left in the cache: the favorite, its info and reading progress, the pages that were read and the
// downloaded chapter. What is cached works, and nothing is downloaded (not a single request): the updates of the
// infos don't start, the other work in the background (preloads) ends without a message, what would need a download
// only says that it isn't available offline. Then connected again, the downloads work again.
static int offlineFlow(const QString& source, const QString& title, const QString& url)
{
    int failures = 0;
    auto check = [&](bool ok, const QString& what)
    {
        out << (ok ? "ok   " : "FAIL ") << what << "\n";
        out.flush();
        failures += !ok;
    };

    UltimateMangaReaderCore core;

    core.sources->setSources(harnessSources(core.networkManager, CONF.sourcesDir));
    core.networkManager->setDownloadSettings(QSize(1404, 1872), &core.settings);
    auto sourceId = harnessSourceId(*core.sources, source);
    core.sources->setCurrent(sourceId);

    QStringList messages;
    auto logMessage = [&](const QString& e)
    {
        messages << e;
        out << "  message: " << e << "\n";
    };
    QObject::connect(&core, &UltimateMangaReaderCore::error, logMessage);
    QObject::connect(core.mangaController, &MangaController::error, logMessage);
    QObject::connect(core.favoritesManager, &FavoritesManager::error, logMessage);
    QObject::connect(core.mangaChapterDownloadManager, &MangaChapterDownloadManager::error, logMessage);
    const QStringList notice{Error::offline().message};

    auto& controller = *core.mangaController;
    QString shown;
    QObject::connect(&controller, &MangaController::currentImageChanged, [&](const QString& path) { shown = path; });
    // the preloads after a page turn (50 ms later)
    auto settle = [&]()
    {
        waitUntil([]() { return false; }, 200);
        waitUntil([]() { return DownloadJobBase::activeReplies() == 0; }, 120000);
    };

    // the updates of infos that were started (offline they fail at once, with Error::Offline)
    int failedUpdates = 0;
    QObject::connect(core.repository, &MangaRepository::infoUpdateFailed, [&]() { failedUpdates++; });

    // a request that is sent anyway fails like without a connection, and is counted
    Fixtures::setOffline(true);
    const int requests = Fixtures::offlineRequests();
    // the connect fails: the desktop's check fails with UMR_OFFLINE
    bool connectEnded = false;
    QObject::connect(core.networkManager, &NetworkManager::wifiConnectFinished, [&]() { connectEnded = true; });
    auto connectWifi = [&](bool online)
    {
        if (online)
            qunsetenv("UMR_OFFLINE");
        else
            qputenv("UMR_OFFLINE", "1");
        connectEnded = false;
        core.networkManager->connectWifiAsync();
        return waitUntil([&]() { return connectEnded; }, 10000) && core.networkManager->isOffline() != online;
    };
    check(connectWifi(false), "the connect failed, the app is offline");

    // --- the favorite, with its cached info
    auto info = core.favoritesManager->count() == 1 ? core.favoritesManager->requireInfo(0) : nullptr;
    check(info && info->url == url && info->chapters.size() > 1, "the favorite has its cached info");
    if (!info || info->chapters.size() < 2)
        return failures;
    check(QFile::exists(info->coverPath), "its cover is cached");
    auto isShown = [&](int chapter, int page)
    { return shown == info->pagePath(chapter, page) && QFile::exists(shown); };

    // --- the update of the favorites (when their tab is shown) doesn't start offline
    core.favoritesManager->updateInfos();
    settle();
    check(failedUpdates == 0 && messages.isEmpty(), "the favorites aren't updated");
    // an update that is started anyway fails quietly
    QElapsedTimer t;
    t.start();
    int chapters = info->chapters.size();
    auto update = core.repository->updateInfo(info, false);
    bool ended = waitUntil([&]() { return update.isFinished(); }, 30000);
    settle();
    check(ended && !update.wait().has_value() && update.wait().error().code == Error::Offline &&
              messages.isEmpty() && info->chapters.size() == chapters,
          QString("an update of the favorite fails without a message (%1 ms)").arg(t.elapsed()));

    // --- opened from the favorites into the reader: at its reading progress, the page from the cache
    messages.clear();
    t.restart();
    ReadingProgress progress(sourceId, url);
    progress.locate(info->sourceId, info->chapters);
    bool opened = controller.setCurrentManga(info);
    int chapter = controller.currentIndex.chapter, page = controller.currentIndex.page;
    check(opened && chapter == progress.index.chapter && page == progress.index.page && isShown(chapter, page) &&
              messages.isEmpty(),
          QString("opened at its reading progress, chapter %1 page %2 (%3 ms)")
              .arg(chapter)
              .arg(page)
              .arg(t.elapsed()));
    // the reader tab's preloads: the pages around it were read or preloaded before
    controller.preloadNeighbours();
    settle();
    check(messages.isEmpty(), "the preloads around it, without a message");

    // --- opened again like from the home list: the cached info, without the update in the background
    messages.clear();
    failedUpdates = 0;
    t.restart();
    core.setCurrentManga(url, title);
    bool reopened = controller.currentManga == info && t.elapsed() < 1000;
    settle();
    check(reopened && failedUpdates == 0 && messages.isEmpty(),
          "opened again from the cache, without an update or a message");

    // --- the downloaded chapter, read to its end like in the reader
    int downloaded = -1;
    for (int c = 0; c < info->chapters.size() && downloaded < 0; c++)
    {
        const auto& ch = info->chapters[c];
        bool all = ch.pagesLoaded && !ch.pages.isEmpty();
        for (int p = 0; all && p < ch.pages.size(); p++)
            all = QFile::exists(info->pagePath(c, p));
        if (all)
            downloaded = c;
    }
    check(downloaded >= 0, QString("chapter %1 is downloaded").arg(downloaded));
    if (downloaded < 0)
        return failures;

    messages.clear();
    int pages = info->chapters[downloaded].pages.size();
    controller.setCurrentIndex({downloaded, 0});
    bool allShown = isShown(downloaded, 0);
    // a tap every 150 ms, the preloads run in between
    qint64 slowestTurn = 0;
    QTimer tapper;
    tapper.setInterval(150);
    QObject::connect(&tapper, &QTimer::timeout,
                     [&]()
                     {
                         if (controller.currentIndex.page + 1 >= pages)
                         {
                             tapper.stop();
                             return;
                         }
                         int next = controller.currentIndex.page + 1;
                         shown.clear();
                         QElapsedTimer turn;
                         turn.start();
                         controller.advanceMangaPage(Forward);
                         slowestTurn = qMax(slowestTurn, turn.elapsed());
                         allShown = allShown && controller.currentIndex.chapter == downloaded &&
                                    controller.currentIndex.page == next && isShown(downloaded, next);
                     });
    tapper.start();
    waitUntil([&]() { return !tapper.isActive(); }, 60000 + pages * 1000);
    settle();
    check(allShown && controller.currentIndex.page == pages - 1 && messages.isEmpty(),
          QString("chapter %1 read to its end without a message: %2 pages from the cache (slowest turn %3 ms)")
              .arg(downloaded)
              .arg(pages)
              .arg(slowestTurn));

    // --- on into the next chapter, which isn't cached: the reader stays
    if (downloaded + 1 < info->chapters.size() && !info->chapters[downloaded + 1].pagesLoaded)
    {
        messages.clear();
        t.restart();
        controller.advanceMangaPage(Forward);
        check(controller.currentIndex.chapter == downloaded && controller.currentIndex.page == pages - 1 &&
                  messages == notice && t.elapsed() < 1000,
              QString("the next chapter isn't cached: the reader stays, it isn't available offline (%1 ms)")
                  .arg(t.elapsed()));
        settle();
    }

    // --- a page that isn't downloaded, of a chapter whose page list is cached: the reader stays
    int pageChapter = -1, missingPage = -1;
    for (int c = 0; c < info->chapters.size() && missingPage < 0; c++)
        for (int p = 0; info->chapters[c].pagesLoaded && p < info->chapters[c].pages.size() && missingPage < 0; p++)
            if (!QFile::exists(info->pagePath(c, p)))
                pageChapter = c, missingPage = p;
    if (missingPage >= 0)
    {
        messages.clear();
        MangaIndex before(controller.currentIndex.chapter, controller.currentIndex.page);
        bool moved = controller.setCurrentIndex({pageChapter, missingPage});
        check(!moved && controller.currentIndex.chapter == before.chapter &&
                  controller.currentIndex.page == before.page && messages == notice,
              QString("page %1 of chapter %2 isn't downloaded: the reader stays, it isn't available offline")
                  .arg(missingPage)
                  .arg(pageChapter));

        // the reading progress is at that page: the manga opens on its info (the reader can't show it)
        messages.clear();
        const auto& ch = info->chapters[pageChapter];
        ReadingProgress there({pageChapter, missingPage}, ch.chapterUrl, info->chapters.size(), ch.pages.size());
        there.serialize(sourceId, url);
        check(!controller.setCurrentManga(info) && controller.currentManga == info && messages == notice,
              "its reading progress is at that page: opened without the reader, it isn't available offline");
    }

    // --- chapter downloads (a retry, or offline meanwhile): the downloaded chapter is done, others stop at once
    int failed = -1;
    QObject::connect(core.mangaChapterDownloadManager, &MangaChapterDownloadManager::downloadCompleted,
                     [&](int f) { failed = f; });
    messages.clear();
    core.mangaChapterDownloadManager->downloadMangaChapters(info, downloaded, downloaded);
    waitUntil([&]() { return failed >= 0; }, 30000);
    check(failed == 0 && messages.isEmpty(), "the downloaded chapter downloads again, done without a message");

    int missing = -1;
    for (int c = 0; c < info->chapters.size() && missing < 0; c++)
        if (!info->chapters[c].pagesLoaded)
            missing = c;
    if (missing >= 0)
    {
        failed = -1;
        messages.clear();
        t.restart();
        core.mangaChapterDownloadManager->downloadMangaChapters(info, missing, missing);
        waitUntil([&]() { return failed >= 0; }, 30000);
        check(failed == 1 && messages == notice && t.elapsed() < 1000,
              QString("chapter %1 isn't cached: its download stopped, it isn't available offline (%2 ms)")
                  .arg(missing)
                  .arg(t.elapsed()));
    }

    // --- a manga that isn't cached can't be opened, the open one stays
    messages.clear();
    t.restart();
    core.setCurrentManga(url + "?not-cached", "Not cached");
    check(controller.currentManga == info && messages == notice && t.elapsed() < 1000,
          QString("a manga that isn't cached: the open one stays, it isn't available offline (%1 ms)")
              .arg(t.elapsed()));

    // --- the update of the manga list (like the dialog)
    QSharedPointer<UpdateProgressToken> token(new UpdateProgressToken());
    token->sourcesProgress[sourceId] = 0;
    QString listError;
    bool listEnded = false;
    QObject::connect(token.get(), &UpdateProgressToken::updateError,
                     [&](const QString& e) { listError = e, listEnded = true; });
    QObject::connect(token.get(), &UpdateProgressToken::updateFinished, [&]() { listEnded = true; });
    core.mangaListUpdater->updateMangaLists(token);
    waitUntil([&]() { return listEnded; }, 30000);
    check(listError == notice.first() && token->sourcesProgress.value(sourceId) == 0,
          "the update of the manga list doesn't start, it isn't available offline");

    settle();
    check(Fixtures::offlineRequests() == requests,
          QString("not a single request (%1)").arg(Fixtures::offlineRequests() - requests));

    // --- connected again: the downloads work
    Fixtures::setOffline(false);
    check(connectWifi(true), "connected again");
    messages.clear();
    auto online = core.repository->updateInfo(info, false);
    check(waitUntil([&]() { return online.isFinished(); }, 60000) && online.wait().has_value() && messages.isEmpty(),
          "its info updates again");
    settle();
    return failures;
}

int flowTests(const QString& source, const QString& title, const QString& url)
{
    int failures = onlineFlow(source, title, url);
    out << "offline:\n";
    return failures + offlineFlow(source, title, url);
}

// The update of the manga list through the core like the update dialog: an update, a cancelled one and
// another one.
int listFlowTests(const QString& source)
{
    int failures = 0;
    auto check = [&](bool ok, const QString& what)
    {
        out << (ok ? "ok   " : "FAIL ") << what << "\n";
        out.flush();
        failures += !ok;
    };

    UltimateMangaReaderCore core;

    core.sources->setSources(harnessSources(core.networkManager, CONF.sourcesDir));
    core.networkManager->setDownloadSettings(QSize(1404, 1872), &core.settings);
    core.networkManager->connected = true;
    auto sourceId = harnessSourceId(*core.sources, source);
    if (sourceId.isEmpty())
    {
        out << "unknown source " << source << "\n";
        return 1;
    }

    int changed = 0;
    QObject::connect(core.mangaListUpdater, &MangaListUpdater::mangaListChanged,
                     [&](const QString& id) { changed += id == sourceId; });

    // like the dialog: a token with the sources, the update ends with finished or an error
    struct Outcome
    {
        bool finished = false;
        QString message, error;
    };
    auto update = [&](int cancelAfter) -> Outcome
    {
        QSharedPointer<UpdateProgressToken> token(new UpdateProgressToken());
        token->sourcesProgress[sourceId] = 0;
        Outcome outcome;
        bool ended = false;
        QObject::connect(token.get(), &UpdateProgressToken::updateFinished,
                         [&](const QString& message) { outcome = {true, message, {}}, ended = true; });
        QObject::connect(token.get(), &UpdateProgressToken::updateError,
                         [&](const QString& error) { outcome.error = error, ended = true; });
        core.mangaListUpdater->updateMangaLists(token);

        if (cancelAfter > 0)
        {
            waitUntil([&]() { return ended; }, cancelAfter);
            // like closing the dialog: nobody listens to the token, the updater stops in the background
            token->canceled = true;
            QObject::disconnect(token.get(), nullptr, nullptr, nullptr);
        }
        else
        {
            // MangaDex takes 10+ minutes (its api throttles)
            waitUntil([&]() { return ended; }, 30 * 60000);
        }
        return outcome;
    };

    QElapsedTimer t;
    t.start();
    auto first = update(0);
    auto& list = core.mangaLists.list(sourceId);
    int size = list.size;
    check(first.finished && first.error.isEmpty() && size > 0 && changed == 1,
          QString("updated: %1 titles (%2 s)%3")
              .arg(size)
              .arg(t.elapsed() / 1000)
              .arg(first.message.isEmpty() ? "" : ", " + first.message));

    // read again from its file
    core.mangaLists.reload(sourceId);
    check(core.mangaLists.list(sourceId).size == size, "saved");

    // a cancel keeps the list, the next update can start once the cancelled one stopped
    changed = 0;
    auto cancelled = update(300);
    check(!cancelled.finished && cancelled.error.isEmpty(), "cancelled without a message");
    // an update without sources only says whether the cancelled one still runs
    auto stillRunning = [&]()
    {
        QSharedPointer<UpdateProgressToken> probe(new UpdateProgressToken());
        bool busy = false;
        QObject::connect(probe.get(), &UpdateProgressToken::updateError, [&]() { busy = true; });
        core.mangaListUpdater->updateMangaLists(probe);
        return busy;
    };
    t.restart();
    bool stopped = waitUntil([&]() { return !stillRunning(); }, 60000);
    check(stopped, QString("the cancelled update stopped (%1 ms)").arg(t.elapsed()));
    check(changed == 0 && core.mangaLists.list(sourceId).size == size, "the list is unchanged");

    t.restart();
    auto again = update(0);
    check(again.finished && again.error.isEmpty() && core.mangaLists.list(sourceId).size > 0,
          QString("updated again: %1 titles (%2 s)")
              .arg(core.mangaLists.list(sourceId).size)
              .arg(t.elapsed() / 1000));

    QElapsedTimer drain;
    drain.start();
    while (DownloadJobBase::activeReplies() > 0 && drain.elapsed() < 30000)
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 50);
    return failures;
}
