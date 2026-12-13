#include "homewidgets.h"

#include "theme.h"

#include <QFontMetrics>
#include <QKeyEvent>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>

namespace {
QFont sized(const QWidget *w, int px)
{
    QFont f = w->font();
    f.setPixelSize(px);
    return f;
}

QFont mono(const QWidget *w, int px)
{
    QFont f = w->font();
    f.setPixelSize(px);
    f.setFamilies({Theme::InterfaceMonoFamily});
    return f;
}
} // namespace

// ---------------------------------------------------------------- WorkspaceCard

WorkspaceCard::WorkspaceCard(QWidget *parent)
    : QWidget(parent)
{
    setFixedHeight(52);
}

void WorkspaceCard::setSubtitle(const QString &subtitle)
{
    if (subtitle == m_subtitle) return;
    m_subtitle = subtitle;
    update();
}

void WorkspaceCard::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::Surface);
    p.drawRoundedRect(QRectF(rect()), Theme::RadiusCard, Theme::RadiusCard);
    constexpr int inset = 10;
    constexpr int tileSize = 30;
    const QRectF tile(inset, (height() - tileSize) / 2.0, tileSize, tileSize);
    p.setBrush(Theme::Text);
    p.drawRoundedRect(tile, Theme::RadiusControl, Theme::RadiusControl);
    p.setPen(Theme::Ink);
    p.setFont(sized(this, 17));
    p.drawText(tile, Qt::AlignCenter, QStringLiteral("✻"));

    const QFont titleFont = mono(this, 13);
    const QFont subtitleFont = sized(this, 11);
    const QFontMetrics titleMetrics(titleFont);
    const QFontMetrics subtitleMetrics(subtitleFont);
    const int x = int(tile.right()) + inset;
    const int blockHeight = titleMetrics.height() + subtitleMetrics.height() + 1;
    const int top = (height() - blockHeight) / 2;
    const int textWidth = width() - x - inset;
    p.setPen(Theme::Text);
    p.setFont(titleFont);
    p.drawText(QRect(x, top, textWidth, titleMetrics.height()),
               Qt::AlignLeft | Qt::AlignVCenter, tr("Myelin"));
    p.setPen(Theme::TextMuted);
    p.setFont(subtitleFont);
    p.drawText(QRect(x, top + titleMetrics.height() + 1, textWidth, subtitleMetrics.height()),
               Qt::AlignLeft | Qt::AlignVCenter, m_subtitle);
}

// ---------------------------------------------------------------- NavItem

NavItem::NavItem(const QString &glyph, const QString &text, const QString &hint, QWidget *parent)
    : QWidget(parent)
    , m_glyph(glyph)
    , m_text(text)
    , m_hint(hint)
{
    setFixedHeight(34);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
}

void NavItem::setSelected(bool selected)
{
    if (selected == m_selected) return;
    m_selected = selected;
    update();
}

void NavItem::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (m_selected || underMouse()) {
        p.setPen(Qt::NoPen);
        p.setBrush(m_selected ? Theme::Surface : Theme::Hover);
        p.drawRoundedRect(QRectF(rect()), Theme::RadiusCard, Theme::RadiusCard);
    }
    const bool strong = m_selected || underMouse();
    p.setPen(strong ? Theme::Text : Theme::TextDim);
    p.setFont(sized(this, 14));
    p.drawText(QRect(10, 0, 20, height()), Qt::AlignCenter, m_glyph);
    p.setFont(sized(this, 13));
    p.drawText(QRect(38, 0, width() - 46, height()), Qt::AlignLeft | Qt::AlignVCenter, m_text);
    if (!m_hint.isEmpty()) {
        p.setPen(Theme::TextMuted);
        p.setFont(mono(this, 11));
        p.drawText(QRect(0, 0, width() - 10, height()), Qt::AlignRight | Qt::AlignVCenter, m_hint);
    }
}

void NavItem::enterEvent(QEnterEvent *) { update(); }
void NavItem::leaveEvent(QEvent *) { update(); }

void NavItem::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && rect().contains(event->position().toPoint()) && clicked) {
        clicked();
    }
}

// ---------------------------------------------------------------- SegmentedTabs

SegmentedTabs::SegmentedTabs(const QStringList &labels, QWidget *parent)
    : QWidget(parent)
    , m_labels(labels)
{
    setFixedHeight(32);
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QSize SegmentedTabs::sizeHint() const
{
    const QFontMetrics fm(sized(this, 13));
    int width = 4;
    for (const QString &label : m_labels) width += fm.horizontalAdvance(label) + 28;
    return {width, 32};
}

QRectF SegmentedTabs::segment(int index) const
{
    const QFontMetrics fm(sized(this, 13));
    qreal x = 3;
    for (int i = 0; i < m_labels.size(); ++i) {
        const qreal w = fm.horizontalAdvance(m_labels.at(i)) + 28;
        if (i == index) return QRectF(x, 3, w - 2, height() - 6);
        x += w;
    }
    return {};
}

int SegmentedTabs::segmentAt(const QPointF &point) const
{
    for (int i = 0; i < m_labels.size(); ++i) {
        if (segment(i).contains(point)) return i;
    }
    return -1;
}

void SegmentedTabs::setCurrent(int index)
{
    if (index == m_current || index < 0 || index >= m_labels.size()) return;
    m_current = index;
    update();
    if (changed) changed(index);
}

void SegmentedTabs::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::Raised);
    p.drawRoundedRect(QRectF(rect()), Theme::RadiusControl, Theme::RadiusControl);
    p.setFont(sized(this, 13));
    for (int i = 0; i < m_labels.size(); ++i) {
        const QRectF r = segment(i);
        if (i == m_current || i == m_hover) {
            p.setPen(Qt::NoPen);
            p.setBrush(i == m_current ? Theme::Selected : Theme::Hover);
            p.drawRoundedRect(r, Theme::RadiusControl, Theme::RadiusControl);
        }
        p.setPen(i == m_current ? Theme::Text : Theme::TextDim);
        p.drawText(r, Qt::AlignCenter, m_labels.at(i));
    }
}

void SegmentedTabs::mouseMoveEvent(QMouseEvent *event)
{
    const int hover = segmentAt(event->position());
    if (hover != m_hover) {
        m_hover = hover;
        update();
    }
}

void SegmentedTabs::leaveEvent(QEvent *)
{
    m_hover = -1;
    update();
}

void SegmentedTabs::mousePressEvent(QMouseEvent *event)
{
    const int index = segmentAt(event->position());
    if (index >= 0) setCurrent(index);
}

// ---------------------------------------------------------------- NotesTable

NotesTable::NotesTable(QWidget *parent)
    : QAbstractScrollArea(parent)
{
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    viewport()->setMouseTracking(true);
    viewport()->setAutoFillBackground(false);
    viewport()->setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    verticalScrollBar()->setSingleStep(kRow / 2);
}

void NotesTable::setRows(const QVector<Row> &rows)
{
    m_rows = rows;
    m_hover = -1;
    m_focus = -1;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).id == m_currentId) m_focus = i;
    }
    updateScroll();
    viewport()->update();
}

void NotesTable::setCurrentId(const QString &id)
{
    if (id == m_currentId) return;
    m_currentId = id;
    m_focus = -1;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).id == id) m_focus = i;
    }
    viewport()->update();
}

void NotesTable::updateScroll()
{
    const int content = kHeader + int(m_rows.size()) * kRow + 8;
    verticalScrollBar()->setRange(0, qMax(0, content - viewport()->height()));
    verticalScrollBar()->setPageStep(viewport()->height());
}

void NotesTable::resizeEvent(QResizeEvent *event)
{
    QAbstractScrollArea::resizeEvent(event);
    updateScroll();
}

int NotesTable::rowAt(const QPoint &point) const
{
    const int y = point.y() + verticalScrollBar()->value() - kHeader;
    if (point.y() < kHeader || y < 0) return -1;
    const int row = y / kRow;
    return row < m_rows.size() ? row : -1;
}

void NotesTable::paintEvent(QPaintEvent *)
{
    QPainter p(viewport());
    p.setRenderHint(QPainter::Antialiasing);
    const int w = viewport()->width();
    const int pad = 16;
    // Columns: Note | Preview | Sources | Modified. Narrow tables drop
    // Modified (under 640 px) and then Preview (under 460 px), so a title
    // never runs into the next column.
    const bool showModified = w >= 640;
    const bool showPreview = w >= 460;
    const int modifiedW = showModified ? 150 : 0;
    const int sourcesW = 64;
    const int xModified = w - pad - modifiedW;
    const int xSources = xModified - sourcesW;
    const int xNote = pad + 10;
    const int noteW = showPreview ? qBound(140, (xSources - xNote) * 2 / 5, 360) : xSources - xNote;
    const int xPreview = xNote + noteW;
    const int previewW = showPreview ? qMax(0, xSources - xPreview - 16) : 0;

    const int scroll = verticalScrollBar()->value();
    const QFont regular = sized(this, 13);
    const QFont small = sized(this, 12);
    const QFont monoSmall = mono(this, 12);
    const QFontMetrics fmRegular(regular);
    const QFontMetrics fmSmall(small);

    const int first = qMax(0, (scroll) / kRow - 1);
    const int last = qMin(int(m_rows.size()) - 1, (scroll + viewport()->height()) / kRow + 1);
    for (int i = first; i <= last; ++i) {
        const Row &row = m_rows.at(i);
        const int y = kHeader + i * kRow - scroll;
        if (y + kRow < kHeader) continue;
        const QRectF band(pad, y + 2, w - 2 * pad, kRow - 4);
        const bool current = row.id == m_currentId;
        if (i == m_hover || current || (i == m_focus && hasFocus())) {
            p.setPen(Qt::NoPen);
            p.setBrush(current ? Theme::Selected : Theme::Hover);
            p.drawRoundedRect(band, Theme::RadiusCard, Theme::RadiusCard);
        }
        p.setFont(regular);
        p.setPen(Theme::Text);
        p.drawText(QRect(xNote, y, noteW - 16, kRow), Qt::AlignLeft | Qt::AlignVCenter,
                   fmRegular.elidedText(row.title, Qt::ElideRight, noteW - 16));
        if (showPreview) {
            p.setFont(regular);
            p.setPen(Theme::TextDim);
            p.drawText(QRect(xPreview, y, previewW, kRow), Qt::AlignLeft | Qt::AlignVCenter,
                       fmRegular.elidedText(row.preview, Qt::ElideRight, previewW));
        }
        p.setFont(monoSmall);
        p.setPen(row.sources > 0 ? Theme::TextDim : Theme::TextMuted);
        p.drawText(QRect(xSources, y, sourcesW, kRow), Qt::AlignLeft | Qt::AlignVCenter,
                   row.sources > 0 ? QString::number(row.sources) : QStringLiteral("—"));
        if (showModified) {
            p.setPen(Theme::TextDim);
            p.drawText(QRect(xModified, y, modifiedW, kRow), Qt::AlignLeft | Qt::AlignVCenter,
                       fmSmall.elidedText(QLocale().toString(row.modified, QStringLiteral("MMMM d, yyyy")),
                                          Qt::ElideRight, modifiedW));
        }
    }
    // Header last: rows scroll under it.
    p.fillRect(QRect(0, 0, w, kHeader), palette().color(QPalette::Window));
    p.setFont(monoSmall);
    p.setPen(Theme::TextMuted);
    p.drawText(QRect(xNote, 0, noteW, kHeader), Qt::AlignLeft | Qt::AlignVCenter, tr("Note"));
    if (showPreview) p.drawText(QRect(xPreview, 0, previewW, kHeader), Qt::AlignLeft | Qt::AlignVCenter, tr("Preview"));
    p.drawText(QRect(xSources, 0, sourcesW, kHeader), Qt::AlignLeft | Qt::AlignVCenter, tr("Sources"));
    if (showModified) p.drawText(QRect(xModified, 0, modifiedW, kHeader), Qt::AlignLeft | Qt::AlignVCenter, tr("Modified"));
    if (m_rows.isEmpty()) {
        p.setFont(regular);
        p.drawText(QRect(0, kHeader, w, 80), Qt::AlignCenter, tr("No notes here yet."));
    }
}

void NotesTable::mouseMoveEvent(QMouseEvent *event)
{
    const int hover = rowAt(event->position().toPoint());
    if (hover != m_hover) {
        m_hover = hover;
        viewport()->update();
    }
}

void NotesTable::leaveEvent(QEvent *)
{
    if (m_hover >= 0) {
        m_hover = -1;
        viewport()->update();
    }
}

void NotesTable::mouseReleaseEvent(QMouseEvent *event)
{
    const int row = rowAt(event->position().toPoint());
    if (event->button() == Qt::LeftButton && row >= 0 && activated) activated(m_rows.at(row).id);
}

void NotesTable::keyPressEvent(QKeyEvent *event)
{
    if (m_rows.isEmpty()) {
        QAbstractScrollArea::keyPressEvent(event);
        return;
    }
    if (event->key() == Qt::Key_Down || event->key() == Qt::Key_Up) {
        m_focus = qBound(0, m_focus + (event->key() == Qt::Key_Down ? 1 : -1), int(m_rows.size()) - 1);
        const int top = m_focus * kRow;
        const int bar = verticalScrollBar()->value();
        if (top < bar) verticalScrollBar()->setValue(top);
        else if (top + kRow > bar + viewport()->height() - kHeader)
            verticalScrollBar()->setValue(top + kRow - viewport()->height() + kHeader);
        viewport()->update();
        return;
    }
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) && m_focus >= 0 && activated) {
        activated(m_rows.at(m_focus).id);
        return;
    }
    QAbstractScrollArea::keyPressEvent(event);
}
