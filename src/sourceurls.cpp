#include "sourceurls.h"

#include <QHash>
#include <QStringList>

// by source: the current base first, then the ones it had before in the session
static QHash<QString, QStringList> &bases()
{
    static QHash<QString, QStringList> bases;
    return bases;
}

void SourceUrls::setBase(const QString &sourceId, const QString &baseUrl)
{
    QString base = baseUrl;
    while (base.endsWith('/'))
        base.chop(1);
    if (base.isEmpty())
        return;

    auto &known = bases()[sourceId];
    known.removeAll(base);
    known.prepend(base);
}

QString SourceUrls::base(const QString &sourceId)
{
    return bases().value(sourceId).value(0);
}

static QStringView stripped(const QString &sourceId, QStringView url)
{
    auto known = bases().constFind(sourceId);
    if (known == bases().cend())
        return url;
    for (const auto &base : *known)
        if (url.size() > base.size() && url[base.size()] == '/' && url.startsWith(base))
            return url.sliced(base.size());
    return url;
}

QString SourceUrls::relative(const QString &sourceId, const QString &url)
{
    auto view = stripped(sourceId, url);
    return view.size() == url.size() ? url : view.toString();
}

QString SourceUrls::absolute(const QString &sourceId, const QString &url)
{
    // not a protocol-relative one
    if (!url.startsWith('/') || url.startsWith(QLatin1String("//")))
        return url;
    auto base = SourceUrls::base(sourceId);
    return base.isEmpty() ? url : base + url;
}

QString SourceUrls::rebased(const QString &sourceId, const QString &url)
{
    return absolute(sourceId, relative(sourceId, url));
}

bool SourceUrls::same(const QString &sourceId, const QString &url1, const QString &url2)
{
    return url1 == url2 || stripped(sourceId, url1) == stripped(sourceId, url2);
}
