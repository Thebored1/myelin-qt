#include "sourcedock.h"

#include "theme.h"

#include <QContextMenuEvent>
#include <QFontMetricsF>
#include <QHelpEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>
#include <QtMath>

#include <algorithm>

namespace {
constexpr qreal kShoulder = 10;  // concave fillet where the tab meets the edge
constexpr qreal kCorner = 10;    // rounded top corners
constexpr qreal kPad = 6;        // body padding left/right
constexpr qreal kGap = 4;
constexpr qreal kDot = 24;       // item width without a name
constexpr qreal kItemHeight = 20;
constexpr qreal kNameMax = 200;  // a hovered name never grows past this

QFont labelFont(const QWidget *w)
{
    QFont f = w->font();
    f.setPixelSize(11);
    return f;
}
QFont numberFont(const QWidget *w)
{
    QFont f = w->font();
    f.setPixelSize(10);
    f.setFamilies({Theme::InterfaceMonoFamily});
    return f;
}
} // namespace

SourceDock::SourceDock(QWidget *parent)
    : QWidget(parent)
{
    setFixedHeight(kHeight);
    setMouseTracking(true);
    setAttribute(Qt::WA_TranslucentBackground); // the shoulders show the pane behind
    setCursor(Qt::PointingHandCursor);
}

QColor SourceDock::kindColor(const QString &kind)
{
    // One colour per document type, the same everywhere.
    if (kind == QLatin1String("pdf")) return {0x5b, 0x8d, 0xef};  // blue
    if (kind == QLatin1String("epub")) return {0x4c, 0xb7, 0x82}; // green
    if (kind == QLatin1String("html")) return {0xe8, 0x9b, 0x4a}; // orange
    if (kind == QLatin1String("md")) return {0xa9, 0x7c, 0xe8};   // violet
    return {0x9a, 0x9a, 0xa2};                                   // text and others: grey
}

void SourceDock::setNames(const QVector<QString> &names)
{
    if (names == m_names) return;
    m_names = names;
    if (m_current >= m_names.size()) m_current = int(m_names.size()) - 1;
    m_hovered = -1;
    relayout();
    emit geometryWanted();
}

void SourceDock::setDetails(const QVector<QString> &details)
{
    m_details = details;
}

void SourceDock::setKinds(const QVector<QString> &kinds)
{
    if (kinds == m_kinds) return;
    m_kinds = kinds;
    update();
}

void SourceDock::setCurrent(int index)
{
    if (index == m_current) return;
    m_current = index;
    update();
}

void SourceDock::setExpanded(bool expanded)
{
    if (expanded == m_expanded) return;
    m_expanded = expanded;
    relayout(); // numbers on the dots, and the other sources' names
    emit geometryWanted();
}

bool SourceDock::showsName(int index) const
{
    // Hover names one source; Ctrl names every source but the open one
    // (its name is already in the header).
    return index == m_hovered || (m_expanded && index != m_current);
}

int SourceDock::itemWidth(int index) const
{
    if (!showsName(index)) return int(kDot);
    const QFontMetricsF metrics(labelFont(this));
    const qreal text = qMin(kNameMax, metrics.horizontalAdvance(m_names.value(index)));
    return qCeil(kDot + 2 + text + 8) + 1; // round up: a name that fits is never elided
}

int SourceDock::preferredWidth(int available) const
{
    const int n = count();
    if (n == 0) return 0;
    qreal items = 0;
    for (int i = 0; i < n; ++i) items += itemWidth(i);
    const qreal natural = items + kGap * (n - 1) + 2 * (kShoulder + kPad);
    return int(qMin<qreal>(available, natural));
}

void SourceDock::relayout()
{
    m_rects.clear();
    const int n = count();
    if (n == 0) {
        update();
        return;
    }
    QVector<qreal> widths(n);
    qreal total = 0;
    for (int i = 0; i < n; ++i) {
        widths[i] = itemWidth(i);
        total += widths[i];
    }
    const qreal body = width() - 2 * (kShoulder + kPad) - kGap * (n - 1);
    if (total > body && body > 0) {
        // Not enough room for every name: named items share what is left
        // fairly (short names keep their width, long ones are elided).
        QVector<int> named;
        qreal room = body;
        for (int i = 0; i < n; ++i) {
            if (showsName(i)) named.append(i);
            else room -= kDot;
        }
        std::sort(named.begin(), named.end(), [&](int a, int b) { return widths[a] < widths[b]; });
        for (int k = 0; k < named.size(); ++k) {
            const qreal share = room / (named.size() - k);
            const int i = named.at(k);
            widths[i] = qMax<qreal>(kDot, qMin(widths[i], share));
            room -= widths[i];
        }
    }
    qreal x = kShoulder + kPad;
    const qreal y = (height() - kItemHeight) / 2 + 2; // optically centred in the tab body
    for (int i = 0; i < n; ++i) {
        m_rects.append(QRectF(x, y, widths[i], kItemHeight));
        x += widths[i] + kGap;
    }
    update();
}

void SourceDock::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    relayout();
}

int SourceDock::indexAt(const QPointF &pos) const
{
    for (int i = 0; i < m_rects.size(); ++i) {
        if (m_rects.at(i).adjusted(-kGap / 2, -6, kGap / 2, 6).contains(pos)) return i;
    }
    return -1;
}

void SourceDock::setHovered(int index)
{
    if (index == m_hovered) return;
    m_hovered = index;
    relayout();
    emit geometryWanted();
}

void SourceDock::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    // Tab body with concave shoulders, rising from the bottom edge.
    const qreal w = width();
    const qreal h = height();
    QPainterPath shape;
    shape.moveTo(0, h);
    shape.quadTo(kShoulder, h, kShoulder, h - kShoulder);
    shape.lineTo(kShoulder, kCorner);
    shape.quadTo(kShoulder, 0, kShoulder + kCorner, 0);
    shape.lineTo(w - kShoulder - kCorner, 0);
    shape.quadTo(w - kShoulder, 0, w - kShoulder, kCorner);
    shape.lineTo(w - kShoulder, h - kShoulder);
    shape.quadTo(w - kShoulder, h, w, h);
    shape.closeSubpath();
    p.fillPath(shape, Theme::Canvas);

    const QFont label = labelFont(this);
    const QFontMetricsF labelMetrics(label);
    for (int i = 0; i < m_rects.size(); ++i) {
        const QRectF r = m_rects.at(i);
        const bool active = i == m_current;
        const bool hovered = i == m_hovered;
        const QRectF d(r.left(), r.top(), kDot, r.height());
        if (hovered && r.width() > kDot + 8) {
            p.setPen(Qt::NoPen);
            p.setBrush(Theme::Hover);
            p.drawRoundedRect(r, Theme::RadiusControl, Theme::RadiusControl);
        }
        QColor colour = kindColor(m_kinds.value(i));
        if (!active && !hovered) colour.setAlphaF(0.75);
        if (m_expanded) {
            // Ctrl: the number for Ctrl+N, near white on a grey disc.
            p.setPen(Qt::NoPen);
            p.setBrush(Theme::Selected);
            p.drawEllipse(d.center(), 8, 8);
            p.setFont(numberFont(this));
            p.setPen(Theme::Text); // near-white numbers on the grey disc
            p.drawText(d, Qt::AlignCenter, QString::number(i + 1));
        } else {
            p.setPen(Qt::NoPen);
            if (active) {
                // The open source: its dot on a grey disc.
                p.setBrush(Theme::Selected);
                p.drawEllipse(d.center(), 8, 8);
            }
            p.setBrush(colour);
            const qreal radius = active ? 4.5 : 3.5;
            p.drawEllipse(d.center(), radius, radius);
        }
        if (showsName(i) && r.width() > kDot + 8) {
            p.setFont(label);
            p.setPen(hovered ? Theme::Text : Theme::TextDim);
            const QRectF text = r.adjusted(kDot + 2, 0, -8, 0);
            p.drawText(text, Qt::AlignVCenter | Qt::AlignLeft,
                       labelMetrics.elidedText(m_names.value(i), Qt::ElideRight, text.width()));
        }
    }
}

void SourceDock::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) return;
    const int index = indexAt(event->position());
    if (index >= 0) emit clicked(index);
}

void SourceDock::mouseMoveEvent(QMouseEvent *event)
{
    setHovered(indexAt(event->position()));
}

void SourceDock::leaveEvent(QEvent *)
{
    setHovered(-1);
}

void SourceDock::contextMenuEvent(QContextMenuEvent *event)
{
    const int index = indexAt(event->pos());
    if (index < 0) return;
    QMenu menu(this);
    QAction *info = menu.addAction(tr("Paper identifier and licence…"));
    if (menu.exec(event->globalPos()) == info) emit infoRequested(index);
}

bool SourceDock::event(QEvent *event)
{
    if (event->type() == QEvent::ToolTip) {
        auto *help = static_cast<QHelpEvent *>(event);
        const int index = indexAt(help->pos());
        if (index >= 0) {
            QToolTip::showText(help->globalPos(),
                               tr("%1\n%2  (Ctrl+%3)\nRight-click to set DOI / arXiv ID")
                                   .arg(m_details.value(index), m_names.value(index))
                                   .arg(index + 1),
                               this, m_rects.at(index).toRect());
        } else {
            QToolTip::hideText();
        }
        return true;
    }
    return QWidget::event(event);
}
