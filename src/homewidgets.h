#pragma once

#include <QAbstractScrollArea>
#include <QHash>
#include <QImage>
#include <QListWidget>
#include <QSet>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

#include <functional>

// Home screen pieces, all painted directly (no stylesheets, no per-row
// widgets): radii follow the theme (cards and rows 8, controls 6).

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

// A large clickable choice: glyph tile, title, explanation and an arrow.
// Painted directly so the text can never overlap the button background.
class ChoiceCard : public QPushButton
{
public:
    ChoiceCard(const QString &glyph, const QString &title, const QString &description,
               bool primary, QWidget *parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    QString m_glyph;
    QString m_title;
    QString m_description;
    bool m_primary = false;
};

// Segmented control: a dark track with the chosen segment raised.
class SegmentedTabs : public QWidget
{
public:
    SegmentedTabs(const QStringList &labels, QWidget *parent);
    int current() const { return m_current; }
    int count() const { return int(m_labels.size()); }
    QString label(int index) const { return m_labels.value(index); }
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

// Home sidebar work list: notes, standalone documents/images and canvases.
// The dropdown filter above it narrows by work/media type; each row shows a
// compact kind tag (NOTE, PDF, IMG, CANVAS, ...) beside the title.
namespace WorkList {
enum Role { KindRole = Qt::UserRole + 80 };
class Delegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
};
} // namespace WorkList

// Global media search results shown on Home (FTS + semantic paragraphs).
// Items carry their target in roles; painting is delegated, no per-row widgets.
namespace HomeSearch {
enum Role {
    WorkIdRole = Qt::UserRole + 10,
    PathRole,
    PageRole,
    StartRole,
    EndRole,
    SemanticRole,
    DerivedRole,
    QueryRole,
    KindRole,
    SnippetRole,
};
struct Item
{
    QString workId;
    QString path;
    int page = -1;
    int start = -1;
    int end = -1;
    bool semantic = false;
    bool ocrDerived = false;
    QString query;
    QString title;
    QString kind;
    QString snippet;
};
}
class HomeSearchList : public QListWidget
{
public:
    explicit HomeSearchList(QWidget *parent = nullptr);
    void setSearchItems(const QVector<HomeSearch::Item> &items);
    QImage thumbnailFor(const QString &path);

private:
    void requestThumbnail(const QString &path);
    QHash<QString, QImage> m_thumbnails;
    QSet<QString> m_thumbPending;
};

// Home's work table: Kind, Item, Preview, Sources, Modified. Rows are notes,
// standalone documents or canvases. Virtualised: paint and hit-testing touch
// only the visible rows.
class NotesTable : public QAbstractScrollArea
{
public:
    enum class ViewMode { Table, Grid };
    struct Row
    {
        QString id;
        QString title;
        QString preview;
        int sources = 0;
        QDateTime modified;
        bool document = false;
        bool canvas = false;
        QString kindTag; // explicit media tag (PDF/IMG/EPUB/…) for media rows
        QString thumbnail; // local image path for inline media preview
    };
    explicit NotesTable(QWidget *parent);
    void setViewMode(ViewMode mode);
    ViewMode viewMode() const { return m_viewMode; }
    void setRows(const QVector<Row> &rows);
    void setCurrentId(const QString &id);
    void setEmptyText(const QString &text);
    void setCountColumn(const QString &header, bool visible);
    int rowCount() const { return int(m_rows.size()); }
    const QVector<Row> &rows() const { return m_rows; }
    std::function<void(const QString &id)> activated;
    std::function<void(const QString &id, const QPoint &globalPos)> contextRequested;

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    enum SortColumn { KindColumn, ItemColumn, PreviewColumn, SourcesColumn, ModifiedColumn };
    struct Columns
    {
        bool showModified = false;
        bool showPreview = false;
        int modifiedW = 0;
        int sourcesW = 0;
        int kindW = 0;
        int xKind = 0;
        int xModified = 0;
        int xSources = 0;
        int xNote = 0;
        int noteW = 0;
        int xPreview = 0;
        int previewW = 0;
    };

    struct GridMetrics
    {
        int cols = 1;
        int pad = 18;
        int topPad = 12;
        int bottomPad = 18;
        int gap = 16;
        int cardW = 220;
        int thumbH = 168;
        int footerH = 50;
        int cardH = 218;
    };

    static constexpr int kHeader = 36;
    static constexpr int kRow = 44;
    static constexpr int kMediaRow = 104;
    Columns columns(int width) const;
    GridMetrics gridMetrics(int width) const;
    void ensureFocusVisible();
    void recalcRowTops();
    void requestThumbnail(const QString &path);
    int rowAt(const QPoint &viewportPoint) const;
    int headerAt(const QPoint &viewportPoint) const;
    void applySort();
    void sortBy(SortColumn column);
    void updateScroll();
    QVector<Row> m_rows;
    QVector<int> m_rowTops;
    QHash<QString, QImage> m_thumbnails;
    QSet<QString> m_thumbPending;
    QString m_currentId;
    QString m_emptyText;
    QString m_countHeader = QStringLiteral("Used by");
    bool m_showCountColumn = true;
    SortColumn m_sortColumn = ModifiedColumn;
    bool m_sortAscending = false;
    ViewMode m_viewMode = ViewMode::Table;
    int m_hover = -1;
    int m_headerHover = -1;
    int m_focus = -1;
};
