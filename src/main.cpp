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
    window.show();

    return app.exec();
}