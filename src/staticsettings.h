#pragma once

#include "sourceurls.h"
#include "utils.h"

// dirstructure (the mangas and their chapters are identified by their urls, relative to the base of the
// source: see SourceUrls; the sources by their ids). A manga that its site moved to another url gets the
// directory of that url, with its files (see MangaRepository::infoMoved()):
//   /cache/ -> favorites.dat settings.dat cacheversion
//   /cache/mangalists/ -> <source id>_mangalist.dat
//   /cache/<source id>/<hash of the manga url>/ -> mangainfo.dat progress.dat cover.<type> cover_scaled.<type>
//   /cache/<source id>/<hash of the manga url>/images/ -> <hash of the chapter url>_<page>.jpg
//   /cache/sources/ -> the installed sources: index.yaml <id>.yaml <id>.lua <id>.png common.lua (see
//                      sources/README.md), bundled.yaml (the index of the bundled ones they got)
//   /sources/ -> the bundled sources, the same files

#define CONF StaticSettings::get()

class StaticSettings
{
public:
    static StaticSettings &get()
    {
        static StaticSettings instance;
        return instance;
    }

    QString cacheDir;
    QString mangaListDir;
    QString screensaverDir;
    // the bundled sources (next to the app)
    QString sourcesDir;
    // the installed sources: the bundled ones and the updates from the repository (see SourceUpdater)
    QString installedSourcesDir;
    // the repository of the sources (the directory of its index.yaml), unless the settings have another one
    QString defaultSourcesRepository;
    const int imageCacheSize = 7;
    const int parallelDownloadsLow = 4;
    const int parallelDownloadsMid = 6;
    const int parallelDownloadsHigh = 8;
    const int forwardPreloads = 3;
    const int backwardPreloads = 1;
    const int autoSuspendIntervalMinutes = 15;
    // idle time before the device goes into standby (when enabled in the settings)
    const int standbyDelaySeconds = 3;
    const int globalTickIntervalSeconds = 60;
    // fixed, so the files don't change with an update of Qt
    const QDataStream::Version dataStreamVersion = QDataStream::Qt_6_0;
    // the layout of the directories above: a cache of another layout is dropped, except for the files that
    // check their own format (favorites, settings, manga lists)
    const int cacheLayoutVersion = 2;

    // paths in cache files are relative to the cache dir, so a cache can be moved (e.g. desktop -> device)
    inline QString relativeCachePath(const QString &path)
    {
        return path.isEmpty() ? path : QDir(cacheDir).relativeFilePath(path);
    }
    inline QString absoluteCachePath(const QString &path)
    {
        return path.isEmpty() || QDir::isAbsolutePath(path) ? path : cacheDir + path;
    }

    inline QString mangasourcedir(const QString &sourceId) { return cacheDir + sourceId + "/"; }
    inline QString mangainfodir(const QString &sourceId, const QString &mangaUrl)
    {
        return mangasourcedir(sourceId) + urlHash(SourceUrls::relative(sourceId, mangaUrl), 16) + "/";
    }
    inline QString mangaimagesdir(const QString &sourceId, const QString &mangaUrl)
    {
        return mangainfodir(sourceId, mangaUrl) + "images/";
    }
    // the file of a page in the images directory
    inline QString pagefilename(const QString &sourceId, const QString &chapterUrl, int page)
    {
        return QString("%1_%2.jpg").arg(urlHash(SourceUrls::relative(sourceId, chapterUrl), 12)).arg(page);
    }

private:
    StaticSettings()
    {
        cacheDir = QCoreApplication::applicationDirPath() + "/cache/";
        screensaverDir = QCoreApplication::applicationDirPath() + "/screensavers/";
        sourcesDir = QCoreApplication::applicationDirPath() + "/sources/";
        mangaListDir = cacheDir + "mangalists/";
        installedSourcesDir = cacheDir + "sources/";
        defaultSourcesRepository = "https://raw.githubusercontent.com/Rain92/UMR-MangaSources/master/";
    };
};
