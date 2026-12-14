#pragma once

#include <QSharedPointer>
#include <QStringList>
#include <QTextStream>

class MangaRepository;
class MangaSourceBase;
class NetworkManager;
class SourceRegistry;
struct MangaList;

// the output that is compared (the log of the app goes to stderr)
extern QTextStream out;

// The sources of the directory of sources (see SourceRegistry::loadDirectory()), the ones that can't be loaded go to
// errors.
QList<QSharedPointer<MangaSourceBase>> harnessSources(NetworkManager *networkManager, const QString &sourcesDir,
                                                      QStringList *errors = nullptr);
// The id of the source that the command line names, by its id or its name (e.g. MangaDex, like the golden files).
// Empty if there's none.
QString harnessSourceId(const SourceRegistry &sources, const QString &idOrName);

// What the source makes of the mangas in the picks file (title<TAB>url per line): the info, the chapters, the
// page lists, image links and the first image. Returns the number of failures.
int captureMangas(MangaRepository &repository, MangaSourceBase *source, const QString &picksFile);
// The update of the manga list of the source, the list goes to result. Returns the number of failures.
int captureList(MangaSourceBase *source, MangaList *result = nullptr);
// Checks the source against its site, whether the app can still read it: the first pageLimit pages of each part of
// its list (update.pageLimit), then the infos of mangas of it as the app loads them (expectedFields: the fields of an
// info that at least one manga must have, e.g. author or coverUrl), their covers, the page lists of their first and
// last chapters, the images of the first pages. Without a list, the mangas of the picks file (title<TAB>url per
// line). Returns the number of failures (warnings are about what can be the site's data).
int liveCheck(MangaRepository &repository, MangaSourceBase *source, const QStringList &expectedFields, int pageLimit,
              const QString &picksFile);

int jobTests(NetworkManager &nm, const QString &server);
// Opens the manga, turns pages, makes it a favorite and downloads a chapter, through the core like the gui. Then
// the same without a connection, with what that left in the cache.
int flowTests(const QString &source, const QString &title, const QString &url);
// Updates the manga list, cancels an update and updates it again, through the core like the gui.
int listFlowTests(const QString &source);
int storageTests(const QString &server);
// The image pipeline: transparent pages, and the memory limits of the decoders.
int imageTests();
// Going to sleep and waking up (SuspendManager), with the requests that come in while it does.
int powerTests();
// The time of what reading asks of the source for the mangas of the picks file (info, page lists, resolved pages,
// images): the median of rounds, of imageRounds for the images.
int benchReading(MangaRepository &repository, MangaSourceBase *source, const QString &picksFile, int rounds,
                 int imageRounds);
// The Lua engine, its libraries and the sources of scripts, against tests/harness/testserver.py. sourcesDir: the
// directory of sources (sources/) for its libraries.
int scriptTests(const QString &server, const QString &sourcesDir);
// Checks the index of the directory of sources (index.yaml): it lists all files of the directory, the files it lists
// are there, the entries are for the major version of the app, and its sources load with the names it has for them.
// The index of the directory of sources; with a base directory (e.g. the published sources), also that the entries
// that changed since then have newer versions.
int checkIndex(NetworkManager *networkManager, const QString &directory, const QString &baseDirectory = {});
