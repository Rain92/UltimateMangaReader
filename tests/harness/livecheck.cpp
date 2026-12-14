// The check of a source against its site (live, tests/run.sh live): whether the app can still read it. The sites
// change what they have all the time, so there's no golden output: the checks are about what the app needs. A
// failure (FAIL) is something that would break the app for every manga (e.g. a page of the site that changed), a
// warning (WARN) something that can be the site's data (an odd title, a missing image of a chapter whose other
// image loads).
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <algorithm>
#include <numeric>

#include "fixtures.h"
#include "harness.h"
#include "imageprocessingnative.h"
#include "mangainfo.h"
#include "mangarepository.h"
#include "mangasourcebase.h"
#include "utils.h"

namespace
{
// a larger share of odd entries of the list (or chapters of a manga) fails the check, a smaller one is a warning: a
// changed site breaks most of them, a few odd ones are the data of the site
const double maxOddShare = 0.1;
// the mangas of the list that are tried for a pick: the ones without chapters (or not found, e.g. licensed) are
// skipped
const int candidatesPerPick = 5;
// the first pages of a chapter whose images are downloaded (the last page is only resolved)
const int imagesPerChapter = 2;
const int coverTimeout = 45000, imageTimeout = 60000;

QString shorten(const QString &s, int n = 100)
{
    QString t = s;
    t.replace('\n', "\\n");
    return t.size() > n ? t.left(n) + "..." : t;
}

QString seconds(const QElapsedTimer &timer)
{
    return QString::number(timer.elapsed() / 1000.0, 'f', 1) + " s";
}

// html that a value of the app shouldn't have: the tags of a page whose patterns match too much, or an entity that
// wasn't decoded ("<Title>" is a title, not a tag; entities are case sensitive, a site's "&Amp;" is its title)
const QRegularExpression htmlRx("</?(?i:a|b|br|div|em|h[1-6]|i|img|li|p|script|span|strong|table|td|tr|ul)\\b[^>]*>"
                                "|&(?:[a-z]+|#[0-9]+|#x[0-9a-fA-F]+);");

// What is odd about a title (of a manga or a chapter), empty if nothing.
QString oddTitle(const QString &title)
{
    if (title.trimmed().isEmpty())
        return "no title";
    // (some are long sentences, a match that runs on has tags too)
    if (title.size() > 1000)
        return QString("a title of %1 characters").arg(title.size());
    if (title.contains('\n'))
        return "a title with a line break";
    if (auto m = htmlRx.match(title); m.hasMatch())
        return "html in the title: " + m.captured();
    return {};
}

struct LiveCheck
{
    LiveCheck(MangaRepository &repository, MangaSourceBase *source) : repository(repository), source(source) {}

    MangaRepository &repository;
    MangaSourceBase *source;

    int failures = 0, warnings = 0;
    // the fields that the mangas had, the covers and the mangas that were checked
    QSet<QString> filledFields;
    int coversTried = 0, coversLoaded = 0, mangasChecked = 0;

    void fail(const QString &what, const QString &why)
    {
        out << "FAIL " << what << ": " << why << "\n";
        out.flush();
        failures++;
    }

    void warn(const QString &what, const QString &why)
    {
        out << "WARN " << what << ": " << why << "\n";
        out.flush();
        warnings++;
    }

    // odd of total items (e.g. of the list) are odd: a failure if they are many, else a warning
    void reportOdd(const QString &what, int odd, int total, const QStringList &examples)
    {
        if (odd == 0)
            return;
        auto text = QString("%1 of %2 are odd, e.g. %3").arg(odd).arg(total).arg(examples.join("; "));
        if (odd > maxOddShare * total)
            fail(what, text);
        else
            warn(what, text);
    }

    QString mangaUrl(const MangaList &list, int i) const
    {
        return list.absoluteUrls ? list.urls[i] : source->baseUrl + list.urls[i];
    }

    // The first pages of the list (update.pageLimit): the update works and its entries are titles with urls of a
    // site. Returns the indices of the entries by their popularity.
    QList<int> checkList(int pageLimit, MangaList &list)
    {
        UpdateProgressToken token;
        token.currentSourceId = source->id;
        token.currentSourceName = source->name;
        token.sourcesProgress.insert(source->id, 0);
        token.pageLimit = pageLimit;

        QElapsedTimer timer;
        timer.start();
        int requestsBefore = Fixtures::requests();
        auto update = source->fetchMangaList(&token, MangaList()).wait();
        int requests = Fixtures::requests() - requestsBefore;
        list = update.list;
        out << "list: " << list.size << " mangas, " << requests << " requests, " << seconds(timer) << "\n";

        if (update.status == MangaListUpdate::Failed)
        {
            fail("list", update.error.message);
            return {};
        }
        // e.g. the popular titles (the order of the list)
        if (update.status == MangaListUpdate::Partial)
            fail("list", "something is missing: " + update.error.message);
        // a script that loads all of the list takes minutes (hundreds of requests, or hundreds of MB)
        if (requests > 5 * pageLimit + 10)
            fail("list", QString("%1 requests for the first %2 pages, does the script ignore update.pageLimit?")
                             .arg(requests)
                             .arg(pageLimit));
        if (list.size < 10 * pageLimit)
            fail("list", QString("only %1 mangas in the first %2 pages").arg(list.size).arg(pageLimit));

        QSet<QString> urls;
        int odd = 0;
        QStringList examples;
        for (int i = 0; i < list.size; i++)
        {
            auto url = mangaUrl(list, i);
            auto problem = oddTitle(list.titles[i]);
            QUrl parsed(url);
            if (!problem.isEmpty())
                problem = "\"" + shorten(list.titles[i], 60) + "\": " + problem;
            else if (!parsed.isValid() || !parsed.scheme().startsWith("http") || parsed.host().isEmpty())
                problem = "not the url of a site: " + url;
            else if (urls.contains(url))
                problem = "twice in the list: " + url;
            urls.insert(url);
            if (!problem.isEmpty() && odd++ < 3)
                examples << QString("#%1 %2").arg(i).arg(problem);
        }
        reportOdd("list", odd, list.size, examples);

        QList<int> order(list.size);
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(),
                         [&](int a, int b) { return list.popularityRanks.value(a) < list.popularityRanks.value(b); });
        for (int k = 0; k < 3 && k < order.size(); k++)
            out << "  " << k << ": " << list.titles[order[k]] << " | " << mangaUrl(list, order[k]) << "\n";
        return order;
    }

    // The page list of the chapter, its first and last pages resolved, the images of the first ones downloaded.
    void checkChapter(QSharedPointer<MangaInfo> info, int c)
    {
        const auto chapter = info->chapters[c];
        const QString what = QString("chapter %1 of %2").arg(c).arg(info->title);
        out << "  chapter " << c << ": " << chapter.chapterTitle << " | " << chapter.chapterUrl << "\n";

        QElapsedTimer timer;
        timer.start();
        auto loaded = repository.loadPageList(info, c).wait();
        if (!loaded)
        {
            // e.g. a chapter without pages
            if (loaded.error().code == Error::NotFound)
                warn(what, loaded.error().message);
            else
                fail(what, "the pages: " + loaded.error().message);
            return;
        }
        int n = info->chapters[c].pages.size();
        out << "    pages: " << n << ", " << seconds(timer) << "\n";

        QList<int> pages;
        for (int p = 0; p < imagesPerChapter && p < n; p++)
            pages << p;
        if (!pages.contains(n - 1))
            pages << n - 1;

        int images = 0, imagesLoaded = 0;
        QStringList imageErrors;
        for (int p : pages)
        {
            auto image = repository.pageImage(info, c, p).wait();
            if (!image)
            {
                if (image.error().code == Error::NotFound)
                    warn(what, QString("page %1: %2").arg(p).arg(image.error().message));
                else
                    fail(what, QString("the image of page %1: %2").arg(p).arg(image.error().message));
                continue;
            }
            if (image->url.isEmpty())
            {
                fail(what, QString("no image for page %1").arg(p));
                continue;
            }
            if (p >= imagesPerChapter)
            {
                out << "    page " << p << ": " << image->url << "\n";
                continue;
            }

            images++;
            timer.restart();
            auto job = repository.downloadImage(source->id, *image, info->pagePath(c, p));
            QImage img;
            QString error;
            if (!job)
                error = "no job";
            else if (!job->await(imageTimeout))
                error = job->error.message;
            else if (img = QImage(job->filepath); img.isNull())
                error = "it doesn't decode";
            out << "    page " << p << ": "
                << (error.isEmpty() ? QString("image %1x%2").arg(img.width()).arg(img.height())
                                    : "image FAILED " + error)
                << ", " << seconds(timer) << " | " << image->url << "\n";
            if (error.isEmpty())
                imagesLoaded++;
            else
                imageErrors << QString("page %1: %2").arg(p).arg(error);
        }
        // one missing image can be the site's (e.g. a file missing on its cdn), all of them are the source's
        if (images > 0 && imagesLoaded == 0)
            fail(what, "no image loaded: " + imageErrors.join("; "));
        else
            for (const auto &error : std::as_const(imageErrors))
                warn(what, error);
    }

    enum class Outcome
    {
        Checked,
        // not there or no chapters: another manga is tried
        Skipped
    };

    // The info of the manga as the app loads it, its cover, and its first and last chapters. Why it was skipped goes
    // to skipped.
    Outcome checkManga(int rank, const QString &title, const QString &url, QStringList &skipped)
    {
        out << "manga " << rank << ": " << title << " | " << url << "\n";
        out.flush();
        QElapsedTimer timer;
        timer.start();
        auto result = repository.loadInfo(source->id, url, title, false).wait();
        if (!result)
        {
            // e.g. licensed, or removed from the site (an old pick, a list that's behind)
            const auto &error = result.error();
            if (error.code == Error::NotFound || error.httpStatus == 404 || error.httpStatus == 410)
            {
                out << "  skipped: " << error.message << "\n";
                skipped << (error.code == Error::NotFound ? shorten(error.message, 60)
                                                          : QString("status %1").arg(error.httpStatus));
                return Outcome::Skipped;
            }
            fail("the info of " + title, error.message);
            return Outcome::Checked;
        }
        auto info = *result;
        int n = info->chapters.size();
        out << "  info: " << n << " chapters, " << seconds(timer) << "\n";
        if (n == 0)
        {
            out << "  skipped: no chapters\n";
            skipped << "no chapters";
            return Outcome::Skipped;
        }
        mangasChecked++;

        // (loading while the chapters are checked)
        bool coverLoaded = false;
        auto coverConnection =
            QObject::connect(info.get(), &MangaInfo::coverLoaded, [&coverLoaded]() { coverLoaded = true; });

        const QList<std::pair<QString, QString>> fields{
            {"author", info->author}, {"artist", info->artist},   {"status", info->status},
            {"year", info->releaseYear}, {"genres", info->genres}, {"summary", info->summary},
            {"coverUrl", info->coverUrl}};
        for (const auto &[name, value] : fields)
        {
            out << "  " << name << ": " << shorten(value) << "\n";
            if (!value.trimmed().isEmpty())
                filledFields.insert(name);
            // (a summary can have anything)
            if (name != "summary" && name != "coverUrl")
                if (auto m = htmlRx.match(value); m.hasMatch())
                    fail(QString("the %1 of %2").arg(name, title), "html: " + m.captured());
        }
        if (!info->releaseYear.isEmpty() && !QRegularExpression("^\\d{4}$").match(info->releaseYear).hasMatch())
            fail("the year of " + title, "not a year: " + info->releaseYear);

        QSet<QString> chapterUrls;
        int odd = 0;
        QStringList examples;
        for (int c = 0; c < n; c++)
        {
            const auto &chapter = info->chapters[c];
            auto problem = oddTitle(chapter.chapterTitle);
            if (!problem.isEmpty())
                problem = "\"" + shorten(chapter.chapterTitle, 60) + "\": " + problem;
            else if (chapter.chapterUrl.isEmpty())
                problem = "no url";
            else if (chapterUrls.contains(chapter.chapterUrl))
                problem = "twice: " + chapter.chapterUrl;
            chapterUrls.insert(chapter.chapterUrl);
            if (!problem.isEmpty() && odd++ < 3)
                examples << QString("chapter %1 %2").arg(c).arg(problem);
        }
        reportOdd("the chapters of " + title, odd, n, examples);

        // the oldest and the newest
        checkChapter(info, 0);
        if (n > 1)
            checkChapter(info, n - 1);

        if (!info->coverUrl.isEmpty())
        {
            coversTried++;
            if (!coverLoaded)
                coverLoaded = awaitSignal(info.get(), coverTimeout, &MangaInfo::coverLoaded);
            QImage cover = coverLoaded ? loadQImageFast(info->coverPath) : QImage();
            if (!cover.isNull())
            {
                coversLoaded++;
                out << "  cover: " << cover.width() << "x" << cover.height() << "\n";
            }
            else
            {
                out << "  cover: FAILED\n";
                warn("the cover of " + title, coverLoaded ? "it doesn't decode" : "not loaded: " + info->coverUrl);
            }
        }
        QObject::disconnect(coverConnection);
        return Outcome::Checked;
    }

    // The mangas of the picks file have urls that the tests have known for a while, like the favorites of a user. A
    // site that moves its mangas to other urls shows here (MangaTown did in 2026, to <url>_1/): the app follows
    // such a move by the title in the manga list (MangaRepository::infoMoved()), the recorded tests need new picks.
    void checkKnownUrls(const QList<std::pair<QString, QString>> &known, const MangaList &list)
    {
        int there = 0;
        for (const auto &[title, url] : known)
        {
            auto details = source->fetchMangaInfo(url, {}).wait();
            there += details.has_value();
            // (the others couldn't be asked: what is broken then shows in the checks above)
            if (details || !details.error().isGone())
                continue;

            QStringList now;
            for (int i = 0; i < list.size; i++)
                if (list.titles[i] == title && mangaUrl(list, i) != url)
                    now << mangaUrl(list, i);
            warn("known url", QString("%1 isn't at %2 anymore, %3")
                                  .arg(title, url,
                                       now.isEmpty() ? QString("the first pages of the list don't have it")
                                                     : "the list has it at " + now.join(", ")));
        }
        out << "known urls: " << there << " of " << known.size() << " are there\n";
    }
};
}  // namespace

int liveCheck(MangaRepository &repository, MangaSourceBase *source, const QStringList &expectedFields, int pageLimit,
              const QString &picksFile)
{
    LiveCheck check(repository, source);
    out << "=== " << source->name << " against " << source->baseUrl << ", the first " << pageLimit
        << " pages of each part of the list\n";

    MangaList list;
    auto order = check.checkList(pageLimit, list);
    // {title, url}, the most popular first
    QList<std::pair<QString, QString>> mangas;
    for (int i : std::as_const(order))
        mangas.append({list.titles[i], check.mangaUrl(list, i)});
    QString from = "the list";

    // the mangas of the recorded tests
    QList<std::pair<QString, QString>> known;
    QFile picks(picksFile);
    bool picksRead = !picksFile.isEmpty() && picks.open(QIODevice::ReadOnly);
    const auto lines = picksRead ? QString::fromUtf8(picks.readAll()).split('\n') : QStringList();
    for (const auto &line : lines)
        if (auto parts = line.split('\t'); !line.startsWith('#') && parts.size() == 2)
            known.append({parts[0], parts[1]});

    // without a list, the infos and the chapters are still checked (they are what the favorites need)
    if (mangas.isEmpty() && !picksFile.isEmpty())
    {
        out << "the mangas of " << picksFile << " instead\n";
        from = picksFile;
        if (!picksRead)
            check.fail("mangas", "can't read " + picksFile);
        mangas = known;
    }

    // the most popular manga, and one from the middle of the list (e.g. after the popular ones of a list that has
    // them first)
    QList<int> starts;
    if (!mangas.isEmpty())
        starts << 0;
    if (mangas.size() > candidatesPerPick)
        starts << mangas.size() / 2;
    for (int start : std::as_const(starts))
    {
        bool checked = false;
        int end = qMin(start + candidatesPerPick, int(mangas.size()));
        QStringList skipped;
        for (int k = start; k < end && !checked; k++)
            checked = check.checkManga(k, mangas[k].first, mangas[k].second, skipped) == LiveCheck::Outcome::Checked;
        if (!checked)
        {
            // e.g. "no chapters (5)": a chapter list that changed
            QStringList reasons;
            for (const auto &reason : std::as_const(skipped))
                if (!reasons.contains(reason))
                    reasons << reason;
            for (auto &reason : reasons)
                reason += QString(" (%1)").arg(skipped.count(reason));
            check.fail("mangas", QString("none of the mangas %1 to %2 of %3 could be checked: %4")
                                     .arg(start)
                                     .arg(end - 1)
                                     .arg(from, reasons.join(", ")));
        }
    }

    if (!known.isEmpty())
        check.checkKnownUrls(known, list);

    if (check.mangasChecked > 0)
    {
        QStringList missing;
        for (const auto &field : expectedFields)
            if (!check.filledFields.contains(field))
                missing << field;
        if (!missing.isEmpty())
            check.fail("the infos",
                       QString("no manga has %1 (the source's golden output has)").arg(missing.join(", ")));
        if (check.coversTried > 0 && check.coversLoaded == 0)
            check.fail("the covers", "none loaded");
    }

    out << "result: "
        << (check.failures > 0 ? QString("%1 FAILED").arg(check.failures) : QString("ok"))
        << (check.warnings > 0 ? QString(", %1 warnings").arg(check.warnings) : QString()) << "\n";
    return check.failures;
}
