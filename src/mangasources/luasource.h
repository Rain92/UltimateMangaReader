#pragma once

#include <memory>

#include "luaengine.h"
#include "mangasourcebase.h"

// A source whose work Lua scripts do. Its files are in a directory of sources (see sources/README.md):
// - <id>.yaml: its definition, {name, baseUrl, headers = {domain: {name: value}} for the requests to the domain and
//   its subdomains, cookies = {domain: {name: value}}, images = {retries, retryDelay, maxRetryDelay} for the
//   downloads of its images (see ImageRetries), ...}. The app reads these, the scripts all of it.
// - the libraries of the directory (e.g. common.lua, which runs the rest of the definition), then <id>.lua if
//   there is one. After them prepare() is called if it's there (e.g. to check the definition), a failure fails the
//   load.
// Then these functions must be there, the ones that the app calls, like the ones of MangaSourceBase. They get and
// return tables, and fail with raise() (or any Lua error):
// - fetchMangaList(update): update = {state (a table that a retry after a failure gets again), currentSize (the
//   titles of the last update), lastProgress, progress(percent) (0 to 100, a fraction is dropped; lets the GUI go
//   on if the script ran for a while without waiting, so a long loop should report its progress now and then),
//   cancelled(), clearState(), knownTitle(url) (the title of the url in the last list, nil if it wasn't there),
//   pageLimit (only in a check of the source against its site, nil in the app: load at most this many pages of each
//   part of the list, e.g. of the popular titles and of the catalogue, and return what they have)}.
//   Returns {titles, urls, absoluteUrls (else relative to baseUrl), popularity (a number per manga, the higher the
//   more popular, e.g. its views) or ranks (from 1), else the order of the list} and a message if something is
//   missing.
// - fetchMangaInfo(url, known): known = the chapters the app has, {{title, url, pagesLoaded}}. Returns {author,
//   artist, releaseYear, genres, status, summary, cover, coverFallbacks, chapters = {{title, url}} (oldest
//   first)}.
// - fetchPageList(chapterUrl): the pages, urls or images {url, headers = {name = value}, xorKey, appendUrl,
//   expires (seconds since the epoch like time(): the image is resolved again from then on)}.
// - resolveImage(page), optional: the image of a page of the page list (when the page list has pages of the
//   site), the page if it is an image already.
//
// Besides lualibs.h the scripts have:
// - http.get(url [, options]): waits for the download and returns {url (the final one), status, body}, fails
//   with the error of the download (code "offline", without a request, while the app is offline). options:
//   timeout (ms, for all attempts), transferTimeout, retries, retryDelay, maxRetryDelay (ms, the pause before a
//   retry doubles from one to the other), retryStatuses (the statuses that are retried besides 408, 429 and 5xx),
//   headers ({name = value}), head (a HEAD request: the url and the status, the body is empty), maxBytes.
// - http.start(url [, options]): a request that runs meanwhile, request:wait([ms]) returns what http.get() does
//   (the same response again when it's called again), with ms nil if the response isn't there after ms.
//   request:failed(), request:done() (the response or the error is there), request:restart() (before the
//   response). http.waitAny(requests [, ms]): the index of one of the requests that is finished, after waiting
//   for one (nil after ms). http.parallel: how many downloads should run at the same time.
// - sleep(ms), log(...), clock() (milliseconds of a monotonic clock, e.g. for the time that attempts may take),
//   time() (seconds since the epoch, by the clock of the device)
// - source: {id, name, baseUrl, definition (the YAML as tables)}
class LuaSource : public MangaSourceBase
{
public:
    // The major version of the sources that this app runs (see SourceIndex::Version): it goes up with a change of
    // the interface above that breaks the sources.
    static const int majorVersion = 3;

    // The source <id> of the directory, with the libraries (files of the directory, run before its script).
    static Result<QSharedPointer<LuaSource>> load(NetworkManager *networkManager, const QString &directory,
                                                  const QString &id, const QStringList &libraries = {},
                                                  LuaLimits limits = {});

    Task<MangaListUpdate> fetchMangaList(UpdateProgressToken *token, MangaList current) override;
    Task<Result<MangaDetails>> fetchMangaInfo(QString mangaUrl, MangaChapterCollection known) override;
    Task<Result<QList<ImageLink>>> fetchPageList(QString chapterUrl) override;
    Task<Result<ImageLink>> resolveImage(ImageLink page) override;

    // for the host functions of the script
    QSharedPointer<DownloadBufferJob> startDownload(const DownloadRequest &request) { return download(request); }

private:
    LuaSource(NetworkManager *networkManager, LuaLimits limits);

    // shared with the state of unfinished list updates (they keep a table of the script)
    std::shared_ptr<LuaEngine> engine;
    bool hasResolveImage;
};
