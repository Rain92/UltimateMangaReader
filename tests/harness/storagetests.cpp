// The storage of the app: the cache layout and its files, mangas and chapters by url, the reading progress,
// the favorites and the image links. Against tests/harness/testserver.py.
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>

#include "favoritesmanager.h"
#include "harness.h"
#include "mangachapterdownloadmanager.h"
#include "mangacontroller.h"
#include "mangainfo.h"
#include "mangarepository.h"
#include "readingprogress.h"
#include "sizes.h"
#include "sourcelistmodel.h"
#include "ultimatemangareadercore.h"
#include "utils.h"

// A source whose chapters and page lists are set by the test, its info "downloads" go to the test server.
class FakeSource : public MangaSourceBase
{
public:
    QString server;
    MangaChapterCollection nextChapters;
    // the info fails with it, if it is set
    Error nextError;
    // the infos of these manga urls fail with their error
    QHash<QString, Error> infoErrors;
    // the authors of the mangas at these urls, "Author" for the others
    QHash<QString, QString> authors;
    // the manga urls of the infos that were asked for
    QStringList infoUrls;
    QString infoPath = "/final";
    QHash<QString, QList<ImageLink>> pageLists;
    // the delays (ms) of the next page lists, one per call
    QList<int> pageListDelays;
    // resolveImage() fails with it, if it is set
    Error resolveError;
    int resolveDelay = 0;
    MangaListUpdate nextListUpdate = MangaListUpdate::complete({});
    int listDelay = 0;
    int infoCalls = 0;
    int pageListCalls = 0;
    int resolveCalls = 0;

    FakeSource(NetworkManager *nm, const QString &server) : MangaSourceBase(nm), server(server)
    {
        id = "fake";
        name = "Fake";
        baseUrl = server;
        headerRules.add("127.0.0.1", "Referer", "https://fake.example/");
    }
    Task<MangaListUpdate> fetchMangaList(UpdateProgressToken *token, MangaList) override
    {
        co_await delay(listDelay);
        if (token->canceled)
            co_return MangaListUpdate::failed({Error::Cancelled, "Download cancelled", 0});
        // like the scripts at their end
        token->sendProgress(100);
        co_return nextListUpdate;
    }
    Task<Result<MangaDetails>> fetchMangaInfo(QString mangaUrl, MangaChapterCollection) override
    {
        infoCalls++;
        infoUrls.append(mangaUrl);
        DownloadRequest request;
        request.url = server + infoPath;
        auto job = download(request);
        if (!co_await job)
            co_return Err(job->error);
        if (!nextError.message.isEmpty())
            co_return Err(nextError);
        if (infoErrors.contains(mangaUrl))
            co_return Err(infoErrors.value(mangaUrl));

        MangaDetails details;
        details.author = authors.value(mangaUrl, "Author");
        details.chapters = nextChapters;
        co_return details;
    }
    Task<Result<QList<ImageLink>>> fetchPageList(QString chapterUrl) override
    {
        pageListCalls++;
        if (!pageListDelays.isEmpty())
            co_await delay(pageListDelays.takeFirst());
        co_return pageLists.value(chapterUrl);
    }
    Task<Result<ImageLink>> resolveImage(ImageLink page) override
    {
        resolveCalls++;
        if (resolveDelay > 0)
            co_await delay(resolveDelay);
        if (!resolveError.message.isEmpty())
            co_return Err(resolveError);
        co_return page;
    }
};

static MangaChapterCollection chapterList(const QStringList &names)
{
    MangaChapterCollection chapters;
    for (const auto &n : names)
        chapters.append(MangaChapter("Chapter " + n, "https://fake.example/chapter/" + n));
    return chapters;
}

static void touch(const QString &path)
{
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    (void)f.open(QIODevice::WriteOnly);
    f.write("x");
}

int storageTests(const QString &server)
{
    int failures = 0;
    auto check = [&](bool ok, const QString &what)
    {
        out << (ok ? "ok   " : "FAIL ") << what << "\n";
        out.flush();
        failures += !ok;
    };
    auto readFile = [](const QString &path)
    {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };

    // --- the cache of the old layout and the old file formats
    QString cache = CONF.cacheDir;
    touch(cache + "mangatown/Old-Title/images/0_0.jpg");
    touch(cache + "mangatown/Old-Title/mangainfo.dat");
    {
        QFile f(cache + "mangalists/mangatown_mangalist.dat");
        QDir().mkpath(cache + "mangalists");
        (void)f.open(QIODevice::WriteOnly);
        QDataStream o(&f);
        o.setVersion(QDataStream::Qt_5_15);
        MangaList list;
        list.append("Title", "/manga/title");
        o << list;
    }
    {
        QFile f(cache + "favorites.dat");
        (void)f.open(QIODevice::WriteOnly);
        QDataStream o(&f);
        o.setVersion(QDataStream::Qt_5_15);
        o << QList<Favorite>{Favorite("mangatown", "Title", "https://www.mangatown.com/manga/title/")};
    }
    {
        QFile f(cache + "settings.dat");
        (void)f.open(QIODevice::WriteOnly);
        f.write(QByteArray(40, 1));
    }

    {
        UltimateMangaReaderCore core;
        core.sources->setSources(harnessSources(core.networkManager, CONF.sourcesDir));
        check(!QFile::exists(cache + "mangatown/Old-Title"), "old manga directory dropped");
        check(QFile::exists(cache + "mangalists/mangatown_mangalist.dat"), "manga lists kept");
        check(readFile(cache + "cacheversion").trimmed() == QByteArray::number(CONF.cacheLayoutVersion),
              "layout version written");
        check(QFile::exists(cache + "favorites.dat.old") && !QFile::exists(cache + "favorites.dat") &&
                  core.favoritesManager->count() == 0,
              "old favorites kept aside as favorites.dat.old");
        check(core.settings.mangaOrder == OrderByPopularity && !core.settings.standbyWhenIdle,
              "old settings: defaults");
        auto &list = core.mangaLists.list("mangatown");
        check(core.sources->source("mangatown") && core.mangaLists.isLoaded("mangatown") && list.size == 0,
              "old manga list not read");
        list.append("Title", "/manga/title");
        core.mangaLists.save("mangatown");
        list = MangaList();
        check(core.mangaLists.reload("mangatown") && core.mangaLists.list("mangatown").size == 1,
              "manga list round trip");
        core.settings.standbyWhenIdle = true;
        core.settings.serialize();

        // sources
        int changes = 0;
        QStringList currentSignalled;
        QObject::connect(core.sources, &SourceRegistry::sourcesChanged, [&]() { changes++; });
        QObject::connect(core.sources, &SourceRegistry::currentChanged, [&](const QString &c) { currentSignalled << c; });
        // the ones of sources/: MangaTown (id mangatown) and others
        const auto n = core.sources->ids().size();
        auto others = core.sources->ids();
        others.removeAll("mangatown");
        check(n >= 2 && core.sources->enabledIds() == core.sources->ids(), "all sources enabled by default");
        core.sources->setCurrent("mangatown");
        check(core.sources->current() == "mangatown" && currentSignalled == QStringList{"mangatown"}, "current source");
        core.sources->setEnabled("mangatown", false);
        check(!core.sources->isEnabled("mangatown") && core.sources->enabledIds().size() == n - 1 && changes == 1 &&
                  !core.settings.enabledMangaSources.value("mangatown", true),
              "disabled source, in the settings");
        check(core.sources->current().isEmpty() && currentSignalled.last().isEmpty(),
              "disabled current source is unset");
        core.sources->setEnabled("mangatown", false);
        check(changes == 1, "no change, no signal");
        check(!core.sources->isEnabled("Unknown") && !core.sources->source("Unknown"), "unknown source isn't enabled");

        // the dialogs: all sources to enable, the enabled ones to select
        SourceListModel all(core.sources, SourceListModel::EnableSources);
        SourceListModel selection(core.sources, SourceListModel::SelectSources);
        int resets = 0;
        QObject::connect(&selection, &QAbstractItemModel::modelReset, [&]() { resets++; });
        // (the order of the index)
        int town = int(core.sources->ids().indexOf("mangatown"));
        check(all.rowCount() == n && !all.isChecked("mangatown") && all.checkedIds().size() == n - 1 &&
                  all.index(town).data(Qt::CheckStateRole).toInt() == Qt::Unchecked &&
                  all.index(town).data().toString() == "MangaTown",
              "all sources, checked are the enabled ones");
        check(selection.rowCount() == n - 1 && selection.checkedIds() == core.sources->enabledIds(),
              "the enabled sources, all selected");
        all.setData(all.index(town), Qt::Checked, Qt::CheckStateRole);
        check(core.sources->isEnabled("mangatown") && changes == 2 && resets == 1 && selection.rowCount() == n &&
                  selection.isChecked("mangatown"),
              "a check enables the source, the other list follows");
        selection.setChecked(others.value(0), false);
        check(!selection.checkedIds().contains(others.value(0)) && selection.checkedIds().size() == n - 1 &&
                  core.sources->isEnabled(others.value(0)),
              "a selection doesn't change the sources");
        selection.selectAll();
        check(selection.checkedIds().size() == n, "select all");

        // lists: only the loaded ones are sorted and signalled (the one of mangatown went with the current source)
        core.mangaLists.list("mangatown");
        QStringList changed;
        QObject::connect(core.mangaListUpdater, &MangaListUpdater::mangaListChanged,
                         [&](const QString &m) { changed << m; });
        core.mangaListUpdater->sortMangaLists();
        check(changed == QStringList{"mangatown"}, "sorting signals the loaded lists");
    }
    touch(cache + "mangatown/0123456789abcdef/keep");
    {
        UltimateMangaReaderCore core;
        core.sources->setSources(harnessSources(core.networkManager, CONF.sourcesDir));
        check(QFile::exists(cache + "mangatown/0123456789abcdef/keep"), "cache of the current layout kept");
        check(core.settings.standbyWhenIdle, "settings round trip");
    }

    // --- mangas by url
    NetworkManager nm;
    nm.setDownloadSettings(QSize(1404, 1872), nullptr);
    Settings settings;
    nm.setDownloadSettings(QSize(1404, 1872), &settings);
    auto fake = QSharedPointer<FakeSource>::create(&nm, server);
    SourceRegistry sources(&settings, {fake});
    MangaRepository repository(&nm, &sources, nullptr);
    const QString url = "https://fake.example/manga/test";
    const QString url2 = "https://fake.example/manga/test-2";

    fake->nextChapters = chapterList({"A", "B", "C"});
    auto infoR = repository.loadInfo("fake", url, "Same Title").wait();
    check(infoR.has_value(), "load info");
    auto info = infoR.value();
    check(info->url == url && info->title == "Same Title" && info->chapters.size() == 3 && info->author == "Author",
          "info has url, title and the details of the source");
    check(info->directory() == CONF.mangasourcedir("fake") + urlHash(url, 16) + "/" &&
              QFile::exists(info->directory() + "mangainfo.dat"),
          "info saved in the directory of its url (also without a cover)");

    fake->nextChapters = chapterList({"D"});
    auto info2 = repository.loadInfo("fake", url2, "Same Title").wait().value();
    check(info2 != info && info2->chapters.size() == 1 && info->chapters.size() == 3 &&
              info2->directory() != info->directory(),
          "same title, other url: another manga");
    check(repository.loadInfo("fake", url, "Renamed", false).wait().value() == info, "same url: the live info");

    // --- page lists
    auto B = info->chapters[1].chapterUrl;
    fake->pageLists[B] = {ImageLink::fromUrl(server + "/image/100x150"), ImageLink::fromUrl(server + "/image/100x151")};
    check(repository.loadPageList(info, 1).wait().has_value() && info->chapters[1].pages.size() == 2 &&
              info->chapters[1].pagesLoaded && fake->pageListCalls == 1,
          "page list loaded");
    check(repository.loadPageList(info, 1).wait().has_value() && fake->pageListCalls == 1,
          "loaded page list not loaded again");
    info->serialize();
    {
        QWeakPointer<MangaInfo> weak = info;
        auto path = info->directory() + "mangainfo.dat";
        auto copy = MangaInfo::deserialize(path);
        check(copy && copy->url == url && copy->chapters.size() == 3 && copy->chapters[1].pages.size() == 2 &&
                  copy->chapters[1].pages[0].link.url == server + "/image/100x150",
              "info round trip");
    }

    // --- chapter updates
    auto A = info->chapters[0].chapterUrl, C = info->chapters[2].chapterUrl;
    touch(info->pagePath(A, 0));
    touch(info->pagePath(B, 0));
    touch(info->pagePath(B, 1));
    touch(info->pagePath(C, 0));
    ReadingProgress(MangaIndex(1, 1), B, 3, 2).serialize("fake", url);

    int moved = 0;
    bool signalled = false, newChapters = false;
    QObject::connect(info.get(), &MangaInfo::chaptersMoved, [&]() { moved++; });
    QObject::connect(info.get(), &MangaInfo::updatedSignal,
                     [&](bool n)
                     {
                         signalled = true;
                         newChapters = n;
                     });
    auto update = [&](const QStringList &names)
    {
        fake->nextChapters = chapterList(names);
        signalled = newChapters = false;
        auto task = repository.updateInfo(info, false);
        QElapsedTimer t;
        t.start();
        while (!task.isFinished() && t.elapsed() < 5000)
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 100);
        return task.isFinished() && task.wait().has_value();
    };

    check(update({"X", "C", "B"}), "update 1 done");
    check(info->chapters.size() == 3 && info->chapters[2].chapterUrl == B && info->chapters[2].pagesLoaded &&
              info->chapters[2].pages.size() == 2 && !info->chapters[0].pagesLoaded,
          "pages stay with their chapter");
    check(!QFile::exists(info->pagePath(A, 0)) && QFile::exists(info->pagePath(B, 0)) &&
              QFile::exists(info->pagePath(B, 1)) && QFile::exists(info->pagePath(C, 0)),
          "pages of the removed chapter deleted, the others kept");
    check(signalled && moved == 1 && newChapters && info->updated, "moved and new chapters signalled");
    {
        ReadingProgress p("fake", url);
        check(p.index.chapter == 2 && p.index.page == 1 && p.chapterUrl == B, "reading progress follows its chapter");
    }

    moved = 0;
    check(update({"X", "C", "B", "Y"}), "update 2 done");
    check(signalled && moved == 0 && newChapters, "appended chapter: nothing moved");

    check(update({"X", "C", "B", "Y"}), "update 3 done");
    check(!signalled && moved == 0, "same chapters: no update signalled");

    ReadingProgress(MangaIndex(1, 3), C, 4, 5).serialize("fake", url);
    check(update({"X", "B", "Y"}), "update 4 done");
    {
        ReadingProgress p("fake", url);
        check(p.index.chapter == 1 && p.index.page == 0 && p.chapterUrl == B,
              "progress of a removed chapter: start of the chapter at its place");
        check(!QFile::exists(info->pagePath(C, 0)), "pages of removed chapter C deleted");
    }

    // a page list loaded again replaces the files of the chapter
    auto X = info->chapters[0].chapterUrl;
    touch(info->pagePath(X, 0));
    touch(info->pagePath(X, 5));
    fake->pageLists[X] = {ImageLink::fromUrl(server + "/image/100x150")};
    check(repository.loadPageList(info, 0).wait().has_value() && !QFile::exists(info->pagePath(X, 0)) &&
              !QFile::exists(info->pagePath(X, 5)) && QFile::exists(info->pagePath(B, 0)),
          "old files of a chapter whose page list is loaded removed");

    // --- the images of the pages
    {
        auto image = repository.pageImage(info, 0, 0).wait();
        check(image && image->url == server + "/image/100x150" && fake->resolveCalls == 1 &&
                  info->chapters[0].pages[0].image.url == image->url,
              "page image resolved and kept");
        check(repository.pageImage(info, 0, 0).wait() && fake->resolveCalls == 1, "kept page image not resolved again");

        info->chapters[0].pages[0].image.expires = QDateTime::currentSecsSinceEpoch() - 1;
        check(repository.pageImage(info, 0, 0).wait() && fake->resolveCalls == 2, "expired page image resolved again");

        info->chapters[0].pages[0].image = ImageLink::fromUrl(server + "/resolved-image");
        info->serialize();
        auto copy = MangaInfo::deserialize(info->directory() + "mangainfo.dat");
        check(copy && copy->chapters[0].pages[0].image.isEmpty() && !copy->chapters[0].pages[0].link.isEmpty(),
              "page images aren't read from the file, the page lists are");
        QByteArray resolvedUrl;
        QDataStream encoded(&resolvedUrl, QIODevice::WriteOnly);
        encoded << QString(server + "/resolved-image");
        check(!readFile(info->directory() + "mangainfo.dat").contains(resolvedUrl.mid(4)),
              "page images aren't written to the file");

        auto broken = ImageLink::fromUrl(server + "/status/404");
        info->chapters[0].pages[0].image = broken;
        auto job = repository.downloadImage("fake", broken, info->directory() + "test/broken.jpg");
        job->await(5000);
        check(job->hasFailed() && info->chapters[0].pages[0].image.isEmpty(),
              "a page image that couldn't be downloaded is forgotten");

        // the retries of the source (e.g. longer for a CDN that answers 429 while it loads an image)
        fake->imageRetries = {5, 50, 100};
        auto retried = repository.downloadImage("fake", ImageLink::fromUrl(server + "/status/503"),
                                                info->directory() + "test/retried.jpg");
        retried->await(5000);
        auto descriptor = repository.imageDownload("fake", broken, info->directory() + "test/other.jpg");
        check(retried->hasFailed() && retried->request.maxRetries == 5 && retried->request.retryDelay == 50 &&
                  retried->request.maxRetryDelay == 100 && descriptor.retries.maxRetries == 5,
              "the image downloads have the retries of their source");
        fake->imageRetries = {};
    }

    // --- updates of the info
    {
        fake->nextChapters = chapterList({"X", "B", "Y"});
        int calls = fake->infoCalls;
        auto first = repository.updateInfo(info);
        auto second = repository.updateInfo(info);
        check(first.wait() && second.wait() && fake->infoCalls == calls + 1, "an update that runs is joined");

        QList<Error> signalled;
        auto c = QObject::connect(&repository, &MangaRepository::infoUpdateFailed,
                                  [&](QSharedPointer<MangaInfo> i, const Error &e)
                                  {
                                      if (i == info)
                                          signalled << e;
                                  });
        fake->nextError = {Error::Parse, "broken page", 0};
        auto failed = repository.updateInfo(info).wait();
        check(!failed && failed.error().code == Error::Parse && signalled.size() == 1 &&
                  signalled[0].message == "broken page" && info->chapters.size() == 3,
              "a failed update is signalled, the info stays");
        fake->nextError = {};

        fake->nextChapters = chapterList({"X"});
        auto shrunk = repository.updateInfo(info).wait();
        check(!shrunk && shrunk.error().code == Error::Parse && signalled.size() == 2 && info->chapters.size() == 3,
              "a chapter list that shrank a lot isn't taken");
        QObject::disconnect(c);

        auto gone = repository.loadInfo("Gone", url, "Title").wait();
        check(!gone && gone.error().code == Error::NotFound, "the manga of a source that isn't there: an error");
    }

    // --- the reader follows its chapter
    {
        ReadingProgress(MangaIndex(1, 1), B, 3, 2).serialize("fake", url);
        MangaController controller(&nm, &repository);
        controller.setCurrentManga(info);
        check(controller.currentIndex.chapter == 1 && controller.currentIndex.page == 1, "reader opens at the progress");
        check(update({"B", "X", "Y"}), "update 5 done");
        check(controller.currentIndex.chapter == 0 && controller.currentIndex.page == 1 &&
                  controller.currentIndex.currentChapter().chapterUrl == B,
              "reader moved with its chapter");
        ReadingProgress p("fake", url);
        check(p.index.chapter == 0 && p.chapterUrl == B, "reader saved the progress");
    }

    // --- the progress of a page turn is written a moment later, it is read from memory until then
    {
        auto onDisk = [&]
        {
            QFile f(CONF.mangainfodir("fake", url) + "progress.dat");
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        ReadingProgress before("fake", url);
        ReadingProgress(MangaIndex(1, 0), B, 3, 2).serialize("fake", url);
        auto written = onDisk();
        ReadingProgress(MangaIndex(1, 5), B, 3, 9).serializeLater("fake", url);
        check(onDisk() == written && ReadingProgress("fake", url).index.page == 5,
              "a progress kept for later is read before it is written");
        ReadingProgress::flushPending();
        check(onDisk() != written && ReadingProgress("fake", url).index.page == 5, "flushPending() writes it");
        ReadingProgress(MangaIndex(1, 6), B, 3, 9).serializeLater("fake", url);
        ReadingProgress(MangaIndex(1, 7), B, 3, 9).serialize("fake", url);
        ReadingProgress::flushPending();
        check(ReadingProgress("fake", url).index.page == 7, "a write drops the progress kept for later");
        before.serialize("fake", url);
    }

    // --- favorites by url
    {
        FavoritesManager favorites(&sources, &repository, &nm);
        QStringList events;
        QObject::connect(&favorites, &FavoritesManager::favoriteInserted, [&](int i) { events << QString("ins %1").arg(i); });
        QObject::connect(&favorites, &FavoritesManager::favoriteRemoved, [&](int i) { events << QString("rem %1").arg(i); });
        favorites.toggleFavorite(info);
        favorites.toggleFavorite(info2);
        check(favorites.isFavorite(info) && favorites.isFavorite(info2) && favorites.count() == 2,
              "two favorites of the same title");
        check(events == QStringList({"ins 0", "ins 0"}), "insertions signalled");
        check(favorites.progress(1).index.chapter == 0 && favorites.progress(1).chapterUrl == B,
              "a new favorite has its reading progress");
    }
    {
        FavoritesManager favorites(&sources, &repository, &nm);
        check(favorites.count() == 2 && favorites.favorite(1).mangaUrl == url &&
                  favorites.favorite(0).mangaUrl == url2 && !favorites.info(0),
              "favorites round trip, infos not loaded yet");
        int resets = 0;
        QObject::connect(&favorites, &FavoritesManager::favoritesReset, [&]() { resets++; });
        favorites.loadInfos();
        check(resets == 1 && favorites.info(1) == info && favorites.info(0) == info2, "favorites get the live infos");
        check(favorites.progress(1).chapterUrl == B, "progress loaded with the infos");

        QStringList events;
        QObject::connect(&favorites, &FavoritesManager::favoriteChanged, [&](int i) { events << QString("chg %1").arg(i); });
        QObject::connect(&favorites, &FavoritesManager::favoriteMoved, [&](int a, int b) { events << QString("mov %1 %2").arg(a).arg(b); });
        QObject::connect(&favorites, &FavoritesManager::favoriteRemoved, [&](int i) { events << QString("rem %1").arg(i); });

        ReadingProgress p(MangaIndex(0, 7), B, 3, 9);
        favorites.setProgress(info.get(), p);
        check(events == QStringList({"chg 1"}) && favorites.progress(1).index.page == 7, "reader progress taken over");

        // new chapters move the favorite to the front, moved ones relocate its progress
        events.clear();
        ReadingProgress(MangaIndex(0, 7), B, 3, 9).serialize("fake", url);
        check(update({"Z", "B", "X", "Y"}), "update 6 done");
        check(events == QStringList({"mov 1 0", "chg 0"}) && favorites.info(0) == info &&
                  favorites.progress(0).index.chapter == 1 && favorites.progress(0).index.page == 7,
              "favorite with new chapters moved to the front, progress located again");

        // the favorites of a disabled source have no infos, they come back when it's enabled again
        events.clear();
        sources.setEnabled("fake", false);
        check(events == QStringList({"chg 0", "chg 1"}) && !favorites.info(0) && !favorites.info(1) &&
                  favorites.count() == 2,
              "a disabled source: its favorites stay, without infos");
        events.clear();
        sources.setEnabled("fake", true);
        check(events == QStringList({"chg 0", "chg 1"}) && favorites.info(0) == info && favorites.info(1) == info2,
              "enabled again: the live infos");

        events.clear();
        favorites.toggleFavorite(info2);
        check(events == QStringList({"rem 1"}) && favorites.count() == 1 && favorites.isFavorite(info) &&
                  !favorites.isFavorite(info2),
              "remove the favorite of one of them");

        // thumbnails
        QImage cover(300, 450, QImage::Format_Grayscale8);
        cover.fill(128);
        info->coverPath = info->directory() + "cover.jpg";
        cover.save(info->coverPath);
        QString thumbKey;
        QSize thumbSize;
        QObject::connect(&favorites, &FavoritesManager::thumbnailLoaded, [&](const QString &k, const QImage &img) { thumbKey = k; thumbSize = img.size(); });
        favorites.loadThumbnails({0}, 2.0);
        QElapsedTimer t;
        t.start();
        while (thumbKey.isEmpty() && t.elapsed() < 5000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        check(thumbKey == "fake/" + url && thumbSize.height() == qRound(SIZES.favoriteCoverSize * 2.0) &&
                  QFile::exists(info->coverThumbnailPath()),
              "thumbnail made from the cover and saved");
    }

    {
        QFile f(CONF.mangainfodir("fake", url2) + "progress.dat");
        (void)f.open(QIODevice::WriteOnly);
        QDataStream o(&f);
        o.setVersion(QDataStream::Qt_5_15);
        o << MangaIndex(3, 4) << 5 << 6;
        f.close();
        ReadingProgress p;
        check(!p.deserialize("fake", url2) && p.index.chapter == 0, "old reading progress not read");
    }

    // --- image links
    auto download = [&](const ImageLink &image, const QString &name)
    {
        auto path = info->directory() + "test/" + name + ".jpg";
        auto job = repository.downloadImage("fake", image, path);

        job->await(10000);
        return QImage(path).size();
    };
    auto plain = download(ImageLink::fromUrl(server + "/image/100x150"), "plain");
    check(!plain.isEmpty(), "plain image");

    ImageLink encrypted = ImageLink::fromUrl(server + "/xorimage/100x150/a1b2c3");
    encrypted.xorKey = QByteArray::fromHex("a1b2c3");
    check(download(encrypted, "xor") == plain, "xor encrypted image");
    encrypted.xorKey.clear();
    check(download(encrypted, "xor-nokey").isEmpty(), "xor encrypted image without key fails");

    ImageLink joined = ImageLink::fromUrl(server + "/image/100x150");
    joined.appendUrl = server + "/image/100x50";
    auto joinedSize = download(joined, "joined");
    check(!joinedSize.isEmpty() && qAbs(double(joinedSize.width()) / joinedSize.height() - 0.5) < 0.01,
          "appended image stitched below");

    ImageLink withHeaders = ImageLink::fromUrl(server + "/image/100x152");
    withHeaders.headers.append(HttpHeader{"X-Test", "abc"});
    download(withHeaders, "headers");
    DownloadRequest lastHeaders;
    lastHeaders.url = server + "/lastheaders";
    auto headersJob = nm.download(lastHeaders);
    headersJob->await();
    check(headersJob->text().contains("X-Test: abc") && headersJob->text().contains("Referer: https://fake.example/"),
          "image request has the link headers and the source headers");

    {
        auto path = info->directory() + "test/ready.jpg";
        QStringList events;
        auto job = repository.downloadImage("fake", ImageLink::fromUrl(server + "/image/100x153"), path);
        auto handedOut = QObject::connect(&nm, &NetworkManager::downloadedImage,
                                          [&](const QString &p, QSharedPointer<QImage> img)
                                          {
                                              if (p == path)
                                                  events << QString("image %1 %2")
                                                                .arg(img && !img->isNull())
                                                                .arg(job->isCompleted);
                                          });
        QObject::connect(job.get(), &DownloadJobBase::completed,
                         [&]() { events << QString("completed %1").arg(QFile::exists(path)); });
        job->await(10000);
        QObject::disconnect(handedOut);
        check(events == QStringList{"image 1 0", "completed 1"}, "the processed page is handed out before it is saved");
    }

    // --- page lists, chapter downloads and the reader, with a manga of their own
    auto waitFor = [](const std::function<bool()> &done, int ms)
    {
        QElapsedTimer t;
        t.start();
        while (!done() && t.elapsed() < ms)
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 20);
        return done();
    };
    const QString url3 = "https://fake.example/manga/test-3";
    fake->nextChapters = chapterList({"K", "L", "M", "N", "O"});
    auto info3 = repository.loadInfo("fake", url3, "Third").wait().value();
    for (const auto &chapter : std::as_const(info3->chapters))
        fake->pageLists[chapter.chapterUrl] = {ImageLink::fromUrl(server + "/image/100x150"),
                                               ImageLink::fromUrl(server + "/image/100x151")};
    const QString K = info3->chapters[0].chapterUrl, N = info3->chapters[3].chapterUrl,
                  O = info3->chapters[4].chapterUrl;
    {
        // the second load finishes first, the page is saved and its image resolved before the first is done
        int calls = fake->pageListCalls;
        fake->pageListDelays = {300, 0};
        auto slow = repository.loadPageList(info3, 0);
        auto fast = repository.loadPageList(info3, 0);
        bool fastFirst = fast.wait().has_value() && !slow.isFinished();
        touch(info3->pagePath(K, 0));
        info3->chapters[0].pages[0].image = ImageLink::fromUrl(server + "/resolved-image");
        check(fastFirst && slow.wait().has_value() && fake->pageListCalls == calls + 2 &&
                  QFile::exists(info3->pagePath(K, 0)) &&
                  info3->chapters[0].pages[0].image.url == server + "/resolved-image",
              "a page list loaded twice at once: the saved page and the resolved image stay");
    }
    {
        MangaChapterDownloadManager downloads(&nm, &repository);
        QStringList errors;
        int failed = -1;
        QObject::connect(&downloads, &MangaChapterDownloadManager::error,
                         [&](const QString &e) { errors << e; });
        QObject::connect(&downloads, &MangaChapterDownloadManager::downloadCompleted,
                         [&](int f) { failed = f; });
        nm.connected = true;

        int calls = fake->resolveCalls;
        fake->resolveError = {Error::Network, "No connection.", 0};
        downloads.downloadMangaChapters(info3, 1, 2);
        check(waitFor([&]() { return failed >= 0; }, 3000) && failed == 2 && errors.size() == 1 &&
                  fake->resolveCalls == calls + 1,
              "a chapter download without a connection stops at the first page, its chapters failed");

        failed = -1;
        errors.clear();
        calls = fake->resolveCalls;
        fake->resolveError = {Error::Parse, "Broken page.", 0};
        downloads.downloadMangaChapters(info3, 1, 2);
        check(waitFor([&]() { return failed >= 0; }, 3000) && failed == 2 && errors.size() == 2 &&
                  fake->resolveCalls == calls + 4,
              "broken pages: the others are still tried, one message per chapter");

        fake->resolveError = {};
        nm.connected = false;
    }
    {
        MangaChapterDownloadManager downloads(&nm, &repository);
        int starts = 0;
        QObject::connect(&downloads, &MangaChapterDownloadManager::downloadStart, [&]() { starts++; });
        int n = info3->chapters.findChapter(info3->sourceId, N);
        fake->pageListDelays = {300};
        downloads.downloadMangaChapters(info3, n, n);
        downloads.downloadMangaChapters(info3, n, n);
        // like a source update that removes the source with its cache
        downloads.cancelSource("fake");
        removeDir(info3->directory());
        check(waitFor([&]() { return !downloads.isRunning(); }, 3000) && starts == 1 &&
                  !QDir(info3->directory()).exists(),
              "the downloads of a removed source stop, its directory isn't written again");
    }
    {
        MangaController controller(&nm, &repository);
        controller.setCurrentManga(info3);
        // the chapters move while a page turn waits for the image of its page
        fake->resolveDelay = 500;
        QTimer::singleShot(100,
                           [&]()
                           {
                               fake->nextChapters = chapterList({"J", "K", "L", "M", "N", "O"});
                               repository.updateInfo(info3, false);
                           });
        controller.setCurrentIndex({info3->chapters.findChapter(info3->sourceId, O), 0});
        check(controller.currentIndex.chapter == 5 &&
                  controller.currentIndex.currentChapter().chapterUrl == O &&
                  ReadingProgress("fake", url3).chapterUrl == O,
              "chapters that move while a page turn waits: the reader stays at the new page");
        fake->resolveDelay = 0;
    }

    // --- page turns into the next chapter and the preloads of the pages ahead
    {
        const QString url4 = "https://fake.example/manga/test-4", url5 = "https://fake.example/manga/test-5";
        fake->nextChapters = chapterList({"P", "Q", "R", "S"});
        auto info4 = repository.loadInfo("fake", url4, "Fourth").wait().value();
        fake->nextChapters = chapterList({"V"});
        auto info5 = repository.loadInfo("fake", url5, "Fifth").wait().value();
        for (const auto &info : {info4, info5})
            for (const auto &chapter : std::as_const(info->chapters))
                fake->pageLists[chapter.chapterUrl] = {ImageLink::fromUrl(server + "/image/100x150"),
                                                       ImageLink::fromUrl(server + "/image/100x151")};

        MangaController controller(&nm, &repository);
        QStringList preloaded;
        QObject::connect(&controller, &MangaController::completedImagePreloadSignal,
                         [&](const QString &path) { preloaded << path; });
        controller.setCurrentManga(info4);
        controller.setCurrentIndex({0, 1});
        controller.advanceMangaPage(Forward);
        check(controller.currentIndex.chapter == 1 && controller.currentIndex.page == 0 &&
                  ReadingProgress("fake", url4).index.chapter == 1,
              "a page turn on the last page of a chapter goes to the next chapter");
        QStringList ahead = {info4->pagePath(1, 1), info4->pagePath(2, 0), info4->pagePath(2, 1)};
        auto allPreloaded = [&]()
        {
            for (const auto &path : std::as_const(ahead))
                if (!preloaded.contains(path) || !QFile::exists(path))
                    return false;
            return true;
        };
        check(waitFor(allPreloaded, 5000) && info4->chapters[2].pagesLoaded,
              "the pages ahead are preloaded, also the ones of the next chapter");

        // another manga is opened while a preload waits for the image of its page (the pages before are there,
        // the first image to resolve is the one of the next chapter)
        fake->resolveDelay = 300;
        int resolves = fake->resolveCalls;
        QTimer opener;
        opener.setInterval(10);
        QObject::connect(&opener, &QTimer::timeout,
                         [&]()
                         {
                             if (fake->resolveCalls == resolves)
                                 return;
                             opener.stop();
                             preloaded.clear();
                             controller.setCurrentManga(info5);
                         });
        controller.advanceMangaPage(Forward);
        opener.start();
        auto pending = info4->pagePath(3, 0);
        bool opened = waitFor([&]() { return QFile::exists(info5->pagePath(0, 0)); }, 5000);
        check(opened && controller.currentManga == info5 && info4->chapters[3].pagesLoaded &&
                  !waitFor([&]() { return QFile::exists(pending); }, 1000) &&
                  preloaded.filter(info4->directory()).isEmpty(),
              "another manga opened while a preload waits: no preload of the old one completes");
        fake->resolveDelay = 0;
    }

    // --- the update of the favorites
    {
        const QString fav1 = "https://fake.example/manga/fav-1", fav2 = "https://fake.example/manga/fav-2";
        fake->nextChapters = chapterList({"F"});
        auto first = repository.loadInfo("fake", fav1, "Fav 1").wait().value();
        auto second = repository.loadInfo("fake", fav2, "Fav 2").wait().value();
        FavoritesManager favorites(&sources, &repository, &nm);
        // only these two
        favorites.removeFavoritesOf("fake");
        favorites.toggleFavorite(first);
        favorites.toggleFavorite(second);
        QStringList updated, errors;
        for (const auto &info : {first, second})
            QObject::connect(info.get(), &MangaInfo::updatedSignal,
                             [&updated, title = info->title](bool) { updated << title; });
        QObject::connect(&favorites, &FavoritesManager::error, [&](const QString &e) { errors << e; });
        // failures without a connection aren't reported
        nm.connected = true;

        int calls = fake->infoCalls;
        fake->nextChapters = chapterList({"F", "G"});
        favorites.updateInfos();
        check(waitFor([&]() { return updated.size() == 2; }, 3000) && updated.contains("Fav 1") &&
                  updated.contains("Fav 2") && fake->infoCalls == calls + 2 && errors.isEmpty(),
              "the update of the favorites updates all of them");
        calls = fake->infoCalls;
        favorites.updateInfos();
        check(fake->infoCalls == calls, "an update right after it doesn't ask the source again");

        // the connection came back, they are updated again
        updated.clear();
        fake->nextChapters = chapterList({"F", "G", "H"});
        fake->infoErrors[fav2] = {Error::Parse, "Broken page.", 0};
        emit nm.wifiConnectFinished(true);
        favorites.updateInfos();
        check(waitFor([&]() { return !errors.isEmpty(); }, 3000) &&
                  errors == QStringList{"Couldn't update a favorite: Broken page."} &&
                  updated == QStringList{"Fav 1"} && second->chapters.size() == 2,
              "a favorite whose update fails: one message, the others are updated");
        fake->infoErrors.clear();

        // e.g. a tab switch right after it
        calls = fake->infoCalls;
        updated.clear();
        favorites.updateInfos();
        check(waitFor([&]() { return !updated.isEmpty(); }, 3000) && updated == QStringList{"Fav 2"} &&
                  fake->infoCalls == calls + 1 && second->chapters.size() == 3,
              "the next update tries the one that failed again, not the others");

        // a connect that fails (the desktop's check fails with UMR_OFFLINE): offline they aren't asked, and they
        // don't count as checked. After the connect also the ones checked a moment ago are asked again.
        qputenv("UMR_OFFLINE", "1");
        nm.connectWifiAsync();
        awaitSignal(&nm, 3000, &NetworkManager::wifiConnectFinished);
        calls = fake->infoCalls;
        favorites.updateInfos();
        bool askedOffline = waitFor([&]() { return fake->infoCalls != calls; }, 300);
        qunsetenv("UMR_OFFLINE");
        nm.connectWifiAsync();
        awaitSignal(&nm, 3000, &NetworkManager::wifiConnectFinished);
        updated.clear();
        fake->nextChapters = chapterList({"F", "G", "H", "I"});
        favorites.updateInfos();
        check(nm.connected && !askedOffline && waitFor([&]() { return updated.size() == 2; }, 3000) &&
                  fake->infoCalls == calls + 2,
              "offline the favorites aren't asked, after the connect all of them are");
        nm.connected = false;
    }

    // --- chapter downloads: a page that fails, the retry, a cancel
    {
        fake->nextChapters = chapterList({"T", "U", "W"});
        auto info6 = repository.loadInfo("fake", "https://fake.example/manga/test-6", "Sixth").wait().value();
        const QString T = info6->chapters[0].chapterUrl, U = info6->chapters[1].chapterUrl,
                      W = info6->chapters[2].chapterUrl;
        for (const auto &chapter : {T, U, W})
            fake->pageLists[chapter] = {ImageLink::fromUrl(server + "/image/100x150"),
                                        ImageLink::fromUrl(server + "/status/503")};
        // the missing pages fail after one retry
        fake->imageRetries = {1, 300, 300};
        nm.connected = true;

        MangaChapterDownloadManager downloads(&nm, &repository);
        QList<int> completed;
        QStringList errors;
        int starts = 0;
        QObject::connect(&downloads, &MangaChapterDownloadManager::downloadStart, [&]() { starts++; });
        QObject::connect(&downloads, &MangaChapterDownloadManager::error,
                         [&](const QString &e) { errors << e; });
        QObject::connect(&downloads, &MangaChapterDownloadManager::downloadCompleted,
                         [&](int failed) { completed << failed; });

        downloads.downloadMangaChapters(info6, 0, 0);
        check(waitFor([&]() { return !completed.isEmpty(); }, 5000) && completed == QList<int>{1} &&
                  errors.size() == 1 && QFile::exists(info6->pagePath(T, 0)) &&
                  !QFile::exists(info6->pagePath(T, 1)),
              "a chapter with a page that can't be downloaded failed");

        // the page is there now
        info6->chapters[0].pages[1].link = ImageLink::fromUrl(server + "/image/100x151");
        completed.clear();
        downloads.retryFailedDownloads();
        check(waitFor([&]() { return !completed.isEmpty(); }, 5000) && completed == QList<int>{0} &&
                  QFile::exists(info6->pagePath(T, 1)) && starts == 2,
              "the retry downloads the failed chapter again");

        // a second download while one runs, both cancelled while the images of the first one download
        completed.clear();
        starts = 0;
        downloads.downloadMangaChapters(info6, 1, 1);
        downloads.downloadMangaChapters(info6, 2, 2);
        bool downloading = waitFor([&]() { return nm.isDownloading(info6->pagePath(U, 1)); }, 3000);
        downloads.cancelDownloads();
        check(downloading && waitFor([&]() { return !downloads.isRunning(); }, 3000) &&
                  completed == QList<int>{0} && starts == 1 && !QFile::exists(info6->pagePath(W, 0)),
              "a cancel: the running images finish unrecorded, the next download doesn't start");
        completed.clear();
        downloads.retryFailedDownloads();
        check(completed == QList<int>{0} && starts == 1, "then there is nothing to retry");
        fake->imageRetries = {};
        nm.connected = false;
    }

    // --- manga list updates
    {
        MangaListStore lists;
        MangaListUpdater updater(&sources, &lists, &settings, &nm, nullptr);
        QStringList changed;
        QObject::connect(&updater, &MangaListUpdater::mangaListChanged, [&](const QString &s) { changed << s; });

        // like the dialog: an update ends with finished or an error, a cancelled one with nothing (token: of a retry)
        int progress = -1;
        auto run = [&](bool cancel, QSharedPointer<UpdateProgressToken> token = {})
        {
            if (!token)
            {
                token.reset(new UpdateProgressToken());
                token->sourcesProgress["fake"] = 0;
            }
            QString outcome;
            // (a retry runs with the token again, it mustn't reach the outcome of this run anymore)
            auto finished = QObject::connect(token.get(), &UpdateProgressToken::updateFinished,
                                             [&](const QString &m) { outcome = "finished:" + m; });
            auto failed = QObject::connect(token.get(), &UpdateProgressToken::updateError,
                                           [&](const QString &e) { outcome = "error:" + e; });
            updater.updateMangaLists(token);
            token->canceled = cancel;
            QElapsedTimer t;
            t.start();
            while (outcome.isEmpty() && t.elapsed() < (cancel ? 500 : 3000))
                QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 20);
            QObject::disconnect(finished);
            QObject::disconnect(failed);
            progress = token->sourcesProgress.value("fake");
            return outcome;
        };
        auto titles = [](int count)
        {
            MangaList list;
            for (int i = 0; i < count; i++)
                list.append(QString("Title %1").arg(i), QString("/manga/%1").arg(i));
            return list;
        };

        fake->nextListUpdate = MangaListUpdate::complete(titles(10));
        auto outcome = run(false);
        bool unloaded = !lists.isLoaded("fake");
        lists.reload("fake");
        check(outcome == "finished:" && lists.list("fake").size == 10 && changed == QStringList{"fake"},
              "list updated, saved and signalled");
        check(progress == 100 && unloaded,
              "the saved list is done, the list that was loaded only for the update isn't kept");

        fake->nextListUpdate = MangaListUpdate::partial(titles(9), {Error::Http, "No ranking.", 404});
        outcome = run(false);
        check(outcome == "finished:Fake: No ranking." && lists.list("fake").size == 9,
              "a partial update is taken, with a message");

        fake->nextListUpdate = MangaListUpdate::failed({Error::Network, "Site down.", 0});
        outcome = run(false);
        check(outcome == "error:Site down." && !lists.isLoaded("fake") && lists.list("fake").size == 9,
              "a failed update keeps the list (not loaded)");

        fake->nextListUpdate = MangaListUpdate::complete(titles(3));
        outcome = run(false);
        check(outcome.startsWith("error:Fake: the update found only 3 of 9 titles") && !lists.isLoaded("fake") &&
                  lists.list("fake").size == 9,
              "a list that shrank a lot isn't taken (the old one isn't kept loaded)");

        changed.clear();
        fake->listDelay = 200;
        fake->nextListUpdate = MangaListUpdate::complete(titles(10));
        outcome = run(true);
        check(outcome.isEmpty() && changed.isEmpty() && lists.list("fake").size == 9,
              "a cancelled update ends quietly, the list stays");
        fake->listDelay = 0;
        check(run(false) == "finished:" && lists.list("fake").size == 10, "the next update after a cancel");

        changed.clear();
        sources.setEnabled("fake", false);
        check(run(false) == "finished:" && changed.isEmpty(), "a disabled source isn't updated");
        sources.setEnabled("fake", true);

        // a directory in the way of the list's file
        auto listFile = CONF.mangaListDir + "fake_mangalist.dat";
        QSharedPointer<UpdateProgressToken> retried(new UpdateProgressToken());
        retried->sourcesProgress["fake"] = 0;
        QFile::remove(listFile);
        QDir().mkpath(listFile);
        fake->nextListUpdate = MangaListUpdate::complete(titles(11));
        bool notSaved = run(false, retried) == "error:Couldn't save the list of Fake." && progress < 100;
        QDir().rmdir(listFile);
        outcome = run(false, retried);
        lists.reload("fake");
        check(notSaved && outcome == "finished:" && lists.list("fake").size == 11,
              "a retry updates the list that couldn't be saved");
    }

    // --- a move of the site: the mangas, their chapters and pages are kept by the urls relative to the base
    // (UTF-16, as QDataStream writes it)
    auto contains = [&readFile](const QString &path, const QString &text)
    {
        QByteArray utf16;
        for (QChar c : text)
            utf16.append(char(c.unicode() >> 8)).append(char(c.unicode() & 0xff));
        return readFile(path).contains(utf16);
    };
    auto chaptersOn = [](const QString &base, const QStringList &names)
    {
        MangaChapterCollection chapters;
        for (const auto &n : names)
            chapters.append(MangaChapter("Chapter " + n, base + "/chapter/" + n));
        return chapters;
    };
    {
        auto moving = QSharedPointer<FakeSource>::create(&nm, server);
        moving->id = "moving";
        moving->name = "Moving";
        moving->baseUrl = "https://old.example";
        SourceRegistry movingSources(&settings, {moving});
        MangaRepository movingRepository(&nm, &movingSources, nullptr);
        const QString oldUrl = "https://old.example/manga/moving", newUrl = "https://new.example/manga/moving";

        moving->nextChapters = chaptersOn("https://old.example", {"A", "B"});
        auto info = movingRepository.loadInfo("moving", oldUrl, "Moving").wait().value();
        info->chapters[1].pages = {{ImageLink::fromUrl("https://old.example/page/B1"), {}}};
        info->chapters[1].pagesLoaded = true;
        info->serialize();
        touch(info->pagePath(1, 0));
        ReadingProgress(MangaIndex(1, 3), info->chapters[1].chapterUrl, 2, 5).serialize("moving", oldUrl);
        FavoritesManager favorites(&movingSources, &movingRepository, &nm);
        favorites.toggleFavorite(info);
        check(info->directory() == CONF.mangasourcedir("moving") + urlHash("/manga/moving", 16) + "/" &&
                  QFileInfo(info->pagePath(1, 0)).fileName() == urlHash("/chapter/B", 12) + "_0.jpg",
              "a manga and its pages are cached by the hashes of the urls relative to the base");
        check(!contains(info->directory() + "mangainfo.dat", "old.example") &&
                  !contains(info->directory() + "progress.dat", "old.example") &&
                  !contains(CONF.cacheDir + "favorites.dat", "old.example") &&
                  contains(info->directory() + "mangainfo.dat", "/chapter/B"),
              "the info, the reading progress and the favorites have the urls relative");

        // an update of the source moves it to another domain
        moving->baseUrl = "https://new.example";
        movingSources.setSources({moving});
        check(movingRepository.loadInfo("moving", newUrl, "Moving", false).wait().value() == info &&
                  favorites.isFavorite(info),
              "the url on the new domain (e.g. from the manga list): the live info, a favorite");
        ReadingProgress moved("moving", newUrl);
        check(info->url == newUrl && info->chapters[1].chapterUrl == "https://new.example/chapter/B" &&
                  info->chapters[1].pages.value(0).link.url == "https://new.example/page/B1" &&
                  moved.locate("moving", info->chapters) == false && moved.index == MangaIndex(1, 3) &&
                  info->chapters.findChapter("moving", "https://old.example/chapter/B") == 1,
              "before its update: the live info is on the new domain, the reading progress finds its chapter (also "
              "a url taken before the move)");

        // the old domain doesn't answer anymore
        moving->infoErrors[oldUrl] = {Error::Parse, "Gone.", 0};
        moving->nextChapters = chaptersOn("https://new.example", {"A", "B", "C"});
        bool updated = movingRepository.updateInfo(info).wait().has_value();
        ReadingProgress progress("moving", newUrl);
        check(updated && info->url == newUrl && info->chapters.size() == 3 && info->chapters[1].pagesLoaded &&
                  info->chapters[1].pages.value(0).link.url == "https://new.example/page/B1" &&
                  QFile::exists(info->pagePath(1, 0)) && progress.locate(info->sourceId, info->chapters) == false &&
                  progress.index == MangaIndex(1, 3) && favorites.isFavorite(info),
              "its update: the info on the new domain keeps its chapters, pages and reading progress");

        // the next start
        MangaRepository restarted(&nm, &movingSources, nullptr);
        FavoritesManager reloaded(&movingSources, &restarted, &nm);
        auto again = restarted.loadInfo("moving", newUrl, "Moving", false).wait().value();
        int fav = reloaded.indexOf(again.get());
        check(again != info && again->url == newUrl && again->chapters.size() == 3 &&
                  again->chapters[1].chapterUrl == "https://new.example/chapter/B" &&
                  again->chapters[1].pages.value(0).link.url == "https://new.example/page/B1" &&
                  QFile::exists(again->pagePath(1, 0)) && fav >= 0 &&
                  reloaded.favorite(fav).mangaUrl == newUrl &&
                  ReadingProgress("moving", newUrl).chapterUrl == "https://new.example/chapter/B",
              "read again: the urls on the new domain");
        reloaded.toggleFavorite(again);
    }

    // --- a manga that its site moved to another url (the old one answers 404): found again by its title in
    // the manga list, with what the app has of it
    {
        auto site = QSharedPointer<FakeSource>::create(&nm, server);
        site->id = "site";
        site->name = "Site";
        site->baseUrl = "https://site.example";
        SourceRegistry siteSources(&settings, {site});
        MangaListStore lists;
        MangaRepository repo(&nm, &siteSources, &lists);
        FavoritesManager favorites(&siteSources, &repo, &nm);
        QStringList moves;
        QObject::connect(&repo, &MangaRepository::infoMoved,
                         [&](QSharedPointer<MangaInfo> i, const QString &from) { moves << from + " > " + i->url; });

        const QString base = "https://site.example";
        const QString oldUrl = base + "/manga/tales/", newUrl = base + "/manga/tales_1/";
        const Error notFound{Error::Http, "Download error 404", 404};
        // the list as an update of it saves it; saved again: a later time (the lookups are kept per saved list)
        auto saveList = [&](const QList<QPair<QString, QString>> &mangas)
        {
            MangaList list;
            for (const auto &manga : mangas)
                list.append(manga.first, manga.second);
            QDateTime before = lists.savedAt("site");
            lists.replace("site", list);
            QFile file(CONF.mangaListDir + "site_mangalist.dat");
            if (before.isValid() && file.open(QIODevice::ReadWrite))
                file.setFileTime(before.addSecs(5), QFileDevice::FileModificationTime);
            lists.unload("site");
        };
        auto update = [&](QSharedPointer<MangaInfo> i)
        {
            site->infoUrls.clear();
            return repo.updateInfo(i).wait();
        };
        auto pageFiles = [](QSharedPointer<MangaInfo> i)
        { return QDir(i->directory() + "images").entryList(QDir::Files, QDir::Name); };

        // chapter 2 has its page list and two pages, the extra chapter (not below the manga) and one that won't
        // be there anymore a page each
        site->nextChapters.clear();
        site->nextChapters.append(MangaChapter("Chapter 1", oldUrl + "c001/"));
        site->nextChapters.append(MangaChapter("Chapter 2", oldUrl + "c002/"));
        site->nextChapters.append(MangaChapter("Extra", base + "/read/extra-old"));
        site->nextChapters.append(MangaChapter("Chapter 9", oldUrl + "c009/"));
        auto info = repo.loadInfo("site", oldUrl, "Tales").wait().value();
        info->chapters[1].pages = {{ImageLink::fromUrl(oldUrl + "c002/1.html"), {}},
                                   {ImageLink::fromUrl("https://cdn.example/tales/2.jpg"), {}}};
        info->chapters[1].pagesLoaded = true;
        info->coverPath = info->directory() + "cover.jpg";
        info->serialize();
        touch(info->coverPath);
        touch(info->pagePath(1, 0));
        touch(info->pagePath(1, 1));
        touch(info->pagePath(2, 0));
        touch(info->pagePath(3, 0));
        ReadingProgress(MangaIndex(1, 1), info->chapters[1].chapterUrl, 4, 2).serialize("site", oldUrl);
        favorites.toggleFavorite(info);
        const int favoriteCount = favorites.count();
        const QString oldDir = info->directory(), newDir = CONF.mangainfodir("site", newUrl);

        site->infoErrors[oldUrl] = notFound;
        site->nextChapters.clear();
        site->nextChapters.append(MangaChapter("Chapter 1", newUrl + "c001/"));
        site->nextChapters.append(MangaChapter("Chapter 2", newUrl + "c002/"));
        site->nextChapters.append(MangaChapter("Extra", base + "/read/extra-new"));
        site->nextChapters.append(MangaChapter("Chapter 3", newUrl + "c003/"));

        // what the user is told: with a newer list it can be found, unless the list has it already
        const QString goneMessage = "Site no longer has the manga at its address.";
        const QString listHint = " Updating the manga list of Site may find it again.";
        QStringList errors;
        auto e = QObject::connect(&favorites, &FavoritesManager::error, [&](const QString &m) { errors << m; });

        auto res = update(info);
        check(!res && res.error().httpStatus == 404 && info->url == oldUrl && site->infoUrls == QStringList{oldUrl},
              "a manga that is gone, no list: not found");
        check(res.error().isGone() && res.error().message == goneMessage + listHint,
              "its error says that an update of the manga list may find it");
        // (without a connection a failed update is no news)
        nm.connected = true;
        favorites.updateInfos();
        check(waitFor([&]() { return !errors.isEmpty(); }, 3000) &&
                  errors == QStringList{"Couldn't update a favorite: " + goneMessage + listHint},
              "the favorites say so too");
        nm.connected = false;
        QObject::disconnect(e);
        saveList({{"Tales", "/manga/tales/"}, {"Other", "/manga/other/"}});
        res = update(info);
        check(!res && info->url == oldUrl && site->infoUrls == QStringList{oldUrl} && !lists.isLoaded("site") &&
                  res.error().message == goneMessage + listHint,
              "the list has it at its url (a list from before the move): not found, the list isn't kept loaded");
        saveList({{"Tales", "/manga/tales/"}, {"Tales", "/manga/tales_1/"}});
        res = update(info);
        check(!res && info->url == oldUrl && site->infoUrls == QStringList{oldUrl},
              "the list has two mangas with its title: not found");

        saveList({{"Other", "/manga/other/"}, {"Tales", "/manga/tales_1/"}});
        site->authors[newUrl] = "Someone Else";
        res = update(info);
        bool asked = site->infoUrls == QStringList{oldUrl, newUrl};
        res = update(info);
        check(!res && asked && info->url == oldUrl && site->infoUrls == QStringList{oldUrl} && moves.isEmpty() &&
                  QFile::exists(oldDir + "mangainfo.dat") && !QDir(newDir).exists(),
              "the manga with its title at another url has another author: not moved, not asked again");

        site->authors[newUrl] = " author";
        site->infoErrors[newUrl] = {Error::Parse, "broken page", 0};
        saveList({{"Other", "/manga/other/"}, {"Tales", "/manga/tales_1/"}});
        res = update(info);
        check(!res && res.error().httpStatus == 404 && info->url == oldUrl &&
                  site->infoUrls == QStringList{oldUrl, newUrl} && res.error().message == goneMessage,
              "the manga at the other url can't be loaded: not moved, the error of the old url");
        site->infoErrors[newUrl] = notFound;
        saveList({{"Other", "/manga/other/"}, {"Tales", "/manga/tales_1/"}});
        res = update(info);
        check(!res && info->url == oldUrl && res.error().message == goneMessage + listHint,
              "the manga is gone from the other url too (a list from before it moved again): a newer list may "
              "find it");
        site->infoErrors.remove(newUrl);
        saveList({{"Other", "/manga/other/"}, {"Tales", "/manga/tales_1/"}});

        bool newChapters = false;
        auto c = QObject::connect(info.get(), &MangaInfo::updatedSignal, [&](bool n) { newChapters = n; });
        res = update(info);
        QObject::disconnect(c);
        check(res.has_value() && info->url == newUrl && moves == QStringList{oldUrl + " > " + newUrl} &&
                  info->directory() == newDir && QFile::exists(newDir + "mangainfo.dat") && !QDir(oldDir).exists(),
              "the list has its title once, at another url, with the same author: the info moved to its directory");
        int fav = favorites.indexOf(info.get());
        check(fav >= 0 && favorites.count() == favoriteCount && favorites.favorite(fav).mangaUrl == newUrl &&
                  favorites.progress(fav).index == MangaIndex(1, 1) &&
                  contains(CONF.cacheDir + "favorites.dat", "/manga/tales_1/") &&
                  !contains(CONF.cacheDir + "favorites.dat", "/manga/tales/"),
              "its favorite is at the new url");
        check(info->chapters.size() == 4 && info->chapters[0].chapterUrl == newUrl + "c001/" &&
                  info->chapters[1].chapterUrl == newUrl + "c002/" && info->chapters[1].pagesLoaded &&
                  info->chapters[1].pages.value(0).link.url == newUrl + "c002/1.html" &&
                  info->chapters[1].pages.value(1).link.url == "https://cdn.example/tales/2.jpg" &&
                  info->chapters[2].chapterUrl == base + "/read/extra-new" && newChapters && info->updated,
              "its chapters are the ones of the new url, with their page lists; only the new one is new");
        check(QFile::exists(info->pagePath(1, 0)) && QFile::exists(info->pagePath(1, 1)) &&
                  QFile::exists(info->pagePath(2, 0)) && pageFiles(info).size() == 3 &&
                  QFileInfo(info->pagePath(1, 0)).fileName() == urlHash("/manga/tales_1/c002/", 12) + "_0.jpg",
              "the downloaded pages moved with their chapters (below the manga, or by title) to the names of the "
              "new chapter urls, the ones of the chapter that is gone are removed");
        ReadingProgress progress("site", newUrl);
        check(progress.index == MangaIndex(1, 1) && progress.chapterUrl == newUrl + "c002/" &&
                  info->coverPath == newDir + "cover.jpg" && QFile::exists(info->coverPath),
              "the reading progress and the cover moved along");
        check(repo.loadInfo("site", newUrl, "Tales", false).wait().value() == info &&
                  repo.cachedInfo("site", oldUrl, "Tales") != info,
              "the new url has the live info");
        res = update(info);
        check(res.has_value() && site->infoUrls == QStringList{newUrl} && moves.size() == 1,
              "the next update asks the new url");

        // the next start
        {
            MangaRepository restarted(&nm, &siteSources, &lists);
            FavoritesManager reloaded(&siteSources, &restarted, &nm);
            reloaded.loadInfos();
            auto again = restarted.cachedInfo("site", newUrl, "Tales");
            int i = reloaded.indexOf(again.get());
            check(reloaded.count() == favoriteCount && i >= 0 && reloaded.info(i) == again && again != info &&
                      again->url == newUrl && again->chapters.size() == 4 && again->chapters[1].pages.size() == 2 &&
                      again->chapters[1].pages[0].link.url == newUrl + "c002/1.html" &&
                      QFile::exists(again->pagePath(1, 1)) && again->coverPath == newDir + "cover.jpg" &&
                      reloaded.progress(i).index == MangaIndex(1, 1),
                  "read again: the favorite, the info, the pages and the progress at the new url");
        }

        // --- the user has the manga at its new url too
        const QString oldSaga = base + "/manga/saga/", newSaga = base + "/manga/saga_1/";
        site->nextChapters.clear();
        site->nextChapters.append(MangaChapter("Chapter 1", oldSaga + "c001/"));
        site->nextChapters.append(MangaChapter("Chapter 2", oldSaga + "c002/"));
        auto saga = repo.loadInfo("site", oldSaga, "Saga").wait().value();
        saga->chapters[0].pages = {{ImageLink::fromUrl(oldSaga + "c001/1.html"), {}}};
        saga->chapters[0].pagesLoaded = true;
        saga->serialize();
        touch(saga->pagePath(0, 0));
        ReadingProgress(MangaIndex(0, 2), oldSaga + "c001/", 2, 5).serialize("site", oldSaga);
        favorites.toggleFavorite(saga);
        site->infoErrors[oldSaga] = notFound;
        site->nextChapters.clear();
        site->nextChapters.append(MangaChapter("Chapter 1", newSaga + "c001/"));
        site->nextChapters.append(MangaChapter("Chapter 2", newSaga + "c002/"));
        saveList({{"Saga", "/manga/saga_1/"}, {"Tales", "/manga/tales_1/"}});
        moves.clear();

        // opened from the list: its own info, directory and reading progress
        auto there = repo.loadInfo("site", newSaga, "Saga", false).wait().value();
        const QString thereDir = there->directory();
        touch(there->pagePath(1, 0));
        ReadingProgress(MangaIndex(1, 0), newSaga + "c002/", 2, 5).serialize("site", newSaga);
        res = update(saga);
        check(!res && saga->url == oldSaga && moves.isEmpty() && site->infoUrls == QStringList{oldSaga} &&
                  res.error().isGone() && res.error().message == goneMessage,
              "the manga at the new url is in use: not moved (the list has it: no update of it asked for)");
        there.reset();
        res = update(saga);
        check(!res && saga->url == oldSaga && moves.isEmpty() && ReadingProgress("site", newSaga).index.chapter == 1,
              "the user read on at the new url: not moved, both stay as they are");

        // a download into its directory
        ReadingProgress(MangaIndex(0, 0), newSaga + "c001/", 2, 5).serialize("site", newSaga);
        auto slow = nm.downloadAsFile(server + "/delay/0.4", saga->directory() + "images/slow_0.jpg");
        res = update(saga);
        bool waited = !res && saga->url == oldSaga && moves.isEmpty();
        slow->await(5000);
        QFile::remove(slow->filepath);
        check(waited, "a page of it is being downloaded: not moved yet");

        res = update(saga);
        fav = favorites.indexOf(saga.get());
        check(res.has_value() && saga->url == newSaga && saga->directory() == thereDir &&
                  moves == QStringList{oldSaga + " > " + newSaga} && fav >= 0 &&
                  favorites.count() == favoriteCount + 1 &&
                  favorites.favorite(fav).mangaUrl == newSaga,
              "the manga at the new url was only opened: moved into its directory");
        check(ReadingProgress("site", newSaga).index == MangaIndex(0, 2) &&
                  ReadingProgress("site", newSaga).chapterUrl == newSaga + "c001/" &&
                  QFile::exists(saga->pagePath(0, 0)) && QFile::exists(saga->pagePath(1, 0)) &&
                  saga->chapters[0].pagesLoaded && !QDir(CONF.mangainfodir("site", oldSaga)).exists(),
              "with its reading progress and pages, the pages that were downloaded there stay");

        favorites.toggleFavorite(saga);
        favorites.toggleFavorite(info);
    }

    out << (failures == 0 ? "all ok" : QString::number(failures) + " FAILED") << "\n";
    return failures == 0 ? 0 : 1;
}
