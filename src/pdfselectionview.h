#pragma once

#include "sourcemark.h"

#include <QColor>
#include <QPdfSelection>
#include <QPdfView>
#include <QPoint>
#include <QRectF>
#include <QString>
#include <QHash>
#include <QPdfSelection>
#include <QVector>

#include <QList>
#include <QPolygonF>

#include <functional>
#include <optional>

class HistoryStore;

// QPdfView renders pages but has no text selection. This adds it: drag to
// select (live highlight), double-click for a word, triple-click for the
// block/paragraph, shift-click to extend, Ctrl+A for the page, Ctrl+C and
// the context menu to copy. Selections are confined to one page because an
// anchor is one span on one page; QPdfSelection indices are already
// page-local. The same operations exist in LiquidView.
class PdfSelectionView : public QPdfView
{
public:
    explicit PdfSelectionView(QWidget *parent = nullptr);
    ~PdfSelectionView() override;
    // The file behind document(): clicks are hit-tested with pdfium on it
    // (QtPdf's own hit-test misses most points between glyph strokes).
    void setSourcePath(const QString &path);
    // Test hook: the character a click at `pagePoint` (page points) lands on.
    int hitTest(int page, QPointF pagePoint) const { return charAt(page, pagePoint); }

    using SelectionCallback = std::function<void(const QString &text, int start, int end, int page)>;
    void setSelectionCallback(SelectionCallback callback);
    // Called when a click outside a transient (search-hit) highlight clears
    // it, so the owner can drop its "Found paragraph" status too.
    void setTransientClearedCallback(std::function<void()> callback);
    void setPinCallback(std::function<void()> callback);
    // Maps a page-local character offset to the containing source block's
    // page span. Returns false when the block is visual or not loaded; the
    // view then falls back to the text line under the click.
    using ParagraphCallback = std::function<bool(int page, int offset, int *start, int *end)>;
    void setParagraphCallback(ParagraphCallback callback);

    // Source marks: highlights, ink, labels and shapes in page space.
    enum class Tool
    {
        Text,
        Select,
        Highlight,
        Ink,
        Label,
        Box,
        Ellipse,
        Line,
        Arrow,
        Region,
        Pan,
        Eraser,
    };
    void setTool(Tool tool);
    Tool tool() const { return m_tool; }
    void setMarkColor(const QColor &color);
    QColor markColor() const { return m_markColor; }
    void setMarkWidth(qreal width);
    qreal markWidth() const { return m_markWidth; }
    void setDocumentSha(const QByteArray &sha);
    void setAnnotations(const QVector<SourceMark> &marks);
    const QVector<SourceMark> &annotations() const { return m_annotations; }
    void addAnnotation(const SourceMark &mark);
    void setAnnotationsChangedCallback(std::function<void()> callback);
    void setSelectionChangedCallback(std::function<void()> callback);
    void setRegionSelectedCallback(std::function<void(int page, const QRectF &rect)> callback);
    void setMarkupVisible(bool visible);
    bool markupVisible() const { return m_markupVisible; }
    // Zoom the page so the page-space rect fills most of the viewport and
    // bring it into view. Used by the Frame/region tool.
    void zoomToRect(int page, const QRectF &rect);
    bool hasSelectedMark() const { return m_selectedMark >= 0; }
    void deleteSelectedMark();
    void setSelectedMarkColor(const QColor &color);
    void setSelectedMarkWidth(qreal width);
    // Undo/redo covers marks. With a HistoryStore attached the revision log
    // is persisted per document SHA across restarts.
    void setHistoryStore(HistoryStore *store);
    void flushHistory();
    bool restoreHistoryRevision(qint64 revisionId);
    bool hasHistory() const;
    bool canUndo() const;
    bool canRedo() const;
    void undo();
    void redo();

    bool hasSelection() const { return m_selectionPage >= 0 && m_selection && m_selection->isValid(); }
    QString selectedText() const { return hasSelection() ? m_selection->text() : QString(); }
    void clearSelection();

    // Persistent highlight for the anchor under the editor cursor.
    // A transient highlight belongs to a search hit and disappears on the
    // next click outside it; a permanent one tracks an anchor under the cursor.
    void setHighlight(int page, int start, int length, const QColor &color,
                      bool transient = false);
    // Highlight boxes for OCR pages, where QtPdf has no text geometry. Boxes
    // are page points; the page is still real and navigable.
    void setOcrHighlight(int page, const QVector<QRectF> &boxes, const QColor &color,
                         bool transient = false);
    void clearHighlight();
    bool highlightIsTransient() const {
        return m_highlightTransient || m_ocrHighlightTransient;
    }
    bool hasOcrHighlight() const {
        return m_ocrHighlightPage >= 0 && !m_ocrHighlightBoxes.isEmpty();
    }
    // Select a known span (semantic paragraph hit) so Ctrl+C / the right-click
    // Pin quote menu work without a mouse drag.
    void selectSpan(int page, int start, int length);

    // Permanent highlights: one per pinned quote on this document. Drawn as
    // an overlay from anchor offsets, never written into the PDF bytes.
    struct Mark { int page; int start; int length; QColor color; };
    // documentKey identifies the bytes (path + sha256); cached geometry is
    // reused while it is unchanged, including across a reload.
    void setMarks(const QVector<Mark> &marks, const QString &documentKey = {});
    // Geometry for an anchor span, cached per document.
    std::optional<QPdfSelection> selectionAt(int page, int start, int length);

    // Page rectangle in viewport coordinates.
    QRectF pageRect(int page) const;
    // Current anchor/paragraph highlight state (used by tests).
    bool hasHighlight() const { return (m_highlightPage >= 0 && m_highlight
                                       && m_highlight->isValid()) || hasOcrHighlight(); }
    int highlightPage() const {
        return hasOcrHighlight() ? m_ocrHighlightPage : m_highlightPage;
    }

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    bool viewportEvent(QEvent *event) override; // touchpad pinch
    void keyPressEvent(QKeyEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void scrollContentsBy(int dx, int dy) override;

private:
    // Reading position held across a resize drag: the page at the top of
    // the view and how far into it. Dropped when the reader scrolls.
    int m_holdPage = -1;
    qreal m_holdFraction = 0;
    bool m_holding = false;
    int pageAt(QPointF viewPoint) const;
    // Document-space page rects, rebuilt only when size/zoom/document change.
    void ensureLayout() const;
    mutable QVector<QRectF> m_layout;
    mutable QSize m_layoutViewport;
    mutable qreal m_layoutZoom = -1;
    mutable int m_layoutMode = -1;
    mutable const void *m_layoutDoc = nullptr;
    mutable int m_layoutPages = -1;
    QPointF toPagePoint(QPointF viewPoint, int page) const;
    bool pressInsideCurrentSpan(QPointF viewPoint) const;
    void updateSelection(QPointF to);
    void updateSelectionPreview(QPointF to);
    QList<QPolygonF> previewBoundsForRange(int page, int start, int end) const;
    void selectSpanAtIndex(int page, int start, int end);
    void selectAllOnPage();
    void zoomBy(qreal factor);
    int indexAt(int page, QPointF viewPoint) const;
    QTransform pageTransform(int page) const;
    int annotationAt(int page, QPointF pagePoint) const;
    int handleAt(const SourceMark &mark, QPointF pagePoint) const;
    void pushAnnotationHistory(const QString &summary = QStringLiteral("Mark edit"));
    void flushPendingMarksHistory();
    void restoreFromMarksBytes(const QByteArray &bytes);
    QString marksSnapshotJson() const;
    void commitAnnotations();
    void rebuildAnnotationIndex();
    void paintAnnotations(QPainter &painter);
    void drawArrowHead(QPainter &painter, const QPointF &from, const QPointF &to,
                       qreal width) const;
    void updateToolCursor();
    // pdfium character boxes for a page, in page points, mapped to QtPdf
    // indices. Built once per page on the first click there.
    struct PageChars
    {
        QVector<QRectF> boxes;
        QVector<int> index; // QtPdf character index per box
        QString text;       // QtPdf page text (offset authority)
    };
    const PageChars *pageChars(int page) const;
    int charAt(int page, QPointF pagePoint) const; // -1 = nothing near
    void paintSelection(QPainter &painter, int page, const QPdfSelection &selection,
                        const QColor &color) const;
    void paintSelectionBounds(QPainter &painter, int page, const QList<QPolygonF> &bounds,
                              const QColor &color) const;
    void copySelection() const;
    void notify();

    // documentKey -> spanKey -> geometry; bounded because each entry is a
    // few glyph polygons per pinned quote.
    QHash<QString, QHash<QString, QPdfSelection>> m_selectionCache;
    QString m_selectionCacheKey;

    bool m_dragging = false;
    // QPdfDocument::getSelection re-parses the page text on every call
    // (~6 ms on a dense page), so mouse moves are coalesced: only the latest
    // point is resolved, once per event-loop pass.
    bool m_selectionQueued = false;
    QPointF m_queuedPoint;
    QPointF m_press;
    int m_selectionPage = -1;
    std::optional<QPdfSelection> m_selection;
    bool m_selectionPreview = false;
    int m_previewPage = -1;
    QList<QPolygonF> m_previewBounds;
    int m_highlightPage = -1;
    std::optional<QPdfSelection> m_highlight;
    QColor m_highlightColor;
    bool m_highlightTransient = false;
    int m_ocrHighlightPage = -1;
    QVector<QRectF> m_ocrHighlightBoxes;
    QColor m_ocrHighlightColor;
    bool m_ocrHighlightTransient = false;
    bool m_pressedInsideSpan = false;
    // Geometry is resolved lazily for visible pages: QPdfDocument reparses
    // the page's text on every getSelectionAtIndex(), so building marks for
    // hundreds of pinned anchors up front used to block for seconds.
    struct PlacedMark
    {
        int page = -1;
        int start = 0;
        int length = 0;
        QColor color;
        std::optional<QPdfSelection> selection;
        bool resolved = false;
    };
    QVector<PlacedMark> m_marks;
    SelectionCallback m_callback;
    std::function<void()> m_pin;
    std::function<void()> m_transientCleared;
    ParagraphCallback m_paragraph;
    qint64 m_lastDoubleClick = 0;
    Tool m_tool = Tool::Text;
    QColor m_markColor {255, 214, 64};
    qreal m_markWidth = 2.0;
    QByteArray m_docSha;
    QVector<SourceMark> m_annotations;
    // Page -> indices into m_annotations, in insertion order. Paint and
    // hit-testing only touch pages/marks that can matter.
    QHash<int, QVector<int>> m_annotationsByPage;
    QVector<QVector<SourceMark>> m_undo;
    QVector<QVector<SourceMark>> m_redo;
    HistoryStore *m_history = nullptr;
    QString m_pendingHistorySummary;
    bool m_pendingHistory = false;
    std::function<void()> m_annotationsChanged;
    std::function<void()> m_selectionChanged;
    std::function<void(int, const QRectF &)> m_regionSelected;
    bool m_markupVisible = true;
    int m_selectedMark = -1;
    int m_activeHandle = -1;
    bool m_markDragging = false;
    bool m_markHistoryPushed = false;
    bool m_drawingMark = false;
    bool m_panning = false;
    QPointF m_panPress;
    QPoint m_panScroll;
    QPointF m_markPress;
    SourceMark m_markBefore;
    SourceMark m_draftMark;
    QRectF m_regionRect;
    int m_regionPage = -1;
    QString m_sourcePath;
    mutable void *m_pdfiumDoc = nullptr; // FPDF_DOCUMENT, opened on first click
    mutable QHash<int, PageChars> m_pageChars;
    // Dragging after a double-click extends the selection a word at a time.
    // The page text is read once per double-click; the selection geometry is
    // re-resolved only when the snapped range changes, not per mouse move.
    bool m_wordDrag = false;
    QString m_wordText;
    int m_wordStart = 0;
    int m_wordEnd = 0;
    int m_wordSelStart = -1;
    int m_wordSelEnd = -1;
    void updateWordSelection(QPointF to);
};
