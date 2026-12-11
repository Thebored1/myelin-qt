// Regression: a PaperFetcher callback that opens a modal dialog (nested event
// loop) used to delete its QNetworkReply mid-signal and crash the app.
// Uses a local TCP server, so no internet is needed.
#include "paperfetch.h"

#include <QApplication>
#include <QMessageBox>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QTemporaryDir dir;

    // Serves an HTML "challenge page" for any request.
    QTcpServer server;
    server.listen(QHostAddress::LocalHost);
    QObject::connect(&server, &QTcpServer::newConnection, [&] {
        QTcpSocket *s = server.nextPendingConnection();
        QObject::connect(s, &QTcpSocket::readyRead, s, [s] {
            s->readAll();
            s->write("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 15\r\n"
                     "Connection: close\r\n\r\n<html>nope</html>");
            s->disconnectFromHost();
        });
    });

    // Dismiss dialogs like a user would.
    QTimer dismiss;
    QObject::connect(&dismiss, &QTimer::timeout, [] {
        for (QWidget *w : QApplication::topLevelWidgets())
            if (auto *box = qobject_cast<QMessageBox *>(w); box && box->isVisible()) box->accept();
    });
    dismiss.start(20);

    PaperFetcher fetcher;
    bool rejected = false;
    bool done = false;
    const QUrl url(QStringLiteral("http://127.0.0.1:%1/paper.pdf").arg(server.serverPort()));
    fetcher.downloadPdf(url, dir.filePath(QStringLiteral("x.pdf")), [&](bool ok, const QString &error) {
        rejected = !ok;
        QMessageBox::warning(nullptr, QStringLiteral("t"), error); // nested event loop
        done = true;
    });
    QTimer::singleShot(10000, &app, [&] { std::fprintf(stderr, "timeout\n"); app.exit(2); });
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] { if (done) QTimer::singleShot(200, &app, [&] { app.exit(0); }); });
    poll.start(10);
    const int rc = app.exec();
    if (rc != 0) return rc;
    if (!rejected) {
        std::fprintf(stderr, "HTML page was accepted as a PDF\n");
        return 1;
    }
    std::printf("ok: HTML rejected as non-PDF, dialog in callback did not crash\n");
    return 0;
}
