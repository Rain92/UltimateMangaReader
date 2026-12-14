#pragma once

#include <map>

#include "downloadqueue.h"
#include "mangainfo.h"
#include "mangaliststore.h"
#include "result.h"
#include "sourceregistry.h"
#include "task.h"

// What the app knows about the mangas of the sources: the infos (cached in files), their covers, the page lists
// of the chapters and the images of the pages. The sources fetch the data (MangaSourceBase), the repository
// merges it into what the app has. The sources are looked up by id (MangaInfo::sourceId) for every call.
//
// There is one info object per manga, every part of the app gets the same one: two copies would both apply an
// update of the chapters to the downloaded pages and to the reading progress.
//
// A manga is identified by its url, its chapters by theirs. A site can move a manga to another url (e.g. MangaTown
// its popular ones to <url>_1/ in 2026, the old urls answer 404): an update of the info finds it again by its
// title in the manga list of the source and moves what the app has of it along, see infoMoved().
class MangaRepository : public QObject
{
    Q_OBJECT

public:
    // lists: the manga lists of the sources, to find the mangas again that their site moved. Without them (null)
    // those stay not found.
    MangaRepository(NetworkManager *networkManager, SourceRegistry *sources, MangaListStore *lists,
                    QObject *parent = nullptr);

    // The cached info of a manga, without downloading anything. If there is none it only has its title and url.
    QSharedPointer<MangaInfo> cachedInfo(const QString &sourceId, const QString &mangaUrl,
                                         const QString &title);
    // The cached info if it has chapters (updated in the background if update is set and it isn't offline), else
    // downloaded.
    Task<Result<QSharedPointer<MangaInfo>>> loadInfo(QString sourceId, QString mangaUrl, QString title,
                                                     bool update = true);
    // Downloads the info again: merges the chapters into it, saves it if it changed and downloads the cover.
    // While an update of the info runs, that one is returned. Failures are also signalled (infoUpdateFailed).
    Task<Result<>> updateInfo(QSharedPointer<MangaInfo> info, bool updateCover = true);
    bool isUpdating(const MangaInfo *info) const { return runningUpdates.count(info) > 0; }

    // Loads the page list of the chapter, unless it is loaded.
    Task<Result<>> loadPageList(QSharedPointer<MangaInfo> info, int chapter);
    // The image of a page (loads the page list first if needed): the one it was resolved to in this session
    // while it works, else resolved by the source.
    Task<Result<ImageLink>> pageImage(QSharedPointer<MangaInfo> info, int chapter, int page);

    // The download of an image to path (a page of a manga, see MangaInfo::pagePath()), with the headers and the
    // retries of the source.
    FileDownloadDescriptor imageDownload(const QString &sourceId, const ImageLink &image,
                                         const QString &path) const;
    QSharedPointer<DownloadFileJob> downloadImage(const QString &sourceId, const ImageLink &image,
                                                  const QString &path);

signals:
    // An update of an info failed (not for cancelled ones), e.g. one in the background.
    void infoUpdateFailed(QSharedPointer<MangaInfo> info, const Error &error);
    // The site has the manga at another url now, info->url: the info, its files, its chapters with their
    // downloaded pages and the reading progress moved along. Before the info is updated from the new url.
    void infoMoved(QSharedPointer<MangaInfo> info, const QString &oldUrl);

private:
    NetworkManager *networkManager;
    SourceRegistry *sources;
    MangaListStore *lists;

    // the infos in use, by source and url (like their files)
    QHash<QString, QWeakPointer<MangaInfo>> liveInfos;
    std::map<const MangaInfo *, Task<Result<>>> runningUpdates;
    // A source update can move the site of a source (or bring back one that failed to load): the infos in use take
    // the current base (see SourceUrls), like an update does.
    void rebaseLiveInfos();

    // An error if there is no source with the id (anymore). It stays alive while the caller keeps it.
    Result<QSharedPointer<MangaSourceBase>> source(const QString &id) const;
    HttpHeaders requestHeaders(const QString &sourceId, const QString &url) const;

    Task<Result<>> runUpdate(QSharedPointer<MangaInfo> info, bool updateCover);

    // Where the list of the source had the title of a manga that is gone, and when that list was saved (it's
    // read for it, which takes a while on the device: once per list). By source and url.
    struct MoveLookup
    {
        QDateTime listSaved;
        QString url;
    };
    QHash<QString, MoveLookup> moveLookups;
    // The details of a manga that is gone (the error of its site) from the url the site moved it to, with what
    // the app has of it moved there. The error if it isn't found at another url, or can't move.
    Task<Result<MangaDetails>> followMove(QSharedPointer<MangaInfo> info, QSharedPointer<MangaSourceBase> source,
                                          Error gone);
    QString movedUrl(const MangaInfo &info, const QString &baseUrl);
    bool canMoveTo(const MangaInfo &info, const QString &newUrl) const;
    void moveInfo(QSharedPointer<MangaInfo> info, const QString &newUrl, const MangaChapterCollection &chapters);
    // Takes over the details and merges the chapters (removes the downloaded pages of the chapters that are
    // gone). Returns whether anything changed.
    Result<bool> merge(QSharedPointer<MangaInfo> info, const MangaDetails &details);
    Task<> downloadCover(QSharedPointer<MangaInfo> info, QStringList fallbackUrls, bool updateCover);

    void removeChapterPages(QSharedPointer<MangaInfo> info, const QString &chapterUrl);
    void removePagesOfRemovedChapters(QSharedPointer<MangaInfo> info);
    // An image that couldn't be downloaded is resolved again the next time.
    void forgetImage(const QString &url);
};
