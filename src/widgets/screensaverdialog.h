#pragma once

#include <QDialog>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QLayout>

#include "enums.h"
#include "staticsettings.h"

namespace Ui
{
class ScreensaverDialog;
}

class ScreensaverDialog : public QDialog
{
    Q_OBJECT
public:
    explicit ScreensaverDialog(QWidget *parent);
    ~ScreensaverDialog();

    void showRandomScreensaver();

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *) override;

private:
    Ui::ScreensaverDialog *ui;
    QImage image;
};
