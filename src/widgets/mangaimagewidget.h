#pragma once

#include <QFrame>
#include <QImage>
#include <QSharedPointer>

class MangaImageWidget : public QFrame
{
    Q_OBJECT

public:
    explicit MangaImageWidget(QWidget *parent);

    void setImage(QSharedPointer<QImage> img);
    void clearImage();
    void showErrorImage();
    void setVOffset(int y);
    // The last touch (or the one that goes on) moved the page, a tall one.
    bool hasScrolled() const { return scrolled; }

protected:
    virtual void paintEvent(QPaintEvent *) override;
    virtual void mousePressEvent(QMouseEvent *event) override;
    virtual void mouseReleaseEvent(QMouseEvent *event) override;
    virtual void mouseMoveEvent(QMouseEvent *event) override;

private:
    QSize displaySize(const QImage &img, QSize deviceSize, bool *tall = nullptr) const;
    QSize deviceSize() const;

    int lastY;
    int vOffset;
    // the last touch moved the page (a tall one), its refreshes were fast ones
    bool scrolled;
    bool showError;
    QSharedPointer<QImage> image;
    QSharedPointer<QImage> errorImage;
};
