// Performance regression test. Performance is the key requirement for this
// app (see CLAUDE.md): every hot path has a time budget, and `ctest` fails if
// a change pushes any of them over.
//
// Runs the real MainWindow offscreen against a throwaway data directory and
// generated PDFs (no user data). Each metric is the median of several runs.
//
//   ./perf-bench            check budgets (exit 1 on regression)
//   MYELIN_PERF_SCALE=2     loosen every budget 2x (slow CI machines)

#include "anchor.h"
#include "mainwindow.h"
#include "markdowneditor.h"
#include "pdfselectionview.h"
#include "searchindex.h"
#include "searchpalette.h"
#include "sourcepane.h"
#include "theme.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfWriter>
#include <QPushButton>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cstdio>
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

} // namespace

int main(int argc, char **argv)
{
    QTemporaryDir data;
    qputenv("XDG_DATA_HOME", data.path().toUtf8());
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
    QApplication::processEvents();

    auto *pane = window.findChild<SourcePane *>();
    auto *list = window.findChild<QListWidget *>();
    auto *editor = window.findChild<MarkdownEditor *>();
    PdfSelectionView *pdfView = nullptr;
    for (QPdfView *v : window.findChildren<QPdfView *>()) {
        pdfView = dynamic_cast<PdfSelectionView *>(v);
        if (pdfView) break;
    }
    QPushButton *newNote = nullptr;
    for (auto *b : window.findChildren<QPushButton *>()) {
        if (b->objectName() == QLatin1String("Primary")) newNote = b;
    }
    if (!pane || !list || !editor || !pdfView || !newNote) {
        std::fprintf(stderr, "perf-bench: UI structure changed, update the benchmark\n");
        return 2;
    }

    // Two notes, each with its own 15 MB PDF and 5 pinned quotes.
    for (int n = 0; n < 2; ++n) {
        const QString pdf = data.filePath(QStringLiteral("source%1.pdf").arg(n));
        writePdf(pdf);
        newNote->click();
        pane->addDocumentPath(pdf);
        const QString copy = pane->documents().value(0);
        QPdfDocument doc;
        doc.load(copy);
        const QByteArray sha = AnchorResolver::fileSha256(copy);
        for (int k = 0; k < 5; ++k) {
            const QString text = doc.getAllText(k * 10).text();
            emit pane->quotePinned(AnchorResolver::make(text, k * 10, 10, 40, sha, 1, copy));
        }
    }
    QApplication::processEvents();

    QVector<Result> results;

    // 1. Switching notes.
    int row = 0;
    results.append({"note switch", medianMs(10, [&] {
        row ^= 1;
        list->setCurrentRow(row);
        QApplication::processEvents();
    }), 100});

    // 2. Full window render (theme / painting cost).
    results.append({"full window render", medianMs(30, [&] { window.grab(); }), 6});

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
