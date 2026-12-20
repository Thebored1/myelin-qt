#include "anchor.h"
#include "ocr.h"
#include "ocrindex.h"
#include "searchindex.h"
#include "paragraphindex.h"
#include "sourceblock.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTimer>
#include <algorithm>
#include <QDebug>

static QStringList shotFiles(const QString &dirPath)
{
    QDir dir(dirPath);
    QStringList names = dir.entryList({QStringLiteral("*.png"), QStringLiteral("*.jpg"),
                                       QStringLiteral("*.jpeg"), QStringLiteral("*.webp")},
                                      QDir::Files, QDir::Name);
    QStringList out;
    for (const QString &n : names) out.append(dir.filePath(n));
    return out;
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Myelin Notes"));
    QApplication::setOrganizationName(QStringLiteral("Myelin"));
    const QString mode = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QStringLiteral("index");
    const QString shotDir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                                     : QDir::homePath() + QStringLiteral("/Pictures/Screenshots");
    const QString root = QStringLiteral("/tmp/shot-eval");
    QDir().mkpath(root);
    QDir().mkpath(root + QStringLiteral("/data"));
    qputenv("XDG_DATA_HOME", (root + QStringLiteral("/data")).toUtf8());
    qputenv("XDG_CONFIG_HOME", (root + QStringLiteral("/config")).toUtf8());
    qputenv("XDG_CACHE_HOME", (root + QStringLiteral("/cache")).toUtf8());
    OcrCache::instance().setDatabasePath(root + QStringLiteral("/ocr.sqlite"));

    if (mode == QLatin1String("index")) {
        const QStringList files = shotFiles(shotDir);
        qInfo() << "files" << files.size();
        QElapsedTimer ocrTimer;
        ocrTimer.start();
        {
            OcrIndex ocr;
            int done = 0;
            QEventLoop loop;
            QObject::connect(&ocr, &OcrIndex::finished, [&](const QString &, const QByteArray &) {
                ++done;
                if (done % 25 == 0 || done == files.size()) {
                    qInfo() << "ocr" << done << "/" << files.size()
                            << "elapsed" << ocrTimer.elapsed() / 1000.0 << "s";
                }
                if (done >= files.size()) loop.quit();
            });
            for (const QString &path : files) ocr.request(path);
            QTimer timeout;
            timeout.setSingleShot(true);
            QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
            timeout.start(3600000);
            loop.exec();
            qInfo() << "OCR_DONE" << done << "in" << ocrTimer.elapsed() / 1000.0 << "s";
            if (done < files.size()) return 2;
        }
        QFile manifest(root + QStringLiteral("/ocr-manifest.tsv"));
        manifest.open(QIODevice::WriteOnly | QIODevice::Truncate);
        for (const QString &path : files) {
            const QByteArray sha = AnchorResolver::fileSha256(path);
            OcrPage page;
            const bool ok = OcrCache::instance().page(sha, 0, &page);
            const bool checked = OcrCache::instance().checked(sha, 0);
            QString text = ok ? page.text : QString();
            text.replace(QLatin1Char('\t'), QLatin1Char(' '));
            text.replace(QLatin1Char('\n'), QLatin1Char(' '));
            manifest.write(QFileInfo(path).fileName().toUtf8());
            manifest.write("\t");
            manifest.write(ok ? "1" : (checked ? "0" : "x"));
            manifest.write("\t");
            manifest.write(text.toUtf8());
            manifest.write("\n");
        }
        manifest.close();

        QElapsedTimer ftsTimer;
        ftsTimer.start();
        {
            SearchIndex index(root + QStringLiteral("/search.sqlite"));
            for (const QString &path : files) {
                index.indexSource(QStringLiteral("shot:") + QFileInfo(path).fileName(), path);
            }
            index.flush();
            qInfo() << "FTS_DONE in" << ftsTimer.elapsed() / 1000.0 << "s";
        }

        qputenv("MYELIN_DEV_PATHS", "1");
        qunsetenv("MYELIN_DISABLE_PARAGRAPH_INDEX");
        QElapsedTimer semTimer;
        semTimer.start();
        {
            ParagraphIndex paragraphs(root + QStringLiteral("/semantic.sqlite"), true);
            QString lastError;
            QObject::connect(&paragraphs, &ParagraphIndex::statusChanged,
                             [&](ParagraphStatus status, const QString &msg, int, int) {
                if (status == ParagraphStatus::Error) lastError = msg;
            });
            for (const QString &path : files) {
                paragraphs.indexSource(QStringLiteral("shot:") + QFileInfo(path).fileName(), path);
            }
            paragraphs.flush();
            qInfo() << "SEMANTIC_DONE in" << semTimer.elapsed() / 1000.0 << "s"
                    << "error" << lastError;
        }
        return 0;
    }

    if (mode == QLatin1String("queries")) {
        const QString queryFile = argc > 2 ? QString::fromLocal8Bit(argv[2])
                                            : root + QStringLiteral("/queries.tsv");
        SearchIndex index(root + QStringLiteral("/search.sqlite"));
        qputenv("MYELIN_DEV_PATHS", "1");
        qunsetenv("MYELIN_DISABLE_PARAGRAPH_INDEX");
        ParagraphIndex paragraphs(root + QStringLiteral("/semantic.sqlite"), true);
        QFile in(queryFile);
        if (!in.open(QIODevice::ReadOnly)) { qWarning() << "cannot open" << queryFile; return 2; }
        QFile out(root + QStringLiteral("/query-results.tsv"));
        out.open(QIODevice::WriteOnly | QIODevice::Truncate);
        while (!in.atEnd()) {
            const QString line = QString::fromUtf8(in.readLine()).trimmed();
            if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
            const QStringList cols = line.split(QLatin1Char('\t'));
            if (cols.size() < 4) continue;
            const QString id = cols.at(0), kind = cols.at(1), expected = cols.at(2), query = cols.at(3);
            const QVector<SearchIndex::Hit> fts = index.search(query, 10);
            QString semError;
            const QVector<ParagraphHit> sem = paragraphs.search(query, 10, &semError);
            out.write(QStringLiteral("Q\t%1\t%2\t%3\t%4\n").arg(id, kind, expected, query).toUtf8());
            int rank = 0;
            for (const SearchIndex::Hit &hit : fts) {
                if (hit.kind != SearchIndex::Hit::Page) continue;
                ++rank;
                // Structural check only: exact text slice and in-bounds non-empty boxes.
                QString validation = QStringLiteral("structural_fail");
                const QByteArray sha = AnchorResolver::fileSha256(hit.path);
                OcrPage page;
                if (OcrCache::instance().page(sha, hit.page, &page) && page.valid()) {
                    qsizetype at = page.text.indexOf(query, 0, Qt::CaseInsensitive);
                    qsizetype length = query.size();
                    if (at < 0) {
                        QStringList tokens = query.split(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}]+")),
                                                         Qt::SkipEmptyParts);
                        tokens.removeDuplicates();
                        std::stable_sort(tokens.begin(), tokens.end(), [](const QString &a, const QString &b) {
                            return a.size() > b.size();
                        });
                        for (const QString &token : tokens) {
                            if (token.size() < 2) continue;
                            at = page.text.indexOf(token, 0, Qt::CaseInsensitive);
                            if (at >= 0) { length = token.size(); break; }
                        }
                    }
                    if (at >= 0) {
                        const QVector<QRectF> boxes = page.boxesForRange(int(at), int(at + length));
                        const QRectF pageRect(QPointF(0, 0), page.pageSize);
                        bool ok = !boxes.isEmpty();
                        for (const QRectF &box : boxes) {
                            if (!pageRect.intersects(box) || box.width() <= 0) ok = false;
                        }
                        validation = ok ? QStringLiteral("structural_ok") : QStringLiteral("structural_fail");
                    } else {
                        validation = QStringLiteral("structural_fail");
                    }
                }
                out.write(QStringLiteral("F\t%1\t%2\t%3\t%4\n")
                              .arg(rank).arg(QFileInfo(hit.path).fileName())
                              .arg(QString::number(hit.rank, 'f', 3), validation).toUtf8());
                if (rank >= 10) break;
            }
            rank = 0;
            for (const ParagraphHit &hit : sem) {
                ++rank;
                // Structural check only: exact text slice and in-bounds non-empty boxes.
                QString validation = QStringLiteral("structural_fail");
                const QByteArray sha = AnchorResolver::fileSha256(hit.path);
                OcrPage page;
                if (OcrCache::instance().page(sha, hit.page, &page) && page.valid()) {
                    const QVector<QRectF> boxes = page.boxesForRange(hit.start, hit.end);
                    const QRectF pageRect(QPointF(0, 0), page.pageSize);
                    bool ok = page.text.mid(hit.start, hit.end - hit.start) == hit.text && !boxes.isEmpty();
                    for (const QRectF &box : boxes) {
                        if (!pageRect.intersects(box) || box.width() <= 0) ok = false;
                    }
                    validation = ok ? QStringLiteral("structural_ok") : QStringLiteral("structural_fail");
                }
                out.write(QStringLiteral("S\t%1\t%2\t%3\t%4\t%5\n")
                              .arg(rank).arg(QFileInfo(hit.path).fileName())
                              .arg(QString::number(hit.score, 'f', 3), validation,
                                   hit.ocrDerived ? QStringLiteral("ocr") : QStringLiteral("native"))
                              .toUtf8());
                if (rank >= 10) break;
            }
            out.write(QStringLiteral("E\t%1\t%2\n").arg(id, semError).toUtf8());
        }
        out.close();
        return 0;
    }
    return 1;
}
