#include "utils.h"

#ifdef Q_OS_LINUX
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include <limits>

#include "simdkernels.h"
#include "staticsettings.h"

QString urlHash(const QString& url, int length)
{
    // QCryptographicHash::hash() sets up the algorithm every time, which takes ms on the device (its Qt hashes
    // with OpenSSL)
    static thread_local QCryptographicHash sha1(QCryptographicHash::Sha1);
    sha1.reset();
    sha1.addData(url.toUtf8());
    return QString::fromLatin1(sha1.resultView().toByteArray().toHex().left(length));
}

PageTurnDirection conditionalReverse(PageTurnDirection dir, bool condition)
{
    if (!condition)
    {
        return dir;
    }
    else
    {
        if (dir == Forward)
            return Backward;
        else
            return Forward;
    }
}

qint64 dirSize(const QString& path)
{
    qint64 size = 0;
    QDir dir(path);
    // calculate total size of current directories' files
    QDir::Filters fileFilters = QDir::Files | QDir::System | QDir::Hidden;
    for (const auto& filePath : dir.entryList(fileFilters))
        size += QFileInfo(dir, filePath).size();

    QDir::Filters dirFilters = QDir::Dirs | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden;

    for (const auto& childDirPath : dir.entryList(dirFilters))
        size += dirSize(path + QDir::separator() + childDirPath);
    return size;
}

bool removeDir(const QString& path, const QString& ignore)
{
    // links are removed, not followed
    if (ignore.isEmpty())
        return QDir(path).removeRecursively();

    bool result = true;
    QDir dir(path);
    for (const auto& info :
         dir.entryInfoList(QDir::NoDotAndDotDot | QDir::System | QDir::Hidden | QDir::AllDirs | QDir::Files))
    {
        if (info.isDir() && !info.isSymLink())
            result = removeDir(info.absoluteFilePath(), ignore) && result;
        else if (!info.fileName().endsWith(ignore))
            result = QFile::remove(info.absoluteFilePath()) && result;
    }
    // it stays when it keeps files
    dir.rmdir(dir.absolutePath());

    return result;
}

qint64 getCacheSize()
{
    qint64 size = dirSize(CONF.cacheDir) / 1024 / 1024;

    return size;
}

qint64 getFreeSpace()
{
    QStorageInfo info(CONF.cacheDir);

    qint64 space = info.bytesAvailable() / 1024 / 1024;
    return space;
}

unsigned long long getFreeSystemMemory()
{
#ifdef Q_OS_LINUX
    // MemFree alone is soon taken up by the page cache (every page that was downloaded or read), the image
    // cache of the reader was always cleared then. The Kobo's kernel (3.0) has no MemAvailable yet.
    QFile file("/proc/meminfo");
    if (file.open(QIODevice::ReadOnly))
    {
        QHash<QByteArray, qint64> values;
        for (const QByteArray& line : file.readAll().split('\n'))
        {
            int colon = line.indexOf(':');
            if (colon > 0)
                values.insert(line.left(colon), line.mid(colon + 1).trimmed().split(' ').first().toLongLong());
        }

        if (values.contains("MemAvailable"))
            return values["MemAvailable"] * 1024;
        if (values.contains("MemFree"))
            return qMax<qint64>(0, values["MemFree"] + values["Buffers"] + values["Cached"] - values["Shmem"]) *
                   1024;
    }

    long pages = sysconf(_SC_AVPHYS_PAGES);
    long page_size = sysconf(_SC_PAGE_SIZE);
    return pages * page_size;
#else
    // not known elsewhere (desktops), they have enough
    return std::numeric_limits<unsigned long long>::max();
#endif
}

bool enoughFreeSystemMemory()
{
    return getFreeSystemMemory() / 1024 / 1024 > 100;
}

void lowerThreadPriority()
{
#ifdef Q_OS_LINUX
    // QThread priorities don't apply to SCHED_OTHER on Linux, the nice value of the thread does
    setpriority(PRIO_PROCESS, syscall(SYS_gettid), 5);
#endif
}

void setIdleThreadPriority(bool idle)
{
#ifdef Q_OS_LINUX
    // pid 0 is the calling thread
    sched_param param = {};
    sched_setscheduler(0, idle ? SCHED_IDLE : SCHED_OTHER, &param);
#else
    Q_UNUSED(idle);
#endif
}

void decryptXorInplace(QByteArray& data, const QByteArray& key)
{
    if (key.isEmpty() || data.isEmpty())
        return;

    xorWithKey((uint8_t*)data.data(), data.size(), (const uint8_t*)key.constData(), key.size());
}
