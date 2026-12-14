#include "screensaverdialog.h"

#include <QPainter>

#include "imageprocessingnative.h"
#include "ui_screensaverdialog.h"
#include "widgetutils.h"

ScreensaverDialog::ScreensaverDialog(QWidget* parent) : QDialog(parent), ui(new Ui::ScreensaverDialog)
{
    ui->setupUi(this);
    setWindowFlags(Qt::Popup);
}
ScreensaverDialog::~ScreensaverDialog()
{
    delete ui;
}

bool ScreensaverDialog::event(QEvent* event)
{
    if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease)
        parent()->event(event);
    return QWidget::event(event);
}

void ScreensaverDialog::showRandomScreensaver()
{
    this->setGeometry(static_cast<QWidget*>(this->parent())->geometry());

    QDir dir(CONF.screensaverDir);

    if (!dir.exists())
        return;

    auto files = dir.entryList({"*.jpg", "*.png"});

    if (files.count() > 0)
    {
        int i = QRandomGenerator::global()->generate() % files.count();

        auto fp = CONF.screensaverDir + files[i];

        QFile file(fp);
        if (file.open(QIODevice::ReadOnly))
        {
            // rendered for the screen's pixels, like the pages
            const qreal ratio = windowPixelRatio();
            const QSize device(qRound(width() * ratio), qRound(height() * ratio));
            image = processImageN(file.readAll(), device, DoublePageNoRotation, false, false);
            update();
        }
        else
        {
            qDebug() << "Can't open screensaver" << fp;
        }
    }

    // not open(): as a popup it gets all input anyway, and a window modal dialog whose modality is reset while it's
    // shown (open() again in the middle of its close) blocks the app's input for good once it's hidden
    show();
}

void ScreensaverDialog::paintEvent(QPaintEvent*)
{
    QPainter painter(this);

    // placed in device pixels, the image is blitted instead of resampled (see MangaImageWidget::paintEvent())
    const qreal ratio = painter.device()->devicePixelRatioF();
    const QSize device(qRound(width() * ratio), qRound(height() * ratio));
    painter.setWorldTransform(QTransform::fromScale(1.0 / ratio, 1.0 / ratio));

    painter.fillRect(QRect(QPoint(0, 0), device), Qt::black);
    if (!image.isNull())
        painter.drawImage(QPoint(device.width() - image.width(), device.height() - image.height()) / 2,
                          image);
}
