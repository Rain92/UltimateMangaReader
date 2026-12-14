#include "mangalistupdater.h"

MangaListUpdater::MangaListUpdater(SourceRegistry* sources, MangaListStore* lists, Settings* settings,
                                   NetworkManager* networkManager, StandbyManager* standbyManager, QObject* parent)
    : QObject(parent),
      sources(sources),
      lists(lists),
      settings(settings),
      networkManager(networkManager),
      standbyManager(standbyManager),
      updating(false),
      updatingId()
{
    // the lists have megabytes: only the one shown on Home stays loaded, and the one an update works with
    connect(sources, &SourceRegistry::currentChanged, this,
            [this](const QString& id) { this->lists->unloadAllBut({id, updatingId}); });
}

void MangaListUpdater::updateMangaLists(QSharedPointer<UpdateProgressToken> progressToken)
{
    // a cancelled update might still be waiting for its last download
    if (updating)
    {
        progressToken->sendError("The previous update is still stopping, please try again.");
        return;
    }

    update(progressToken);
}

Task<> MangaListUpdater::update(QSharedPointer<UpdateProgressToken> progressToken)
{
    updating = true;
    if (standbyManager)
        standbyManager->setInhibited(true);

    bool ok = true;
    QStringList warnings;
    for (const auto& id : progressToken->sourcesProgress.keys())
    {
        // the scripts check it too, but one can finish after the cancel (no finished then, the dialog is gone)
        if (progressToken->canceled)
        {
            ok = false;
            break;
        }
        // 100: its list was saved
        if (progressToken->sourcesProgress[id] == 100)
            continue;

        // it might have been disabled meanwhile
        if (!sources->isEnabled(id))
            continue;
        // nothing is downloaded offline (a retry goes on from here)
        if (networkManager->isOffline())
        {
            progressToken->sendError(Error::offline().message);
            ok = false;
            break;
        }
        auto ms = sources->source(id);

        progressToken->currentSourceId = id;
        progressToken->currentSourceName = ms->name;
        // the updates compare with the list and keep its titles
        updatingId = id;
        auto update = co_await ms->fetchMangaList(progressToken.get(), lists->list(id));
        updatingId.clear();
        // an update of the sources removed it meanwhile (and its list)
        if (!sources->source(id))
            continue;
        if (update.status == MangaListUpdate::Failed)
        {
            // the dialog is gone after a cancel. (A source can have put the error of being offline into its own.)
            if (!update.error.isCancelled())
                progressToken->sendError(networkManager->isOffline() ? Error::offline().message
                                                                     : update.error.userMessage());
            ok = false;
            break;
        }

        // A list that shrank a lot is more likely a broken update (the site changed) than the titles being
        // gone: the old one stays, a retry starts over.
        int oldSize = lists->list(id).size;
        int newSize = update.list.size;
        if (oldSize > 0 && newSize < oldSize / 2)
        {
            qDebug() << "Update of" << ms->name << "found only" << newSize << "of" << oldSize << "titles";
            progressToken->clearResumeState();
            progressToken->sourcesProgress[id] = 0;
            progressToken->sendError(QString("%1: the update found only %2 of %3 titles, the old list is kept.")
                                         .arg(ms->name)
                                         .arg(newSize)
                                         .arg(oldSize));
            ok = false;
            break;
        }

        // only the updated lists are saved, writing all of them takes a while on the device
        bool saved = lists->replace(id, std::move(update.list));
        // the list on the home screen indexes into it
        emit mangaListChanged(id);
        if (!saved)
        {
            // (its progress is below 100, a retry updates it again)
            progressToken->sendError(QString("Couldn't save the list of %1.").arg(ms->name));
            ok = false;
            break;
        }
        progressToken->sourcesProgress[id] = 100;
        if (update.status == MangaListUpdate::Partial)
            warnings.append(ms->name + ": " + update.error.message);
        progressToken->clearResumeState();
        // the one on the home screen stays (the next sources need the memory)
        if (sources->current() != id)
            lists->unload(id);
    }
    // also after a failed or cancelled update
    lists->unloadAllBut({sources->current()});

    updating = false;
    if (standbyManager)
        standbyManager->setInhibited(false);

    if (ok)
        progressToken->sendFinished(warnings.join('\n'));
}

void MangaListUpdater::sortMangaLists()
{
    for (const auto& id : lists->setOrder(settings->mangaOrder))
        emit mangaListChanged(id);
}
