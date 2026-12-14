#include "sourceregistry.h"

#include <QDir>
#include <algorithm>

#include "luasource.h"
#include "sourceindex.h"
#include "sourceurls.h"

SourceRegistry::SourceRegistry(Settings *settings, QList<QSharedPointer<MangaSourceBase>> sources,
                               QObject *parent)
    : QObject(parent), settings(settings), sources(std::move(sources)), currentId()
{
    for (const auto &source : std::as_const(this->sources))
    {
        SourceUrls::setBase(source->id, source->baseUrl);
        source->addCookies();
    }
}

QList<QSharedPointer<MangaSourceBase>> SourceRegistry::loadDirectory(NetworkManager *networkManager,
                                                                     const QString &directory, QStringList *errors)
{
    QList<QSharedPointer<MangaSourceBase>> sources;
    if (directory.isEmpty())
        return sources;
    auto report = [errors](const QString &message)
    {
        qWarning().noquote() << message;
        if (errors)
            errors->append(message);
    };

    auto index = SourceIndex::read(directory);
    if (!index)
    {
        report(index.error().message);
        return sources;
    }

    QStringList libraries;
    for (const auto &library : std::as_const(index->libraries))
    {
        // not an error: it waits for its update to the version of the app
        if (!library.isCompatible())
            qWarning().noquote() << QString("The library %1 is version %2, this app runs %3.x.")
                                        .arg(library.id, library.version.toString())
                                        .arg(LuaSource::majorVersion);
        else
            libraries.append(library.files);
    }

    for (const auto &entry : std::as_const(index->sources))
    {
        if (!entry.isCompatible())
        {
            qWarning().noquote() << QString("The source %1 is version %2, this app runs %3.x.")
                                        .arg(entry.name, entry.version.toString())
                                        .arg(LuaSource::majorVersion);
            continue;
        }
        auto loaded = LuaSource::load(networkManager, directory, entry.id, libraries);
        if (!loaded)
        {
            report(QString("Couldn't load the source %1: %2").arg(entry.name, loaded.error().message));
            continue;
        }
        // the updates name the sources by the index (e.g. the removed ones), the app by their definitions
        if ((*loaded)->name != entry.name)
        {
            report(
                QString("The source %1 is named %2 in %3.yaml.").arg(entry.name, (*loaded)->name, entry.id));
            continue;
        }
        auto named = [&entry](const QSharedPointer<MangaSourceBase> &s) { return s->name == entry.name; };
        if (std::any_of(sources.cbegin(), sources.cend(), named))
        {
            report(QString("There are two sources named %1.").arg(entry.name));
            continue;
        }
        sources.append(*loaded);
    }
    return sources;
}

void SourceRegistry::setSources(QList<QSharedPointer<MangaSourceBase>> newSources)
{
    sources = std::move(newSources);
    for (const auto &source : std::as_const(sources))
    {
        SourceUrls::setBase(source->id, source->baseUrl);
        source->addCookies();
    }
    emit sourcesChanged();
    if (!currentId.isEmpty() && !source(currentId))
        setCurrent({});
}

QStringList SourceRegistry::ids() const
{
    QStringList ids;
    for (const auto &source : sources)
        ids.append(source->id);
    return ids;
}

QSharedPointer<MangaSourceBase> SourceRegistry::source(const QString &id) const
{
    for (const auto &source : sources)
        if (source->id == id)
            return source;
    return {};
}

QString SourceRegistry::name(const QString &id) const
{
    auto source = this->source(id);
    return source ? source->name : id;
}

bool SourceRegistry::isEnabled(const QString &id) const
{
    return settings->enabledMangaSources.value(id, true) && source(id);
}

QStringList SourceRegistry::enabledIds() const
{
    QStringList ids;
    for (const auto &source : sources)
        if (settings->enabledMangaSources.value(source->id, true))
            ids.append(source->id);
    return ids;
}

void SourceRegistry::setEnabled(const QString &id, bool enabled)
{
    if (isEnabled(id) == enabled)
        return;

    settings->enabledMangaSources[id] = enabled;
    settings->scheduleSerialize();
    emit sourcesChanged();

    // the list of a source that was disabled isn't shown anymore
    if (!enabled && currentId == id)
        setCurrent({});
}

void SourceRegistry::setCurrent(const QString &id)
{
    currentId = id;
    emit currentChanged(id);
}
