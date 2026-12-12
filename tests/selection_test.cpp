#include "liquidview.h"
#include "pdfselectionview.h"
#include "sourceblock.h"
#include "theme.h"

#include <QApplication>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPageSize>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfWriter>
#include <QScrollBar>
#include <QTemporaryDir>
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

    liquid.resize(600, 60);
    QApplication::processEvents();
    liquid.verticalScrollBar()->setValue(0);
    {
        QKeyEvent key(QEvent::KeyPress, Qt::Key_PageDown, Qt::NoModifier);
        QApplication::sendEvent(&liquid, &key);
    }
    check(liquid.verticalScrollBar()->value() > 0, "PageDown scrolls the liquid view");

    std::printf("%s (%d failures)\n",
                failures ? "selection tests FAILED" : "selection tests ok", failures);
    return failures ? 1 : 0;
}