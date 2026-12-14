#pragma once

#include <QDialog>
#include <QLabel>
#include <QPushButton>

#include "mangaindex.h"
#include "mangainfo.h"
#include "readingprogress.h"

namespace Ui
{
class GotoDialog;
}

// A sheet at the bottom of the screen: a chapter row and a page row, each a number box between a previous and a
// next button, the numpad types into the active row, Go jumps to the chapter and page as shown.
class GotoDialog : public QDialog
{
    Q_OBJECT

public:
    explicit GotoDialog(QWidget *parent = nullptr);
    ~GotoDialog();

    void open() override;

    // The current position, the rows start from it.
    void setup(const ReadingProgress &progress);
    // The manga of the position: the titles and the page counts of its chapters.
    void setManga(QSharedPointer<MangaInfo> manga);

    MangaIndex selectedindex;
    MangaIndex currentindex;

protected:
    bool eventFilter(QObject *obj, QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private slots:
    void on_pushButtonGo_clicked();
    void on_pushButtonCancel_clicked();

private:
    enum Row
    {
        ChapterRow = 0,
        PageRow = 1
    };

    void place();
    void activate(Row row);
    void typeDigit(int digit);
    void backspace();
    void step(Row row, int delta);
    void chapterChanged();
    void updateRow(Row row);
    void updateChapterTitle();
    // the number in the box, 0 when it's empty
    int value(Row row) const;
    // the highest number of the row, 0 when it isn't known (the pages of a chapter that wasn't opened yet)
    int maximum(Row row) const;
    QLabel *valueLabel(Row row) const;
    static void setActive(QWidget *widget, bool active);

    Ui::GotoDialog *ui;
    QWeakPointer<MangaInfo> manga;
    int numChapters = 0;
    int numPages = 0;
    // the digits in the boxes
    QString texts[2];
    Row activeRow = PageRow;
    // the next typed digit replaces the number of the active row (the row was tapped, or the sheet just opened)
    bool replaceOnType = true;
    // the chapter the page row was set up for: another one resets it
    int pageRowChapter = 0;
};
