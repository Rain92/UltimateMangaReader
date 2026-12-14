#include <QApplication>
#include <QtCore>

#include "mainwidget.h"
#include "perftimer.h"
#include "stacktrace.h"

int main(int argc, char *argv[])
{
    registerBacktraceHandlers();

    // the log (log.txt on the Kobo) with the time of each line; QT_MESSAGE_PATTERN overrides it (e.g. the perf runs)
    qSetMessagePattern("%{time MM-dd hh:mm:ss.zzz} %{message}");

    QApplication app(argc, argv);

    PerfTimer startup("startup");

    MainWidget mainwidget;
    startup.lap("main widget");

    // after the widgets are created: applying it first makes creating them more than twice as slow
    QApplication::setStyle("windows");
    QFile stylesheetFile(":/eink.qss");
    if (stylesheetFile.open(QFile::ReadOnly))
        mainwidget.setStyleSheet(QString::fromUtf8(stylesheetFile.readAll()));
    else
        qDebug() << "Can't load the stylesheet";
    startup.lap("style");

    mainwidget.show();
    startup.lap("show");

    startStallWatchdog(&app);
    QTimer::singleShot(0, &app, [&startup]() { startup.lap("first events"); });

    return app.exec();
}
