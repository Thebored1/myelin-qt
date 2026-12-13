#pragma once

#include <QColor>
#include <QRectF>
#include <QString>
#include <QVector>
#include <QWidget>

// The source switcher: a small tab rising from the bottom edge of the source
// pane with one coloured dot per attached document (colour = file type).
// Hovering a dot widens just that one to show the name; holding Ctrl puts
// each source's number on its dot (Ctrl+N switches) and shows the names of
// all the other sources (the open one is named in the header). Item
// rectangles are laid out once per state change, never per mouse move or
// paint.
class SourceDock : public QWidget
{
    Q_OBJECT
public:
    explicit SourceDock(QWidget *parent = nullptr);

    void setNames(const QVector<QString> &names);
    void setDetails(const QVector<QString> &details); // tooltip text per source
    void setKinds(const QVector<QString> &kinds);     // "pdf", "epub", "html", "md", "txt"
    void setCurrent(int index);
    void setExpanded(bool expanded); // Ctrl held: numbers, and the other sources' names
    // Width the dock wants for its current state; `available` caps it.
    int preferredWidth(int available) const;
    int count() const { return int(m_names.size()); }
    int hovered() const { return m_hovered; }
    // Colour of a document type's dot ("pdf" blue, "epub" green, ...).
    static QColor kindColor(const QString &kind);

    static constexpr int kHeight = 30;

signals:
    void clicked(int index);
    void infoRequested(int index);
    void geometryWanted(); // preferred width changed

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    bool event(QEvent *event) override;

private:
    int indexAt(const QPointF &pos) const;
    void setHovered(int index);
    void relayout();
    int itemWidth(int index) const;
    bool showsName(int index) const;

    QVector<QString> m_names;
    QVector<QString> m_details;
    QVector<QString> m_kinds;
    QVector<QRectF> m_rects; // item rects, valid for the current state
    int m_current = -1;
    int m_hovered = -1;
    bool m_expanded = false;
};
