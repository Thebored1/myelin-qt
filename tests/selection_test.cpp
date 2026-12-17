#include "liquidview.h"
#include "pdfselectionview.h"
#include "sourceblock.h"
#include "sourcemark.h"
#include "theme.h"

#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QImage>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPageSize>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfWriter>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QWheelEvent>

#include <cstdio>

static int failures = 0;

static void check(bool condition, const char *what)
{
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

class TestPdfView : public PdfSelectionView
{
public:
    using PdfSelectionView::mouseDoubleClickEvent;
    using PdfSelectionView::mousePressEvent;
    using PdfSelectionView::mouseReleaseEvent;
    using PdfSelectionView::mouseMoveEvent;
};

static QPointF viewportPoint(const PdfSelectionView &view, int page, const QPointF &pagePoint)
{
    const QRectF rect = view.pageRect(page);
    const QSizeF points = view.document()->pagePointSize(page);
    if (rect.isEmpty() || points.isEmpty()) return {};
    return rect.topLeft() + QPointF(pagePoint.x() * rect.width() / points.width(),
                                    pagePoint.y() * rect.height() / points.height());
}

static void mouse(TestPdfView &view, QEvent::Type type, const QPointF &at,
                  Qt::KeyboardModifiers modifiers = {}, Qt::MouseButton button = Qt::LeftButton)
{
    QMouseEvent event(type, at, view.viewport()->mapToGlobal(at.toPoint()), button,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                      modifiers);
    if (type == QEvent::MouseButtonPress) view.mousePressEvent(&event);
    else if (type == QEvent::MouseButtonDblClick) view.mouseDoubleClickEvent(&event);
    else if (type == QEvent::MouseMove) view.mouseMoveEvent(&event);
    else view.mouseReleaseEvent(&event);
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Myelin Notes"));
    QApplication::setOrganizationName(QStringLiteral("Myelin"));
    Theme::apply(app);

    QTemporaryDir dir;
    const QString pdfPath = dir.filePath(QStringLiteral("selection.pdf"));
    {
        QPdfWriter writer(pdfPath);
        writer.setPageSize(QPageSize(QPageSize::A4));
        writer.setResolution(72);
        QPainter p(&writer);
        p.setFont(QFont(QStringLiteral("DejaVu Sans"), 11));
        p.drawText(QPointF(50, 60), QStringLiteral("Introduction"));
        p.drawText(QPointF(50, 80), QStringLiteral("First line of the paragraph."));
        p.drawText(QPointF(50, 100), QStringLiteral("Second line follows here."));
    }

    QPdfDocument document;
    document.load(pdfPath);
    for (int i = 0; i < 100 && document.status() != QPdfDocument::Status::Ready; ++i) {
        QApplication::processEvents();
        QThread::msleep(10);
    }
    check(document.status() == QPdfDocument::Status::Ready, "selection-test PDF loads");
    const QString pageText = document.getAllText(0).text();
    check(!pageText.isEmpty(), "selection-test PDF has text");

    TestPdfView view;
    view.resize(900, 1000);
    view.setDocument(&document);
    view.setSourcePath(pdfPath); // pdfium hit-testing, as in the app
    view.setPageMode(QPdfView::PageMode::MultiPage);
    view.setZoomMode(QPdfView::ZoomMode::FitToWidth);
    view.show();
    QApplication::processEvents();
    check(!view.pageRect(0).isEmpty(), "page is laid out");

    // A known span selects exactly its characters.
    if (pageText.size() >= 20) {
        view.selectSpan(0, 5, 15);
        check(view.hasSelection(), "selectSpan selects");
        check(view.selectedText() == pageText.mid(5, 15), "selected text is the exact slice");
    }

    // Ctrl+A selects the page, matching LiquidView's select-all.
    view.clearSelection();
    {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
        QApplication::sendEvent(&view, &key);
    }
    check(view.hasSelection(), "Ctrl+A selects the page");
    check(view.selectedText() == pageText, "Ctrl+A selects all page text");

    // The selection is one band per text line: no white seams between the
    // glyph boxes the PDF engine returns.
    {
        const QImage img = view.viewport()->grab().toImage();
        int bands = 0;
        int seamed = 0;
        for (int y = 0; y < img.height(); ++y) {
            int first = -1, last = -1, tinted = 0;
            for (int x = 0; x < img.width(); ++x) {
                const QColor c = img.pixelColor(x, y);
                if (c.blue() > c.red() + 8 && c.blue() > 150) {
                    ++tinted;
                    if (first < 0) first = x;
                    last = x;
                }
            }
            if (tinted < 20 || last - first < 40) continue;
            int white = 0;
            bool seam = false;
            for (int x = first + 1; x < last; ++x) {
                if (qGray(img.pixelColor(x, y).rgb()) > 252) {
                    if (++white > 3) seam = true;
                } else {
                    white = 0;
                }
            }
            if (seam) ++seamed;
            else ++bands;
        }
        check(bands > 0 && seamed == 0, "selection paints continuous line bands");
    }

    // Ctrl+= / Ctrl+- zoom, Ctrl+0 restores fit-to-width.
    view.setZoomMode(QPdfView::ZoomMode::FitToWidth);
    const qreal before = view.zoomFactor();
    {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_Equal, Qt::ControlModifier);
        QApplication::sendEvent(&view, &key);
    }
    check(view.zoomMode() == QPdfView::ZoomMode::Custom, "Ctrl+= switches to custom zoom");
    check(!qFuzzyCompare(before, view.zoomFactor()), "Ctrl+= changes the zoom factor");
    {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_0, Qt::ControlModifier);
        QApplication::sendEvent(&view, &key);
    }
    check(view.zoomMode() == QPdfView::ZoomMode::FitToWidth, "Ctrl+0 restores fit-to-width");

    // Ctrl+wheel zooms the PDF view, as it does in liquid.
    view.setZoomMode(QPdfView::ZoomMode::FitToWidth);
    {
        const QPoint at(120, 120);
        QWheelEvent wheel(QPointF(at), view.viewport()->mapToGlobal(at), QPoint(),
                          QPoint(0, 120), Qt::NoButton, Qt::ControlModifier,
                          Qt::NoScrollPhase, false);
        QApplication::sendEvent(view.viewport(), &wheel);
    }
    check(view.zoomMode() == QPdfView::ZoomMode::Custom, "Ctrl+wheel zooms the PDF view");
    view.setZoomMode(QPdfView::ZoomMode::FitToWidth);

    // Home/End and PageUp/PageDown move the reading position, like liquid.
    view.verticalScrollBar()->setValue(0);
    {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_End, Qt::NoModifier);
        QApplication::sendEvent(&view, &key);
    }
    check(view.verticalScrollBar()->value() > 0, "End scrolls the PDF view");

    // Shift-click extends the selection from its start to the clicked point.
    view.selectSpan(0, 0, 5);
    const QPointF secondLine = viewportPoint(view, 0, QPointF(150, 100));
    check(!secondLine.isNull(), "second line has a viewport position");
    mouse(view, QEvent::MouseButtonPress, secondLine, Qt::ShiftModifier);
    check(view.hasSelection() && view.selectedText().size() > 5,
          "shift-click extends the page selection");

    // Drag selection: the live preview comes from cached pdfium boxes and
    // the exact QtPdf selection is committed once on release.
    {
        const QPointF from = viewportPoint(view, 0, QPointF(55, 80));
        const QPointF to = viewportPoint(view, 0, QPointF(190, 80));
        mouse(view, QEvent::MouseButtonPress, from);
        mouse(view, QEvent::MouseMove, to);
        QApplication::processEvents();
        check(!view.viewport()->grab().isNull(), "drag preview paints");
        mouse(view, QEvent::MouseButtonRelease, to);
        check(view.hasSelection()
                  && view.selectedText().startsWith(QStringLiteral("First"))
                  && view.selectedText().contains(QStringLiteral("line")),
              "PDF drag commits the exact QtPdf selection on release");
    }

    // Triple-click asks the block callback for the paragraph, exactly like
    // LiquidView's triple-click.
    bool asked = false;
    view.setParagraphCallback([&](int page, int offset, int *start, int *end) {
        asked = true;
        check(page == 0, "paragraph callback page");
        check(offset >= 0, "paragraph callback offset");
        *start = 0;
        *end = qMin(20, int(pageText.size()));
        return true;
    });
    const QPointF title = viewportPoint(view, 0, QPointF(75, 80));
    mouse(view, QEvent::MouseButtonPress, title);
    mouse(view, QEvent::MouseButtonDblClick, title);
    mouse(view, QEvent::MouseButtonPress, title);
    check(asked, "triple-click asks for the paragraph block");
    check(view.selectedText() == pageText.left(qMin(20, int(pageText.size()))),
          "triple-click selects the paragraph span");

    // A click anywhere inside a word lands on it (QtPdf's own hit-test
    // missed about 4 clicks in 5, between glyph strokes).
    {
        int probes = 0, hits = 0;
        for (int i = 0; i < pageText.size(); ++i) {
            if (!pageText.at(i).isLetter() || (i > 0 && pageText.at(i - 1).isLetter())) continue;
            int e = i;
            while (e < pageText.size() && pageText.at(e).isLetter()) ++e;
            const QPdfSelection word = document.getSelectionAtIndex(0, i, e - i);
            if (word.bounds().isEmpty()) continue;
            const QRectF box = word.bounds().first().boundingRect();
            for (int k = 1; k < 8; ++k) {
                const int at = view.hitTest(0, QPointF(box.left() + box.width() * k / 8.0, box.center().y()));
                ++probes;
                if (at >= i && at < e) ++hits;
            }
        }
        check(probes > 0 && hits * 100 >= probes * 95, "clicks inside words hit them");
    }

    // Double-click a word, keep the button down and drag: the selection
    // grows a whole word at a time, forwards and backwards.
    {
        view.setParagraphCallback({});
        const QPointF first = viewportPoint(view, 0, QPointF(60, 80));
        const QPointF inParagraph = viewportPoint(view, 0, QPointF(185, 80));
        mouse(view, QEvent::MouseButtonPress, first);
        mouse(view, QEvent::MouseButtonRelease, first);
        QTest::qWait(QApplication::doubleClickInterval() + 50); // not a triple-click
        mouse(view, QEvent::MouseButtonPress, first);
        mouse(view, QEvent::MouseButtonDblClick, first);
        mouse(view, QEvent::MouseMove, inParagraph);
        QApplication::processEvents(); // moves are resolved once per pass
        mouse(view, QEvent::MouseButtonRelease, inParagraph);
        const QString forward = view.selectedText();
        check(forward.startsWith(QStringLiteral("First")) && forward.contains(QStringLiteral("paragraph")),
              "PDF double-click drag extends forwards by whole words");

        QTest::qWait(QApplication::doubleClickInterval() + 50);
        const QPointF follows = viewportPoint(view, 0, QPointF(140, 100));
        const QPointF second = viewportPoint(view, 0, QPointF(56, 100));
        mouse(view, QEvent::MouseButtonPress, follows);
        mouse(view, QEvent::MouseButtonDblClick, follows);
        mouse(view, QEvent::MouseMove, second);
        QApplication::processEvents();
        mouse(view, QEvent::MouseButtonRelease, second);
        const QString backward = view.selectedText();
        check(backward.startsWith(QStringLiteral("Second")) && backward.contains(QStringLiteral("follows")),
              "PDF double-click drag extends backwards by whole words");
    }

    // Liquid: one highlight across two blocks paints and selects both, and
    // select-all is available from the same key sequence as the PDF view.
    QVector<SourceBlock> blocks;
    const QByteArray docSha(32, 'c');
    for (int i = 0; i < 3; ++i) {
        SourceBlock block;
        block.docSha256 = docSha;
        block.recipe = QStringLiteral("text");
        block.recipeVersion = SourceBlockRules::kTextRecipeVersion;
        block.page = 0;
        block.order = i;
        block.box = QRectF(72, 72 + i * 20, 450, 18);
        block.kind = QStringLiteral("paragraph");
        block.text = QStringList{QStringLiteral("Alpha beta gamma."),
                                 QStringLiteral("Delta epsilon zeta."),
                                 QStringLiteral("Eta theta iota.")}.at(i);
        block.textStart = i * 18;
        block.textEnd = block.textStart + int(block.text.size());
        block.id = SourceBlockRules::makeTextId(docSha, 0, block.box, block.text, 3);
        blocks.append(block);
    }
    LiquidView liquid;
    liquid.resize(600, 400);
    liquid.show();
    liquid.setZoom(1.0);
    check(qAbs(liquid.readingColumnWidth() - Theme::ReadingColumnPx) < 0.5,
          "liquid prose measure is the shared reading column");
    liquid.setZoom(1.5);
    check(qAbs(liquid.readingColumnWidth() - Theme::ReadingColumnPx * 1.5) < 0.5,
          "liquid reading column scales with zoom");
    liquid.setZoom(1.0);
    liquid.setBlocks(blocks);
    QApplication::processEvents();
    check(liquid.blocks().size() == 3, "liquid holds all text blocks");
    const QVector<LiquidView::Mark> marks{
        {blocks.at(0).id, 0, 5, QColor(255, 214, 64, 150)},
        {blocks.at(1).id, 0, 5, QColor(255, 214, 64, 150)}};
    liquid.setHighlights(marks, true);
    liquid.setMarks(marks);
    check(liquid.markCount() == 2, "liquid keeps every pinned mark");
    check(liquid.hasTransientHighlight(), "liquid multi-block highlight is active");
    liquid.viewport()->repaint();
    const QPixmap shot = liquid.grab();
    check(!shot.isNull(), "liquid paints multi-block highlights");
    liquid.selectSpans(marks);
    check(liquid.hasSelection(), "liquid selectSpans selects");
    const auto spans = liquid.selectionSpans();
    check(spans.size() == 2, "selection covers both marked blocks");
    if (spans.size() == 2) {
        check(spans.at(0).text == QStringLiteral("Alpha beta gamma."),
              "first selected span runs to the block end");
        check(spans.at(1).text == QStringLiteral("Delta"), "second selected span");
    }
    liquid.clearAnchorHighlight();
    check(!liquid.hasTransientHighlight(), "liquid clears transient highlight");
    {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
        QApplication::sendEvent(&liquid, &key);
    }
    check(liquid.hasSelection() && liquid.selectionSpans().size() == 3,
          "liquid Ctrl+A selects every block");

    // Liquid: double-click a word and drag, the selection grows by words.
    {
        QWidget *vp = liquid.viewport();
        auto send = [&](QEvent::Type type, const QPointF &at) {
            QMouseEvent event(type, at, vp->mapToGlobal(at.toPoint()), Qt::LeftButton,
                              type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, {});
            QApplication::sendEvent(vp, &event);
        };
        // Find a row where both "Alpha" and "gamma" can be double-clicked.
        QPointF alpha, gamma;
        for (int y = 0; y < 120 && gamma.isNull(); y += 3) {
            QPointF a, g;
            for (int x = 0; x < 600; x += 4) {
                send(QEvent::MouseButtonDblClick, QPointF(x, y));
                send(QEvent::MouseButtonRelease, QPointF(x, y));
                const QString word = liquid.selectedText();
                if (word == QStringLiteral("Alpha") && a.isNull()) a = QPointF(x, y);
                if (word == QStringLiteral("gamma") && g.isNull()) g = QPointF(x, y);
            }
            if (!a.isNull() && !g.isNull()) { alpha = a; gamma = g; }
        }
        check(!alpha.isNull() && !gamma.isNull(), "liquid words can be double-clicked");
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        send(QEvent::MouseButtonDblClick, alpha);
        send(QEvent::MouseMove, gamma);
        send(QEvent::MouseButtonRelease, gamma);
        check(liquid.selectedText() == QStringLiteral("Alpha beta gamma"),
              "liquid double-click drag selects whole words");
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        send(QEvent::MouseButtonDblClick, gamma);
        send(QEvent::MouseMove, alpha + QPointF(4, 0));
        send(QEvent::MouseButtonRelease, alpha + QPointF(4, 0));
        check(liquid.selectedText() == QStringLiteral("Alpha beta gamma"),
              "liquid double-click drag backwards selects whole words");
    }

    // Liquid crops: text inside a figure/table crop is selectable through
    // pdfium's character boxes; a click off the text opens the lightbox.
    {
        SourceBlock crop;
        crop.id = QByteArray(32, 'v');
        crop.recipe = QStringLiteral("visual");
        crop.kind = QStringLiteral("visual");
        crop.page = 0;
        crop.textStart = -1;
        crop.box = QRectF(40, 40, 360, 75);
        LiquidView cropView;
        cropView.resize(700, 500);
        cropView.setZoom(1.0);
        cropView.setPdfDocument(&document);
        cropView.setSourcePath(pdfPath);
        cropView.setBlocks({crop});
        cropView.show();
        QApplication::processEvents();
        QWidget *vp = cropView.viewport();
        auto send = [&](QEvent::Type type, const QPointF &at, Qt::KeyboardModifiers mods = {}) {
            QMouseEvent event(type, at, vp->mapToGlobal(at.toPoint()), Qt::LeftButton,
                              type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, mods);
            QApplication::sendEvent(vp, &event);
        };
        auto wordBox = [&](const QString &word) {
            const int at = int(pageText.indexOf(word));
            return at < 0 ? QRectF() : document.getSelectionAtIndex(0, at, int(word.size())).boundingRectangle();
        };
        const QRectF first = wordBox(QStringLiteral("First"));
        const QRectF paragraph = wordBox(QStringLiteral("paragraph"));
        const QRectF second = wordBox(QStringLiteral("Second"));
        check(!first.isEmpty() && !paragraph.isEmpty() && !second.isEmpty(), "crop words located");
        // Drag from the start of "First" to the end of "paragraph".
        const QPointF from = cropView.cropViewPoint(0, QPointF(first.left() + 1, first.center().y()));
        const QPointF to = cropView.cropViewPoint(0, QPointF(paragraph.right() - 1, paragraph.center().y()));
        send(QEvent::MouseButtonPress, from);
        send(QEvent::MouseMove, to);
        send(QEvent::MouseButtonRelease, to);
        check(cropView.hasCropSelection(), "drag in a crop selects its text");
        check(cropView.selectedText() == QStringLiteral("First line of the paragraph"),
              "crop selection copies the characters dragged over");
        if (cropView.selectedText() != QStringLiteral("First line of the paragraph"))
            std::printf("  got: %s\n", qPrintable(cropView.selectedText()));
        check(cropView.selectionSpans().isEmpty(), "crop text is not pinned as a page span");
        {
            QPixmap shot = cropView.grab(); // paints the selection runs
            check(!shot.isNull(), "crop selection paints");
        }
        // Double-click a word, drag to the next line: whole words.
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        const QPointF line = cropView.cropViewPoint(0, wordBox(QStringLiteral("line")).center());
        send(QEvent::MouseButtonPress, line);
        send(QEvent::MouseButtonRelease, line);
        send(QEvent::MouseButtonDblClick, line);
        check(cropView.selectedText() == QStringLiteral("line"), "double-click in a crop selects the word");
        const QPointF secondAt = cropView.cropViewPoint(0, QPointF(second.left() + 2, second.center().y()));
        send(QEvent::MouseMove, secondAt);
        send(QEvent::MouseButtonRelease, secondAt);
        check(cropView.selectedText() == QStringLiteral("line of the paragraph.\nSecond"),
              "crop word drag extends by words across lines");
        if (cropView.selectedText() != QStringLiteral("line of the paragraph.\nSecond"))
            std::printf("  got: %s\n", qPrintable(cropView.selectedText()));
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        const QPointF paraAt = cropView.cropViewPoint(0, paragraph.center());
        send(QEvent::MouseButtonDblClick, paraAt);
        send(QEvent::MouseMove, line + QPointF(2, 0));
        send(QEvent::MouseButtonRelease, line + QPointF(2, 0));
        check(cropView.selectedText() == QStringLiteral("line of the paragraph"),
              "crop word drag backwards selects whole words");
        send(QEvent::MouseButtonDblClick, line);
        send(QEvent::MouseMove, secondAt);
        send(QEvent::MouseButtonRelease, secondAt);
        // Ctrl+C puts it on the clipboard.
        {
            QKeyEvent key(QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier);
            QApplication::sendEvent(&cropView, &key);
            check(QApplication::clipboard()->text() == cropView.selectedText(), "Ctrl+C copies crop text");
        }
        // A click off the text opens the lightbox and clears the selection.
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        const int before = int(cropView.findChildren<QWidget *>(Qt::FindDirectChildrenOnly).size());
        const QPointF blank = cropView.cropViewPoint(0, QPointF(380, 45));
        send(QEvent::MouseButtonPress, blank);
        send(QEvent::MouseButtonRelease, blank);
        check(!cropView.hasSelection(), "a click off crop text clears the selection");
        check(cropView.findChildren<QWidget *>(Qt::FindDirectChildrenOnly).size() == before + 1,
              "a click off crop text opens the figure");
    }

    // Liquid Ctrl+F: every match highlighted, the current one selected; next
    // and previous wrap.
    {
        const QPair<int, int> first = liquid.findStep(QStringLiteral("a"), 0);
        check(first.second > 1 && first.first >= 0, "liquid find counts matches");
        check(liquid.highlightCount() == first.second + 1, "liquid find highlights every match");
        check(liquid.selectedText().compare(QStringLiteral("a"), Qt::CaseInsensitive) == 0,
              "liquid find selects the current match");
        const QPair<int, int> back = liquid.findStep(QStringLiteral("a"), -1);
        check(back.first == (first.first + first.second - 1) % first.second, "liquid find previous wraps");
        const QPair<int, int> none = liquid.findStep(QStringLiteral("zzzz"), 0);
        check(none.first == -1 && none.second == 0, "liquid find with no match");
        liquid.clearFind();
    }

    liquid.resize(600, 60);
    QApplication::processEvents();
    liquid.verticalScrollBar()->setValue(0);
    {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_PageDown, Qt::NoModifier);
        QApplication::sendEvent(&liquid, &key);
    }
    check(liquid.verticalScrollBar()->value() > 0, "PageDown scrolls the liquid view");

    // Resizing holds the reading position: a drag-resize (many events,
    // narrower then back) keeps the same text at the top of the liquid view
    // and the same spot of the same page in the PDF view.
    {
        QVector<SourceBlock> longBlocks;
        for (int i = 0; i < 120; ++i) {
            SourceBlock block;
            block.docSha256 = QByteArray(32, 'r');
            block.recipe = QStringLiteral("text");
            block.page = i / 10;
            block.order = i;
            block.box = QRectF(72, 72 + (i % 10) * 60, 450, 50);
            block.kind = QStringLiteral("paragraph");
            block.text = QStringLiteral("Paragraph %1. ").arg(i)
                + QStringLiteral("Words that wrap across several lines of the column when it narrows. ").repeated(4);
            block.textStart = (i % 10) * 400;
            block.textEnd = block.textStart + int(block.text.size());
            block.id = SourceBlockRules::makeTextId(block.docSha256, block.page, block.box, block.text, 3);
            longBlocks.append(block);
        }
        LiquidView reader;
        reader.resize(700, 500);
        reader.setZoom(1.0);
        reader.show();
        reader.setBlocks(longBlocks);
        QApplication::processEvents();
        reader.verticalScrollBar()->setValue(reader.verticalScrollBar()->maximum() / 2 + 37);
        QApplication::processEvents();
        // Start mid-paragraph: a line well past the block's first.
        for (int k = 0; k < 60 && reader.topTextPosition().second < 120; ++k) {
            reader.verticalScrollBar()->setValue(reader.verticalScrollBar()->value() + 7);
            QApplication::processEvents();
        }
        const QPair<int, int> before = reader.topTextPosition();
        bool steady = true;
        for (int step = 0; step < 20; ++step) {
            reader.resize(700 - step * 15, 500);
            QApplication::processEvents();
            const QPair<int, int> now = reader.topTextPosition();
            // The held character stays on the top line (its line start may
            // move back as the text rewraps).
            if (now.first != before.first || now.second > before.second || before.second - now.second > 70) {
                if (steady) std::printf("  drift at step %d: %d:%d -> %d:%d\n", step, before.first, before.second, now.first, now.second);
                steady = false;
            }
        }
        for (int step = 19; step >= 0; --step) {
            reader.resize(700 - step * 15, 500);
            QApplication::processEvents();
        }
        QTest::qWait(50); // idle refinement of off-screen heights must not move it either
        const QPair<int, int> after = reader.topTextPosition();
        check(before.second >= 120, "liquid resize test starts mid-paragraph");
        check(steady, "liquid keeps the top line's text while the width changes");
        check(after == before, "liquid returns to the exact line after a resize drag");
        if (after != before) std::printf("  before %d:%d after %d:%d\n", before.first, before.second, after.first, after.second);

        const QString pagesPdf = dir.filePath(QStringLiteral("pages.pdf"));
        {
            QPdfWriter writer(pagesPdf);
            writer.setPageSize(QPageSize(QPageSize::A4));
            writer.setResolution(72);
            QPainter p(&writer);
            for (int page = 0; page < 12; ++page) {
                if (page) writer.newPage();
                p.drawText(QPointF(50, 60), QStringLiteral("Page %1").arg(page));
            }
        }
        QPdfDocument pagesDoc;
        pagesDoc.load(pagesPdf);
        TestPdfView pdf;
        pdf.resize(800, 600);
        pdf.setDocument(&pagesDoc);
        pdf.setPageMode(QPdfView::PageMode::MultiPage);
        pdf.setZoomMode(QPdfView::ZoomMode::FitToWidth);
        pdf.show();
        QApplication::processEvents();
        auto spot = [&] {
            for (int page = 0; page < pagesDoc.pageCount(); ++page) {
                const QRectF r = pdf.pageRect(page);
                if (r.bottom() > 0) return qMakePair(page, r.height() > 0 ? -r.top() / r.height() : 0.0);
            }
            return qMakePair(-1, 0.0);
        };
        const QRectF six = pdf.pageRect(6);
        pdf.verticalScrollBar()->setValue(pdf.verticalScrollBar()->value() + int(six.top() + six.height() * 0.3));
        QApplication::processEvents();
        const auto pdfBefore = spot();
        bool pdfSteady = true;
        for (int step = 0; step < 20; ++step) {
            pdf.resize(800 - step * 20, 600);
            QApplication::processEvents();
            const auto now = spot();
            if (now.first != pdfBefore.first || qAbs(now.second - pdfBefore.second) > 0.01) pdfSteady = false;
        }
        check(pdfBefore.first == 6, "PDF scrolled into page 7");
        check(pdfSteady, "PDF keeps the same spot of the same page while the width changes");
    }

    // Page annotations: indexed per page, selectable/deletable, with undo and
    // redo; painting never touches marks on other pages.
    {
        view.setTool(PdfSelectionView::Tool::Select);
        view.verticalScrollBar()->setValue(0);
        QApplication::processEvents();
        SourceMark mark;
        mark.id = QStringLiteral("ann-1");
        mark.page = 0;
        mark.kind = SourceMarkKind::Box;
        mark.rect = QRectF(60, 70, 40, 30);
        mark.color = QColor(255, 120, 40);
        mark.width = 2.0;
        mark.created = mark.modified = QDateTime::currentDateTime();
        view.addAnnotation(mark);
        check(view.annotations().size() == 1, "annotation is added");
        const QPointF at = viewportPoint(view, 0, QPointF(75, 80));
        mouse(view, QEvent::MouseButtonPress, at);
        mouse(view, QEvent::MouseButtonRelease, at);
        check(view.hasSelectedMark(), "clicking an annotation selects it");
        view.deleteSelectedMark();
        check(view.annotations().isEmpty(), "selected annotation is deleted");
        view.undo();
        check(view.annotations().size() == 1, "undo restores the annotation");
        view.redo();
        check(view.annotations().isEmpty(), "redo removes it again");
        view.addAnnotation(mark);
        check(!view.viewport()->grab().toImage().isNull(), "annotations paint");
        view.setTool(PdfSelectionView::Tool::Text);
        view.setAnnotations({});
    }

    std::printf("%s (%d failures)\n",
                failures ? "selection tests FAILED" : "selection tests ok", failures);
    return failures ? 1 : 0;
}