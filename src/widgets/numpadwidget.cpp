#include "numpadwidget.h"

#include "ui_numpadwidget.h"

NumpadWidget::NumpadWidget(QWidget *parent) : QWidget(parent), ui(new Ui::NumpadWidget)
{
    ui->setupUi(this);

    setupButtons();
}

NumpadWidget::~NumpadWidget()
{
    delete ui;
}

void NumpadWidget::setupButtons()
{
    const auto buttons = ui->buttonGroupAllButtons->buttons();
    for (QAbstractButton *btn : buttons)
    {
        if (btn->text() == "<-")
        {
            btn->setProperty("key", Qt::Key_Backspace);
            QIcon icon = QIcon(
                QPixmap(":/images/icons/backspace.png").scaledToHeight(SIZES.buttonSize, Qt::SmoothTransformation));
            btn->setIconSize(QSize(SIZES.buttonSize * 0.5, SIZES.buttonSize * 0.5));
            btn->setIcon(icon);
            btn->setText("");
        }
        else
            btn->setProperty("key", Qt::Key_0 + btn->text().trimmed().toInt());

        btn->setFocusPolicy(Qt::NoFocus);
        btn->setFixedHeight(SIZES.buttonSize);
        // the 0 spans two columns
        const int keyWidth = SIZES.buttonSize * 2;
        btn->setFixedWidth(btn == ui->pushButton0 ? keyWidth * 2 + ui->gridLayout->spacing() : keyWidth);
    }

    QObject::connect(ui->buttonGroupAllButtons, &QButtonGroup::buttonPressed, this,
                     &NumpadWidget::numButtonPressed);
}

void NumpadWidget::numButtonPressed(QAbstractButton *button)
{
    Qt::Key key = (Qt::Key)button->property("key").toInt();

    QString repr = QKeySequence(key).toString();

    // The focus widget of the numpad's window: the application's focus widget is only set while the window
    // is the active one, which a dialog that is shown again isn't always (the key events went nowhere then).
    QWidget *target = window()->focusWidget();
    if (!target)
        target = qApp->focusWidget();
    if (!target)
        return;

    QKeyEvent *pressEvent = new QKeyEvent(QEvent::KeyPress, key, Qt::NoModifier, repr);
    QKeyEvent *releaseEvent = new QKeyEvent(QEvent::KeyRelease, key, Qt::NoModifier, repr);
    qApp->postEvent(target, pressEvent);
    qApp->postEvent(target, releaseEvent);
}
