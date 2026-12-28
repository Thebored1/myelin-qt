#pragma once

#include "formulaplace.h"
#include "formulastore.h"
#include "sourceblock.h"

#include <QAbstractScrollArea>
#include <QByteArray>
#include <QCache>
#include <QColor>
#include <QHash>
#include <QImage>
#include <QPointer>
#include <QSet>
#include <QTextLayout>
#include <QVector>

#include <functional>
#include <memory>

class QPdfDocument;
class QPdfPageRenderer;
class QTimer;

// Reflowed reading column over a source's content-addressed blocks.
//
// Everything the PDF view does works here too, through the same block IDs
// and page-local offsets: drag/double/triple-click selection (across blocks),
// copy, Pin quote, the permanent marks of every pinned quote, the anchor
// highlight with its status colour, and the transient search-hit highlight
// that clears on a click elsewhere. Figures and tables are shown as crops of
// the original page, rendered off the GUI thread.
//
// Performance: layout is virtualised. Only blocks near the viewport are laid
// out exactly; the rest use an estimate refined in small idle slices, with
// the reading position held steady. Paint and mouse handling reuse cached
// QTextLayouts; hit-testing is a binary search over block tops.
class LiquidView : public QAbstractScrollArea
{
    Q_OBJECT
public:
    explicit LiquidView(QWidget *parent = nullptr);
    ~LiquidView() override;

    struct Mark
    {
        QByteArray blockId;
        int start = 0;
        int end = 0;
        QColor color;
    };

    struct SelectionSpan
    {
        QByteArray blockId;
        int blockStart = 0;
        int blockEnd = 0;
        int page = 0;
        int pageStart = 0;
        int pageEnd = 0;
        QString text;
    };

    void setBlocks(const QVector<SourceBlock> &blocks);
    const QVector<SourceBlock> &blocks() const { return m_blocks; }
    // Page renderer source for figure crops (PDF sources only).
    void setPdfDocument(QPdfDocument *document);
    // Image source for standalone image media (figure crops are cut from it).
    void setImage(const QImage &image);
    // The PDF file itself: text inside figure/table crops is selected through
    // pdfium's character boxes, loaded per crop on first use.
    void setSourcePath(const QString &path);
    void setPlaceholder(const QString &text);

    // Anchor under the editor cursor (stays until replaced or cleared).
    void setAnchorHighlight(const QByteArray &blockId, int start, int end, const QColor &color);
    // Search-hit preview: cleared by the next click outside it.
    void setTransientHighlight(const QByteArray &blockId, int start, int end, const QColor &color);
    // A span that crosses blocks (an old page-offset anchor, or a paragraph
    // that spans two reflowed blocks) is drawn in every block it covers, like
    // the PDF view's one-selection overlay.
    void setHighlights(const QVector<Mark> &marks, bool transient = false);
    void clearAnchorHighlight();
    bool hasTransientHighlight() const { return m_highlightTransient && !m_highlights.isEmpty(); }
    // Permanent marks for every pinned quote on this source.
    void setMarks(const QVector<Mark> &marks);
    // Scroll so the span is in view (about a third from the top).
    void scrollToSpan(const QByteArray &blockId, int start);

    // Reading position in source coordinates, for keeping the place when
    // switching between the liquid and original views.
    struct Position
    {
        int page = -1;
        qreal y = 0;   // page points
    };
    Position topPosition() const;
    void scrollToPosition(const Position &position);

    // Reading zoom (Ctrl+wheel, Ctrl+= / Ctrl+- / Ctrl+0), remembered.
    void setZoom(qreal zoom);
    qreal zoom() const { return m_zoom; }

    // Ctrl+F over the reflowed text blocks: every match is highlighted, the
    // current one selected and scrolled to. direction 0 = first match from
    // the top of the view (or keep the current one), 1 / -1 = next /
    // previous, wrapping. Returns {index, total}.
    QPair<int, int> findStep(const QString &query, int direction);
    void clearFind();

    bool hasSelection() const;
    QString selectedText() const;
    QVector<SelectionSpan> selectionSpans() const;
    void clearSelection();
    // Select a known span (search hit) so Copy / Pin quote work without a drag.
    void selectSpan(const QByteArray &blockId, int start, int end);
    // Select every span in order; used when a search hit or legacy anchor
    // covers more than one block. Selection remains one continuous range,
    // exactly as a drag across those blocks would produce it.
    void selectSpans(const QVector<Mark> &spans);

    // Test/benchmark hooks.
    int exactCount() const;
    int highlightCount() const { return int(m_highlights.size()); }
    int markCount() const { return int(m_markList.size()); }
    // Test hook: the prose measure in pixels
    // (Theme::ReadingColumnPx at the current zoom), before the pane clamp.
    qreal readingColumnWidth() const { return m_columnMeasure; }
    qreal contentHeight() const { return m_tops.isEmpty() ? 0 : m_tops.last(); }
    // Test hook: {block, first character on the top line} of the view.
    QPair<int, int> topTextPosition() const;
    // Test hook: where a page point of a crop is in viewport coordinates.
    QPointF cropViewPoint(int blockIndex, const QPointF &pagePoint) const;
    bool hasCropSelection() const { return m_cropBlock >= 0 && m_cropAnchor != m_cropFocus; }

    // Formula readings of scanned formulas (derived, per page) and the
    // user's corrections. Trusted formulas are set as type, in crops and
    // inside sentences (liquidview_typeset.cpp); doubtful ones stay pieces of
    // the scan. A formula crop's text becomes the OCR words around
    // its formulas plus each formula's LaTeX ($...$), so copy gives LaTeX;
    // formulas that need review carry a small badge that opens the review.
    void setFormulaPage(int page, const QVector<FormulaRecord> &records,
                        const FormulaPlacement &placement = {});
    void setFormulaCorrections(const QVector<FormulaCorrection> &corrections);
    void clearFormulas();
    bool hasFormulas() const { return !m_formulaPages.isEmpty(); }
    int formulaFlagCount() const;            // formulas needing review
    // Pages in view first, then the pages just around it.
    QVector<int> visiblePages() const;
    // Test hooks: is the crop set as type; formulas set in a text block.
    bool isTypeset(int index) const { return typeset(index) != nullptr; }
    int inlineFormulaCount(int index) const { return int(m_inlines.value(index).size()); }
    // Test hook: crop text (as copied) of block `index`.
    QString cropText(int index) const;

signals:
    void selectionChanged();
    void pinRequested();
    void transientCleared();
    // Debounced; drives lazy formula recognition (visible pages first).
    void visiblePagesChanged(const QVector<int> &pages);
    // Review one formula (box on page), or every formula when page < 0.
    void formulaReviewRequested(int page, const QRectF &box);

protected:
    bool viewportEvent(QEvent *event) override; // touchpad pinch
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void scrollContentsBy(int dx, int dy) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;

private:
    bool isVisual(int index) const;
    qreal columnWidth() const;
    qreal columnLeft() const;
    qreal measureColumn() const;
    QFont fontFor(const QString &kind) const;
    qreal marginTop(int index) const;
    qreal estimateHeight(int index) const;
    qreal visualHeight(int index) const;
    qreal visualWidth(int index) const;
    QRectF visualArea(int index, qreal top) const;
    QTextLayout *layout(int index) const;
    QList<QTextLayout::FormatRange> listingFormats(int index, const QFont &font) const;
    void measure(int index);
    void rebuildTops();
    void relayout();
    void captureHold();
    qreal heldScroll();
    void makeVisibleExact();
    void refineSome();
    int indexAtY(qreal y) const;      // content y -> block index (clamped)
    qreal textTop(int index) const { return m_tops.at(index) + marginTop(index); }
    bool positionAt(const QPointF &viewPoint, int *blockIndex, int *offset) const;
    bool orderedSelection(int *firstBlock, int *firstOffset, int *lastBlock, int *lastOffset) const;
    void drawSpan(QPainter *painter, int index, QTextLayout *layout, qreal x, qreal y,
                  int start, int end, const QColor &color) const;
    const QString &display(int index) const;
    int toDisplay(int index, int offset) const;
    int toSource(int index, int offset) const;
    void requestCrop(int index);
    void selectAll();

    // Text inside a crop: pdfium characters whose centre lies in the block's
    // box, in pdfium reading order. sep[k] goes before character k on copy.
    struct CropChars
    {
        QVector<QRectF> boxes;   // page points, top-left origin
        QVector<QString> chars;
        QVector<char> sep;       // 0 none, ' ' or '\n'
    };
    const CropChars *cropChars(int index) const;
    // Crop character under a viewport point: exact box, else the nearest on
    // the same line within a few points; nearest == true takes any nearest.
    int cropCharAt(int index, const QPointF &viewPoint, bool nearest) const;
    qreal cropScale(int index) const;
    QPointF cropOrigin(int index, qreal top) const;
    void setCropSelection(int index, int anchor, int focus);
    void clearCropSelection();
    QString cropSelectedText() const;
    bool cropWordChar(const CropChars &chars, int k) const;
    QRectF expandButton(int index, qreal top) const;
    void setSelection(int anchorBlock, int anchorOffset, int focusBlock, int focusOffset);

    QVector<SourceBlock> m_blocks;
    mutable QHash<int, QVector<int>> m_toDisplay; // only blocks with inserted spaces
    mutable QHash<int, QVector<int>> m_toSource;
    mutable QVector<QString> m_display;    // one-for-one display text, made lazily
    QHash<QByteArray, int> m_indexById;
    QVector<qreal> m_heights;              // content height per block at m_width
    QVector<char> m_exact;
    QVector<qreal> m_tops;                 // block i occupies [m_tops[i], m_tops[i+1])
    qreal m_width = -1;
    qreal m_zoom = 1.0;
    qreal m_columnMeasure = 720;   // Theme::ReadingColumnPx at m_zoom
    mutable QHash<int, QTextLayout *> m_layouts;
    mutable QHash<QString, QPair<qreal, qreal>> m_metrics; // kind -> avg char width, line spacing
    QTimer *m_refineTimer = nullptr;
    int m_refineCursor = 0;
    bool m_adjusting = false;
    // Reading position held across a resize (see captureHold()).
    struct Hold
    {
        int block = -1;
        int character = -1;   // first character on the top line (text blocks)
        qreal fraction = 0;   // into that line, or into a figure
        qreal above = 0;      // pixels above the block's text (margin)
    };
    Hold m_hold;

    QPointer<QPdfDocument> m_pdf;
    QImage m_image;
    quint64 m_nextCropId = 0;              // crop render requests
    QHash<int, QImage> m_crops;            // block index -> crop at m_width
    QHash<quint64, int> m_pendingCrops;    // request -> block index
    QHash<int, quint64> m_cropRequested;
    QString m_sourcePath;
    // FPDF_DOCUMENT for crop text and crop renders, opened lazily; shared
    // with the render worker, guarded by Pdfium::mutex().
    struct PdfiumDoc
    {
        QString path;
        void *document = nullptr;
        bool closed = false;
    };
    std::shared_ptr<PdfiumDoc> m_pdfiumDoc;
    void cropRendered(quint64 id, const QImage &image);
    mutable QHash<int, CropChars> m_cropChars; // block index -> characters
    // Scans: crop text comes from the page's OCR words (page -> words).
    mutable QHash<int, QVector<QPair<QRectF, QString>>> m_ocrWords;
    bool ocrCropChars(int index, CropChars &out) const;
    int m_cropBlock = -1;                  // crop holding the crop selection
    int m_cropAnchor = 0;                  // character positions in CropChars
    int m_cropFocus = 0;                   // exclusive end when ordered
    bool m_cropSelecting = false;
    bool m_cropWordMode = false;
    int m_cropWordStart = 0;
    int m_cropWordEnd = 0;
    int m_pressCrop = -1;                  // press off text: lightbox on release
    QPointF m_pressAt;
    int m_hoverCrop = -1;                  // crop under the mouse (expand button)

    // Formula layer (liquidview_formulas.cpp).
    QHash<int, QVector<FormulaRecord>> m_formulaPages;     // page -> readings
    QVector<FormulaCorrection> m_formulaCorrections;
    QHash<int, QVector<int>> m_formulaBlocksByPage;        // page -> formula block indices
    QHash<int, QVector<int>> m_blockFormulas;              // block -> record indices on its page
    QHash<int, int> m_formulaFlags;                        // block -> formulas needing review
    QTimer *m_pagesTimer = nullptr;
    QVector<int> m_lastPages;
    void indexFormulaBlocks();
    void updateFormulaPage(int page, bool reflow);
    bool formulaCropChars(int index, CropChars &out) const;
    QRectF formulaBadge(int index, qreal top) const;
    // Formula record (index on the block's page) under a viewport point, -1.
    int formulaAt(int index, const QPointF &viewPoint) const;
    void schedulePagesUpdate();
    void emitVisiblePages();
    void paintFormulaBadge(QPainter *painter, int index, qreal top) const;
    FormulaStatus::Status formulaStatus(const FormulaRecord &record) const;
    QString formulaText(const FormulaRecord &record) const;

    // Formulas set as type (liquidview_typeset.cpp).
    struct MathSize
    {
        QSizeF size;          // empty: cannot be drawn
        qreal baseline = 0;
    };
    struct Typeset
    {
        struct Item
        {
            int record = -1;  // formula on the block's page; -1 = a word
            QString text;     // LaTeX or the word
            bool display = false;
            QRectF source;    // page units
            QRectF rect;      // pixels from the block's top left
        };
        QVector<Item> items;  // reading order; empty = stays a crop
        QSizeF size;
        qreal pixels = 0;
    };
    struct Inline
    {
        int start = 0;        // block text it stands for
        int end = 0;
        int record = -1;
        QRectF box;
        QString latex;
        bool doubtful = false; // drawn as the scan
        int shown = 0;        // its place in the shown text
        qreal pixels = 0;
        QSizeF size;
        qreal baseline = 0;
    };
    QHash<int, FormulaPlacement> m_placements;              // page -> where readings belong
    QHash<int, QVector<int>> m_proseByPage;                 // page -> OCR text blocks
    QSet<int> m_typesetBlocks;                              // crops that may be set as type
    mutable QHash<int, Typeset> m_typesets;                 // at the current width and zoom
    mutable QHash<int, QVector<Inline>> m_inlines;          // text block -> formulas, in order
    mutable QHash<int, qreal> m_textHeights;                // text block with formulas -> height
    mutable QHash<QString, MathSize> m_mathSizes;
    mutable QCache<QString, QImage> m_mathImages;
    QHash<QPair<int, int>, QImage> m_inlineCrops;           // {page, record} -> scan piece
    quint64 m_inlineCropGeneration = 0;
    qreal readingPixels(const QString &kind) const;
    MathSize mathSize(const QString &latex, qreal pixels, bool display) const;
    void keepMath(const QString &key, QImage image) const;
    void drawMath(QPainter *painter, const QPointF &at, const QString &latex, qreal pixels,
                  bool display) const;
    // The formulas and words only this crop shows: what its cut edge shares
    // with a sentence next to it is that sentence's.
    QVector<int> cropFormulas(int index) const;
    QVector<FormulaPlacement::Word> cropWords(int index) const;
    bool shownAsText(int page, int start, int end) const;
    bool canTypeset(int index) const;
    const Typeset *typeset(int index) const;                // null: shown as the crop
    void drawTypeset(QPainter *painter, const Typeset &set, const QPointF &origin) const;
    void typesetChars(const Typeset &set, const QPointF &origin, CropChars &out) const;
    QVector<Inline> inlinesFor(int index) const;
    const Inline *inlineAt(int index, int offset) const;
    QList<QTextLayout::FormatRange> inlineFormats(int index, const QFont &font) const;
    void drawInlines(QPainter *painter, int index, QTextLayout *layout, const QPointF &at);
    QString shownText(int index, int from, int to) const;
    void updateTypesetPage(int page, bool reflow);
    void clearTypeset();
    void renderRegion(int page, const QRectF &box, qreal scale,
                      const std::function<void(const QImage &)> &done);
    void addFormulaActions(class QMenu *menu, const QPoint &viewPoint, QAction **review,
                           QAction **copyLatex, QAction **reviewAll, int *page, QRectF *box,
                           QString *latex);

    QString m_placeholder;
    QString m_findQuery;
    QVector<Mark> m_findMatches;           // block-relative, reading order
    QVector<int> m_findBlocks;             // block index per match
    int m_findIndex = -1;
    QHash<int, QVector<Mark>> m_marks;     // block index -> marks
    QVector<Mark> m_markList;
    QVector<Mark> m_highlights;            // active anchor / search highlight
    bool m_highlightTransient = false;

    int m_selAnchorBlock = -1;
    int m_selAnchorOffset = 0;
    int m_selFocusBlock = -1;
    int m_selFocusOffset = 0;
    bool m_selecting = false;
    qint64 m_lastDoubleClick = 0;
    // Dragging after a double-click extends the selection a word at a time.
    bool m_wordMode = false;
    int m_wordBlock = -1;
    int m_wordStart = 0;
    int m_wordEnd = 0;
};
