#include "mainwindow.h"

#include "theme.h"

#include <QApplication>

#ifdef Q_OS_LINUX
#include <unistd.h>
#endif

int main(int argc, char *argv[])
{
    // Tesseract's LSTM uses OpenMP internally. libgomp reads its thread
    // limits before main(), so re-exec once with the limits set to keep OCR
    // on one background core (typing/scrolling/PDF rendering keep the rest).
    if (qEnvironmentVariable("MYELIN_OCR_THREADS_SET") != QLatin1String("1")) {
        qputenv("OMP_NUM_THREADS", "1");
        qputenv("OMP_THREAD_LIMIT", "1");
        qputenv("MYELIN_OCR_THREADS_SET", "1");
#ifdef Q_OS_LINUX
        char self[4096];
        const ssize_t length = readlink("/proc/self/exe", self, sizeof(self) - 1);
        if (length > 0) {
            self[length] = '\0';
            execv(self, argv);
        }
#endif
    }
    // Keep file dialogs in the app's dark palette instead of jumping to the
    // desktop's light native dialog theme.
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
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