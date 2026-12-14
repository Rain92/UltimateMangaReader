#include "mangaliststore.h"

#include <QFileInfo>
#include <QSaveFile>

#include "cachefile.h"
#include "perftimer.h"
#include "staticsettings.h"

static QString listPath(const QString &sourceId)
{
    return CONF.mangaListDir + sourceId + "_mangalist.dat";
}

MangaList &MangaListStore::list(const QString &sourceId)
{
    auto it = lists.find(sourceId);
    if (it != lists.end())
        return it->second;

    PerfTimer timer("loadMangaList");
    if (read(sourceId) && !lists[sourceId].isSortedBy(listOrder))
    {
        lists[sourceId].sortBy(listOrder);
        save(sourceId);
    }
    return lists[sourceId];
}

void MangaListStore::remove(const QString &sourceId)
{
    lists.erase(sourceId);
    QFile::remove(listPath(sourceId));
}

bool MangaListStore::isLoaded(const QString &sourceId) const
{
    return lists.contains(sourceId);
}

void MangaListStore::unload(const QString &sourceId)
{
    lists.erase(sourceId);
}

void MangaListStore::unloadAllBut(const QStringList &sourceIds)
{
    std::erase_if(lists, [&sourceIds](const auto &entry) { return !sourceIds.contains(entry.first); });
}

bool MangaListStore::save(const QString &sourceId)
{
    // the old list stays until the new one is complete (the lists have megabytes)
    QSaveFile file(listPath(sourceId));
    if (!file.open(QIODevice::WriteOnly))
        return false;

    QDataStream out(&file);
    writeCacheFileHeader(out, CacheFile::MangaList);
    out << lists[sourceId];
    return out.status() == QDataStream::Ok && file.commit();
}

bool MangaListStore::replace(const QString &sourceId, MangaList list)
{
    list.filter();
    list.sortBy(listOrder);
    lists[sourceId] = std::move(list);
    return save(sourceId);
}

bool MangaListStore::reload(const QString &sourceId)
{
    return read(sourceId);
}

bool MangaListStore::read(const QString &sourceId)
{
    auto &list = lists[sourceId];
    list = MangaList();

    QFile file(listPath(sourceId));
    if (!file.open(QIODevice::ReadOnly))
        return false;

    QDataStream in(&file);
    if (readCacheFileHeader(in, CacheFile::MangaList))
        in >> list;

    bool consistent = list.urls.size() == list.titles.size() &&
                      list.popularityRanks.size() == list.titles.size() && list.size == list.titles.size();
    if (in.status() != QDataStream::Ok || !consistent)
    {
        qDebug() << "Couldn't read the manga list of" << sourceId;
        list = MangaList();
        return false;
    }

    return true;
}

QString MangaListStore::urlOfTitle(const QString &sourceId, const QString &title, const QString &baseUrl)
{
    bool loaded = isLoaded(sourceId);
    const auto &list = this->list(sourceId);

    QString url;
    qsizetype first = list.titles.indexOf(title);
    if (first >= 0 && list.titles.indexOf(title, first + 1) < 0)
        url = list.absoluteUrls ? list.urls[first] : baseUrl + list.urls[first];

    // the lists have megabytes, only the ones that are shown or updated stay
    if (!loaded)
        unload(sourceId);
    return url;
}

QDateTime MangaListStore::savedAt(const QString &sourceId) const
{
    return QFileInfo(listPath(sourceId)).lastModified();
}

QStringList MangaListStore::setOrder(MangaOrderMethod order)
{
    listOrder = order;

    // the lists that aren't loaded yet are sorted when they are (loading all of them takes seconds)
    QStringList sorted;
    for (auto &[sourceId, list] : lists)
    {
        list.sortBy(order);
        save(sourceId);
        sorted.append(sourceId);
    }
    return sorted;
}
