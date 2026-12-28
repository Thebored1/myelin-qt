#include "toolbar.h"

#include "theme.h"

#include <QHBoxLayout>
#include <QHash>
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QVBoxLayout>

#include <functional>

namespace {

using P = QPointF;

void line(QPainter &p, P a, P b) { p.drawLine(a, b); }
void open(QPainter &p, const QPolygonF &points) { p.drawPolyline(points); }
void shape(QPainter &p, const QPolygonF &points) { p.drawPolygon(points); }
void box(QPainter &p, qreal x, qreal y, qreal w, qreal h, qreal r = 1.2) { p.drawRoundedRect(QRectF(x, y, w, h), r, r); }
void dot(QPainter &p, P at, qreal r)
{
    p.save();
    p.setBrush(p.pen().color());
    p.setPen(Qt::NoPen);
    p.drawEllipse(at, r, r);
    p.restore();
}
void mirrored(QPainter &p, const std::function<void()> &draw)
{
    p.save();
    p.translate(16, 0);
    p.scale(-1, 1);
    draw();
    p.restore();
}

void undo(QPainter &p)
{
    open(p, {P(5.6, 2.8), P(2.6, 5.8), P(5.6, 8.8)});
    QPainterPath back(P(2.6, 5.8));
    back.lineTo(9.6, 5.8);
    back.cubicTo(P(14.2, 5.8), P(14.2, 12.8), P(9.6, 12.8));
    back.lineTo(6.4, 12.8);
    p.drawPath(back);
}

void chevron(QPainter &p) { open(p, {P(10, 3.5), P(5.5, 8), P(10, 12.5)}); }

using Draw = void (*)(QPainter &);

const QHash<QString, Draw> &drawings()
{
    static const QHash<QString, Draw> all{
        // Moving about
        {QStringLiteral("previous"), chevron},
        {QStringLiteral("next"), [](QPainter &p) { mirrored(p, [&] { chevron(p); }); }},
        {QStringLiteral("up"), [](QPainter &p) { line(p, P(8, 13), P(8, 3.2)); open(p, {P(4.2, 7), P(8, 3.2), P(11.8, 7)}); }},
        {QStringLiteral("down"), [](QPainter &p) { line(p, P(8, 3), P(8, 12.8)); open(p, {P(4.2, 9), P(8, 12.8), P(11.8, 9)}); }},
        {QStringLiteral("minus"), [](QPainter &p) { line(p, P(3.2, 8), P(12.8, 8)); }},
        {QStringLiteral("plus"), [](QPainter &p) { line(p, P(3.2, 8), P(12.8, 8)); line(p, P(8, 3.2), P(8, 12.8)); }},
        {QStringLiteral("home"), [](QPainter &p) {
             open(p, {P(2, 7.8), P(8, 2.6), P(14, 7.8)}); open(p, {P(3.8, 6.6), P(3.8, 13.2), P(12.2, 13.2), P(12.2, 6.6)}); open(p, {P(6.6, 13.2), P(6.6, 9.4), P(9.4, 9.4), P(9.4, 13.2)});
         }},
        {QStringLiteral("document"), [](QPainter &p) {
             shape(p, {P(3.6, 2.4), P(9.4, 2.4), P(12.6, 5.6), P(12.6, 13.6), P(3.6, 13.6)}); open(p, {P(9.4, 2.4), P(9.4, 5.6), P(12.6, 5.6)}); line(p, P(6, 8.4), P(10.2, 8.4)); line(p, P(6, 11), P(10.2, 11));
         }},
        {QStringLiteral("canvas"), [](QPainter &p) { box(p, 2.4, 2.4, 6, 4.6, 0.8); box(p, 7.6, 9, 6, 4.6, 0.8); open(p, {P(5.4, 7), P(5.4, 11.3), P(7.6, 11.3)}); }},
        {QStringLiteral("fit-width"), [](QPainter &p) {
             line(p, P(2, 3), P(2, 13)); line(p, P(14, 3), P(14, 13)); line(p, P(4.6, 8), P(11.4, 8));
             open(p, {P(6.6, 6), P(4.6, 8), P(6.6, 10)}); open(p, {P(9.4, 6), P(11.4, 8), P(9.4, 10)});
         }},
        {QStringLiteral("find"), [](QPainter &p) { p.drawEllipse(P(7, 7), 4.4, 4.4); line(p, P(10.3, 10.3), P(13.6, 13.6)); }},
        {QStringLiteral("pages"), [](QPainter &p) { box(p, 2.5, 2.8, 11, 10.4); line(p, P(6.4, 2.8), P(6.4, 13.2)); }},
        {QStringLiteral("opening-view"), [](QPainter &p) {
             p.drawEllipse(P(8, 8), 4, 4); dot(p, P(8, 8), 1);
             line(p, P(8, 1.6), P(8, 4)); line(p, P(8, 12), P(8, 14.4)); line(p, P(1.6, 8), P(4, 8)); line(p, P(12, 8), P(14.4, 8));
         }},
        {QStringLiteral("export"), [](QPainter &p) {
             line(p, P(8, 2.4), P(8, 10)); open(p, {P(4.9, 7), P(8, 10.1), P(11.1, 7)});
             open(p, {P(2.8, 10.8), P(2.8, 13.4), P(13.2, 13.4), P(13.2, 10.8)});
         }},
        // Marks and regions
        {QStringLiteral("show-marks"), [](QPainter &p) {
             QPainterPath eye(P(1.6, 8));
             eye.cubicTo(P(4.4, 2.6), P(11.6, 2.6), P(14.4, 8));
             eye.cubicTo(P(11.6, 13.4), P(4.4, 13.4), P(1.6, 8));
             p.drawPath(eye); p.drawEllipse(P(8, 8), 2, 2);
         }},
        {QStringLiteral("zoom-region"), [](QPainter &p) {
             open(p, {P(9.6, 2.6), P(13.4, 2.6), P(13.4, 6.4)}); line(p, P(13.4, 2.6), P(9.4, 6.6));
             open(p, {P(6.4, 13.4), P(2.6, 13.4), P(2.6, 9.6)}); line(p, P(2.6, 13.4), P(6.6, 9.4));
         }},
        {QStringLiteral("copy-region"), [](QPainter &p) {
             box(p, 5.6, 5.6, 7.9, 7.9); open(p, {P(3.6, 10.4), P(2.5, 10.4), P(2.5, 2.5), P(10.4, 2.5), P(10.4, 3.6)});
         }},
        {QStringLiteral("save-region"), [](QPainter &p) { shape(p, {P(4.4, 2.5), P(11.6, 2.5), P(11.6, 13.5), P(8, 10.7), P(4.4, 13.5)}); }},
        {QStringLiteral("select-text"), [](QPainter &p) {
             line(p, P(8, 3.6), P(8, 12.4)); open(p, {P(5.8, 2.4), P(8, 3.6), P(10.2, 2.4)}); open(p, {P(5.8, 13.6), P(8, 12.4), P(10.2, 13.6)});
         }},
        {QStringLiteral("pointer"), [](QPainter &p) {
             shape(p, {P(4, 2.4), P(4, 12), P(6.6, 9.7), P(8.3, 13.5), P(10, 12.7), P(8.4, 9.1), P(11.8, 8.8)});
         }},
        {QStringLiteral("pan"), [](QPainter &p) {
             line(p, P(8, 2), P(8, 14)); line(p, P(2, 8), P(14, 8));
             open(p, {P(6.3, 3.7), P(8, 2), P(9.7, 3.7)}); open(p, {P(6.3, 12.3), P(8, 14), P(9.7, 12.3)});
             open(p, {P(3.7, 6.3), P(2, 8), P(3.7, 9.7)}); open(p, {P(12.3, 6.3), P(14, 8), P(12.3, 9.7)});
         }},
        {QStringLiteral("highlight"), [](QPainter &p) {
             shape(p, {P(9.8, 2.2), P(13.2, 5.6), P(7.6, 10.8), P(4.8, 10.8), P(4.8, 8)}); line(p, P(2.6, 13.6), P(13.4, 13.6));
         }},
        {QStringLiteral("pen"), [](QPainter &p) {
             shape(p, {P(10.9, 2.5), P(13.5, 5.1), P(5.6, 13), P(2.6, 13.4), P(3, 10.4)}); line(p, P(9.1, 4.3), P(11.7, 6.9));
         }},
        {QStringLiteral("label"), [](QPainter &p) {
             open(p, {P(3.4, 4.8), P(3.4, 3), P(12.6, 3), P(12.6, 4.8)}); line(p, P(8, 3), P(8, 13)); line(p, P(6.2, 13), P(9.8, 13));
         }},
        {QStringLiteral("box"), [](QPainter &p) { box(p, 2.6, 3.2, 10.8, 9.6, 0.8); }},
        {QStringLiteral("ellipse"), [](QPainter &p) { p.drawEllipse(P(8, 8), 5.6, 4.9); }},
        {QStringLiteral("line"), [](QPainter &p) { line(p, P(3, 13), P(13, 3)); }},
        {QStringLiteral("arrow"), [](QPainter &p) { line(p, P(3, 13), P(13, 3)); open(p, {P(7.4, 3), P(13, 3), P(13, 8.6)}); }},
        {QStringLiteral("region"), [](QPainter &p) {
             QPen dashed = p.pen();
             dashed.setDashPattern({1.7, 1.9});
             dashed.setCapStyle(Qt::FlatCap);
             p.setPen(dashed); p.drawRect(QRectF(2.6, 3.2, 10.8, 9.6));
         }},
        {QStringLiteral("eraser"), [](QPainter &p) {
             shape(p, {P(9.2, 2.8), P(13.4, 7), P(7.6, 12.8), P(5.2, 12.8), P(2.6, 10.2)}); line(p, P(5.9, 6.4), P(10, 10.4)); line(p, P(7.6, 12.8), P(13.6, 12.8));
         }},
        {QStringLiteral("undo"), undo},
        {QStringLiteral("redo"), [](QPainter &p) { mirrored(p, [&] { undo(p); }); }},
        {QStringLiteral("delete"), [](QPainter &p) {
             line(p, P(2.8, 4.4), P(13.2, 4.4)); open(p, {P(6, 4.4), P(6, 2.6), P(10, 2.6), P(10, 4.4)});
             open(p, {P(4.1, 4.4), P(4.8, 13.4), P(11.2, 13.4), P(11.9, 4.4)}); line(p, P(6.8, 7), P(6.8, 10.9)); line(p, P(9.2, 7), P(9.2, 10.9));
         }},
        {QStringLiteral("close"), [](QPainter &p) { line(p, P(4, 4), P(12, 12)); line(p, P(12, 4), P(4, 12)); }},
        {QStringLiteral("more"), [](QPainter &p) { for (const qreal x : {3.4, 8.0, 12.6}) dot(p, P(x, 8), 1.15); }},
        // Writing
        {QStringLiteral("bold"), [](QPainter &p) {
             QPen heavy = p.pen();
             heavy.setWidthF(heavy.widthF() * 1.45);
             p.setPen(heavy);
             QPainterPath b(P(4.8, 3));
             b.lineTo(8.4, 3); b.cubicTo(P(11.4, 3), P(11.4, 7.8), P(8.4, 7.8)); b.lineTo(4.8, 7.8);
             b.moveTo(8.4, 7.8); b.cubicTo(P(12.4, 7.8), P(12.4, 13), P(8.8, 13)); b.lineTo(4.8, 13); b.lineTo(4.8, 3);
             p.drawPath(b);
         }},
        {QStringLiteral("italic"), [](QPainter &p) { line(p, P(7, 3), P(12, 3)); line(p, P(4, 13), P(9, 13)); line(p, P(9.6, 3), P(6.4, 13)); }},
        {QStringLiteral("strike"), [](QPainter &p) {
             line(p, P(2.4, 8), P(13.6, 8));
             QPainterPath s(P(11.4, 4.8));
             s.cubicTo(P(10.6, 2.2), P(4.8, 2), P(4.9, 5.4));
             s.moveTo(10.6, 9.4); s.cubicTo(P(12.4, 11.2), P(10.4, 13.4), P(8, 13.4)); s.cubicTo(P(6.2, 13.4), P(4.9, 12.4), P(4.5, 11));
             p.drawPath(s);
         }},
        {QStringLiteral("code"), [](QPainter &p) {
             open(p, {P(5, 4.6), P(1.8, 8), P(5, 11.4)}); open(p, {P(11, 4.6), P(14.2, 8), P(11, 11.4)}); line(p, P(9.3, 3.4), P(6.7, 12.6));
         }},
        {QStringLiteral("link"), [](QPainter &p) {
             p.translate(8, 8); p.rotate(-45); p.translate(-8, -8);
             auto half = [&] {
                 QPainterPath end(P(6.6, 5.4));
                 end.lineTo(3.9, 5.4); end.cubicTo(P(0.5, 5.4), P(0.5, 10.6), P(3.9, 10.6)); end.lineTo(6.6, 10.6);
                 p.drawPath(end);
             };
             half(); mirrored(p, half); line(p, P(5.4, 8), P(10.6, 8));
         }},
        {QStringLiteral("bullet-list"), [](QPainter &p) { for (const qreal y : {3.8, 8.0, 12.2}) { dot(p, P(3, y), 1.1); line(p, P(6.4, y), P(13.6, y)); } }},
        {QStringLiteral("numbered-list"), [](QPainter &p) {
             for (const qreal y : {3.8, 8.0, 12.2}) line(p, P(7.2, y), P(13.6, y));
             open(p, {P(2.4, 2.9), P(3.6, 2.2), P(3.6, 6)});
             QPainterPath two(P(2.2, 10.6));
             two.cubicTo(P(2.6, 9.2), P(4.9, 9.4), P(4.6, 11)); two.lineTo(2.2, 13.8); two.lineTo(4.8, 13.8);
             p.drawPath(two);
         }},
        {QStringLiteral("task-list"), [](QPainter &p) { box(p, 2.6, 2.6, 10.8, 10.8, 2); open(p, {P(5.2, 8.2), P(7.2, 10.2), P(10.8, 5.9)}); }},
        {QStringLiteral("quote"), [](QPainter &p) {
             for (const qreal x : {2.6, 9.2}) {
                 p.drawRoundedRect(QRectF(x, 7.6, 4.2, 4.6), 1, 1);
                 QPainterPath tail(P(x, 9.2)); tail.cubicTo(P(x, 6), P(x + 1, 4.4), P(x + 3.2, 3.8)); p.drawPath(tail);
             }
         }},
        {QStringLiteral("code-block"), [](QPainter &p) {
             box(p, 1.8, 2.8, 12.4, 10.4, 1.6); open(p, {P(6, 6), P(4.2, 8), P(6, 10)}); open(p, {P(10, 6), P(11.8, 8), P(10, 10)});
         }},
        {QStringLiteral("table"), [](QPainter &p) { box(p, 2.4, 2.8, 11.2, 10.4); line(p, P(2.4, 6.4), P(13.6, 6.4)); line(p, P(2.4, 9.8), P(13.6, 9.8)); line(p, P(8, 6.4), P(8, 13.2)); }},
        {QStringLiteral("divider"), [](QPainter &p) { line(p, P(1.8, 8), P(14.2, 8)); line(p, P(4.6, 3.8), P(11.4, 3.8)); line(p, P(4.6, 12.2), P(11.4, 12.2)); }},
    };
    return all;
}

class LineIcon : public QIconEngine
{
public:
    explicit LineIcon(const QString &name) : m_name(name) {}
    void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State state) override
    {
        // The theme's colour of this moment: nothing to refresh on a switch.
        QColor ink = state == QIcon::On ? Theme::Text : Theme::TextDim;
        if (mode == QIcon::Disabled) {
            ink = Theme::TextMuted;
            ink.setAlphaF(0.6f);
        }
        ToolBar::paintIcon(painter, rect, m_name, ink);
    }
    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override
    {
        QPixmap out(size);
        out.fill(Qt::transparent);
        QPainter painter(&out);
        paint(&painter, QRect(QPoint(0, 0), size), mode, state);
        return out;
    }
    QIconEngine *clone() const override { return new LineIcon(m_name); }

private:
    QString m_name;
};

} // namespace

namespace ToolBar {

QIcon icon(const QString &name)
{
    Q_ASSERT(drawings().contains(name));
    return QIcon(new LineIcon(name));
}

void paintIcon(QPainter *painter, const QRectF &rect, const QString &name, const QColor &ink)
{
    const Draw draw = drawings().value(name);
    if (!draw) return;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->translate(rect.topLeft());
    painter->scale(rect.width() / 16.0, rect.height() / 16.0);
    painter->setPen(QPen(ink, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    draw(*painter);
    painter->restore();
}

QStringList iconNames()
{
    QStringList names = drawings().keys();
    names.sort();
    return names;
}

QIcon swatch(const QColor &color)
{
    QPixmap square(IconSize * 2, IconSize * 2);
    square.setDevicePixelRatio(2);
    square.fill(Qt::transparent);
    QPainter p(&square);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.drawRoundedRect(QRectF(1.5, 1.5, IconSize - 3, IconSize - 3), 2.5, 2.5);
    return QIcon(square);
}

QPushButton *button(const QString &name, const QString &tip, QWidget *parent, bool checkable)
{
    auto *button = new QPushButton(parent);
    button->setObjectName(QStringLiteral("Ghost"));
    if (!name.isEmpty()) button->setIcon(icon(name));
    button->setIconSize(QSize(IconSize, IconSize));
    button->setToolTip(tip);
    button->setAccessibleName(tip);
    button->setCheckable(checkable);
    button->setCursor(Qt::PointingHandCursor);
    button->setFocusPolicy(Qt::NoFocus); // the caret or selection stays where it is
    button->setFixedSize(ButtonWidth, ButtonHeight);
    button->setProperty("_tool", true);
    return button;
}

QPushButton *moreButton(const QString &tip, QWidget *parent)
{
    QPushButton *more = button(QStringLiteral("more"), tip, parent, true);
    more->setProperty("_tool", false); // never narrowed
    more->hide();
    return more;
}

QWidget *gap(QWidget *parent)
{
    // A widget (not layout spacing) so that it can move between lines.
    auto *holder = new QWidget(parent);
    holder->setFixedSize(12, 18);
    holder->setProperty("_separator", true);
    return holder;
}

void layoutRow(QWidget *host, QWidget *rowWidget, QWidget *overflowWidget, QPushButton *more,
               const QVector<QWidget *> &items, int &cachedWidth, int available)
{
    if (!rowWidget || !overflowWidget || !more || available <= 0) return;
    if (available == cachedWidth) return;
    cachedWidth = available;

    auto *row = static_cast<QHBoxLayout *>(rowWidget->layout());
    auto *overflow = static_cast<QVBoxLayout *>(overflowWidget->layout());
    while (QLayoutItem *item = row->takeAt(0)) delete item;
    // Move items out of old overflow lines before deleting those lines.
    for (QWidget *w : items) w->setParent(host);
    more->setParent(host);
    while (QLayoutItem *item = overflow->takeAt(0)) {
        delete item->widget();
        delete item;
    }

    const int spacing = row->spacing();
    // Gaps and icons have a fixed width; a plain gap has no size hint at all.
    auto width = [spacing](QWidget *w) {
        return qBound(w->minimumWidth(), w->sizeHint().width(), w->maximumWidth()) + spacing;
    };
    // A narrow pane moves the tools together before it hides any.
    constexpr int kGap = 12, kNarrowGap = 7, kWideGap = 28;
    int gaps = 0;
    int total = 0;
    for (const bool roomy : {true, false}) {
        gaps = total = 0;
        for (QWidget *w : items) {
            if (w->property("_separator").toBool()) {
                w->setFixedWidth(roomy ? kGap : kNarrowGap);
                ++gaps;
            } else if (w->property("_tool").toBool()) {
                w->setFixedWidth(roomy ? ButtonWidth : NarrowWidth);
            }
            total += width(w);
        }
        if (total <= available) break;
    }
    // Room left over sets the groups further apart.
    if (gaps > 0 && total < available) {
        int now = kGap;
        for (QWidget *w : items) {
            if (w->property("_separator").toBool()) now = w->minimumWidth();
        }
        const int gap = qMin(kWideGap, now + (available - total) / gaps);
        for (QWidget *w : items) {
            if (w->property("_separator").toBool()) w->setFixedWidth(gap);
        }
        total += gaps * (gap - now);
    }
    const bool overflowing = total > available;
    const int budget = overflowing ? available - width(more) : available;

    // First line limited by budget, the rest by the full width.
    QVector<QVector<QWidget *>> lines(1);
    int used = 0;
    for (QWidget *w : items) {
        const int limit = lines.size() == 1 ? budget : available;
        if (used + width(w) > limit && !lines.last().isEmpty()) {
            lines.append(QVector<QWidget *>());
            used = 0;
        }
        lines.last().append(w);
        used += width(w);
    }
    for (int l = 0; l < lines.size(); ++l) {
        QHBoxLayout *line = row;
        if (l > 0) {
            auto *holder = new QWidget(overflowWidget);
            line = new QHBoxLayout(holder);
            line->setContentsMargins(0, 0, 0, 0);
            line->setSpacing(spacing);
            overflow->addWidget(holder);
        }
        for (int i = 0; i < lines[l].size(); ++i) {
            QWidget *w = lines[l][i];
            line->addWidget(w);
            // Separators only between groups, never at a line's edge.
            const bool separator = w->property("_separator").toBool();
            w->setVisible(!(separator && (i == 0 || i == lines[l].size() - 1)));
        }
        line->addStretch(1);
    }
    if (overflowing) row->addWidget(more);
    more->setVisible(overflowing);
    overflowWidget->setVisible(overflowing && more->isChecked());
}

} // namespace ToolBar
