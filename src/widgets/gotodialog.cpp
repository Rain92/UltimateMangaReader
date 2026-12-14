#include "gotodialog.h"

#include <QKeyEvent>
#include <QStyle>

#include "sizes.h"
#include "ui_gotodialog.h"

GotoDialog::GotoDialog(QWidget *parent)
    : QDialog(parent, Qt::Dialog), selectedindex(0, 0), currentindex(0, 0), ui(new Ui::GotoDialog)
{
    ui->setupUi(this);
    setWindowFlags(Qt::Popup);
    // the numpad posts its keys to the focus widget of the window: the sheet itself, its buttons take no focus
    setFocusPolicy(Qt::StrongFocus);

    ui->labelTitle->setStyleSheet("font-size: 12pt; font-weight: bold");

    for (auto button :
         {ui->pushButtonChapterPrev, ui->pushButtonChapterNext, ui->pushButtonPagePrev, ui->pushButtonPageNext})
    {
        button->setFixedSize(SIZES.buttonSize * 1.3, SIZES.buttonSize);
        // holding it keeps stepping
        button->setAutoRepeat(true);
        button->setAutoRepeatDelay(500);
        button->setAutoRepeatInterval(150);
    }
    for (auto label : {ui->labelChapter, ui->labelPage})
        label->setFixedHeight(SIZES.buttonSize);
    for (auto label : {ui->labelChapterValue, ui->labelPageValue})
        label->setFixedSize(SIZES.buttonSize * 2.5, SIZES.buttonSize);
    for (auto label : {ui->labelChapterMax, ui->labelPageMax})
        label->setMinimumWidth(SIZES.buttonSize * 2.3);
    ui->labelChapterTitle->setFixedHeight(ui->labelChapterTitle->fontMetrics().height() + 2);
    ui->numpadWidget->setFixedHeight(SIZES.numpadHeight);
    ui->pushButtonCancel->setFixedSize(SIZES.buttonSize * 4, SIZES.buttonSize);
    ui->pushButtonGo->setFixedSize(SIZES.buttonSize * 4, SIZES.buttonSize);

    // a tap on a row makes it the one the numpad types into
    for (auto widget : {ui->labelChapter, ui->labelChapterValue, ui->labelChapterMax, ui->labelChapterTitle})
        widget->installEventFilter(this);
    for (auto widget : {ui->labelPage, ui->labelPageValue, ui->labelPageMax})
        widget->installEventFilter(this);

    connect(ui->pushButtonChapterPrev, &QPushButton::clicked, this, [this]() { step(ChapterRow, -1); });
    connect(ui->pushButtonChapterNext, &QPushButton::clicked, this, [this]() { step(ChapterRow, 1); });
    connect(ui->pushButtonPagePrev, &QPushButton::clicked, this, [this]() { step(PageRow, -1); });
    connect(ui->pushButtonPageNext, &QPushButton::clicked, this, [this]() { step(PageRow, 1); });
}

GotoDialog::~GotoDialog()
{
    delete ui;
}

void GotoDialog::setup(const ReadingProgress &progress)
{
    currentindex = MangaIndex(progress.index);
    selectedindex = MangaIndex(progress.index);
    numChapters = progress.numChapters;
    numPages = progress.numPages;
}

void GotoDialog::setManga(QSharedPointer<MangaInfo> manga)
{
    this->manga = manga;
}

void GotoDialog::open()
{
    // the rows start at the current position, typing replaces the page (the usual case)
    texts[ChapterRow] = QString::number(currentindex.chapter + 1);
    texts[PageRow] = QString::number(currentindex.page + 1);
    pageRowChapter = currentindex.chapter + 1;
    ui->labelNow->setText(QString::fromUtf8("now: chapter %1 · page %2")
                              .arg(currentindex.chapter + 1)
                              .arg(currentindex.page + 1));
    updateRow(ChapterRow);
    updateRow(PageRow);
    activate(PageRow);

    place();
    // the title is elided to the width the row got
    updateChapterTitle();

    QDialog::open();
    setFocus();
}

// The whole width of the screen, at its bottom.
void GotoDialog::place()
{
    auto screen = parentWidget()->window();
    layout()->activate();
    int width = screen->width();
    int height = sizeHint().height();
    auto bottomLeft = screen->mapToGlobal(QPoint(0, screen->height()));
    setGeometry(bottomLeft.x(), bottomLeft.y() - height, width, height);
    layout()->activate();
}

bool GotoDialog::eventFilter(QObject *obj, QEvent *event)
{
    if (event->type() == QEvent::MouseButtonPress)
    {
        bool chapter = obj == ui->labelChapter || obj == ui->labelChapterValue || obj == ui->labelChapterMax ||
                       obj == ui->labelChapterTitle;
        activate(chapter ? ChapterRow : PageRow);
    }

    return QDialog::eventFilter(obj, event);
}

void GotoDialog::keyPressEvent(QKeyEvent *event)
{
    int key = event->key();
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
        typeDigit(key - Qt::Key_0);
    else if (key == Qt::Key_Backspace)
        backspace();
    else if (key == Qt::Key_Enter || key == Qt::Key_Return)
        on_pushButtonGo_clicked();
    else
        QDialog::keyPressEvent(event);
}

void GotoDialog::activate(Row row)
{
    activeRow = row;
    replaceOnType = true;

    setActive(ui->labelChapter, row == ChapterRow);
    setActive(ui->labelChapterValue, row == ChapterRow);
    setActive(ui->labelPage, row == PageRow);
    setActive(ui->labelPageValue, row == PageRow);
}

void GotoDialog::setActive(QWidget *widget, bool active)
{
    if (widget->property("active").toBool() == active)
        return;
    widget->setProperty("active", active);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

void GotoDialog::typeDigit(int digit)
{
    QString next = replaceOnType ? QString() : texts[activeRow];
    // no leading zero
    if (next.isEmpty() && digit == 0)
        return;
    next += QString::number(digit);

    // a digit that would exceed the highest number is dropped, like the spin box rejected it
    int max = maximum(activeRow);
    if (next.toInt() > (max > 0 ? max : 999))
        return;

    texts[activeRow] = next;
    replaceOnType = false;
    if (activeRow == ChapterRow)
        chapterChanged();
    else
        updateRow(PageRow);
}

void GotoDialog::backspace()
{
    // the number of a tapped row is replaced as a whole
    if (replaceOnType)
        texts[activeRow].clear();
    else
        texts[activeRow].chop(1);
    replaceOnType = false;

    if (activeRow == ChapterRow)
        chapterChanged();
    else
        updateRow(PageRow);
}

void GotoDialog::step(Row row, int delta)
{
    activate(row);

    int max = maximum(row);
    int current = value(row);
    // an empty box steps to 1
    int next = current > 0 ? current + delta : 1;
    texts[row] = QString::number(qBound(1, next, max > 0 ? max : 999));

    if (row == ChapterRow)
        chapterChanged();
    else
        updateRow(PageRow);
}

// Another chapter starts at its first page, the current one at the current page.
void GotoDialog::chapterChanged()
{
    int chapter = value(ChapterRow);
    if (chapter != pageRowChapter)
    {
        pageRowChapter = chapter;
        texts[PageRow] = chapter == currentindex.chapter + 1 ? QString::number(currentindex.page + 1) : "1";
        updateRow(PageRow);
    }

    updateRow(ChapterRow);
    updateChapterTitle();
}

void GotoDialog::updateRow(Row row)
{
    valueLabel(row)->setText(texts[row]);

    int max = maximum(row);
    auto maxLabel = row == ChapterRow ? ui->labelChapterMax : ui->labelPageMax;
    maxLabel->setText(max > 0 ? QString("of %1").arg(max) : QString::fromUtf8("of –"));
}

void GotoDialog::updateChapterTitle()
{
    QString title;
    int chapter = value(ChapterRow);
    if (auto info = manga.toStrongRef(); info && chapter > 0 && chapter <= info->chapters.count())
        title = info->chapters.at(chapter - 1).chapterTitle;

    auto label = ui->labelChapterTitle;
    label->setText(label->fontMetrics().elidedText(title, Qt::ElideRight, label->width()));
}

int GotoDialog::value(Row row) const
{
    return texts[row].toInt();
}

int GotoDialog::maximum(Row row) const
{
    if (row == ChapterRow)
        return numChapters;

    int chapter = value(ChapterRow);
    if (chapter == currentindex.chapter + 1)
        return numPages;
    if (auto info = manga.toStrongRef(); info && chapter > 0 && chapter <= info->chapters.count())
    {
        const auto &c = info->chapters.at(chapter - 1);
        if (c.pagesLoaded)
            return c.pages.count();
    }
    return 0;
}

QLabel *GotoDialog::valueLabel(Row row) const
{
    return row == ChapterRow ? ui->labelChapterValue : ui->labelPageValue;
}

void GotoDialog::on_pushButtonGo_clicked()
{
    // an empty chapter box keeps the chapter, an empty page box means the first page; a page beyond the last
    // one of the chapter lands on the last one (the controller knows the count)
    int chapter = value(ChapterRow);
    selectedindex.chapter = chapter > 0 ? qMin(chapter, numChapters) - 1 : currentindex.chapter;
    selectedindex.page = qMax(1, value(PageRow)) - 1;
    accept();
}

void GotoDialog::on_pushButtonCancel_clicked()
{
    close();
}
