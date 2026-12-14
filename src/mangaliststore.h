#pragma once

#include <QDateTime>

#include <map>

#include "enums.h"
#include "mangalist.h"

// The manga lists of the sources, by the id of the source. A list is read from its file the first time it is
// needed: the lists of all sources have tens of MB (seconds to read on the device, more in memory) and most
// sessions don't need them.
class MangaListStore
{
public:
    // The list of the source, empty if there is none. The reference stays valid until the list is unloaded or
    // removed.
    MangaList &list(const QString &sourceId);
    bool isLoaded(const QString &sourceId) const;
    // Forgets the list (its file stays), list() reads it again.
    void unload(const QString &sourceId);
    // Forgets all lists but the ones of these sources.
    void unloadAllBut(const QStringList &sourceIds);
    // Writes the list into its file.
    bool save(const QString &sourceId);
    // Replaces the list with an update of it: filtered, sorted in the order of the lists and saved. Returns
    // whether it was saved (it is replaced anyway).
    bool replace(const QString &sourceId, MangaList list);
    // Forgets the list and deletes its file (e.g. of a source that isn't there anymore).
    void remove(const QString &sourceId);
    // Reads the list again from its file (empty if there is none).
    bool reload(const QString &sourceId);

    // The url of the manga with the title, if the list of the source has exactly one (with baseUrl if the list
    // has its urls relative), else empty. A list that isn't loaded is read for it and forgotten again.
    QString urlOfTitle(const QString &sourceId, const QString &title, const QString &baseUrl);
    // When the file of the list was written, invalid if there is none.
    QDateTime savedAt(const QString &sourceId) const;

    // The order of the lists: sorts the ones that are loaded and saves them, returns their sources. A list that
    // was saved in another order is sorted when it's loaded.
    QStringList setOrder(MangaOrderMethod order);

private:
    std::map<QString, MangaList> lists;
    MangaOrderMethod listOrder = OrderByPopularity;

    bool read(const QString &sourceId);
};
