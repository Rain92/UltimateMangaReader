#pragma once

#include <QString>

// The urls of a source's site relative to its base url (MangaSourceBase::baseUrl), so the user's data survives a
// move of the site to another domain (an update of the source): the cache files keep the urls relative and the
// mangas and their pages are cached under the hashes of the relative urls (see StaticSettings), like the manga
// lists keep them. In memory the urls are absolute. On the gui thread.
namespace SourceUrls
{
// The base of a loaded source. The bases it had before in the session are kept: the urls that were loaded with
// them stay relative to it.
void setBase(const QString &sourceId, const QString &baseUrl);
// Empty if the source isn't known (it isn't loaded).
QString base(const QString &sourceId);

// The url without the base of the source (starting with '/'). Others (of another domain, or of a source that
// isn't known) as they are.
QString relative(const QString &sourceId, const QString &url);
// A relative url with the base of the source. Others as they are, also when the source isn't known.
QString absolute(const QString &sourceId, const QString &url);
// With the current base: of a base the source had before in the session, or relative.
QString rebased(const QString &sourceId, const QString &url);
// Whether they are the same, relative to the source.
bool same(const QString &sourceId, const QString &url1, const QString &url2);
}  // namespace SourceUrls
