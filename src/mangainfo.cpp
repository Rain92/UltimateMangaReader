#include "mangainfo.h"

#include <QSaveFile>

#include "cachefile.h"
#include "perftimer.h"

MangaInfo::MangaInfo() : QObject(), updated(false)
{
}

MangaInfo::~MangaInfo() = default;

// The urls of the site in the chapters: theirs and the ones of their pages.
template <typename Map>
static void mapUrls(MangaChapterCollection &chapters, Map map)
{
    for (auto &chapter : chapters)
    {
        chapter.chapterUrl = map(chapter.chapterUrl);
        for (auto &page : chapter.pages)
        {
            page.link.url = map(page.link.url);
            page.link.appendUrl = map(page.link.appendUrl);
        }
    }
}

QSharedPointer<MangaInfo> MangaInfo::deserialize(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};

    auto mi = QSharedPointer<MangaInfo>(new MangaInfo());

    QDataStream in(&file);
    if (readCacheFileHeader(in, CacheFile::MangaInfo))
        in >> mi->sourceId >> mi->title >> mi->url >> mi->author >> mi->artist >> mi->releaseYear >> mi->status >>
            mi->genres >> mi->summary >> mi->coverUrl >> mi->coverPath >> mi->chapters;

    if (in.status() != QDataStream::Ok || mi->url.isEmpty())
    {
        qDebug() << "Couldn't read" << path;
        return {};
    }

    mi->coverPath = CONF.absoluteCachePath(mi->coverPath);
    auto absolute = [&mi](const QString &url) { return SourceUrls::absolute(mi->sourceId, url); };
    mi->url = absolute(mi->url);
    mi->coverUrl = absolute(mi->coverUrl);
    mapUrls(mi->chapters, absolute);

    // resolved images expire, the files of earlier versions have them
    for (auto &chapter : mi->chapters)
        for (auto &page : chapter.pages)
            page.image = {};

    return mi;
}

void MangaInfo::serialize()
{
    // an info that never loaded would end up in the root of the cache
    if (sourceId.isEmpty() || url.isEmpty())
        return;

    PerfTimer perf("serialize info");
    QDir().mkpath(directory());
    QSaveFile file(directory() + "mangainfo.dat");
    if (!file.open(QIODevice::WriteOnly))
        return;

    auto relative = [this](const QString &url) { return SourceUrls::relative(sourceId, url); };
    auto storedChapters = chapters;
    mapUrls(storedChapters, relative);

    QDataStream out(&file);
    writeCacheFileHeader(out, CacheFile::MangaInfo);
    out << sourceId << title << relative(url) << author << artist << releaseYear << status << genres << summary
        << relative(coverUrl) << CONF.relativeCachePath(coverPath) << storedChapters;
    if (out.status() != QDataStream::Ok || !file.commit())
        qDebug() << "Couldn't save the info of" << title;
}

void MangaInfo::updateCompleted(const MangaChapterCollection::MergeResult &merge, bool changed)
{
    if (merge.newChapters)
        updated = true;

    if (merge.chaptersMoved)
    {
        // the favorites show the index of the chapter
        ReadingProgress progress;
        if (progress.deserialize(sourceId, url) && progress.locate(sourceId, chapters))
        {
            qDebug() << "Reading index changed for" << title << "to" << progress.index.chapter;
            progress.serialize(sourceId, url);
        }
        emit chaptersMoved();
    }

    if (changed)
        emit updatedSignal(merge.newChapters);
}

void MangaInfo::sendCoverLoaded()
{
    emit coverLoaded();
}

void MangaInfo::rebaseUrls()
{
    auto rebased = [this](const QString &url) { return SourceUrls::rebased(sourceId, url); };
    url = rebased(url);
    coverUrl = rebased(coverUrl);
    mapUrls(chapters, rebased);
}

QString MangaInfo::directory() const
{
    return CONF.mangainfodir(sourceId, url);
}

QString MangaInfo::pagePath(const QString &chapterUrl, int page) const
{
    return CONF.mangaimagesdir(sourceId, url) + CONF.pagefilename(sourceId, chapterUrl, page);
}

QString MangaInfo::pagePath(int chapter, int page) const
{
    if (chapter < 0 || chapter >= chapters.count())
        return {};

    return pagePath(chapters[chapter].chapterUrl, page);
}

QString MangaInfo::coverThumbnailPath() const
{
    if (coverPath == "" || coverPath.length() < 4)
        return "";

    // thumbnails are saved as jpg unless the cover is a png
    QFileInfo coverInfo(coverPath);
    QString filetype = coverInfo.suffix().toLower() == "png" ? ".png" : ".jpg";

    return coverInfo.path() + "/" + coverInfo.completeBaseName() + "_scaled" + filetype;
}
