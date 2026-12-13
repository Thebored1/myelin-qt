#pragma once

#include <QAbstractScrollArea>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

#include <functional>

// Home screen pieces, all painted directly (no stylesheets, no per-row
// widgets): radii follow the theme (cards and rows 8, controls 6).

// Sidebar header: app mark in a white tile, app name, a subtitle.
class WorkspaceCard : public QWidget
{
public:
    explicit WorkspaceCard(QWidget *parent);
    void setSubtitle(const QString &subtitle);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_subtitle;
};

// A sidebar row: a small glyph, a label, an optional key hint.
class NavItem : public QWidget
{
public:
    NavItem(const QString &glyph, const QString &text, const QString &hint, QWidget *parent);
    void setSelected(bool selected);
    std::function<void()> clicked;

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    QString m_glyph;
    QString m_text;
    QString m_hint;
    bool m_selected = false;
};

// Segmented control: a dark track with the chosen segment raised.
class SegmentedTabs : public QWidget
{
public:
    SegmentedTabs(const QStringList &labels, QWidget *parent);
    int current() const { return m_current; }
    void setCurrent(int index);
    std::function<void(int)> changed;
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;

private:
    QRectF segment(int index) const;
    int segmentAt(const QPointF &point) const;
    QStringList m_labels;
    int m_current = 0;
    int m_hover = -1;
};

// The notes table: Note, Preview, Sources, Modified. Virtualised: paint
// and hit-testing touch only the visible rows.
class NotesTable : public QAbstractScrollArea
{
public:
    struct Row
    {
        QString id;
        QString title;
        QString preview;
        int sources = 0;
        QDateTime modified;
    };
    explicit NotesTable(QWidget *parent);
    void setRows(const QVector<Row> &rows);
    void setCurrentId(const QString &id);
    int rowCount() const { return int(m_rows.size()); }
    std::function<void(const QString &id)> activated;

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    static constexpr int kHeader = 36;
    static constexpr int kRow = 44;
    int rowAt(const QPoint &viewportPoint) const;
    void updateScroll();
    QVector<Row> m_rows;
    QString m_currentId;
    int m_hover = -1;
    int m_focus = -1;
};
