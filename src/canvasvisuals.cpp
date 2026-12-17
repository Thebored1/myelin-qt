#include "canvasvisuals.h"

#include "canvasstore.h"
#include "theme.h"

#include <QFont>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonObject>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>

#include <algorithm>
#include <cmath>

namespace {

QColor colorFrom(const QString &value, const QColor &fallback)
{
    if (value.isEmpty()) return fallback;
    const QColor c(value);
    return c.isValid() ? c : fallback;
}

QFont labelFont(qreal size, bool mono = false, bool bold = false)
{
    QFont font(mono ? Theme::InterfaceMonoFamily : Theme::NoteFamily);
    if (!mono) font.setFamilies(Theme::noteFamilies());
    font.setPixelSize(qMax(7, qRound(size)));
    font.setBold(bold);
    return font;
}

QString textValue(const QJsonValue &value)
{
    if (value.isString()) return value.toString();
    if (value.isDouble()) {
        const double d = value.toDouble();
        if (std::floor(d) == d) return QString::number(qint64(d));
        return QString::number(d, 'g', 6);
    }
    return {};
}

void drawWrapped(QPainter &painter, const QRectF &rect, int flags, const QString &text)
{
    if (text.isEmpty() || rect.isEmpty()) return;
    painter.drawText(rect, flags | Qt::TextWordWrap, text);
}

void drawArrow(QPainter &painter, const QPointF &from, const QPointF &to, const QColor &color)
{
    painter.setPen(QPen(color, 1.5));
    painter.drawLine(from, to);
    const QPointF d = to - from;
    const qreal len = std::hypot(d.x(), d.y());
    if (len < 0.1) return;
    const QPointF u(d.x() / len, d.y() / len);
    const QPointF n(-u.y(), u.x());
    const qreal size = qMin<qreal>(10.0, len * 0.35);
    const QPointF base = to - u * size;
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawPolygon(QPolygonF{to, base + n * (size * 0.45), base - n * (size * 0.45)});
}

// timeline: events along a horizontal axis; numeric "at" values are placed
// proportionally, otherwise events are spread evenly in array order.
void paintTimeline(QPainter &painter, const CanvasObject &object, const QRectF &r)
{
    const QJsonArray events = object.data.value(QStringLiteral("events")).toArray();
    const QColor accent = colorFrom(object.recipe.value(QStringLiteral("accent")).toString(),
                                    Theme::AccentInk);
    const QColor dim = Theme::TextDim;
    const QColor muted = Theme::TextMuted;
    const qreal pad = 18;
    const QRectF area = r.adjusted(pad, pad, -pad, -pad);
    if (area.width() <= 10 || area.height() <= 10) return;

    const qreal axisY = area.center().y();
    painter.setPen(QPen(Theme::BorderHi, 2));
    painter.drawLine(QPointF(area.left(), axisY), QPointF(area.right(), axisY));
    if (events.isEmpty()) {
        painter.setFont(labelFont(12));
        painter.setPen(muted);
        painter.drawText(area, Qt::AlignCenter, QStringLiteral("Timeline — add events in data"));
        return;
    }

    QVector<double> numeric(events.size(), qQNaN());
    bool allNumeric = true;
    for (int i = 0; i < events.size(); ++i) {
        const QJsonValue at = events.at(i).toObject().value(QStringLiteral("at"));
        bool ok = false;
        const double value = at.isDouble() ? at.toDouble()
                                           : at.toString().toDouble(&ok);
        if (at.isDouble() || ok) numeric[i] = value;
        else allNumeric = false;
    }
    double lo = 0, hi = 1;
    if (allNumeric && events.size() > 1) {
        lo = *std::min_element(numeric.cbegin(), numeric.cend());
        hi = *std::max_element(numeric.cbegin(), numeric.cend());
        if (qFuzzyCompare(lo, hi)) { lo -= 1; hi += 1; }
    }
    const QString axisLabel = object.recipe.value(QStringLiteral("axis")).toString();
    if (!axisLabel.isEmpty()) {
        painter.setFont(labelFont(10, true));
        painter.setPen(muted);
        painter.drawText(QRectF(area.left(), r.bottom() - pad - 16, area.width(), 16),
                         Qt::AlignLeft | Qt::AlignVCenter, axisLabel);
    }

    const qreal labelH = qMax<qreal>(26, (area.height() - 16) * 0.38);
    painter.setFont(labelFont(qMin<qreal>(15, qMax<qreal>(9, r.height() / 14))));
    for (int i = 0; i < events.size(); ++i) {
        const QJsonObject event = events.at(i).toObject();
        qreal x = area.left() + (events.size() == 1 ? area.width() / 2
                                  : area.width() * i / qreal(events.size() - 1));
        if (allNumeric && events.size() > 1) {
            x = area.left() + area.width() * (numeric.at(i) - lo) / (hi - lo);
        }
        const bool above = (i % 2) == 0;
        painter.setPen(QPen(accent, 2));
        painter.setBrush(accent);
        painter.drawEllipse(QPointF(x, axisY), 6, 6);
        const QRectF textRect(x - qMin<qreal>(86, area.width() / 4), above
                                  ? axisY - 14 - labelH : axisY + 14,
                              qMin<qreal>(172, area.width() / 2), labelH);
        const QString label = event.value(QStringLiteral("label")).toString(
            event.value(QStringLiteral("title")).toString());
        painter.setPen(Theme::Text);
        drawWrapped(painter, textRect, (above ? Qt::AlignBottom : Qt::AlignTop)
                                           | Qt::AlignHCenter, label);
        const QString atText = textValue(event.value(QStringLiteral("at")));
        if (!atText.isEmpty()) {
            painter.setFont(labelFont(9, true));
            painter.setPen(dim);
            const qreal y = above ? textRect.top() - 16 : textRect.bottom() + 2;
            painter.drawText(QRectF(textRect.left(), y, textRect.width(), 16),
                             Qt::AlignHCenter | Qt::AlignVCenter, atText);
            painter.setFont(labelFont(qMin<qreal>(15, qMax<qreal>(9, r.height() / 14))));
        }
    }
    Q_UNUSED(muted);
}

// matrix: rows x columns table/heatmap with editable cell values.
void paintMatrix(QPainter &painter, const CanvasObject &object, const QRectF &r)
{
    const QJsonArray rows = object.data.value(QStringLiteral("rows")).toArray();
    const QJsonArray columns = object.data.value(QStringLiteral("columns")).toArray();
    const QJsonArray values = object.data.value(QStringLiteral("values")).toArray();
    const QColor accent = colorFrom(object.recipe.value(QStringLiteral("color")).toString(),
                                    Theme::Brand);
    const bool showValues = object.recipe.value(QStringLiteral("show_values")).toBool(true);
    const qreal pad = 10;
    const QRectF area = r.adjusted(pad, pad, -pad, -pad);
    if (area.width() < 20 || area.height() < 20 || columns.isEmpty() || rows.isEmpty()) {
        painter.setFont(labelFont(12));
        painter.setPen(Theme::TextMuted);
        painter.drawText(area, Qt::AlignCenter, QStringLiteral("Matrix — add rows, columns and values"));
        return;
    }
    qreal leftW = 56;
    painter.setFont(labelFont(qMin<qreal>(12, area.height() / (rows.size() + 3))));
    const QFontMetricsF fm(painter.font());
    for (const QJsonValue &row : rows) {
        leftW = qMax(leftW, fm.horizontalAdvance(textValue(row)) + 12);
    }
    leftW = qMin(leftW, area.width() * 0.34);
    const qreal headerH = qMin<qreal>(28, area.height() * 0.22);
    const QRectF grid(area.left() + leftW, area.top() + headerH,
                      qMax<qreal>(10, area.width() - leftW),
                      qMax<qreal>(10, area.height() - headerH));
    const qreal cellW = grid.width() / columns.size();
    const qreal cellH = grid.height() / rows.size();

    double hi = 0;
    for (const QJsonValue &rowValue : values) {
        for (const QJsonValue &v : rowValue.toArray()) hi = qMax(hi, std::abs(v.toDouble()));
    }
    if (hi <= 0) hi = 1;

    for (int c = 0; c < columns.size(); ++c) {
        painter.setFont(labelFont(qMin<qreal>(11, cellW / 5.2), true));
        painter.setPen(Theme::TextDim);
        painter.drawText(QRectF(grid.left() + c * cellW, area.top(), cellW, headerH),
                         Qt::AlignCenter, textValue(columns.at(c)));
    }
    for (int row = 0; row < rows.size(); ++row) {
        painter.setFont(labelFont(qMin<qreal>(11, cellH / 2.4)));
        painter.setPen(Theme::TextDim);
        painter.drawText(QRectF(area.left(), grid.top() + row * cellH, leftW - 6, cellH),
                         Qt::AlignRight | Qt::AlignVCenter, textValue(rows.at(row)));
        const QJsonArray rowValues = values.size() > row ? values.at(row).toArray() : QJsonArray();
        for (int col = 0; col < columns.size(); ++col) {
            const QRectF cell(grid.left() + col * cellW, grid.top() + row * cellH, cellW, cellH);
            const double value = col < rowValues.size() ? rowValues.at(col).toDouble() : 0;
            QColor fill = accent;
            fill.setAlpha(int(qBound<qreal>(0.08, 0.12 + 0.72 * std::abs(value) / hi, 0.86) * 255));
            painter.fillRect(cell, fill);
            painter.setPen(QPen(Theme::BorderHi, 1));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(cell);
            if (showValues && col < rowValues.size()) {
                painter.setFont(labelFont(qMin<qreal>(11, qMin(cellW, cellH) / 2.4), true));
                painter.setPen(Theme::Text);
                painter.drawText(cell, Qt::AlignCenter, textValue(rowValues.at(col)));
            }
        }
    }
}

// radar: axes around a circle, one polygon per series.
void paintRadar(QPainter &painter, const CanvasObject &object, const QRectF &r)
{
    const QJsonArray axes = object.data.value(QStringLiteral("axes")).toArray();
    const QJsonArray series = object.data.value(QStringLiteral("series")).toArray();
    const QRectF area = r.adjusted(32, 26, -32, -26);
    if (axes.size() < 3 || area.width() < 20 || area.height() < 20) {
        painter.setFont(labelFont(12));
        painter.setPen(Theme::TextMuted);
        painter.drawText(r.adjusted(10, 10, -10, -10), Qt::AlignCenter,
                         QStringLiteral("Radar — add axes and series"));
        return;
    }
    const QPointF center = area.center();
    const qreal radius = qMax<qreal>(8, qMin(area.width(), area.height()) / 2);
    double maxValue = object.recipe.value(QStringLiteral("max")).toDouble(0.0);
    if (maxValue <= 0) {
        for (const QJsonValue &s : series) {
            for (const QJsonValue &v : s.toObject().value(QStringLiteral("values")).toArray()) {
                maxValue = qMax(maxValue, v.toDouble());
            }
        }
    }
    if (maxValue <= 0) maxValue = 1;

    const int count = axes.size();
    auto pointAt = [&](int axis, qreal fraction) {
        const qreal angle = -M_PI / 2 + 2 * M_PI * axis / count;
        return center + QPointF(std::cos(angle), std::sin(angle)) * radius * fraction;
    };
    painter.setPen(QPen(Theme::Border, 1));
    painter.setBrush(Qt::NoBrush);
    for (int ring = 1; ring <= 4; ++ring) {
        QPolygonF polygon;
        for (int i = 0; i < count; ++i) polygon << pointAt(i, ring / 4.0);
        painter.drawPolygon(polygon);
    }
    for (int i = 0; i < count; ++i) {
        painter.setPen(QPen(Theme::Border, 1));
        painter.drawLine(center, pointAt(i, 1.0));
        painter.setFont(labelFont(10));
        painter.setPen(Theme::TextDim);
        const QPointF labelPoint = center + (pointAt(i, 1.0) - center) * 1.13;
        const QRectF labelRect(labelPoint.x() - 48, labelPoint.y() - 10, 96, 20);
        painter.drawText(labelRect, Qt::AlignCenter, textValue(axes.at(i)));
    }
    const QColor fallback[] = {Theme::AccentInk, Theme::Success, Theme::Warning, Theme::Danger};
    for (int s = 0; s < series.size(); ++s) {
        const QJsonObject item = series.at(s).toObject();
        const QJsonArray values = item.value(QStringLiteral("values")).toArray();
        if (values.isEmpty()) continue;
        QColor color = fallback[s % 4];
        const QJsonArray colors = object.recipe.value(QStringLiteral("colors")).toArray();
        if (s < colors.size()) color = colorFrom(colors.at(s).toString(), color);
        QPolygonF polygon;
        for (int i = 0; i < count; ++i) {
            const double value = i < values.size() ? values.at(i).toDouble() : 0;
            polygon << pointAt(i, qBound<qreal>(0, value / maxValue, 1));
        }
        QColor fill = color;
        fill.setAlpha(56);
        painter.setPen(QPen(color, 2));
        painter.setBrush(fill);
        painter.drawPolygon(polygon);
        painter.setBrush(color);
        painter.setPen(Qt::NoPen);
        for (const QPointF &p : polygon) painter.drawEllipse(p, 3, 3);
    }
    Q_UNUSED(radius);
}

// relations: nodes at normalized positions (or a deterministic circle) and
// directed edges with optional relation labels.
void paintRelations(QPainter &painter, const CanvasObject &object, const QRectF &r)
{
    const QJsonArray nodes = object.data.value(QStringLiteral("nodes")).toArray();
    const QJsonArray edges = object.data.value(QStringLiteral("edges")).toArray();
    const QRectF area = r.adjusted(14, 14, -14, -14);
    if (nodes.isEmpty() || area.width() < 20 || area.height() < 20) {
        painter.setFont(labelFont(12));
        painter.setPen(Theme::TextMuted);
        painter.drawText(area, Qt::AlignCenter,
                         QStringLiteral("Relations — add nodes and edges"));
        return;
    }
    QHash<QString, QPointF> positions;
    QHash<QString, QString> labels;
    QVector<QString> ids;
    for (int i = 0; i < nodes.size(); ++i) {
        const QJsonObject node = nodes.at(i).toObject();
        const QString id = node.value(QStringLiteral("id")).toString(QString::number(i));
        ids.append(id);
        labels.insert(id, node.value(QStringLiteral("label")).toString(id));
        qreal x = node.value(QStringLiteral("x")).toDouble(qQNaN());
        qreal y = node.value(QStringLiteral("y")).toDouble(qQNaN());
        if (qIsNaN(x) || qIsNaN(y)) {
            const qreal angle = -M_PI / 2 + 2 * M_PI * i / nodes.size();
            x = 0.5 + 0.38 * std::cos(angle);
            y = 0.5 + 0.38 * std::sin(angle);
        }
        positions.insert(id, QPointF(area.left() + qBound<qreal>(0.02, x, 0.98) * area.width(),
                                     area.top() + qBound<qreal>(0.02, y, 0.98) * area.height()));
    }
    const QColor edgeColor = colorFrom(object.recipe.value(QStringLiteral("edge_color")).toString(),
                                       Theme::AccentInk);
    const QColor nodeFill = colorFrom(object.recipe.value(QStringLiteral("node_color")).toString(),
                                      Theme::VioletBg);
    painter.setFont(labelFont(9, true));
    for (const QJsonValue &e : edges) {
        const QJsonObject edge = e.toObject();
        const QString from = edge.value(QStringLiteral("from")).toString();
        const QString to = edge.value(QStringLiteral("to")).toString();
        if (!positions.contains(from) || !positions.contains(to)) continue;
        const QPointF a = positions.value(from);
        const QPointF b = positions.value(to);
        drawArrow(painter, a, b, edgeColor);
        const QString label = edge.value(QStringLiteral("label")).toString();
        if (!label.isEmpty()) {
            const QPointF mid = (a + b) / 2;
            painter.setPen(Theme::TextDim);
            painter.drawText(QRectF(mid.x() - 44, mid.y() - 9, 88, 18),
                             Qt::AlignCenter, label);
        }
    }
    painter.setFont(labelFont(11));
    for (const QString &id : ids) {
        const QPointF p = positions.value(id);
        const QString label = labels.value(id);
        const QFontMetricsF fm(painter.font());
        const qreal w = qBound<qreal>(42, fm.horizontalAdvance(label) + 20, 130);
        const QRectF box(p.x() - w / 2, p.y() - 13, w, 26);
        painter.setPen(QPen(Theme::BorderHi, 1));
        painter.setBrush(nodeFill);
        painter.drawRoundedRect(box, 5, 5);
        painter.setPen(Theme::Text);
        painter.drawText(box.adjusted(4, 0, -4, 0), Qt::AlignCenter,
                         fm.elidedText(label, Qt::ElideRight, int(w - 8)));
    }
}

// map: normalized geographic polygons from data, colored by a numeric value.
void paintMap(QPainter &painter, const CanvasObject &object, const QRectF &r)
{
    const QJsonArray features = object.data.value(QStringLiteral("features")).toArray();
    const QRectF area = r.adjusted(10, 10, -10, -10);
    if (features.isEmpty() || area.width() < 20 || area.height() < 20) {
        painter.setFont(labelFont(12));
        painter.setPen(Theme::TextMuted);
        painter.drawText(area, Qt::AlignCenter, QStringLiteral("Map — add polygon features"));
        return;
    }
    QJsonArray bounds = object.data.value(QStringLiteral("bounds")).toArray();
    double minX = bounds.size() >= 4 ? bounds.at(0).toDouble() : 1e30;
    double minY = bounds.size() >= 4 ? bounds.at(1).toDouble() : 1e30;
    double maxX = bounds.size() >= 4 ? bounds.at(2).toDouble() : -1e30;
    double maxY = bounds.size() >= 4 ? bounds.at(3).toDouble() : -1e30;
    double minV = 0, maxV = 0;
    bool haveValues = false;
    auto considerBounds = [&](const QJsonValue &value) {
        if (bounds.size() >= 4) return;
        const QJsonArray pair = value.toArray();
        if (pair.size() != 2) return;
        minX = qMin(minX, pair.at(0).toDouble());
        maxX = qMax(maxX, pair.at(0).toDouble());
        minY = qMin(minY, pair.at(1).toDouble());
        maxY = qMax(maxY, pair.at(1).toDouble());
    };
    for (const QJsonValue &fv : features) {
        const QJsonObject feature = fv.toObject();
        if (feature.contains(QStringLiteral("value"))) {
            const double v = feature.value(QStringLiteral("value")).toDouble();
            if (!haveValues) { minV = maxV = v; haveValues = true; }
            else { minV = qMin(minV, v); maxV = qMax(maxV, v); }
        }
        for (const QJsonValue &pv : feature.value(QStringLiteral("polygons")).toArray()) {
            for (const QJsonValue &pt : pv.toArray()) considerBounds(pt);
        }
    }
    if (minX > maxX || minY > maxY) { minX = 0; maxX = 1; minY = 0; maxY = 1; }
    if (qFuzzyCompare(minX, maxX)) maxX = minX + 1;
    if (qFuzzyCompare(minY, maxY)) maxY = minY + 1;
    const QColor accent = colorFrom(object.recipe.value(QStringLiteral("color")).toString(),
                                    Theme::Brand);
    const bool showLabels = object.recipe.value(QStringLiteral("show_labels")).toBool(true);
    auto mapPoint = [&](const QJsonValue &v) {
        const QJsonArray pair = v.toArray();
        const qreal x = area.left() + (pair.at(0).toDouble() - minX) / (maxX - minX) * area.width();
        const qreal y = area.top() + (pair.at(1).toDouble() - minY) / (maxY - minY) * area.height();
        return QPointF(x, y);
    };
    for (const QJsonValue &fv : features) {
        const QJsonObject feature = fv.toObject();
        double fraction = 0.55;
        if (haveValues && maxV > minV && feature.contains(QStringLiteral("value"))) {
            fraction = (feature.value(QStringLiteral("value")).toDouble() - minV) / (maxV - minV);
        }
        QColor fill = accent;
        fill.setAlpha(int(qBound<qreal>(0.16, 0.22 + 0.68 * fraction, 0.9) * 255));
        painter.setPen(QPen(Theme::TextDim, 1));
        painter.setBrush(fill);
        QPointF labelAt;
        bool haveLabelAt = false;
        for (const QJsonValue &pv : feature.value(QStringLiteral("polygons")).toArray()) {
            const QJsonArray ring = pv.toArray();
            if (ring.size() < 3) continue;
            QPolygonF polygon;
            for (const QJsonValue &pt : ring) polygon << mapPoint(pt);
            painter.drawPolygon(polygon);
            const QPointF c = polygon.isEmpty() ? QPointF() : polygon.boundingRect().center();
            labelAt = haveLabelAt ? (labelAt + c) / 2 : c;
            haveLabelAt = true;
        }
        const QString name = feature.value(QStringLiteral("name")).toString();
        if (showLabels && haveLabelAt && !name.isEmpty()) {
            painter.setFont(labelFont(10, true));
            painter.setPen(Theme::Text);
            painter.drawText(QRectF(labelAt.x() - 48, labelAt.y() - 9, 96, 18),
                             Qt::AlignCenter, name);
        }
    }
}

} // namespace

bool CanvasVisuals::paint(QPainter &painter, const CanvasObject &object)
{
    if (object.kind != QLatin1String("visual")) return false;
    const QRectF bounds = object.bounds();
    if (bounds.width() <= 1 || bounds.height() <= 1) return true;
    painter.save();
    painter.setClipRect(bounds);
    painter.setRenderHint(QPainter::Antialiasing, true);
    if (object.visualKind == QLatin1String("timeline")) paintTimeline(painter, object, bounds);
    else if (object.visualKind == QLatin1String("matrix")) paintMatrix(painter, object, bounds);
    else if (object.visualKind == QLatin1String("radar")) paintRadar(painter, object, bounds);
    else if (object.visualKind == QLatin1String("relations")) paintRelations(painter, object, bounds);
    else if (object.visualKind == QLatin1String("map")) paintMap(painter, object, bounds);
    else {
        painter.setFont(labelFont(12));
        painter.setPen(Theme::TextMuted);
        painter.drawText(bounds, Qt::AlignCenter,
                         QStringLiteral("Visual — choose timeline, matrix, radar, map or relations"));
    }
    painter.restore();
    return true;
}
