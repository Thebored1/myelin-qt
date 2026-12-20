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
#include <memory>
#ifdef Q_OS_LINUX
#include <sys/stat.h>
#include <fcntl.h>
#endif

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

static QImage darkScreenshotImage(const QString &text)
{
    QImage image(1500, 560, QImage::Format_RGB32);
    image.fill(QColor(28, 31, 36));
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    // A dark-mode chat/code style bubble and cursor.
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(48, 55, 66));
    p.drawRoundedRect(QRect(45, 40, 1410, 300), 22, 22);
    p.setBrush(QColor(71, 121, 186));
    p.drawRoundedRect(QRect(45, 390, 780, 120), 22, 22);
    p.setPen(QColor(226, 230, 238));
    QFont f(QStringLiteral("DejaVu Sans"));
    f.setPixelSize(52);
    p.setFont(f);
    p.drawText(QRect(90, 85, 1310, 210), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap,
               text);
    p.setPen(QColor(240, 244, 250));
    p.drawText(QRect(85, 415, 700, 70), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("darkmode screenshot"));
    p.end();
    return image;
}

static QImage tallTextImage(const QString &text)
{
    QImage image(1600, 1400, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter p(&image);
    p.setPen(Qt::black);
    QFont f(QStringLiteral("DejaVu Sans"));
    f.setPixelSize(64);
    p.setFont(f);
    p.drawText(QRect(80, 180, 1440, 1000), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, text);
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


    if (available) {
        // Dark-mode screenshots / code windows are primary media: OCR must
        // not reject them by appearance before recognition.
        {
            const QImage dark = darkScreenshotImage(
                QStringLiteral("Dark mode chat mentions zephyrquill and a colour palette."));
            const OcrPage darkPage = Ocr::recognize(
                dark, QSizeF(dark.width(), dark.height()), 0);
            check(darkPage.status == OcrStatus::Recognized && darkPage.valid(),
                  "dark-mode screenshot is not gated out before OCR");
            check(darkPage.text.contains(QStringLiteral("zephyrquill"), Qt::CaseInsensitive),
                  "OCR reads text from a dark screenshot");
            const QString darkPath = sandbox.filePath(QStringLiteral("dark-chat.png"));
            check(dark.save(darkPath), "dark screenshot fixture is writable");
            const QByteArray darkSha = AnchorResolver::fileSha256(darkPath);
            OcrIndex darkOcr;
            bool darkDone = false;
            QObject::connect(&darkOcr, &OcrIndex::finished,
                             [&](const QString &path, const QByteArray &) {
                if (path == darkPath) darkDone = true;
            });
            darkOcr.request(darkPath);
            QElapsedTimer darkTimer;
            darkTimer.start();
            while (!darkDone && darkTimer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            OcrPage cachedDark;
            check(darkDone && OcrCache::instance().page(darkSha, 0, &cachedDark)
                      && cachedDark.text.contains(QStringLiteral("zephyrquill"),
                                                  Qt::CaseInsensitive),
                  "dark screenshot is OCR-indexed in the background");
            SearchIndex darkIndex(sandbox.filePath(QStringLiteral("dark-search.sqlite")));
            darkIndex.indexSource(QStringLiteral("dark-doc"), darkPath);
            darkIndex.flush();
            bool darkHit = false;
            for (const SearchIndex::Hit &hit : darkIndex.search(QStringLiteral("zephyrquill"), 5)) {
                if (hit.kind == SearchIndex::Hit::Page && hit.path == darkPath) darkHit = true;
            }
            check(darkHit, "global search finds dark screenshot text");
        }

        // Cancellation and failure are not completed empty classifications;
        // never cache a poisoned skip marker for them.
        {
            const QImage dark = darkScreenshotImage(QStringLiteral("Cancellation probe text."));
            const OcrPage cancelled = Ocr::recognize(
                dark, QSizeF(dark.width(), dark.height()), 0, [] { return true; });
            check(cancelled.status == OcrStatus::Cancelled && !cancelled.completed()
                      && !cancelled.valid(),
                  "cancelled recognition is not a completed empty classification");
            const QString corruptPath = sandbox.filePath(QStringLiteral("corrupt-image.png"));
            QFile corrupt(corruptPath);
            check(corrupt.open(QIODevice::WriteOnly), "corrupt image fixture is writable");
            corrupt.write("not an image");
            corrupt.close();
            const QByteArray corruptSha = AnchorResolver::fileSha256(corruptPath);
            QString corruptError;
            const OcrPage failed = OcrCache::instance().ensureImagePage(
                corruptPath, corruptSha, &corruptError);
            check(failed.status == OcrStatus::Failed
                      && !OcrCache::instance().checked(corruptSha, 0),
                  "failed OCR writes no skip marker into the cache");

            // Cancel a real background OCR job between progress and completion:
            // the worker must leave no checked/skip marker for a later retry.
            QImage dense(2400, 2400, QImage::Format_RGB32);
            dense.fill(Qt::white);
            {
                QPainter p(&dense);
                p.setPen(Qt::black);
                QFont f(QStringLiteral("DejaVu Sans"));
                f.setPixelSize(32);
                p.setFont(f);
                for (int line = 0; line < 55; ++line) {
                    p.drawText(QRect(40, 30 + line * 42, 2320, 40),
                               Qt::AlignLeft | Qt::AlignVCenter,
                               QStringLiteral("Cancellation dense page line %1 with prose words "
                                              "for recognition timing.").arg(line));
                }
            }
            const QString cancelPath = sandbox.filePath(QStringLiteral("cancel-dense.png"));
            check(dense.save(cancelPath), "dense cancellation fixture is writable");
            const QByteArray cancelSha = AnchorResolver::fileSha256(cancelPath);
            bool progressSeen = false;
            {
                std::unique_ptr<OcrIndex> ocr(new OcrIndex);
                QObject::connect(ocr.get(), &OcrIndex::progress,
                                 [&](const QString &path, int, int) {
                    if (path == cancelPath) progressSeen = true;
                });
                ocr->request(cancelPath);
                QElapsedTimer cancelTimer;
                cancelTimer.start();
                while (!progressSeen && cancelTimer.elapsed() < 5000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 5);
                    QThread::msleep(1);
                }
                ocr.reset(); // stop + cancel recognition, wait cooperatively
            }
            OcrPage cancelPage;
            check(progressSeen && !OcrCache::instance().checked(cancelSha, 0)
                      && !OcrCache::instance().page(cancelSha, 0, &cancelPage),
                  "cancelled OCR job writes no checked/skip marker into the cache");
        }

        // Recipe identity includes the traineddata bytes and preprocessing /
        // orientation identity; changing them invalidates cached pages.
        {
            const QString baseRecipe = Ocr::recipe();
            check(baseRecipe.contains(QStringLiteral("data="))
                      && baseRecipe.contains(QStringLiteral("pre="))
                      && baseRecipe.contains(QStringLiteral("orient=")),
                  "OCR recipe records traineddata hash and preprocessing/orientation");
            const QString systemTess = Ocr::tessdataPath();
            const QString sourceData = systemTess + QStringLiteral("/eng.traineddata");
            const QString alternateData = systemTess + QStringLiteral("/osd.traineddata");
            QTemporaryDir tessDir;
            const QString copyData = tessDir.filePath(QStringLiteral("eng.traineddata"));
            check(QFile::copy(sourceData, copyData), "traineddata copy is writable");
            const QByteArray savedPrefix = qgetenv("MYELIN_TESSDATA_PREFIX");
            qputenv("MYELIN_TESSDATA_PREFIX", tessDir.path().toUtf8());
            check(Ocr::recipe() == baseRecipe,
                  "identical traineddata bytes keep the same OCR recipe");
            const QByteArray recipeSha(32, 'R');
            OcrPage recipePage = Ocr::recognize(
                darkScreenshotImage(QStringLiteral("Recipe cache probe text.")),
                QSizeF(1500, 560), 0);
            recipePage.page = 0;
            check(OcrCache::instance().storePage(recipeSha, recipePage),
                  "recipe test page is cached");
            // Replace one byte while preserving size and mtime exactly: the
            // digest must still change (no metadata-based memoization).
            {
                QFileInfo beforeInfo(copyData);
                const qint64 beforeSize = beforeInfo.size();
                const qint64 beforeMtime = beforeInfo.lastModified().toMSecsSinceEpoch();
#ifdef Q_OS_LINUX
                struct stat st {};
                stat(QFile::encodeName(copyData).constData(), &st);
#endif
                QFile mutate(copyData);
                check(mutate.open(QIODevice::ReadWrite), "traineddata copy opens for same-meta edit");
                mutate.seek(100);
                const char oldByte = mutate.read(1).at(0);
                mutate.seek(100);
                mutate.write(QByteArray(1, char(uchar(oldByte) ^ 0x5A)));
                mutate.close();
#ifdef Q_OS_LINUX
                const struct timespec times[2] = {st.st_atim, st.st_mtim};
                utimensat(AT_FDCWD, QFile::encodeName(copyData).constData(), times, 0);
#endif
                const QFileInfo afterInfo(copyData);
                check(afterInfo.size() == beforeSize
                          && afterInfo.lastModified().toMSecsSinceEpoch() == beforeMtime,
                      "traineddata replacement preserves size and mtime");
            }
            const QString changedRecipe = Ocr::recipe();
            check(changedRecipe != baseRecipe,
                  "same-metadata traineddata byte change changes the OCR recipe");
            OcrPage afterChange;
            check(!OcrCache::instance().page(recipeSha, 0, &afterChange),
                  "traineddata change invalidates cached OCR lookup");
            QFile::remove(copyData);
            check(QFile::copy(sourceData, copyData), "traineddata copy restores");
            check(Ocr::recipe() == baseRecipe,
                  "restoring traineddata restores the recipe identity");
            check(OcrCache::instance().page(recipeSha, 0, &afterChange),
                  "old cached page is readable again for identical bytes");

            // The loaded Tesseract engine must follow the digest as well, not
            // just the cache key: replace with a different model and verify
            // the old model is no longer used, then restore and recognize.
            const QImage reloadImage = textImage(QStringLiteral(
                "Engine reloadword verification phrase for Tesseract."));
            const OcrPage engineBefore = Ocr::recognize(
                reloadImage, QSizeF(reloadImage.width(), reloadImage.height()), 0);
            check(engineBefore.valid()
                      && engineBefore.text.contains(QStringLiteral("reloadword"),
                                                    Qt::CaseInsensitive),
                  "engine recognizes with the original traineddata");
            QFile::remove(copyData);
            check(QFile::copy(alternateData, copyData),
                  "alternate traineddata replaces the language file");
            const OcrPage engineReplaced = Ocr::recognize(
                reloadImage, QSizeF(reloadImage.width(), reloadImage.height()), 0);
            check(engineReplaced.recipe != engineBefore.recipe
                      && !(engineReplaced.valid()
                           && engineReplaced.text.contains(QStringLiteral("reloadword"),
                                                           Qt::CaseInsensitive)),
                  "engine reinitializes after traineddata digest changes");
            QFile::remove(copyData);
            check(QFile::copy(sourceData, copyData), "original traineddata restores");
            const OcrPage engineRestored = Ocr::recognize(
                reloadImage, QSizeF(reloadImage.width(), reloadImage.height()), 0);
            check(engineRestored.recipe == engineBefore.recipe && engineRestored.valid()
                      && engineRestored.text.contains(QStringLiteral("reloadword"),
                                                      Qt::CaseInsensitive),
                  "engine reinitializes when the original traineddata returns");

            qputenv("MYELIN_OCR_LANG", "osd");
            check(Ocr::recipe() != baseRecipe, "language changes invalidate the OCR recipe");
            qunsetenv("MYELIN_OCR_LANG");
            if (savedPrefix.isNull()) qunsetenv("MYELIN_TESSDATA_PREFIX");
            else qputenv("MYELIN_TESSDATA_PREFIX", savedPrefix);
        }

        // Mixed PDF: native header/footer text over the old 24-char threshold
        // but a large scanned image body. Geometry-aware classification must
        // OCR it, index the body, and never treat OCR text as an ordinary
        // native verified anchor.
        {
            const QString mixedPdf = sandbox.filePath(QStringLiteral("mixed-scan.pdf"));
            const QString nativeToken = QStringLiteral("NVHDR7391");
            QString nativeHeader = nativeToken + QLatin1Char(' ');
            for (int i = 0; i < 60; ++i) {
                nativeHeader += QStringLiteral("Native Header Text ");
            }
            {
                QPdfWriter writer(mixedPdf);
                writer.setResolution(72);
                writer.setPageSize(QPageSize(QPageSize::A4));
                QPainter p(&writer);
                QFont nf(QStringLiteral("DejaVu Sans"));
                nf.setPointSizeF(4.5);
                p.setFont(nf);
                p.setPen(Qt::black);
                p.drawText(QRectF(20, 5, 555, 70), Qt::TextWordWrap, nativeHeader);
                const QImage body = tallTextImage(QStringLiteral(
                    "Mixed scanned body with unique mixedbodyword phrase for OCR. "
                    "This page has a native header and a raster body, so the page "
                    "classifier must decide from image coverage rather than trusting "
                    "the native header glyphs alone."));
                p.drawImage(QRectF(25, 130, 545, 480), body);
                p.end();
            }
            QPdfDocument nativeDoc;
            check(nativeDoc.load(mixedPdf) == QPdfDocument::Error::None,
                  "mixed PDF fixture loads");
            const QString nativeText = nativeDoc.getAllText(0).text();
            check(!Ocr::needsOcr(nativeText),
                  "mixed fixture native header crosses the text-only threshold");
            check(nativeText.contains(nativeToken)
                      && !nativeText.contains(QStringLiteral("mixedbodyword")),
                  "mixed fixture native layer has the exact header but not the body text");
            const QByteArray mixedSha = AnchorResolver::fileSha256(mixedPdf);
            {
                OcrIndex mixedOcr;
                bool mixedDone = false;
                QObject::connect(&mixedOcr, &OcrIndex::finished,
                                 [&](const QString &path, const QByteArray &) {
                    if (path == mixedPdf) mixedDone = true;
                });
                mixedOcr.request(mixedPdf);
                QElapsedTimer mixedTimer;
                mixedTimer.start();
                while (!mixedDone && mixedTimer.elapsed() < 20000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(5);
                }
                check(mixedDone, "mixed PDF background OCR finishes");
            }
            OcrPage mixedPage;
            check(OcrCache::instance().page(mixedSha, 0, &mixedPage)
                      && mixedPage.text.contains(QStringLiteral("mixedbodyword"),
                                                 Qt::CaseInsensitive),
                  "mixed PDF geometry classification OCRs the scanned body");
            SearchIndex mixedIndex(sandbox.filePath(QStringLiteral("mixed-search.sqlite")));
            mixedIndex.indexSource(QStringLiteral("mixed-doc"), mixedPdf);
            mixedIndex.flush();
            bool mixedBodyHit = false;
            for (const SearchIndex::Hit &hit : mixedIndex.search(QStringLiteral("mixedbodyword"), 5)) {
                if (hit.kind == SearchIndex::Hit::Page && hit.path == mixedPdf) mixedBodyHit = true;
            }
            check(mixedBodyHit, "mixed PDF body is searchable");
            bool mixedHeaderHit = false;
            for (const SearchIndex::Hit &hit : mixedIndex.search(nativeToken, 5)) {
                if (hit.kind == SearchIndex::Hit::Page && hit.path == mixedPdf) mixedHeaderHit = true;
            }
            check(mixedHeaderHit, "mixed PDF exact native header remains searchable");
            const QVector<SourceBlock> mixedBlocks = SourceBlockExtractor::extract(
                mixedPdf, mixedSha, {}, nullptr);
            const SourceBlock *nativeBlock = nullptr;
            bool mixedOcrBlock = false;
            for (const SourceBlock &block : mixedBlocks) {
                if (block.recipe == QLatin1String("text")
                    && block.text.contains(nativeToken)) {
                    nativeBlock = &block;
                }
                if (block.recipe == QLatin1String("ocr")
                    && block.text.contains(QStringLiteral("mixedbodyword"), Qt::CaseInsensitive)) {
                    mixedOcrBlock = true;
                }
            }
            check(nativeBlock != nullptr,
                  "mixed PDF extraction preserves the exact native header block");
            check(mixedOcrBlock,
                  "mixed PDF extraction keeps OCR blocks for the scanned body only");
            if (nativeBlock) {
                const int headerAt = int(nativeText.indexOf(nativeToken));
                Anchor nativeAnchor = AnchorResolver::make(
                    nativeText, 0, headerAt, headerAt + nativeToken.size(), mixedSha, mixedPdf);
                nativeAnchor.blockId = nativeBlock->id;
                nativeAnchor.blockStart = quint32(headerAt - nativeBlock->textStart);
                nativeAnchor.blockEnd = quint32(headerAt + nativeToken.size() - nativeBlock->textStart);
                const ResolveResult nativeResolved = AnchorResolver::resolvePdf(
                    nativeAnchor, &nativeDoc, mixedSha);
                check(nativeResolved.status == AnchorStatus::Exact,
                      "native header anchor still resolves exactly on the mixed page");

                SourcePane mixedPane;
                mixedPane.resize(900, 700);
                mixedPane.show();
                mixedPane.loadNoteDocuments({mixedPdf}, false);
                mixedPane.setLiquidMode(true);
                LiquidView *mixedLiquid = mixedPane.findChild<LiquidView *>();
                QElapsedTimer liquidTimer;
                liquidTimer.start();
                while (mixedLiquid && mixedLiquid->blocks().isEmpty()
                       && liquidTimer.elapsed() < 15000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(5);
                }
                bool liquidNative = false;
                bool liquidOcr = false;
                if (mixedLiquid) {
                    for (const SourceBlock &block : mixedLiquid->blocks()) {
                        if (block.recipe == QLatin1String("text")
                            && block.text.contains(nativeToken)) liquidNative = true;
                        if (block.recipe == QLatin1String("ocr")
                            && block.text.contains(QStringLiteral("mixedbodyword"),
                                                   Qt::CaseInsensitive)) liquidOcr = true;
                    }
                    mixedPane.showAnchor(nativeAnchor, AnchorStatus::Exact, 1);
                    QApplication::processEvents();
                    check(mixedLiquid->highlightCount() > 0,
                          "native header anchor appears in Liquid on the mixed page");
                }
                check(liquidNative && liquidOcr,
                      "mixed Liquid view carries both exact native text and OCR body blocks");
            }
            if (mixedPage.valid()) {
                const int at = int(mixedPage.text.indexOf(QStringLiteral("mixedbodyword")));
                if (at >= 0) {
                    const Anchor ocrAnchor = AnchorResolver::make(
                        mixedPage.text, 0, at, at + 13, mixedSha, mixedPdf);
                    const ResolveResult resolved = AnchorResolver::resolvePdf(
                        ocrAnchor, &nativeDoc, mixedSha);
                    check(resolved.status != AnchorStatus::Exact,
                          "OCR body text does not resolve as an ordinary native anchor");
                }
            }
        }
    }

    if (failures == 0) std::printf("ocr tests ok\n");
    else std::printf("ocr tests failed (%d failures)\n", failures);
    return failures == 0 ? 0 : 1;
}
