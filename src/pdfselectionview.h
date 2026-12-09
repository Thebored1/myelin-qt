#pragma once

#include <QColor>
#include <QPdfSelection>
#include <QPdfView>
#include <QPoint>
#include <QRectF>
#include <QString>
#include <QVector>

#include <functional>
#include <optional>

// QPdfView renders pages but has no text selection. This adds it: drag to
// select (live highlight), double-click for a word, Ctrl+C / context menu to
// copy. Selections are confined to one page because an anchor is one span on
// one page; QPdfSelection indices are already page-local.
class PdfSelectionView : public QPdfView
{
public:
    explicit PdfSelectionView(QWidget *parent = nullptr);

    using SelectionCallback = std::function<void(const QString &text, int start, int end, int page)>;
    void setSelectionCallback(SelectionCallback callback);
    void setPinCallback(std::function<void()> callback);

    bool hasSelection() const { return m_selectionPage >= 0 && m_selection && m_selection->isValid(); }
    QString selectedText() const { return hasSelection() ? m_selection->text() : QString(); }
    void clearSelection();

    // Persistent highlight for the anchor under the editor cursor.
    void setHighlight(int page, int start, int length, const QColor &color);
    void clearHighlight();

    // Permanent highlights: one per pinned quote on this document. Drawn as
    // an overlay from anchor offsets, never written into the PDF bytes.
    struct Mark { int page; int start; int length; QColor color; };
    void setMarks(const QVector<Mark> &marks);

    // Page rectangle in viewport coordinates.
    QRectF pageRect(int page) const;

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;

private:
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
    void updateSelection(QPointF to);
    void paintSelection(QPainter &painter, int page, const QPdfSelection &selection,
                        const QColor &color) const;
    void copySelection() const;
    void notify();

    bool m_dragging = false;
    // QPdfDocument::getSelection re-parses the page text on every call
    // (~6 ms on a dense page), so mouse moves are coalesced: only the latest
    // point is resolved, once per event-loop pass.
    bool m_selectionQueued = false;
    QPointF m_queuedPoint;
    QPointF m_press;
    int m_selectionPage = -1;
    std::optional<QPdfSelection> m_selection;
    int m_highlightPage = -1;
    std::optional<QPdfSelection> m_highlight;
    QColor m_highlightColor;
    struct PlacedMark { int page; QPdfSelection selection; QColor color; };
    QVector<PlacedMark> m_marks;
    SelectionCallback m_callback;
    std::function<void()> m_pin;
};
