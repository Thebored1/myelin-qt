// Performance regression test. Performance is the key requirement for this
// app (see CLAUDE.md): every hot path has a time budget, and `ctest` fails if
// a change pushes any of them over.
//
// Runs the real MainWindow offscreen against a throwaway data directory and
// generated PDFs (no user data). Each metric is the median of several runs.
//
//   ./perf-bench            check budgets (exit 1 on regression)
//   MYELIN_PERF_SCALE=2     loosen every budget 2x (slow CI machines)

#include "activitybar.h"
#include "anchor.h"
#include "canvasstore.h"
#include "canvaswidget.h"
#include "mainwindow.h"
#include "markdowneditor.h"
#include "paragraphindex.h"
#include "paragraphrank.h"
#include "homewidgets.h"
#include "inwindow.h"
#include "pdfselectionview.h"
#include "formulastore.h"
#include "liquidview.h"
#include "ocrlayout.h"
#include "pdfiumlib.h"
#include "sourceblock.h"
#include "searchindex.h"
#include "searchpalette.h"
#include "sourcepane.h"
#include "sourcedock.h"
#include "sourcelibrary.h"
#include "sourcemark.h"
#include "theme.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QLineF>
#include <QListWidget>
#include <QLineEdit>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPointingDevice>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QScrollBar>
#include <QTextTable>
#include <QWheelEvent>
#include <QJsonArray>
#include <QJsonObject>
#include <QPdfWriter>
#include <QPushButton>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <functional>

namespace {

// ~15 MB, 60 text pages + 6 incompressible image pages: big enough that
// any whole-file work on a hot path shows up clearly.
void writePdf(const QString &path)
{
    QPdfWriter writer(path);
    QPainter p(&writer);
    p.setFont(QFont(QStringLiteral("DejaVu Sans"), 9));
    for (int page = 0; page < 60; ++page) {
        if (page) writer.newPage();
        for (int line = 0; line < 50; ++line) {
            p.drawText(150, 200 + line * 180,
                       QStringLiteral("Page %1 line %2: the quick brown fox jumps over the lazy dog.")
                           .arg(page).arg(line));
        }
    }
    QRandomGenerator rng(42);
    for (int i = 0; i < 6; ++i) {
        QImage noise(1500, 1500, QImage::Format_RGB32);
        for (int y = 0; y < noise.height(); ++y) {
            auto *row = reinterpret_cast<quint32 *>(noise.scanLine(y));
            for (int x = 0; x < noise.width(); ++x) row[x] = rng.generate();
        }
        writer.newPage();
        p.drawImage(QRect(0, 0, 4000, 4000), noise);
    }
}

double medianMs(int runs, const std::function<void()> &work)
{
    QVector<double> times;
    for (int i = 0; i < runs; ++i) {
        QElapsedTimer timer;
        timer.start();
        work();
        times.append(timer.nsecsElapsed() / 1e6);
    }
    std::sort(times.begin(), times.end());
    return times.at(times.size() / 2);
}

struct Result { const char *name; double ms; double budget; };

// One touchpad pinch event (scale delta `value`) at `at` in `target`.
void sendPinch(QWidget *target, const QPointF &at, qreal value)
{
    QNativeGestureEvent pinch(Qt::ZoomNativeGesture, QPointingDevice::primaryPointingDevice(), 2,
                              at, at, target->mapToGlobal(at), value, QPointF());
    QApplication::sendEvent(target, &pinch);
}

} // namespace

int main(int argc, char **argv)
{
    QTemporaryDir data;
    qputenv("MYELIN_DISABLE_PARAGRAPH_INDEX", "1");
    qputenv("MYELIN_DISABLE_OCR", "1");
    qputenv("MYELIN_DISABLE_FORMULAS", "1");
    qputenv("XDG_DATA_HOME", data.path().toUtf8());
    qputenv("XDG_CACHE_HOME", data.filePath(QStringLiteral("cache")).toUtf8());
    qputenv("HOME", data.path().toUtf8());
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");

    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Myelin Notes"));
    QApplication::setOrganizationName(QStringLiteral("Myelin"));
    Theme::apply(app);
    const double scale = qEnvironmentVariableIsSet("MYELIN_PERF_SCALE")
        ? qEnvironmentVariable("MYELIN_PERF_SCALE").toDouble() : 1.0;

    MainWindow window;
    window.resize(1360, 860);
    window.show();
    window.showNoteScreen(); // the app opens on Home; measure the note screen
    QApplication::processEvents();

    auto *pane = window.findChild<SourcePane *>();
    auto *list = window.findChild<QListWidget *>(QStringLiteral("WorkList"));
    auto *editor = window.findChild<MarkdownEditor *>();
    PdfSelectionView *pdfView = nullptr;
    for (QPdfView *v : window.findChildren<QPdfView *>()) {
        pdfView = dynamic_cast<PdfSelectionView *>(v);
        if (pdfView) break;
    }
    if (!pane || !list || !editor || !pdfView) {
        std::fprintf(stderr, "perf-bench: UI structure changed, update the benchmark\n");
        return 2;
    }

    // New work stays available in the sidebar; the benchmark creates notes
    // through the same invokable action path used by its tests.
    auto createNote = [&] {
        QMetaObject::invokeMethod(&window, "createNote", Qt::DirectConnection);
        QApplication::processEvents();
    };

    auto currentId = [&] {
        const auto *item = list->currentItem();
        return item ? item->data(Qt::UserRole).toString() : QString();
    };
    auto rowForId = [&](const QString &id) {
        for (int i = 0; i < list->count(); ++i) {
            if (list->item(i)->data(Qt::UserRole).toString() == id) return i;
        }
        return -1;
    };

    // Two notes, each with its own 15 MB PDF and 5 pinned quotes.
    QStringList pdfIds;
    QStringList pdfCopies;
    for (int n = 0; n < 2; ++n) {
        const QString pdf = data.filePath(QStringLiteral("source%1.pdf").arg(n));
        writePdf(pdf);
        createNote();
        QApplication::processEvents();
        pdfIds.append(currentId());
        pane->addDocumentPath(pdf);
        const QString copy = pane->documents().value(0);
        pdfCopies.append(copy);
        QPdfDocument doc;
        doc.load(copy);
        const QByteArray sha = AnchorResolver::fileSha256(copy);
        for (int k = 0; k < 5; ++k) {
            const QString text = doc.getAllText(k * 10).text();
            emit pane->quotesPinned({AnchorResolver::make(text, k * 10, 10, 40, sha, copy)});
        }
    }
    // A third note: a 1 MB plain-text source with one pinned quote. Text
    // used to be laid out in a QTextBrowser, where applying the highlight
    // selections relaid out the whole book (~220 ms) on every open.
    const QString book = data.filePath(QStringLiteral("book.txt"));
    QString bookText;
    bookText.reserve(1100000);
    for (int line = 0; bookText.size() < 1000000; ++line) {
        bookText += QStringLiteral("Line %1: the quick brown fox jumps over the lazy dog.\n").arg(line);
    }
    {
        QFile file(book);
        file.open(QIODevice::WriteOnly);
        file.write(bookText.toUtf8());
    }
    createNote();
    QApplication::processEvents();
    const QString bookId = currentId();
    pane->addDocumentPath(book);
    const QString bookCopy = pane->documents().value(0);
    QFile bookFile(bookCopy);
    bookFile.open(QIODevice::ReadOnly);
    bookText = QString::fromUtf8(bookFile.readAll());
    const QByteArray bookSha = AnchorResolver::fileSha256(bookCopy);
    emit pane->quotesPinned(
        {AnchorResolver::make(bookText, 5000, 40, 40, bookSha, bookCopy)});
    QApplication::processEvents();

    QVector<Result> results;

    // 1. Switching notes.
    const int pdfRowA = rowForId(pdfIds.value(0));
    const int pdfRowB = rowForId(pdfIds.value(1));
    const int bookRow = rowForId(bookId);
    if (pdfRowA < 0 || pdfRowB < 0 || bookRow < 0) {
        std::fprintf(stderr, "perf-bench: could not locate generated notes\n");
        return 2;
    }
    int row = pdfRowA;
    results.append({"note switch", medianMs(10, [&] {
        row = row == pdfRowA ? pdfRowB : pdfRowA;
        list->setCurrentRow(row);
        QApplication::processEvents();
    }), 100});

    // 1a. What a tap shows: the note's text painted, before its sources
    //     load (they follow on the next event-loop pass, not timed here).
    QVector<double> firstPaint;
    for (int i = 0; i < 10; ++i) {
        row = row == pdfRowA ? pdfRowB : pdfRowA;
        QElapsedTimer timer;
        timer.start();
        list->setCurrentRow(row);
        window.repaint();
        firstPaint.append(timer.nsecsElapsed() / 1e6);
        QApplication::processEvents();
    }
    std::sort(firstPaint.begin(), firstPaint.end());
    results.append({"note switch to first paint", firstPaint.at(firstPaint.size() / 2), 16});

    // 1a'. Rendering a real-shaped note: ~35 KB of headings, prose, lists,
    //      and every fourth section a table and a code block. Every inserted
    //      construct used to relay out the document (300 ms for a real 33 KB
    //      note); one edit block for the whole rebuild fixes it.
    QString formatted;
    for (int s = 0; formatted.size() < 35000; ++s) {
        formatted += QStringLiteral("## Section %1\n\n").arg(s);
        for (int p = 0; p < 3; ++p) {
            formatted += QStringLiteral("Prose with **bold**, *italic*, `code` and a [link](https://example.org) "
                                        "that wraps across the reading column a few times over, the way "
                                        "real notes do when they explain a decision.\n\n");
        }
        formatted += QStringLiteral("- first item\n- second item with `code`\n1. numbered\n\n");
        if (s % 4 == 0) {
            formatted += QStringLiteral("| Key | Value | Note |\n|---|---|---|\n| a | 1 | x |\n| b | 2 | y |\n\n");
            formatted += QStringLiteral("```\nint main() { return %1; }\n```\n\n").arg(s);
        }
    }
    results.append({"note render, 35 KB formatted", medianMs(5, [&] {
        editor->setMarkdownSource(formatted);
    }), 80}); // was ~700 ms before the batched rebuild; now ~40 ms

    // 1a''. Moving the cursor into another paragraph turns it raw: only the
    //       paragraph left and the one entered are re-rendered (a full
    //       re-render of this note was ~40 ms, before batching ~700 ms).
    {
        int down = 0;
        results.append({"cursor into next paragraph", medianMs(10, [&] {
            QTest::keyClick(editor, ++down % 2 ? Qt::Key_Down : Qt::Key_Up);
        }), 10});
    }

    // 1a'''. Ctrl+F in the 35 KB note: each keystroke finds the match from
    //        the caret, selects it and highlights every match.
    {
        int typed = 0;
        results.append({"note find keystroke (35 KB)", medianMs(20, [&] {
            const QPair<int, int> r = editor->findStep(++typed % 2 ? QStringLiteral("decisio")
                                                                   : QStringLiteral("decision"), 0);
            if (r.second <= 0) typed = -1000;
        }), 16});
        results.append({"note find next (35 KB)", medianMs(20, [&] {
            editor->findStep(QStringLiteral("decision"), 1);
        }), 16});
        if (typed < 0) {
            std::fprintf(stderr, "perf-bench: note find matched nothing\n");
            return 2;
        }
        editor->clearFind();
    }

    // 1b. Switching to the 1 MB text note (from a PDF note, so every open
    //     really loads and lays out the text; not a cached re-show).
    QVector<double> textSwitch;
    for (int i = 0; i < 10; ++i) {
        list->setCurrentRow(pdfRowA);
        QApplication::processEvents();
        QElapsedTimer timer;
        timer.start();
        list->setCurrentRow(bookRow);
        QApplication::processEvents();
        textSwitch.append(timer.nsecsElapsed() / 1e6);
    }
    std::sort(textSwitch.begin(), textSwitch.end());
    results.append({"note switch, 1 MB text", textSwitch.at(textSwitch.size() / 2), 80});

    // 1b'. Ctrl+F in the 1 MB text source: the scan runs on the find worker,
    //     so a keystroke returns at once and the first match arrives without
    //     the GUI thread walking a whole QTextDocument.
    {
        int found = -1;
        int current = -1;
        bool searching = true;
        auto connection = QObject::connect(pane, &SourcePane::findCount,
                                           [&](int index, int total, bool more) {
                                               current = index;
                                               found = total;
                                               searching = more;
                                           });
        double firstKey = 0.0;
        double firstMatch = 0.0;
        {
            found = -1;
            current = -1;
            searching = true;
            QElapsedTimer total;
            total.start();
            QElapsedTimer key;
            key.start();
            pane->find(QStringLiteral("lazy dog"), 0);
            firstKey = key.nsecsElapsed() / 1e6;
            for (int guard = 0; (searching || current < 0) && guard < 200000; ++guard) {
                QApplication::processEvents(QEventLoop::AllEvents, 5);
                if (current >= 0 && firstMatch <= 0.0) {
                    firstMatch = total.nsecsElapsed() / 1e6;
                }
                if (searching || current < 0) QThread::usleep(200);
            }
        }
        if (found <= 0 || current < 0) {
            std::fprintf(stderr, "perf-bench: text find found %d (current %d)\n", found, current);
            return 2;
        }
        results.append({"text find keystroke, GUI cost", firstKey, 2});
        results.append({"text find keystroke to first match", firstMatch, 16});
        pane->clearFind();
        QObject::disconnect(connection);
    }

    // 1c. Correctness: a search hit in another note's source opens that note,
    //     loads its source at once (not on the deferred pass), and shows the
    //     paragraph on its page, selected.
    {
        list->setCurrentRow(pdfRowA);
        QApplication::processEvents();
        auto *palette = window.findChild<SearchPalette *>();
        QPdfDocument doc;
        doc.load(pdfCopies.value(1));
        ParagraphHit hit;
        hit.noteId = pdfIds.value(1);
        hit.path = pdfCopies.value(1);
        hit.page = 30;
        hit.start = 0;
        hit.end = 40;
        hit.text = doc.getAllText(30).text().left(40);
        if (!palette) {
            std::fprintf(stderr, "perf-bench: no search palette\n");
            return 2;
        }
        emit palette->paragraphActivated(hit);
        QApplication::processEvents();
        const bool shown = currentId() == hit.noteId && pdfView->hasSelection()
            && pdfView->pageNavigator()->currentPage() == 30;
        if (!shown) {
            std::fprintf(stderr, "perf-bench: search hit in another note was not shown "
                                 "(note %d, selection %d, page %d)\n",
                         int(currentId() == hit.noteId), int(pdfView->hasSelection()),
                         pdfView->pageNavigator()->currentPage());
            return 2;
        }
    }

    // 1d. Ctrl+F in a 66-page PDF. Pages are read and searched on the find
    //     thread; the GUI only queues the query and shows the first match
    //     (one span's geometry). Measured: the keystroke's GUI cost, the
    //     longest GUI step while the scan runs, and keystroke to first match
    //     shown with page text already cached.
    {
        list->setCurrentRow(pdfRowA);
        QTest::qWait(100); // the note's sources load on the pass after its text
        int found = -1;
        int current = -1;
        bool searching = true;
        auto connection = QObject::connect(pane, &SourcePane::findCount,
                                           [&](int index, int total, bool more) {
                                               current = index;
                                               found = total;
                                               searching = more;
                                           });
        struct Scan { double key = 0; double longest = 0; double firstMatch = -1; };
        auto runScan = [&](const QString &query) {
            Scan scan;
            QElapsedTimer t;
            QElapsedTimer total;
            total.start();
            t.start();
            pane->find(query, 0);
            scan.key = t.nsecsElapsed() / 1e6;
            for (int guard = 0; (searching || current < 0) && guard < 200000; ++guard) {
                t.restart();
                QApplication::processEvents(QEventLoop::AllEvents, 5);
                scan.longest = std::max(scan.longest, t.nsecsElapsed() / 1e6);
                if (current >= 0 && scan.firstMatch < 0) scan.firstMatch = total.nsecsElapsed() / 1e6;
                if (searching || current < 0) QThread::usleep(200);
            }
            return scan;
        };
        const Scan cold = runScan(QStringLiteral("lazy dog"));
        const int expected = 60 * 50; // one "lazy dog" per line
        if (found != expected || current < 0 || !pdfView->hasSelection()) {
            std::fprintf(stderr, "perf-bench: PDF find found %d of %d (current %d)\n", found, expected, current);
            return 2;
        }
        double longest = cold.longest;
        int typed = 0;
        QVector<double> keys;
        results.append({"PDF find keystroke to all results", medianMs(10, [&] {
            const Scan warm = runScan(++typed % 2 ? QStringLiteral("quick brow") : QStringLiteral("quick brown"));
            longest = std::max(longest, warm.longest);
            keys.append(warm.key);
        }), 16});
        std::sort(keys.begin(), keys.end());
        results.append({"PDF find keystroke, GUI cost", keys.at(keys.size() / 2), 2});
        QVector<double> firsts;
        for (int k = 0; k < 10; ++k) {
            firsts.append(runScan(k % 2 ? QStringLiteral("jumps ove") : QStringLiteral("jumps over")).firstMatch);
        }
        std::sort(firsts.begin(), firsts.end());
        results.append({"PDF find keystroke to first match", firsts.at(firsts.size() / 2), 16});
        results.append({"PDF find longest GUI step", longest, 16});
        pane->clearFind();
        QObject::disconnect(connection);
        // Back to the text note the sections below measure.
        list->setCurrentRow(bookRow);
        QApplication::processEvents();
    }

    // 2. Full window render (theme / painting cost).
    results.append({"full window render", medianMs(30, [&] { window.grab(); }), 6});

    // 3b. A question over the note, shown, painted and closed again.
    results.append({"panel in the window, open + close", medianMs(20, [&] {
        auto *box = new QMessageBox(QMessageBox::Question, QStringLiteral("Delete note"),
                                    QStringLiteral("Delete “Bench”? This cannot be undone."),
                                    QMessageBox::Yes | QMessageBox::No, &window);
        InWindow::open(box);
        QApplication::processEvents();
        window.repaint();
        box->reject();
        QApplication::processEvents();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }), 40});

    // Home's global search field: typing only arms the debounced filter and
    // media searches; the GUI step must stay tiny (queries run off-thread).
    {
        QLineEdit *homeSearch = nullptr;
        for (QLineEdit *line : window.findChildren<QLineEdit *>()) {
            if (line->placeholderText() == QStringLiteral("Search all media…")) {
                homeSearch = line;
                break;
            }
        }
        if (!homeSearch) {
            std::fprintf(stderr, "perf-bench: Home global search field missing\n");
            return 2;
        }
        int toggle = 0;
        results.append({"Home search keystroke, GUI cost", medianMs(30, [&] {
            homeSearch->setText((++toggle % 2) ? QStringLiteral("quick") : QStringLiteral("quick b"));
            homeSearch->clear();
        }), 2});
    }

    // Home's custom-painted table: virtualised, so painting 1000 rows must
    // only touch the visible rows.
    {
        NotesTable table(nullptr);
        table.resize(900, 650);
        QVector<NotesTable::Row> rows;
        rows.reserve(1000);
        const QDateTime base = QDateTime::currentDateTime();
        for (int i = 0; i < 1000; ++i) {
            rows.append({QStringLiteral("id-%1").arg(i), QStringLiteral("Work item %1").arg(i),
                         QStringLiteral("A preview snippet of work item %1 that fits one row.").arg(i),
                         i % 4, base.addSecs(-i * 60), i % 5 == 0});
        }
        table.setRows(rows);
        table.show();
        QApplication::processEvents();
        // Every Home rebuild (incl. search keystrokes) collects source uses
        // and compares the library signature; hashing happens on a worker.
        {
            QVector<SourceLibrary::Use> uses;
            for (int i = 0; i < 1000; ++i) {
                uses.append({QStringLiteral("/home/user/.local/share/Myelin/notes/%1/source-%2.pdf")
                                 .arg(i % 300).arg(i),
                             QStringLiteral("work-%1").arg(i % 300),
                             QStringLiteral("Work item %1").arg(i % 300),
                             SourceLibrary::WorkKind::Note, QStringLiteral("Paper title %1").arg(i)});
            }
            QByteArray last;
            results.append({"source library change check (1k uses)", medianMs(30, [&] {
                QVector<SourceLibrary::Use> copy = uses; // collection cost
                const QByteArray signature = SourceLibrary::signature(copy);
                if (signature != last) last = signature;
            }), 2});
        }
        results.append({"Home table paint (1k rows)", medianMs(30, [&] {
            table.viewport()->repaint();
        }), 6});
    }

    // 3. Cursor moves inside a [[anchor:N]] line (resolves the anchor).
    editor->setFocus();
    QTextCursor cursor = editor->textCursor();
    cursor.movePosition(QTextCursor::End);
    cursor.movePosition(QTextCursor::PreviousBlock);
    cursor.movePosition(QTextCursor::StartOfBlock);
    editor->setTextCursor(cursor);
    QApplication::processEvents();
    bool forward = true;
    results.append({"cursor move on anchor line", medianMs(50, [&] {
        QTextCursor c = editor->textCursor();
        c.movePosition(forward ? QTextCursor::Right : QTextCursor::Left);
        forward = !forward;
        editor->setTextCursor(c);
        QApplication::processEvents();
    }), 2});

    // 4. Typing a character.
    cursor = editor->textCursor();
    cursor.movePosition(QTextCursor::End);
    editor->setTextCursor(cursor);
    results.append({"keystroke", medianMs(40, [&] {
        QTest::keyClick(editor, Qt::Key_A);
        QApplication::processEvents();
    }), 8});

    // 5. Drag-selecting text in the PDF (per mouse move).
    QWidget *viewport = pdfView->viewport();
    const QRectF page = pdfView->pageRect(0);
    const QPoint start = (page.topLeft() + QPointF(20, 20)).toPoint();
    QTest::mousePress(viewport, Qt::LeftButton, {}, start);
    int step = 0;
    // A mouse reports several moves per screen frame; budget one frame's worth
    // (8 moves + repaint) against a 60 Hz frame (16 ms), with headroom.
    results.append({"PDF drag, 8 moves/frame", medianMs(30, [&] {
        for (int m = 0; m < 8; ++m) {
            const QPoint at = start + QPoint(4 * (step % 60), 2 * (step % 30));
            ++step;
            QMouseEvent move(QEvent::MouseMove, at, viewport->mapToGlobal(at),
                             Qt::LeftButton, Qt::LeftButton, {});
            QApplication::sendEvent(viewport, &move);
        }
        QApplication::processEvents();
    }), 10});
    QTest::mouseRelease(viewport, Qt::LeftButton, {}, start + QPoint(40, 10));

    // 4b. Double-click a word and drag: the selection grows by whole words.
    //     Hit-testing uses the page's cached pdfium character map, and the
    //     geometry is re-resolved only when the word range changes.
    {
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        const QPoint word = start + QPoint(60, 40);
        QTest::mousePress(viewport, Qt::LeftButton, {}, word);
        QMouseEvent dbl(QEvent::MouseButtonDblClick, word, viewport->mapToGlobal(word),
                        Qt::LeftButton, Qt::LeftButton, {});
        QApplication::sendEvent(viewport, &dbl);
        int wstep = 0;
        results.append({"PDF word drag, 8 moves/frame", medianMs(30, [&] {
            for (int m = 0; m < 8; ++m) {
                const QPoint at = word + QPoint(4 * (wstep % 60), 0);
                ++wstep;
                QMouseEvent move(QEvent::MouseMove, at, viewport->mapToGlobal(at),
                                 Qt::LeftButton, Qt::LeftButton, {});
                QApplication::sendEvent(viewport, &move);
            }
            QApplication::processEvents();
        }), 10});
        QTest::mouseRelease(viewport, Qt::LeftButton, {}, word);
    }

    // 4c. Touchpad pinch on the PDF: one gesture event re-zooms and repaints
    //     (pinches arrive at input rate, like mouse moves). Zoom is restored
    //     afterwards so later PDF metrics see the same layout.
    {
        const QPdfView::ZoomMode mode = pdfView->zoomMode();
        const qreal factor = pdfView->zoomFactor();
        int pinchStep = 0;
        results.append({"PDF pinch step + paint", medianMs(30, [&] {
            sendPinch(viewport, QPointF(200, 200), (++pinchStep % 2) ? 0.04 : -0.04);
            viewport->repaint();
        }), 10});
        pdfView->setZoomMode(mode);
        pdfView->setZoomFactor(factor);
        QApplication::processEvents();
    }

    // 5a. Pinned-quote marks are rebuilt on every note keystroke that touches
    //     an anchor token. Geometry is lazy (visible pages only), so setting
    //     a large mark list must stay O(n) vector work, never 12 ms per span.
    {
        QVector<PdfSelectionView::Mark> marks;
        for (int i = 0; i < 1000; ++i) {
            marks.append({0, i * 3, 10, QColor(255, 214, 64, 150)});
        }
        results.append({"PDF marks, 1000 set", medianMs(20, [&] {
            pdfView->setMarks(marks, QStringLiteral("bench"));
        }), 2});
        pdfView->setMarks({}, QString());
    }

    // 5b. Live citation preview: each arrow key selects a paragraph, scrolls
    //     the PDF and redraws the spotlight.
    list->setCurrentRow(pdfRowA);
    QApplication::processEvents();
    const QString previewPath = pane->documents().value(0);
    int previewOffset = 0;
    pane->showParagraph(previewPath, 0, 200, 120);
    QApplication::processEvents();
    results.append({"paragraph preview (new span)", medianMs(30, [&] {
        previewOffset = (previewOffset + 40) % 800;
        pane->showParagraph(previewPath, 0, 200 + previewOffset, 120);
        QApplication::processEvents();
    }), 25});

    // 5c. Page annotations: 1000 marks spread across every page. Paint and
    //     hit-testing are indexed by page, so only page 0's ~16 marks touch
    //     each frame.
    {
        if (auto *navigator = pdfView->pageNavigator()) {
            navigator->jump(0, QPointF());
        }
        QApplication::processEvents();
        const int pages = qMax(1, pdfView->document() ? pdfView->document()->pageCount() : 1);
        QVector<SourceMark> annotations;
        annotations.reserve(1000);
        const QDateTime now = QDateTime::currentDateTime();
        for (int i = 0; i < 1000; ++i) {
            SourceMark mark;
            mark.id = QStringLiteral("bench-%1").arg(i);
            mark.page = i % pages;
            mark.kind = SourceMarkKind::Box;
            mark.color = QColor(255, 214, 64);
            mark.width = 2.0;
            mark.rect = QRectF(20 + (i % 10) * 5, 20 + ((i / 10) % 10) * 5, 12, 12);
            mark.created = mark.modified = now;
            annotations.append(mark);
        }
        pdfView->setAnnotations(annotations);
        QApplication::processEvents();
        results.append({"PDF annotations paint (1k)", medianMs(30, [&] {
            pdfView->viewport()->repaint();
        }), 6});

        pdfView->setTool(PdfSelectionView::Tool::Select);
        const QRectF page0 = pdfView->pageRect(0);
        const QSizeF points0 = pdfView->document()->pagePointSize(0);
        const QPoint hit = (page0.topLeft()
                            + QPointF(26.0 * page0.width() / points0.width(),
                                      26.0 * page0.height() / points0.height())).toPoint();
        QTest::mousePress(viewport, Qt::LeftButton, {}, hit);
        QTest::mouseRelease(viewport, Qt::LeftButton, {}, hit);
        QApplication::processEvents();
        if (!pdfView->hasSelectedMark()) {
            std::fprintf(stderr, "perf-bench: annotation hit-test missed\n");
            return 2;
        }
        results.append({"PDF annotations hit-test (1k)", medianMs(30, [&] {
            QTest::mousePress(viewport, Qt::LeftButton, {}, hit);
            QTest::mouseRelease(viewport, Qt::LeftButton, {}, hit);
        }), 2});
        pdfView->setTool(PdfSelectionView::Tool::Text);
        pdfView->setAnnotations({});
        QApplication::processEvents();
    }

    // 6. Ctrl+K search: one query + result list rebuild, as per keystroke.
    //    Index holds both notes and every page of both 66-page PDFs.
    auto *index = window.findChild<SearchIndex *>();
    auto *palette = window.findChild<SearchPalette *>();
    if (!index || !palette) {
        std::fprintf(stderr, "perf-bench: search UI missing\n");
        return 2;
    }
    index->flush(); // wait for background indexing to finish
    if (index->search(QStringLiteral("quick brown")).isEmpty()) {
        std::fprintf(stderr, "perf-bench: search returned nothing; index broken\n");
        return 2;
    }
    const QStringList queries = {QStringLiteral("q"), QStringLiteral("qu"), QStringLiteral("quick"),
                                 QStringLiteral("quick br"), QStringLiteral("lazy dog"),
                                 QStringLiteral("page 42 line")};
    int qi = 0;
    // GUI-thread cost of a keystroke in the palette (query runs elsewhere).
    results.append({"search keystroke, GUI cost", medianMs(30, [&] {
        palette->runQuery(queries.at(qi++ % queries.size()));
    }), 1});
    while (palette->resultsPending()) QApplication::processEvents();
    // Keystroke until the result list is on screen.
    results.append({"search keystroke to results", medianMs(30, [&] {
        palette->runQuery(queries.at(qi++ % queries.size()));
        while (palette->resultsPending()) {
            QApplication::processEvents(QEventLoop::WaitForMoreEvents);
        }
    }), 16});

    // 7. Paragraph ranking over a 5k-paragraph library, 1024-d Harrier
    //    vectors. This is the per-keystroke hot path once the query embedding
    //    returns; the model call itself runs on the worker.
    constexpr int kParagraphs = 5000;
    constexpr int kDim = 1024;
    QVector<float> rankMatrix(kParagraphs * kDim);
    QVector<float> rankQuery(kDim);
    for (int i = 0; i < rankMatrix.size(); ++i) {
        rankMatrix[i] = float((i * 37) % 1000) / 1000.0f - 0.5f;
    }
    for (int i = 0; i < kDim; ++i) {
        rankQuery[i] = float((i * 53) % 1000) / 1000.0f - 0.5f;
    }
    QVector<ParagraphRank> rankResult;
    results.append({"paragraph rank (5k x 1024)", medianMs(15, [&] {
        rankResult = rankVectors(rankMatrix.constData(), kParagraphs, kDim,
                                 rankQuery.constData(), 3);
    }), 30});
    if (rankResult.size() != 3) {
        std::fprintf(stderr, "perf-bench: paragraph ranking returned %lld rows\n",
                     static_cast<long long>(rankResult.size()));
        return 2;
    }

    // 8. Liquid view: a 1000-paragraph reflowed source (a long paper or a
    //    short book). Loading, resizing, scrolling and drag-selecting are
    //    hot paths; layout is virtualised, so none may scale with the
    //    document.
    {
        QVector<SourceBlock> blocks;
        const QString sentence = QStringLiteral(
            "Reflowed paragraphs keep their exact characters, so anchors made here land on the "
            "same offsets as in the original page; hyphen\uFFFEated words rejoin. ");
        for (int i = 0; i < 1000; ++i) {
            SourceBlock block;
            block.recipe = i % 50 == 25 ? QStringLiteral("visual") : QStringLiteral("text");
            block.page = i / 20;
            block.order = i % 20;
            block.box = QRectF(72, 72 + (i % 20) * 30, 450, 28);
            block.kind = i % 20 == 0 ? QStringLiteral("heading") : QStringLiteral("paragraph");
            block.text = block.recipe == QLatin1String("visual") ? QString()
                : (i % 20 == 0 ? QStringLiteral("%1. Section heading").arg(i / 20)
                               : sentence.repeated(1 + i % 4));
            block.textStart = 0;
            block.textEnd = int(block.text.size());
            block.id = SourceBlockRules::makeTextId(QByteArray(32, 'b'), block.page, block.box,
                                                    block.text + QString::number(i), 4);
            blocks.append(block);
        }
        LiquidView liquid;
        liquid.resize(520, 760);
        liquid.show();
        QApplication::processEvents();
        results.append({"liquid load (1k blocks)", medianMs(10, [&] {
            liquid.setBlocks(blocks);
            liquid.viewport()->repaint();
        }), 16});
        // Pinned-quote marks are painted on every scroll frame. A real note
        // has a few dozen; 140 is a stress case for the same budget.
        QVector<LiquidView::Mark> marks;
        for (int i = 0; i < blocks.size(); i += 7) {
            const SourceBlock &block = blocks.at(i);
            if (block.recipe != QLatin1String("text") || block.text.isEmpty()) continue;
            marks.append({block.id, 0, qMin(24, int(block.text.size())),
                          QColor(255, 214, 64, 150)});
        }
        liquid.setMarks(marks);
        liquid.setHighlights(marks.mid(0, qMin(3, int(marks.size()))), false);
        int width = 520;
        results.append({"liquid resize (1k blocks)", medianMs(20, [&] {
            width = width == 520 ? 527 : 520;
            liquid.resize(width, 760);
            liquid.viewport()->repaint();
        }), 16});
        {
            // Pinch re-measures the column like a resize; same budget.
            const qreal zoom = liquid.zoom();
            int pinchStep = 0;
            results.append({"liquid pinch step + paint", medianMs(20, [&] {
                sendPinch(liquid.viewport(), QPointF(200, 200),
                          (++pinchStep % 2) ? 0.04 : -0.04);
                liquid.viewport()->repaint();
            }), 16});
            liquid.setZoom(zoom);
        }
        int scrollStep = 0;
        results.append({"liquid scroll + paint", medianMs(40, [&] {
            QScrollBar *bar = liquid.verticalScrollBar();
            bar->setValue((++scrollStep * 700) % qMax(1, bar->maximum()));
            liquid.viewport()->repaint();
        }), 8});
        liquid.verticalScrollBar()->setValue(0);
        QWidget *port = liquid.viewport();
        const QPoint from(60, 40);
        QTest::mousePress(port, Qt::LeftButton, {}, from);
        int dragStep = 0;
        results.append({"liquid drag, 8 moves/frame", medianMs(30, [&] {
            for (int m = 0; m < 8; ++m) {
                const QPoint at = from + QPoint(5 * (dragStep % 70), 3 * (dragStep % 150));
                ++dragStep;
                QMouseEvent move(QEvent::MouseMove, at, port->mapToGlobal(at),
                                 Qt::LeftButton, Qt::LeftButton, {});
                QApplication::sendEvent(port, &move);
            }
            liquid.viewport()->repaint();
        }), 8});
        QTest::mouseRelease(port, Qt::LeftButton, {}, from + QPoint(100, 100));
        if (!liquid.hasSelection()) {
            std::fprintf(stderr, "perf-bench: liquid drag selected nothing\n");
            return 2;
        }
    }

    // 8a. Liquid formula layer: scanned formula crops carry LaTeX readings
    //     and review badges. Paint does one hash lookup per crop; a page of
    //     readings arriving, the visible-page report that drives the lazy
    //     recogniser and a crop's text layer must stay cheap.
    {
        QVector<SourceBlock> blocks;
        for (int i = 0; i < 1000; ++i) {
            SourceBlock block;
            const bool formula = i % 5 == 2;
            block.recipe = formula ? QStringLiteral("visual") : QStringLiteral("text");
            block.kind = formula ? QStringLiteral("formula") : QStringLiteral("paragraph");
            block.page = i / 20;
            block.order = i % 20;
            block.box = QRectF(72, 72 + (i % 20) * 30, 450, 28);
            block.text = formula ? QString()
                : QStringLiteral("Since the triangle is a figure with base a and height r, its area is half ar. ")
                      .repeated(1 + i % 3);
            block.textStart = 0;
            block.textEnd = int(block.text.size());
            block.docSha256 = QByteArray(32, 'f');
            block.id = SourceBlockRules::makeTextId(QByteArray(32, 'f'), block.page, block.box,
                                                    block.text + QString::number(i), 4);
            blocks.append(block);
        }
        auto pageRecords = [&](int page) {
            QVector<FormulaRecord> records;
            for (int k = 0; k < 20; ++k) {
                if (k % 5 != 2) continue;
                FormulaRecord r;
                r.page = page;
                r.index = int(records.size());
                r.kind = QStringLiteral("display");
                r.box = QRectF(140, 72 + k * 30 + 4, 300, 20);
                r.latexA = QStringLiteral("\\Delta = \\frac { 1 } { 2 } ( a + b + c ) r = s r .");
                r.latexB = k % 10 == 2 ? r.latexA : QStringLiteral("\\Delta = \\sharp ( a + b + c ) r = s r .");
                r.matchA = r.matchB = 0.8;
                records.append(r);
            }
            return records;
        };
        LiquidView liquid;
        liquid.resize(520, 760);
        liquid.show();
        liquid.setBlocks(blocks);
        for (int page = 0; page < 50; ++page) liquid.setFormulaPage(page, pageRecords(page));
        liquid.viewport()->repaint();
        int formulaPage = 0;
        results.append({"liquid formula page arrives", medianMs(40, [&] {
            const int page = formulaPage++ % 50;
            liquid.setFormulaPage(page, pageRecords(page));
        }), 1});
        int scrollStep = 0;
        results.append({"liquid scroll + paint (formula layer)", medianMs(40, [&] {
            QScrollBar *bar = liquid.verticalScrollBar();
            bar->setValue((++scrollStep * 700) % qMax(1, bar->maximum()));
            liquid.viewport()->repaint();
        }), 8});
        results.append({"liquid visible pages", medianMs(40, [&] {
            const QVector<int> pages = liquid.visiblePages();
            if (pages.isEmpty()) std::fprintf(stderr, "perf-bench: no visible pages\n");
        }), 0.5});
        int textStep = 0;
        results.append({"liquid formula crop text", medianMs(40, [&] {
            liquid.setFormulaPage(textStep % 50, pageRecords(textStep % 50)); // drop the cache
            const QString text = liquid.cropText(((textStep++ % 50) * 20) + 2);
            if (!text.contains(QLatin1String("$$"))) std::fprintf(stderr, "perf-bench: formula text missing\n");
        }), 1});
        if (liquid.formulaFlagCount() == 0) {
            std::fprintf(stderr, "perf-bench: formula layer flagged nothing\n");
            return 2;
        }
    }

    // 8a2. Formulas set as type: sentences with four formulas each and trusted
    //      crops. A page's readings re-lay its paragraphs, a resize re-wraps
    //      the lines around the formulas, and paint draws them from the cache.
    {
        const QString sentence = QStringLiteral("If S? is the product of R1 and R2 then (RT)? is a translation along the "
                                                "first mirror, whose length is twice the distance between the mirrors. ");
        const int at[4][2] = {{3, 5}, {24, 26}, {31, 33}, {39, 44}};
        const QStringList latex{QStringLiteral("S ^ { 2 }"), QStringLiteral("R _ { 1 }"),
                                QStringLiteral("R _ { 2 }"), QStringLiteral("( R T ) ^ { 2 }")};
        QVector<SourceBlock> blocks;
        for (int i = 0; i < 1000; ++i) {
            SourceBlock block;
            const bool crop = i % 5 == 2;
            block.recipe = crop ? QStringLiteral("visual") : QStringLiteral("ocr");
            block.kind = crop ? QStringLiteral("formula") : QStringLiteral("paragraph");
            block.page = i / 20;
            block.box = QRectF(72, 72 + (i % 20) * 30, 450, 28);
            block.text = crop ? QString() : sentence;
            block.textStart = crop ? -1 : (i % 20) * 1000;
            block.textEnd = crop ? -1 : block.textStart + int(block.text.size());
            block.docSha256 = QByteArray(32, 'g');
            block.id = SourceBlockRules::makeTextId(block.docSha256, block.page, block.box,
                                                    block.text + QString::number(i), 4);
            blocks.append(block);
        }
        // `variant` changes the readings, so that nothing is reused.
        auto page = [&](int number, int variant) {
            QPair<QVector<FormulaRecord>, FormulaPlacement> out;
            for (int k = 0; k < 20; ++k) {
                for (int f = 0; f < (k % 5 == 2 ? 1 : 4); ++f) {
                    FormulaRecord r;
                    r.page = number;
                    r.index = int(out.first.size());
                    const bool crop = k % 5 == 2;
                    r.kind = crop ? QStringLiteral("display") : QStringLiteral("inline");
                    r.box = QRectF(140 + 60 * f, 72 + k * 30 + 4, crop ? 300 : 40, 20);
                    r.latexA = r.latexB = crop ? QStringLiteral("\\Delta = \\frac { 1 } { 2 } ( a + b + c ) r = s r")
                                               : latex.at((f + variant) % 4);
                    r.matchA = r.matchB = 0.8;
                    if (!crop) out.second.spans.append({r.index, k * 1000 + at[f][0], k * 1000 + at[f][1]});
                    out.first.append(r);
                }
            }
            return out;
        };
        LiquidView liquid;
        liquid.resize(760, 760);
        liquid.show();
        liquid.setBlocks(blocks);
        for (int number = 0; number < 50; ++number) {
            const auto readings = page(number, 0);
            liquid.setFormulaPage(number, readings.first, readings.second);
        }
        QApplication::processEvents();
        liquid.viewport()->repaint();
        if (!liquid.isTypeset(2) || liquid.inlineFormulaCount(0) != 4) {
            std::fprintf(stderr, "perf-bench: formulas are not set as type\n");
            return 2;
        }
        int variant = 0;
        results.append({"liquid formulas re-set in view", medianMs(40, [&] {
            const auto readings = page(0, ++variant);
            liquid.setFormulaPage(0, readings.first, readings.second);
            liquid.viewport()->repaint();
        }), 16});
        int width = 760;
        results.append({"liquid resize (formulas in text)", medianMs(40, [&] {
            width = width == 760 ? 560 : 760;
            liquid.resize(width, 760);
            liquid.viewport()->repaint();
        }), 16});
        int step = 0;
        results.append({"liquid scroll + paint (formulas in text)", medianMs(40, [&] {
            QScrollBar *bar = liquid.verticalScrollBar();
            bar->setValue((++step * 700) % qMax(1, bar->maximum()));
            liquid.viewport()->repaint();
        }), 8});
    }

    // 8b. Notes editor soft wrap: a resize reflows prose at the 70ch measure
    //     and rebuilds the scroll-block layouts; horizontal block scrolling
    //     paints on every wheel step. Both are new hot paths.
    {
        MarkdownEditor soft;
        soft.resize(700, 700);
        soft.show();
        QString source;
        source.reserve(120000);
        for (int i = 0; i < 300; ++i) {
            source += QStringLiteral("Paragraph %1 has a long sentence that wraps in the "
                                     "reading column and keeps the editor responsive while "
                                     "typing and resizing. ").arg(i);
        }
        source += QStringLiteral("\n\n| ") + QStringLiteral("WIDE_CELL ").repeated(28)
            + QStringLiteral(" | ") + QStringLiteral("WIDE_CELL ").repeated(28)
            + QStringLiteral(" |\n|---|---|\n| a | b |\n\n```cpp\n")
            + QStringLiteral("PERF_CODE_").repeated(60) + QStringLiteral("\n```\n");
        soft.setMarkdownSource(source);
        QApplication::processEvents();
        QTextTable *codeTable = nullptr;
        for (QTextBlock block = soft.document()->begin(); block.isValid(); block = block.next()) {
            QTextTable *table = QTextCursor(block).currentTable();
            if (table && block.text().contains(QStringLiteral("PERF_CODE"))) {
                codeTable = table;
                break;
            }
        }
        int editorWidth = 700;
        results.append({"editor soft-wrap resize", medianMs(20, [&] {
            editorWidth = editorWidth == 700 ? 900 : 700;
            soft.resize(editorWidth, 700);
            soft.viewport()->repaint();
            QApplication::processEvents();
        }), 25});
        if (!codeTable) {
            std::fprintf(stderr, "perf-bench: soft-wrap probe has no code table\n");
            return 2;
        }
        QTextCursor codeCursor = codeTable->cellAt(0, 0).firstCursorPosition();
        const QRect codeRect = soft.cursorRect(codeCursor);
        const QPoint codeAt = codeRect.topLeft() + QPoint(80, 4);
        results.append({"editor block h-scroll + paint", medianMs(40, [&] {
            QWheelEvent wheel(QPointF(codeAt), soft.viewport()->mapToGlobal(codeAt), QPoint(),
                              QPoint(0, -120), Qt::NoButton, Qt::ShiftModifier,
                              Qt::NoScrollPhase, false);
            QApplication::sendEvent(soft.viewport(), &wheel);
            soft.viewport()->repaint();
            QApplication::processEvents();
        }), 4});
    }

    // 8c. Canvas: a fixed 1080-wide sheet with 500 placed text objects and
    //     20 directed camera views. Paint uses strip culling and cached text
    //     layouts; Read scrolling interpolates the camera over one canvas.
    {
        CanvasWork work;
        work.id = QStringLiteral("bench-canvas");
        work.title = QStringLiteral("Bench canvas");
        work.created = work.modified = QDateTime::currentDateTime();
        for (int i = 0; i < 500; ++i) {
            CanvasObject object;
            object.id = QStringLiteral("text-%1").arg(i);
            object.kind = QStringLiteral("text");
            object.x = 40 + (i % 3) * 330;
            object.y = 40 + (i / 3) * 180;
            object.w = 300;
            object.h = 120;
            object.fontSize = 24;
            object.text = QStringLiteral("Canvas block %1: a composed piece of writing with enough words to wrap.")
                              .arg(i);
            work.objects.append(object);
        }
        for (int i = 0; i < 20; ++i) {
            CanvasView view;
            view.id = QStringLiteral("view-%1").arg(i);
            view.centerX = 540;
            view.centerY = 240 + i * 420;
            view.zoom = (i % 3 == 0) ? 1.0 : 1.4;
            work.views.append(view);
        }
        CanvasObject observation;
        observation.id = QStringLiteral("obs-1");
        observation.kind = QStringLiteral("source");
        observation.x = 40;
        observation.y = 320;
        observation.w = 320;
        observation.h = 220;
        observation.sourcePath = QStringLiteral("survey.glb");
        work.objects.append(observation);
        CanvasLink support;
        support.id = QStringLiteral("link-1");
        support.fromId = QStringLiteral("text-0");
        support.toId = observation.id;
        support.label = QStringLiteral("supports");
        work.links.append(support);
        CanvasWidget canvas;
        canvas.resize(900, 700);
        canvas.show();
        canvas.setCanvas(work);
        QApplication::processEvents();
        results.append({"canvas paint (500 objects)", medianMs(30, [&] {
            canvas.repaint();
        }), 6});
        {
            // Touchpad pinch: O(1) camera update + one paint per gesture event.
            int pinchStep = 0;
            results.append({"canvas pinch step + paint", medianMs(30, [&] {
                sendPinch(&canvas, QPointF(450, 350), (++pinchStep % 2) ? 0.04 : -0.04);
                canvas.repaint();
            }), 6});
        }

        {
            // Turning an object by its handle: one object changes per move.
            const CanvasObject target = canvas.canvas().objects.at(1);
            canvas.selectObjects({target.id});
            const QPointF centre = canvas.worldToViewport(target.pivot());
            const QPointF handle = canvas.worldToViewport(QPointF(target.pivot().x(), target.y))
                - QPointF(0, 26);
            auto send = [&](QEvent::Type type, const QPointF &at) {
                QMouseEvent event(type, at, canvas.mapToGlobal(at),
                                  type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                                  type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                                  Qt::NoModifier);
                QApplication::sendEvent(&canvas, &event);
            };
            send(QEvent::MouseButtonPress, handle);
            int turnStep = 0;
            results.append({"canvas rotate drag + paint", medianMs(30, [&] {
                const double a = -M_PI / 2 + 0.05 * (++turnStep);
                send(QEvent::MouseMove, centre + QPointF(std::cos(a), std::sin(a)) * 80);
                canvas.repaint();
            }), 6});
            const bool turned = canvas.canvas().objects.at(1).rotation != 0;
            send(QEvent::MouseButtonRelease, centre + QPointF(0, -80));
            if (!turned) {
                std::fprintf(stderr, "perf-bench: the rotate handle was not hit\n");
                return 2;
            }
            while (canvas.canUndo()) canvas.undo();
            canvas.selectObjects({});
        }

        canvas.setMode(CanvasWidget::Mode::Read);
        canvas.goToView(0, false);
        const QPointF c0 = canvas.cameraCenter();
        const qreal z0 = canvas.cameraZoom();
        canvas.setRoutePosition(0.5);
        const QPointF cm = canvas.cameraCenter();
        const qreal zm = canvas.cameraZoom();
        canvas.setRoutePosition(0.0);
        const QPointF cBack = canvas.cameraCenter();
        const qreal zBack = canvas.cameraZoom();
        if (qAbs(c0.y() - 240) > 0.5 || qAbs(z0 - 1.0) > 0.001
            || qAbs(cm.y() - 450) > 0.5 || qAbs(zm - std::sqrt(1.0 * 1.4)) > 0.01
            || qAbs(cBack.y() - 240) > 0.5 || qAbs(zBack - 1.0) > 0.001) {
            std::fprintf(stderr, "perf-bench: canvas route interpolation is wrong\n");
            return 2;
        }
        qreal routeStep = 0.0;
        results.append({"canvas route scroll (20 views)", medianMs(30, [&] {
            routeStep = std::fmod(routeStep + 0.37, 19.0);
            canvas.setRoutePosition(routeStep);
            canvas.repaint();
        }), 8});

        // Stop the route and inspect freely: wheel pans without moving the
        // route position; Return restores the same place.
        canvas.goToView(0, false);
        canvas.pauseRoute();
        const qreal pausedRoute = canvas.routePosition();
        const QPointF pausedCenter = canvas.cameraCenter();
        {
            QWheelEvent wheel(QPointF(450, 350), canvas.mapToGlobal(QPointF(450, 350)),
                              QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                              Qt::NoScrollPhase, false);
            QApplication::sendEvent(&canvas, &wheel);
        }
        if (!canvas.exploring() || !qFuzzyCompare(canvas.routePosition() + 1.0, pausedRoute + 1.0)
            || QLineF(pausedCenter, canvas.cameraCenter()).length() < 1.0) {
            std::fprintf(stderr, "perf-bench: free inspect did not pause the route\n");
            return 2;
        }
        canvas.resumeRoute();
        if (canvas.exploring() || !qFuzzyCompare(canvas.routePosition() + 1.0, pausedRoute + 1.0)) {
            std::fprintf(stderr, "perf-bench: return to route lost the place\n");
            return 2;
        }
        // Clicking a linked decision reveals the observation that supports it
        // without moving the route position.
        canvas.goToView(0, false);
        const QPointF textPoint = canvas.worldToViewport(QPointF(120, 60));
        QTest::mousePress(&canvas, Qt::LeftButton, {}, textPoint.toPoint());
        QTest::mouseRelease(&canvas, Qt::LeftButton, {}, textPoint.toPoint());
        if (!canvas.exploring()) {
            std::fprintf(stderr, "perf-bench: support link reveal did not pause the route\n");
            return 2;
        }
        canvas.resumeRoute();
    }

    // 8d. Composition paint: editable masks, shapes, callouts, connectors and
    //     data-driven visuals drawn live on one canvas (never flattened).
    {
        CanvasWork work;
        work.id = QStringLiteral("bench-composition");
        work.title = QStringLiteral("Composition bench");
        work.created = work.modified = QDateTime::currentDateTime();
        const QStringList shapes{QStringLiteral("rect"), QStringLiteral("ellipse"),
                                 QStringLiteral("frame"), QStringLiteral("line"),
                                 QStringLiteral("arrow"), QStringLiteral("polygon")};
        for (int i = 0; i < 90; ++i) {
            CanvasObject shape;
            shape.id = QStringLiteral("shape-%1").arg(i);
            shape.kind = QStringLiteral("shape");
            shape.shape = shapes.at(i % shapes.size());
            shape.x = 20 + (i % 9) * 116;
            shape.y = 20 + (i / 9) * 52;
            shape.w = 78;
            shape.h = 34;
            shape.fill = QStringLiteral("#2a3244");
            shape.stroke = QStringLiteral("#b4c2dc");
            shape.strokeWidth = 1.5;
            shape.opacity = (i % 3 == 0) ? 0.75 : 1.0;
            if (i % 4 == 0) {
                shape.mask = QStringLiteral("ellipse");
                shape.maskRect = QRectF(0.05, 0.05, 0.9, 0.9);
            } else if (i % 7 == 0) {
                shape.mask = QStringLiteral("polygon");
                shape.maskPolygon = {QPointF(0.5, 0), QPointF(1, 0.8), QPointF(0.1, 0.9)};
            }
            if (i > 0 && i % 9 != 0) {
                shape.points = {QPointF(0, 0.5), QPointF(1, 0.5)};
            }
            work.objects.append(shape);
        }
        for (int i = 0; i < 48; ++i) {
            CanvasObject label;
            label.id = QStringLiteral("label-%1").arg(i);
            label.kind = QStringLiteral("label");
            label.text = QStringLiteral("Detail %1").arg(i + 1);
            label.callout = i + 1;
            label.fontSize = 14;
            label.bold = true;
            label.x = 24 + (i % 8) * 128;
            label.y = 430 + (i / 8) * 42;
            label.w = 110;
            label.h = 30;
            work.objects.append(label);
        }
        QVector<QJsonObject> visualData;
        {
            QJsonObject event1{{QStringLiteral("at"), 2020}, {QStringLiteral("label"), QStringLiteral("A")}};
            QJsonObject event2{{QStringLiteral("at"), 2025}, {QStringLiteral("label"), QStringLiteral("B")}};
            visualData.append(QJsonObject{{QStringLiteral("events"), QJsonArray{event1, event2}}});
        }
        visualData.append(QJsonObject{
            {QStringLiteral("rows"), QJsonArray{QStringLiteral("R1"), QStringLiteral("R2")}},
            {QStringLiteral("columns"), QJsonArray{QStringLiteral("C1"), QStringLiteral("C2")}},
            {QStringLiteral("values"), QJsonArray{QJsonArray{1, 0.2}, QJsonArray{0.4, 0.9}}}});
        visualData.append(QJsonObject{
            {QStringLiteral("axes"), QJsonArray{QStringLiteral("A"), QStringLiteral("B"),
                                                QStringLiteral("C"), QStringLiteral("D")}},
            {QStringLiteral("series"), QJsonArray{QJsonObject{
                {QStringLiteral("values"), QJsonArray{2, 4, 3, 5}}}}}});
        {
            QJsonObject feature{{QStringLiteral("name"), QStringLiteral("A")},
                                {QStringLiteral("value"), 0.5}};
            feature.insert(QStringLiteral("polygons"), QJsonArray{QJsonArray{
                QJsonArray{1, 1}, QJsonArray{8, 1}, QJsonArray{8, 8}, QJsonArray{1, 8}}});
            visualData.append(QJsonObject{
                {QStringLiteral("bounds"), QJsonArray{0, 0, 10, 10}},
                {QStringLiteral("features"), QJsonArray{feature}}});
        }
        {
            QJsonObject nodeA{{QStringLiteral("id"), QStringLiteral("a")},
                              {QStringLiteral("x"), 0.2}, {QStringLiteral("y"), 0.5}};
            QJsonObject nodeB{{QStringLiteral("id"), QStringLiteral("b")},
                              {QStringLiteral("x"), 0.8}, {QStringLiteral("y"), 0.5}};
            QJsonObject edge{{QStringLiteral("from"), QStringLiteral("a")},
                             {QStringLiteral("to"), QStringLiteral("b")}};
            visualData.append(QJsonObject{
                {QStringLiteral("nodes"), QJsonArray{nodeA, nodeB}},
                {QStringLiteral("edges"), QJsonArray{edge}}});
        }
        const QStringList visualKinds{QStringLiteral("timeline"), QStringLiteral("matrix"),
                                      QStringLiteral("radar"), QStringLiteral("map"),
                                      QStringLiteral("relations")};
        for (int i = 0; i < 10; ++i) {
            CanvasObject visual;
            visual.id = QStringLiteral("visual-%1").arg(i);
            visual.kind = QStringLiteral("visual");
            visual.visualKind = visualKinds.at(i % visualKinds.size());
            visual.data = visualData.at(i % visualData.size());
            visual.recipe = QJsonObject{};
            visual.x = 40 + (i % 3) * 300;
            visual.y = 660 + (i / 3) * 160;
            visual.w = 260;
            visual.h = 140;
            work.objects.append(visual);
        }
        for (int i = 0; i < 16; ++i) {
            CanvasObject connector;
            connector.id = QStringLiteral("connector-%1").arg(i);
            connector.kind = QStringLiteral("connector");
            connector.shape = QStringLiteral("connector");
            connector.fromId = QStringLiteral("shape-%1").arg(i);
            connector.toId = QStringLiteral("shape-%1").arg(i + 20);
            connector.stroke = QStringLiteral("#93a9d2");
            connector.strokeWidth = 1.5;
            work.objects.append(connector);
        }
        CanvasWidget canvas;
        canvas.resize(900, 700);
        canvas.show();
        canvas.setCanvas(work);
        QApplication::processEvents();
        results.append({"canvas composition paint", medianMs(30, [&] {
            canvas.repaint();
        }), 8});
    }

    // 8e. Native illustration: freehand vector strokes with pressure samples
    // paint on the same canvas path as shapes and visuals.
    {
        CanvasWork work;
        work.id = QStringLiteral("bench-drawing");
        work.title = QStringLiteral("Bench native drawing");
        work.created = work.modified = QDateTime::currentDateTime();
        CanvasObject drawing;
        drawing.id = QStringLiteral("drawing-1");
        drawing.kind = QStringLiteral("drawing");
        drawing.x = 40;
        drawing.y = 40;
        drawing.w = 1000;
        drawing.h = 1200;
        for (int s = 0; s < 40; ++s) {
            CanvasStroke stroke;
            stroke.id = QStringLiteral("stroke-%1").arg(s);
            stroke.color = (s % 2) ? QStringLiteral("#f0c36b") : QStringLiteral("#9fb4d8");
            stroke.width = 2.0 + (s % 5) * 1.1;
            stroke.opacity = 0.85;
            const qreal cx = 0.15 + (s % 8) * 0.1;
            const qreal cy = 0.1 + (s / 8) * 0.22;
            for (int i = 0; i < 64; ++i) {
                const qreal a = i * 0.19 + s * 0.4;
                const qreal r = 0.02 + 0.015 * i;
                stroke.points.append(QPointF(
                    qBound<qreal>(0.0, cx + std::cos(a) * r, 1.0),
                    qBound<qreal>(0.0, cy + std::sin(a) * r * 0.7, 1.0)));
                stroke.pressures.append(0.35 + 0.65 * std::sin(a * 0.5) * std::sin(a * 0.5));
            }
            drawing.strokes.append(stroke);
        }
        work.objects.append(drawing);
        CanvasWidget canvas;
        canvas.resize(900, 700);
        canvas.show();
        canvas.setCanvas(work);
        canvas.fitWorldRect(QRectF(40, 40, 1000, 1200));
        QApplication::processEvents();
        results.append({"canvas native drawing paint (40 strokes)", medianMs(30, [&] {
            canvas.repaint();
        }), 6});
    }

    // 8f. Tall whole-canvas drawing board (180 strokes x 18 samples) during a
    // continuous zoom sweep. Tiles render only while needed for the current
    // viewport at the resolution required for close inspection; cached tiles
    // stay reusable while zooming out. Cold-cache sweeps include tile renders
    // so both ordinary frames and refresh spikes are measured.
    {
        CanvasWork work;
        work.id = QStringLiteral("bench-tall-board");
        work.title = QStringLiteral("Bench tall drawing board");
        work.created = work.modified = QDateTime::currentDateTime();
        CanvasObject board;
        board.id = QStringLiteral("board");
        board.kind = QStringLiteral("drawing");
        board.canvasBoard = true;
        board.x = 0;
        board.y = 0;
        board.w = 1080;
        board.h = 3600;
        for (int s = 0; s < 180; ++s) {
            CanvasStroke stroke;
            stroke.id = QStringLiteral("stroke-%1").arg(s);
            stroke.color = (s % 2) ? QStringLiteral("#f0c36b") : QStringLiteral("#9fb4d8");
            stroke.width = 2.5 + (s % 5) * 0.7;
            stroke.opacity = 0.85;
            const qreal cx = 80 + (s * 73 % 920);
            const qreal cy = 60 + (s * 137 % 3300);
            for (int k = 0; k < 18; ++k) {
                const qreal a = k * 0.35;
                const qreal x = cx + std::cos(a) * (26 + (s % 7) * 3) + k * 2.0;
                const qreal y = cy + std::sin(a) * (18 + (s % 5) * 2) + k * 1.2;
                stroke.points.append(QPointF(qBound<qreal>(0.0, x, 1080.0) / 1080.0,
                                             qBound<qreal>(0.0, y, 3600.0) / 3600.0));
                if (s % 3) {
                    stroke.pressures.append(0.25 + 0.75 * std::fabs(std::sin(a * 0.8 + s)));
                }
            }
            board.strokes.append(stroke);
        }
        work.objects.append(board);
        CanvasWidget canvas;
        canvas.resize(900, 700);
        canvas.show();
        QVector<double> sweepAverages;
        QVector<double> allFrames;
        for (int run = 0; run < 5; ++run) {
            canvas.setCanvas(work);
            canvas.fitWorldRect(QRectF(0, 300, 1080, 900));
            QApplication::processEvents();
            canvas.repaint();
            QApplication::processEvents();
            QElapsedTimer sweep;
            sweep.start();
            for (int frame = 0; frame < 32; ++frame) {
                canvas.zoomAround(QPointF(450, 350), frame < 16 ? 1.10 : 1.0 / 1.10);
                QElapsedTimer one;
                one.start();
                canvas.repaint();
                QApplication::processEvents();
                allFrames.append(one.nsecsElapsed() / 1e6);
            }
            sweepAverages.append(sweep.nsecsElapsed() / 1e6 / 32.0);
        }
        std::sort(sweepAverages.begin(), sweepAverages.end());
        std::sort(allFrames.begin(), allFrames.end());
        const double average = sweepAverages.at(sweepAverages.size() / 2);
        const double p95 = allFrames.at(qBound(0, int(allFrames.size() * 0.95),
                                               int(allFrames.size()) - 1));
        results.append({"canvas tall board continuous zoom", average, 8});
        results.append({"canvas tall board zoom p95 frame", p95, 16});
    }

    // OCR layout refinement runs on every OCR page read (OcrCache::page),
    // including on the GUI thread when an OCR hit or mark is shown. Dense
    // two-column scan page: 2 x 50 lines x 13 words, specks and a figure.
    {
        OcrPage raw;
        raw.status = OcrStatus::Recognized;
        raw.pageSize = QSizeF(612, 792);
        raw.visuals = {QRectF(360, 300, 200, 80)};
        for (int column = 0; column < 2; ++column) {
            for (int para = 0; para < 10; ++para) {
                if (!raw.text.isEmpty()) raw.text += QStringLiteral("\n\n");
                OcrParagraph p;
                p.start = int(raw.text.size());
                for (int line = 0; line < 5; ++line) {
                    if (line > 0) raw.text += QLatin1Char('\n');
                    const qreal y = 60 + (para * 5 + line) * 13.5;
                    for (int w = 0; w < 13; ++w) {
                        if (w > 0) raw.text += QLatin1Char(' ');
                        OcrWord word;
                        word.text = (w % 5 == 4) ? QStringLiteral("i") : QStringLiteral("geometry");
                        word.box = QRectF(20 + column * 300 + w * 21, y, 18, w % 5 == 4 ? 0.8 : 6.5);
                        word.confidence = 90;
                        word.start = int(raw.text.size());
                        raw.text += word.text;
                        word.end = int(raw.text.size());
                        raw.words.append(word);
                        p.box = p.box.isNull() ? word.box : p.box.united(word.box);
                    }
                }
                p.end = int(raw.text.size());
                p.text = raw.text.mid(p.start, p.end - p.start);
                raw.paragraphs.append(p);
            }
        }
        int kept = 0;
        results.append({"OCR page layout refine (1.3k words)", medianMs(30, [&] {
            kept = int(OcrLayout::refine(raw).words.size());
        }), 2});
        if (kept == 0) std::fprintf(stderr, "perf-bench: OCR refine kept no words\n");
    }

    // 9. Block extraction (background, once per document, cached forever):
    //    per-page cost on the 66-page benchmark PDF, geometry from pdfium.
    {
        const QString pdf = data.filePath(QStringLiteral("source0.pdf"));
        QPdfDocument probe;
        probe.load(pdf);
        const int pages = qMax(1, probe.pageCount());
        QVector<SourceBlock> extracted;
        const double total = medianMs(3, [&] {
            QString error;
            extracted = SourceBlockExtractor::extract(pdf, QByteArray(32, 'e'), {}, &error);
        });
        results.append({"block extraction per page", total / pages, 25});

        // Liquid crop drag: selecting text inside a figure/table crop. A
        // dense crop (a whole text page, ~3000 characters) hit-tested per
        // move against its cached pdfium character boxes, plus the repaint.
        {
            SourceBlock crop;
            crop.id = QByteArray(32, 'c');
            crop.recipe = QStringLiteral("visual");
            crop.kind = QStringLiteral("visual");
            crop.page = 0;
            crop.textStart = -1;
            const QSizeF size = probe.pagePointSize(0);
            crop.box = QRectF(QPointF(0, 0), size);
            LiquidView liquid;
            liquid.resize(700, 900);
            liquid.setZoom(1.0);
            liquid.setPdfDocument(&probe);
            liquid.setSourcePath(pdf);
            liquid.setBlocks({crop});
            liquid.show();
            QTest::qWait(50);
            const QString text = probe.getAllText(0).text();
            const int at = int(text.indexOf(QStringLiteral("quick")));
            const QRectF word = probe.getSelectionAtIndex(0, qMax(0, at), 5).boundingRectangle();
            QWidget *port = liquid.viewport();
            const QPoint from = liquid.cropViewPoint(0, word.center()).toPoint();
            QTest::mousePress(port, Qt::LeftButton, {}, from); // builds the char map once
            int cropStep = 0;
            results.append({"liquid crop drag, 8 moves/frame", medianMs(30, [&] {
                for (int m = 0; m < 8; ++m) {
                    const QPoint to = from + QPoint(4 * (cropStep % 80), 3 * (cropStep % 120));
                    ++cropStep;
                    QMouseEvent move(QEvent::MouseMove, to, port->mapToGlobal(to),
                                     Qt::LeftButton, Qt::LeftButton, {});
                    QApplication::sendEvent(port, &move);
                }
                port->repaint();
            }), 8});
            QTest::mouseRelease(port, Qt::LeftButton, {}, from + QPoint(100, 100));
            if (!liquid.hasCropSelection()) {
                std::fprintf(stderr, "perf-bench: liquid crop drag selected nothing\n");
                return 2;
            }
        }

        // Source dock: a mouse move across the dots (hover widens one and
        // the dock is re-placed) plus its repaint; and Ctrl numbering.
        {
            QWidget host; // as in the app: a child of the pane, painted over it
            host.resize(900, 200);
            SourceDock &dock = *new SourceDock(&host);
            QVector<QString> names;
            for (int i = 0; i < 8; ++i) names.append(QStringLiteral("Source document number %1").arg(i));
            dock.setNames(names);
            dock.setCurrent(2);
            dock.resize(dock.preferredWidth(900), SourceDock::kHeight);
            QObject::connect(&dock, &SourceDock::geometryWanted, &dock,
                             [&] { dock.resize(dock.preferredWidth(900), SourceDock::kHeight); });
            host.show();
            dock.show();
            QTest::qWait(50);
            int step = 0;
            results.append({"source dock hover + paint", medianMs(60, [&] {
                const QPointF at(16 + (step++ % 8) * 28 + 12, SourceDock::kHeight / 2.0 + 2);
                QMouseEvent move(QEvent::MouseMove, at, dock.mapToGlobal(at), Qt::NoButton,
                                 Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(&dock, &move);
                dock.repaint();
            }), 1});
            if (dock.hovered() < 0) {
                std::fprintf(stderr, "perf-bench: source dock does not track hover\n");
                return 1;
            }
            bool expanded = false;
            results.append({"source dock Ctrl numbers + paint", medianMs(30, [&] {
                dock.setExpanded(expanded = !expanded);
                dock.repaint();
            }), 2});
        }

        // Activity bar: one progress report per parsed page plus its repaint
        // (and the 25 fps indeterminate frame) must stay far below a frame.
        {
            ActivityBar bar;
            bar.resize(320, 20);
            bar.setJob(QStringLiteral("a"), QStringLiteral("Parsing paper.pdf"), 0, 100);
            bar.setJob(QStringLiteral("b"), QStringLiteral("Indexing paper.pdf"));
            bar.show();
            QTest::qWait(400); // past the show delay
            int page = 0;
            results.append({"activity bar update + paint", medianMs(60, [&] {
                bar.setJob(QStringLiteral("a"), QStringLiteral("Parsing paper.pdf"), ++page % 100, 100);
                bar.repaint();
            }), 1});
            if (!bar.isVisible() || !bar.currentText().contains(QStringLiteral("+1 more"))) {
                std::fprintf(stderr, "perf-bench: activity bar not showing jobs\n");
                return 1;
            }
            bar.finishJob(QStringLiteral("a"));
            bar.finishJob(QStringLiteral("b"));
            if (bar.isVisible()) {
                std::fprintf(stderr, "perf-bench: activity bar stays after its jobs finished\n");
                return 1;
            }
        }
        int lines = 0;
        for (const SourceBlock &block : extracted) lines += int(block.text.count(QLatin1Char('\n'))) + 1;
        if (extracted.isEmpty() || !Pdfium::api()) {
            std::fprintf(stderr, "perf-bench: extraction failed (pdfium: %s)\n",
                         qPrintable(Pdfium::loadError()));
            return 2;
        }
    }

    // Canvas screen integration: create one from New work, add a text object
    // and a camera view, and enter Read mode on the same canvas.
    {
        QMetaObject::invokeMethod(&window, "openNewWork", Qt::DirectConnection);
        QApplication::processEvents();
        QPushButton *canvasChoice = nullptr;
        for (QPushButton *button : window.findChildren<QPushButton *>()) {
            if ((button->text() == QStringLiteral("Create canvas")
                 || button->accessibleName() == QStringLiteral("Create canvas"))
                && button->isVisible()) {
                canvasChoice = button;
                break;
            }
        }
        if (!canvasChoice) {
            std::fprintf(stderr, "perf-bench: New work has no Create canvas choice\n");
            return 2;
        }
        canvasChoice->click();
        QApplication::processEvents();
        auto *canvas = window.findChild<CanvasWidget *>();
        if (!canvas) {
            std::fprintf(stderr, "perf-bench: canvas screen missing\n");
            return 2;
        }
        canvas->addTextObject();
        canvas->addView();
        canvas->setMode(CanvasWidget::Mode::Read);
        canvas->setRoutePosition(0);
        if (canvas->canvas().objects.size() != 1 || canvas->views().size() != 1
            || canvas->mode() != CanvasWidget::Mode::Read) {
            std::fprintf(stderr, "perf-bench: canvas screen editing failed\n");
            return 2;
        }
    }

    bool ok = true;
    std::printf("%-28s %10s %10s\n", "metric", "median", "budget");
    for (const Result &r : results) {
        const double budget = r.budget * scale;
        const bool pass = r.ms <= budget;
        ok = ok && pass;
        std::printf("%-28s %8.2f ms %7.1f ms  %s\n", r.name, r.ms, budget, pass ? "ok" : "OVER BUDGET");
    }
    return ok ? 0 : 1;
}
