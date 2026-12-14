#include "favorite.h"

Favorite::Favorite() = default;

Favorite::Favorite(const QString &sourceId, const QString &title,
                   const QString &mangaurl)
    : sourceId(sourceId), title(title), mangaUrl(mangaurl)
{
}

QDataStream &operator<<(QDataStream &str, const Favorite &m)
{
    // relative to the source, like the info (see SourceUrls)
    str << m.title << m.sourceId << SourceUrls::relative(m.sourceId, m.mangaUrl);

    return str;
}

QDataStream &operator>>(QDataStream &str, Favorite &m)
{
    str >> m.title >> m.sourceId >> m.mangaUrl;
    m.mangaUrl = SourceUrls::absolute(m.sourceId, m.mangaUrl);

    return str;
}
