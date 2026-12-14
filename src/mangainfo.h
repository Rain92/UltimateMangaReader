#pragma once

#include "mangachaptercollection.h"
#include "readingprogress.h"
#include "staticsettings.h"

class MangaInfo : public QObject
{
    Q_OBJECT

public:
    MangaInfo();
    ~MangaInfo();

    // Null if the file is missing or can't be read. The images the pages were resolved to are dropped: they
    // can expire, or only work in the session that resolved them (the page files don't need them).
    static QSharedPointer<MangaInfo> deserialize(const QString &path);

    void serialize();
    // for display
    QString title;
    // the identity of the manga (with sourceId): the url of its entry in the manga list of the source. It changes
    // when the site moves the manga to another url (see MangaRepository::infoMoved()).
    QString url;

    QString author;
    QString artist;
    QString releaseYear;
    QString genres;
    QString status;
    QString summary;
    QString coverPath;
    QString coverUrl;

    QString sourceId;

    bool updated;

    MangaChapterCollection chapters;

    // After the chapters were merged. changed: whether the details or the chapters changed, updatedSignal is only
    // emitted then.
    void updateCompleted(const MangaChapterCollection::MergeResult &merge, bool changed);

    QString coverThumbnailPath() const;

    // Moves the urls of the site to the current base of the source, e.g. after an update of the source (see
    // SourceUrls). The chapters keep their pages.
    void rebaseUrls();

    // The directory of the manga in the cache.
    QString directory() const;
    // The file of a downloaded page.
    QString pagePath(const QString &chapterUrl, int page) const;
    // Empty when there's no such chapter.
    QString pagePath(int chapter, int page) const;

    void sendCoverLoaded();

signals:
    void updatedSignal(bool newchapters);
    // the chapters that were there before have other indices now (or are gone)
    void chaptersMoved();
    void coverLoaded();
};
