#include "sourceupdater.h"

#include <QDir>
#include <QSaveFile>

#include "luasource.h"
#include "sourceregistry.h"
#include "utils.h"

// the bundled index that the installed sources got their bundled ones from
static const char *bundledIndexFile = "bundled.yaml";

using Entry = SourceIndex::Entry;

static const Entry *find(const QList<Entry> &entries, const QString &id)
{
    for (const auto &entry : entries)
        if (entry.id == id)
            return &entry;
    return nullptr;
}

static QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

static bool writeFile(const QString &path, const QByteArray &content)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(content) == content.size() && file.commit();
}

// The url of the repository's directory, with a / at the end (also from the url of its index.yaml).
static QString directoryUrl(const QString &repositoryUrl)
{
    auto url = repositoryUrl.trimmed();
    if (url.endsWith("/index.yaml"))
        url.chop(QString("index.yaml").size());
    return url.endsWith('/') ? url : url + '/';
}

QString SourceUpdater::Changes::summary() const
{
    QStringList parts;
    for (const auto &name : updated)
        parts.append(name + " updated");
    for (const auto &name : added)
        parts.append(name + " new");
    for (const auto &entry : removed)
        parts.append(entry.name + " removed");
    if (parts.isEmpty())
        parts.append("The shared scripts updated");
    return parts.join(", ");
}

SourceUpdater::SourceUpdater(NetworkManager *networkManager, const QString &bundledDir, const QString &installedDir,
                             QObject *parent)
    : QObject(parent),
      networkManager(networkManager),
      bundledDir(QDir::cleanPath(bundledDir)),
      installedDir(QDir::cleanPath(installedDir))
{
}

QString SourceUpdater::installBundled()
{
    // an install that was interrupted between replacing the directories
    if (!QDir(installedDir).exists() && QDir(installedDir + ".old").exists())
        QDir().rename(installedDir + ".old", installedDir);

    // e.g. the tests
    if (!QFile::exists(bundledDir + "/index.yaml"))
        return installedDir;
    auto bundledYaml = readFile(bundledDir + "/index.yaml");
    auto bundled = SourceIndex::parse(bundledYaml, bundledDir + "/index.yaml");
    auto installed = SourceIndex::read(installedDir);
    if (!bundled)
    {
        qWarning().noquote() << bundled.error().message;
        return installedDir;
    }
    auto previousYaml = readFile(installedDir + "/" + bundledIndexFile);
    if (installed && previousYaml == bundledYaml)
        return installedDir;

    // the entries of the bundled index that are newer, and the ones that are new in it (not the ones the
    // repository removed), in its order (the libraries run in it), then the installed ones it doesn't have
    auto previous = SourceIndex::parse(previousYaml, bundledIndexFile).value_or(SourceIndex());
    auto installedIndex = installed.value_or(SourceIndex());
    QHash<QString, QString> fromBundled;
    auto merge = [&](const QList<Entry> &installedEntries, const QList<Entry> &bundledEntries,
                     const QList<Entry> &previousEntries)
    {
        QList<Entry> into;
        for (const auto &entry : bundledEntries)
        {
            auto current = find(installedEntries, entry.id);
            // also instead of a newer one for another version of the app
            bool take = entry.isCompatible() &&
                        (current ? !current->isCompatible() || entry.version > current->version
                                 : !installed || !find(previousEntries, entry.id));
            if (take)
            {
                into.append(entry);
                fromBundled.insert(entry.id, bundledDir);
            }
            else if (current)
            {
                into.append(*current);
            }
        }
        for (const auto &entry : installedEntries)
            if (!find(bundledEntries, entry.id))
                into.append(entry);
        return into;
    };
    SourceIndex merged;
    merged.libraries = merge(installedIndex.libraries, bundled->libraries, previous.libraries);
    merged.sources = merge(installedIndex.sources, bundled->sources, previous.sources);

    if (installed && fromBundled.isEmpty())
    {
        writeFile(installedDir + "/" + bundledIndexFile, bundledYaml);
        return installedDir;
    }
    auto written = writeInstalled(merged, fromBundled, {{bundledIndexFile, bundledYaml}});
    if (!written)
    {
        qWarning().noquote() << "Couldn't install the bundled sources:" << written.error().message;
        // the app has its sources anyway
        return installed ? installedDir : bundledDir;
    }
    qDebug() << "Installed the bundled sources";
    return installedDir;
}

Result<QList<QSharedPointer<MangaSourceBase>>> SourceUpdater::writeInstalled(const SourceIndex &index,
                                                                             const QHash<QString, QString> &entryDirs,
                                                                             const QMap<QString, QByteArray> &extraFiles)
{
    auto staging = installedDir + ".new";
    removeDir(staging);
    if (!QDir().mkpath(staging))
        return Err(Error::Storage, QString("Couldn't create %1.").arg(staging));

    for (const auto &entries : {index.libraries, index.sources})
        for (const auto &entry : entries)
        {
            auto dir = entryDirs.value(entry.id, installedDir);
            for (const auto &file : entry.files)
                if (!QFile::copy(dir + "/" + file, staging + "/" + file))
                {
                    removeDir(staging);
                    return Err(Error::Storage, QString("The file %1 of %2 isn't there.").arg(file, entry.id));
                }
        }

    auto extra = extraFiles;
    if (!extra.contains(bundledIndexFile))
        extra.insert(bundledIndexFile, readFile(installedDir + "/" + bundledIndexFile));
    extra.insert("index.yaml", index.toYaml());
    for (auto it = extra.cbegin(); it != extra.cend(); ++it)
        if (!writeFile(staging + "/" + it.key(), it.value()))
        {
            removeDir(staging);
            return Err(Error::Storage, QString("Couldn't write %1.").arg(it.key()));
        }

    // all of its sources have to load
    QStringList errors;
    auto sources = SourceRegistry::loadDirectory(networkManager, staging, &errors);
    if (!errors.isEmpty())
    {
        removeDir(staging);
        return Err(Error::Failed, errors.first());
    }

    auto old = installedDir + ".old";
    removeDir(old);
    if (QDir(installedDir).exists() && !QDir().rename(installedDir, old))
    {
        removeDir(staging);
        return Err(Error::Storage, QString("Couldn't replace %1.").arg(installedDir));
    }
    if (!QDir().rename(staging, installedDir))
    {
        QDir().rename(old, installedDir);
        removeDir(staging);
        return Err(Error::Storage, QString("Couldn't replace %1.").arg(installedDir));
    }
    removeDir(old);

    // they read their scripts when they loaded, only their icons are read later
    for (const auto &source : std::as_const(sources))
        if (!source->iconPath.isEmpty())
            source->iconPath = installedDir + "/" + QFileInfo(source->iconPath).fileName();
    return sources;
}

Task<Result<SourceUpdater::Changes>> SourceUpdater::check(QString repositoryUrl)
{
    DownloadRequest request;
    request.url = directoryUrl(repositoryUrl) + "index.yaml";
    request.timeout = 20000;
    request.verifyTls = true;
    auto job = networkManager->download(request);
    if (!co_await job)
        co_return Err(job->error);
    auto remote = SourceIndex::parse(job->buffer, request.url);
    if (!remote)
        co_return Err(remote.error());
    auto installed = SourceIndex::read(installedDir).value_or(SourceIndex());

    // the entries of the repository (or the installed ones if they are as new, or if the repository's are for
    // another version of the app), without the installed ones the repository doesn't have
    Changes changes;
    changes.repositoryUrl = repositoryUrl;
    auto compare = [&changes](const QList<Entry> &remoteEntries, const QList<Entry> &installedEntries,
                              QList<Entry> &into, bool isSource)
    {
        for (const auto &entry : remoteEntries)
        {
            auto current = find(installedEntries, entry.id);
            if (!entry.isCompatible() || (current && current->isCompatible() && current->version >= entry.version))
            {
                if (current)
                    into.append(*current);
                continue;
            }
            into.append(entry);
            changes.downloads.append(entry.id);
            if (isSource)
                (current ? changes.updated : changes.added).append(entry.name);
        }
        for (const auto &entry : installedEntries)
            if (!find(remoteEntries, entry.id))
            {
                if (isSource)
                    changes.removed.append(entry);
                else
                    changes.removedLibraries++;
            }
    };
    compare(remote->libraries, installed.libraries, changes.index.libraries, false);
    compare(remote->sources, installed.sources, changes.index.sources, true);
    co_return changes;
}

Task<Result<QList<QSharedPointer<MangaSourceBase>>>> SourceUpdater::install(Changes changes)
{
    auto downloads = installedDir + ".download";
    removeDir(downloads);
    QDir().mkpath(downloads);

    // the files of the changed entries, all at once
    QStringList files;
    QList<QSharedPointer<DownloadBufferJob>> jobs;
    QHash<QString, QString> entryDirs;
    for (const auto &entries : {changes.index.libraries, changes.index.sources})
        for (const auto &entry : entries)
            if (changes.downloads.contains(entry.id))
            {
                entryDirs.insert(entry.id, downloads);
                for (const auto &file : entry.files)
                {
                    DownloadRequest request;
                    request.url = directoryUrl(changes.repositoryUrl) + file;
                    request.timeout = 30000;
                    request.verifyTls = true;
                    files.append(file);
                    jobs.append(networkManager->download(request));
                }
            }

    Result<> result;
    for (int i = 0; i < jobs.size() && result; i++)
    {
        auto job = jobs[i];
        if (!co_await job)
            result = Err(job->error.code, QString("Couldn't download %1: %2").arg(files[i], job->error.message));
        else if (!writeFile(downloads + "/" + files[i], job->buffer))
            result = Err(Error::Storage, QString("Couldn't write %1.").arg(files[i]));
    }
    if (!result)
    {
        removeDir(downloads);
        co_return Err(result.error());
    }
    auto installed = writeInstalled(changes.index, entryDirs, {});
    removeDir(downloads);
    co_return installed;
}
