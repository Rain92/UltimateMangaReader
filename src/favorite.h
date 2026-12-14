#pragma once

#include "mangainfo.h"

// A favorite is identified by the id of its source and its url (relative to the source, see SourceUrls), the
// title is shown. The url follows the manga when its site moves it (see MangaRepository::infoMoved()).
struct Favorite
{
    QString sourceId;
    QString title;
    QString mangaUrl;

    Favorite();

    Favorite(const QString &sourceId, const QString &title, const QString &mangaUrl);

    static Favorite fromMangaInfo(MangaInfo *info)
    {
        return Favorite(info->sourceId, info->title, info->url);
    }

    // unique among the favorites
    QString key() const { return sourceId + '/' + mangaUrl; }
};

QDataStream &operator<<(QDataStream &str, const Favorite &m);

QDataStream &operator>>(QDataStream &str, Favorite &m);
