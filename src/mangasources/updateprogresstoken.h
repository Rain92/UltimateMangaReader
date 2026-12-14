#pragma once

#include <QHash>
#include <QMap>
#include <QObject>
#include <any>

class UpdateProgressToken : public QObject
{
    Q_OBJECT

public:
    UpdateProgressToken();

    // of the current source, at most 99: 100 is the updater's, when it saved the list
    void sendProgress(int p);
    void sendError(const QString &message);
    // message: what is missing in the lists that were updated (see MangaListUpdate::Partial), if anything
    void sendFinished(const QString &message = {});

    // What the current source got done so far: a retry with the same token continues from there instead of
    // starting over. It is cleared when the source finished. It belongs to the source that made it (another
    // source of the same id, e.g. an updated one, can't use it).
    template <typename T>
    T &resumeState()
    {
        auto &state = resumeStates[currentSourceId];
        if (!std::any_cast<T>(&state))
            state = T();
        return *std::any_cast<T>(&state);
    }
    void clearResumeState();
    // the ones of all sources (e.g. of an update that won't be retried)
    void clearResumeStates();

    // the source being updated: its id, its name (to show)
    QString currentSourceId, currentSourceName;
    // by the ids of the sources
    QMap<QString, int> sourcesProgress;
    bool canceled;
    // A check of the sources (the harness's live command, see tests/README.md): they load at most this many pages
    // of each part of their lists, e.g. of the popular titles and of the catalogue. 0: all of them (the app).
    int pageLimit = 0;
signals:
    void updateProgress();
    void updateError(const QString &message);
    void updateFinished(const QString &message);

private:
    QHash<QString, std::any> resumeStates;
};
