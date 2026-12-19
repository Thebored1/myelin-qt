// OCR + image indexing tests: Tesseract is linked directly (no Python) and
// results are cached by source SHA + page + recipe, never stored as source
// bytes.

#include "anchor.h"
#include "ocr.h"
#include "ocrindex.h"
#include "searchindex.h"
#include "sourceblock.h"
#include "sourcepane.h"
#include "liquidview.h"
#include "imageview.h"
#include "pdfselectionview.h"
#include "mainwindow.h"
#include "documentstore.h"
#include "homewidgets.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFont>
#include <QImage>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfView>
#include <QPdfWriter>
#include <QPageSize>
#include <QFile>
#include <QDir>
#include <QJsonObject>
#include <QJsonDocument>
#include <QLineEdit>
#include <QListWidget>
#include <QStackedWidget>
#include <QTest>
#include <QTimer>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <cstdio>

static int failures = 0;

static void check(bool condition, const char *what)
{
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

static QImage textImage(const QString &text)
{
    QImage image(1600, 420, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter p(&image);
    p.setPen(Qt::black);
    QFont f(QStringLiteral("DejaVu Sans"));
    f.setPixelSize(58);
    p.setFont(f);
    p.drawText(QRect(70, 100, 1460, 220), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, text);
    p.end();
    return image;
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir sandbox;
    qputenv("XDG_DATA_HOME", sandbox.filePath(QStringLiteral("data")).toUtf8());
    qputenv("XDG_CONFIG_HOME", sandbox.filePath(QStringLiteral("config")).toUtf8());
    qputenv("XDG_CACHE_HOME", sandbox.filePath(QStringLiteral("cache")).toUtf8());
    qputenv("HOME", sandbox.filePath(QStringLiteral("home")).toUtf8());
    qputenv("MYELIN_DISABLE_PARAGRAPH_INDEX", "1");
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Myelin Notes"));
    QApplication::setOrganizationName(QStringLiteral("Myelin"));

    QString ocrError;
    const bool available = Ocr::available(&ocrError);
    check(available, qPrintable(QStringLiteral("Tesseract OCR is available: %1").arg(ocrError)));

    if (available) {
        OcrCache::instance().setDatabasePath(sandbox.filePath(QStringLiteral("ocr.sqlite")));
        const QImage image = textImage(QStringLiteral(
            "The quick brown fox jumps over the lazy dog. Geometry is searchable."));
        const OcrPage page = Ocr::recognize(image, QSizeF(image.width(), image.height()), 0);
        check(page.valid(), "Tesseract recognizes text from an image");
        check(page.text.contains(QStringLiteral("quick"), Qt::CaseInsensitive),
              "OCR page text contains the rendered word");
        check(!page.paragraphs.isEmpty() && !page.words.isEmpty(),
              "OCR page carries paragraphs and word boxes");
        bool wordOffsets = !page.words.isEmpty();
        for (const OcrWord &word : page.words) {
            if (word.start < 0 || word.end <= word.start || word.end > page.text.size()
                || page.text.mid(word.start, word.end - word.start) != word.text) {
                wordOffsets = false;
                break;
            }
        }
        check(wordOffsets, "OCR words index exact page-text offsets");
        const QVector<QRectF> boxes = page.boxesForRange(
            int(page.text.indexOf(QStringLiteral("quick"))), int(page.text.indexOf(QStringLiteral("quick"))) + 5);
        check(!boxes.isEmpty() && boxes.first().isValid(), "OCR hit boxes cover search offsets");

        const QString imagePath = sandbox.filePath(QStringLiteral("scan.png"));
        check(image.save(imagePath), "synthetic scan is writable");
        const QByteArray sha = AnchorResolver::fileSha256(imagePath);
        check(OcrCache::instance().storePage(sha, page), "OCR page can be stored in the cache");

        QString error;
        const QVector<SourceBlock> blocks = SourceBlockExtractor::extract(
            imagePath, sha, {}, &error);
        bool hasOcr = false;
        bool hasText = false;
        for (const SourceBlock &block : blocks) {
            if (block.recipe == QLatin1String("ocr")) {
                hasOcr = true;
                if (block.text.contains(QStringLiteral("geometry"), Qt::CaseInsensitive)) hasText = true;
                if (block.textEnd > 0
                    && page.text.mid(block.textStart, block.textEnd - block.textStart) != block.text) {
                    hasText = false;
                }
            }
        }
        check(hasOcr && hasText, "image extraction yields OCR blocks with page-local offsets");

        OcrPage cached;
        check(OcrCache::instance().page(sha, 0, &cached) && cached.text == page.text,
              "OCR page is cached by source SHA + recipe");

        SearchIndex index(sandbox.filePath(QStringLiteral("search.sqlite")));
        index.indexSource(QStringLiteral("doc-image"), imagePath);
        index.flush();
        const QVector<SearchIndex::Hit> hits = index.search(QStringLiteral("geometry"), 10);
        bool imageHit = false;
        for (const SearchIndex::Hit &hit : hits) {
            if (hit.kind == SearchIndex::Hit::Page && hit.path == imagePath && hit.page == 0) {
                imageHit = true;
            }
        }
        check(imageHit, "global FTS search finds OCR text in an image");
    }


    if (available) {
        OcrCache::instance().setDatabasePath(sandbox.filePath(QStringLiteral("ocr.sqlite")));
        // A scanned PDF (an image drawn into a PDF page): QtPdf has no text
        // layer, so OCR must supply both search text and Liquid blocks.
        const QString scanPdf = sandbox.filePath(QStringLiteral("scanned.pdf"));
        {
            QPdfWriter writer(scanPdf);
            writer.setResolution(72);
            writer.setPageSize(QPageSize(QPageSize::A4));
            QPainter p(&writer);
            const QImage scan = textImage(QStringLiteral(
                "Scanned geometry page with unique ocrword and searchable prose."));
            p.drawImage(QRectF(40, 90, 515, 135), scan);
            p.end();
        }
        {
            QPdfDocument doc;
            check(doc.load(scanPdf) == QPdfDocument::Error::None, "scanned PDF fixture loads");
            check(doc.pageCount() == 1, "scanned PDF has one page");
            check(Ocr::needsOcr(doc.getAllText(0).text()), "scanned PDF has no usable text layer");
            const QByteArray sha = AnchorResolver::fileSha256(scanPdf);
            QString error;
            {
                OcrIndex ocr;
                bool done = false;
                QObject::connect(&ocr, &OcrIndex::finished,
                                 [&](const QString &path, const QByteArray &) {
                    if (path == scanPdf) done = true;
                });
                ocr.request(scanPdf);
                QElapsedTimer waitTimer;
                waitTimer.start();
                while (!done && waitTimer.elapsed() < 15000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(5);
                }
                check(done, "background OCR finishes a scanned PDF");
                OcrPage cached;
                check(OcrCache::instance().page(sha, 0, &cached) && cached.valid(),
                      "background OCR stores the scanned page by source hash");
            }
            const QVector<SourceBlock> blocks = SourceBlockExtractor::extract(
                scanPdf, sha, {}, &error);
            bool hasOcrBlock = false;
            bool hasWord = false;
            for (const SourceBlock &block : blocks) {
                if (block.recipe == QLatin1String("ocr")) {
                    hasOcrBlock = true;
                    if (block.text.contains(QStringLiteral("ocrword"), Qt::CaseInsensitive)) {
                        hasWord = true;
                    }
                }
            }
            check(hasOcrBlock && hasWord, "scanned PDF extracts OCR text blocks");

            SearchIndex index(sandbox.filePath(QStringLiteral("scan-search.sqlite")));
            index.indexSource(QStringLiteral("doc-scan"), scanPdf);
            index.flush();
            const QVector<SearchIndex::Hit> hits = index.search(QStringLiteral("ocrword"), 10);
            bool pageHit = false;
            for (const SearchIndex::Hit &hit : hits) {
                if (hit.kind == SearchIndex::Hit::Page && hit.path == scanPdf && hit.page == 0) {
                    pageHit = true;
                }
            }
            check(pageHit, "global search finds OCR text in a scanned PDF");

            SourceBlockStore store(sandbox.filePath(QStringLiteral("scan-blocks.sqlite")));
            check(store.open(&error), "scanned PDF block store opens");
            check(store.ingestAll(sha, blocks,
                                  {{QStringLiteral("text"), SourceBlockRules::kTextRecipeVersion},
                                   {QStringLiteral("visual"), SourceBlockRules::kVisualRecipeVersion},
                                   {QStringLiteral("ocr"), SourceBlockRules::kOcrRecipeVersion}},
                                  &error),
                  "OCR blocks ingest into block store");
            bool activeOcr = false;
            for (const SourceBlock &block : store.activeAll(sha)) {
                if (block.recipe == QLatin1String("ocr")) activeOcr = true;
            }
            check(activeOcr, "OCR blocks become active in the shared block store");
        }
        // Scanned PDF in the real SourcePane: Ctrl+F finds the OCR term,
        // highlights OCR boxes, and Liquid reflows OCR blocks.
        {
            SourcePane pane;
            pane.resize(900, 700);
            pane.show();
            pane.loadNoteDocuments({scanPdf}, false);
            int found = -1;
            bool searching = false;
            QObject::connect(&pane, &SourcePane::findCount,
                             [&](int, int total, bool more) { found = total; searching = more; });
            pane.find(QStringLiteral("ocrword"), 0);
            QElapsedTimer timer;
            timer.start();
            while ((searching || found < 0) && timer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            check(found > 0, "Ctrl+F finds OCR text in a scanned PDF");
            PdfSelectionView *pdfView = nullptr;
            for (QPdfView *view : pane.findChildren<QPdfView *>()) {
                pdfView = dynamic_cast<PdfSelectionView *>(view);
                if (pdfView) break;
            }
            check(pdfView != nullptr && pdfView->hasOcrHighlight(),
                  "OCR search hit highlights boxes on the PDF page");
            pane.setLiquidMode(true);
            LiquidView *liquid = pane.findChild<LiquidView *>();
            timer.restart();
            while (liquid && liquid->blocks().isEmpty() && timer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            bool liquidOcr = false;
            if (liquid) {
                for (const SourceBlock &block : liquid->blocks()) {
                    if (block.recipe == QLatin1String("ocr")) liquidOcr = true;
                }
            }
            check(liquidOcr, "Liquid mode has OCR blocks for the scanned PDF");
        }
        // Standalone image as a first-class medium: viewer, OCR, Liquid.
        {
            const QString imagePath = sandbox.filePath(QStringLiteral("standalone.png"));
            const QImage image = textImage(QStringLiteral(
                "Standalone image with unique imageword and fuzzy prose."));
            check(image.save(imagePath), "standalone image fixture is writable");
            const QByteArray imageSha = AnchorResolver::fileSha256(imagePath);
            {
                OcrIndex ocr;
                bool done = false;
                QObject::connect(&ocr, &OcrIndex::finished,
                                 [&](const QString &path, const QByteArray &) {
                    if (path == imagePath) done = true;
                });
                ocr.request(imagePath);
                QElapsedTimer waitTimer;
                waitTimer.start();
                while (!done && waitTimer.elapsed() < 15000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(5);
                }
                OcrPage cached;
                check(done && OcrCache::instance().page(imageSha, 0, &cached) && cached.valid(),
                      "background OCR indexes a standalone image");
            }
            SourcePane pane;
            pane.resize(700, 600);
            pane.show();
            pane.loadNoteDocuments({imagePath}, false);
            ImageSourceView *imageView = pane.findChild<ImageSourceView *>();
            check(imageView != nullptr && !imageView->image().isNull(),
                  "standalone image opens in the image reader");
            int found = -1;
            bool searching = false;
            QObject::connect(&pane, &SourcePane::findCount,
                             [&](int, int total, bool more) { found = total; searching = more; });
            pane.find(QStringLiteral("imageword"), 0);
            QElapsedTimer timer;
            timer.start();
            while ((searching || found < 0) && timer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            check(found > 0, "Ctrl+F finds OCR text in a standalone image");
            pane.setLiquidMode(true);
            LiquidView *liquid = pane.findChild<LiquidView *>();
            timer.restart();
            while (liquid && liquid->blocks().isEmpty() && timer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            bool imageLiquid = false;
            if (liquid) {
                for (const SourceBlock &block : liquid->blocks()) {
                    if (block.recipe == QLatin1String("ocr")
                        && block.text.contains(QStringLiteral("imageword"), Qt::CaseInsensitive)) {
                        imageLiquid = true;
                    }
                }
            }
            check(imageLiquid, "image Liquid mode reflows OCR paragraph blocks");
        }
        // Home global search: a standalone image imported as a Document is
        // indexed by OCR and shown in Home's search results.
        {
            const QString imagePath = sandbox.filePath(QStringLiteral("home-ocr.png"));
            const QImage image = textImage(QStringLiteral(
                "Homepage OCR media search with unique homeword phrase."));
            check(image.save(imagePath), "home search image fixture is writable");
            DocumentStore documents;
            const SourceDocument created = documents.createFromFile(imagePath);
            check(!created.id.isEmpty(), "standalone image becomes a Document");
            OcrCache::instance().setDatabasePath(sandbox.filePath(QStringLiteral("ocr.sqlite")));
            MainWindow window;
            window.resize(1100, 760);
            window.show();
            // Wait for background OCR + FTS indexing to produce the page hit.
            const QByteArray sha = AnchorResolver::fileSha256(created.path);
            QElapsedTimer timer;
            timer.start();
            OcrPage page;
            while (!OcrCache::instance().page(sha, 0, &page) && timer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(10);
            }
            QLineEdit *search = nullptr;
            for (QLineEdit *line : window.findChildren<QLineEdit *>()) {
                if (line->placeholderText() == QStringLiteral("Search all media…")) {
                    search = line;
                    break;
                }
            }
            check(search != nullptr, "Home exposes the global search field");
            QListWidget *resultsWidget = window.findChild<QListWidget *>(
                QStringLiteral("HomeSearchResults"));
            HomeSearchList *results = static_cast<HomeSearchList *>(resultsWidget);
            check(results != nullptr, "Home exposes global media search results");
            if (search && results) {
                // Let the search index worker finish writing the OCR page.
                QApplication::processEvents();
                timer.restart();
                while (timer.elapsed() < 1500) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(10);
                }
                search->setText(QStringLiteral("homeword"));
                bool populated = false;
                timer.restart();
                while (!populated && timer.elapsed() < 8000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(10);
                    populated = results->count() > 0;
                }
                check(populated, "Home global search finds OCR text in imported media");
                bool hasPath = false;
                for (int i = 0; i < results->count(); ++i) {
                    if (results->item(i)->data(HomeSearch::PathRole).toString() == created.path
                        || results->item(i)->data(HomeSearch::WorkIdRole).toString() == created.id) {
                        hasPath = true;
                    }
                }
                check(hasPath, "Home search result points at the standalone image document");
                if (hasPath && results->count() > 0) {
                    const QRect rect = results->visualItemRect(results->item(0));
                    QTest::mouseClick(results->viewport(), Qt::LeftButton, {}, rect.center());
                    QApplication::processEvents(QEventLoop::AllEvents, 50);
                    SourcePane *pane = window.findChild<SourcePane *>();
                    check(pane != nullptr && pane->documents().contains(created.path),
                          "activating a Home search hit opens the image document");
                }
            }
        }
    }

    if (failures == 0) std::printf("ocr tests ok\n");
    else std::printf("ocr tests failed (%d failures)\n", failures);
    return failures == 0 ? 0 : 1;
}
