#include "mangaindextraverser.h"

MangaIndexTraverser::MangaIndexTraverser(MangaRepository *repository, QSharedPointer<MangaInfo> mangainfo,
                                         int chapter, int page)
    : MangaIndex(chapter, page), repository(repository), mangaInfo(mangainfo)
{
}

Result<int> MangaIndexTraverser::loadPageList(int chapter)
{
    if (mangaInfo->chapters.at(chapter).pagesLoaded)
        return chapter;

    const QString chapterUrl = mangaInfo->chapters.at(chapter).chapterUrl;
    auto res = repository->loadPageList(mangaInfo, chapter).wait();
    if (!res.has_value())
        return Err(res.error());
    // the next session would download it again
    mangaInfo->serialize();

    // an update of the chapters can have moved it meanwhile (event loop)
    chapter = mangaInfo->chapters.findChapter(mangaInfo->sourceId, chapterUrl);
    if (chapter < 0)
        return Err(Error::NotFound, QString("The chapter isn't there anymore."));
    return chapter;
}

Result<bool> MangaIndexTraverser::increment()
{
    if (chapter < 0 || chapter >= mangaInfo->chapters.count())
        return false;

    // without its page list the chapter would count as one without pages (e.g. its open failed offline)
    auto current = loadPageList(chapter);
    if (!current.has_value())
        return Err(current.error());
    chapter = current.value();

    if (page + 1 < mangaInfo->chapters.at(chapter).pages.count())
    {
        return setChecked(chapter, page + 1);
    }
    else if (chapter + 1 < mangaInfo->chapters.count())
    {
        return setChecked(chapter + 1, 0);
    }
    else
    {
        return false;
    }
}

Result<bool> MangaIndexTraverser::decrement()
{
    if (chapter < 0 || chapter >= mangaInfo->chapters.count())
        return false;

    if (page > 0)
    {
        return setChecked(chapter, page - 1);
    }
    else if (chapter > 0)
    {
        auto previous = loadPageList(chapter - 1);
        if (!previous.has_value())
            return Err(previous.error());

        return setChecked(previous.value(), qMax(0, mangaInfo->chapters.at(previous.value()).pages.count() - 1));
    }
    else
    {
        return false;
    }
}

Result<bool> MangaIndexTraverser::setChecked(int chapter, int page)
{
    if (chapter < 0 || page < 0 || chapter >= mangaInfo->chapters.count() ||
        (chapter == this->chapter && page == this->page))
        return false;

    auto loaded = loadPageList(chapter);
    if (!loaded.has_value())
        return Err(loaded.error());
    chapter = loaded.value();

    // a jump beyond the last page (the goto sheet can't know the count of a chapter that wasn't opened) lands on it
    const int pages = mangaInfo->chapters.at(chapter).pages.count();
    if (pages == 0)
        return false;
    page = qMin(page, pages - 1);
    if (chapter == this->chapter && page == this->page)
        return false;

    this->chapter = chapter;
    this->page = page;

    return true;
}
