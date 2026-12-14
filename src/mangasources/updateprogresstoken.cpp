#include "updateprogresstoken.h"

UpdateProgressToken::UpdateProgressToken()
    : QObject(), currentSourceId(), currentSourceName(), sourcesProgress(), canceled(false), resumeStates()
{
}

void UpdateProgressToken::sendProgress(int p)
{
    sourcesProgress[currentSourceId] = qMin(p, 99);
    emit updateProgress();
}

void UpdateProgressToken::sendError(const QString& message)
{
    emit updateError(message);
}

void UpdateProgressToken::sendFinished(const QString& message)
{
    emit updateFinished(message);
}

void UpdateProgressToken::clearResumeState()
{
    resumeStates.remove(currentSourceId);
}

void UpdateProgressToken::clearResumeStates()
{
    resumeStates.clear();
}
