#include "mainwindow.h"

#include "theme.h"

#include <QApplication>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Myelin Notes"));
    QApplication::setOrganizationName(QStringLiteral("Myelin"));
    QApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    Theme::apply(app);

    MainWindow window;
    // Update/relaunch from the agent: show in the taskbar without taking
    // focus or covering whatever the user is doing.
    if (app.arguments().contains(QStringLiteral("--minimized"))) {
        window.setAttribute(Qt::WA_ShowWithoutActivating);
        window.showMinimized();
    } else {
        window.show();
    }

    return app.exec();
}