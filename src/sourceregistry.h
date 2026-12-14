#pragma once

#include <QObject>

#include "mangasourcebase.h"
#include "settings.h"

// The manga sources by id: which ones there are, which ones are enabled (in the settings) and the one whose
// manga list is shown. The rest of the app keeps the ids, the names are only shown. The sources themselves are
// shared: one that is replaced or removed (e.g. a script that was updated) stays alive for the work that still
// uses it.
class SourceRegistry : public QObject
{
    Q_OBJECT

public:
    SourceRegistry(Settings *settings, QList<QSharedPointer<MangaSourceBase>> sources,
                   QObject *parent = nullptr);
    // The sources of a directory of sources (its index, see SourceIndex and LuaSource), in the order of the index.
    // The ones that can't be loaded (also one whose definition has another name than the index, or a name
    // that another one has) are left out, logged and their errors added to errors. The ones for another major
    // version of the app (see SourceIndex::Entry::isCompatible()) are left out and only logged, they aren't
    // errors: they wait for their update (SourceUpdater relies on that).
    static QList<QSharedPointer<MangaSourceBase>> loadDirectory(NetworkManager *networkManager,
                                                                const QString &directory,
                                                                QStringList *errors = nullptr);

    // Replaces all sources (e.g. after an update of the scripts). Like the constructor, it sets their cookies.
    void setSources(QList<QSharedPointer<MangaSourceBase>> sources);

    // All of them, in the order they are shown.
    QStringList ids() const;
    // Null if there is none with the id.
    QSharedPointer<MangaSourceBase> source(const QString &id) const;
    // How the source is shown: its name, the id if it isn't there (e.g. one that was removed).
    QString name(const QString &id) const;

    // A source that isn't in the settings yet is enabled, one that isn't there (anymore) isn't.
    bool isEnabled(const QString &id) const;
    QStringList enabledIds() const;
    void setEnabled(const QString &id, bool enabled);

    // Empty if none is chosen.
    QString current() const { return currentId; }
    void setCurrent(const QString &id);

signals:
    // Sources were added, removed or replaced, or enabled or disabled.
    void sourcesChanged();
    void currentChanged(const QString &id);

private:
    Settings *settings;
    QList<QSharedPointer<MangaSourceBase>> sources;
    QString currentId;
};
