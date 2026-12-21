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

QJsonArray colorJson(const QColor &color)
{
    return QJsonArray{color.red(), color.green(), color.blue(), color.alpha()};
}

QJsonArray pointJson(const QPointF &p)
{
    return QJsonArray{p.x(), p.y()};
}

QColor colorFromJson(const QJsonValue &value)
{
    const QJsonArray a = value.toArray();
    if (a.size() != 4) return {};
    return QColor(qBound(0, a.at(0).toInt(), 255), qBound(0, a.at(1).toInt(), 255),
                  qBound(0, a.at(2).toInt(), 255), qBound(0, a.at(3).toInt(), 255));
}

QPointF pointFromJson(const QJsonValue &value)
{
    const QJsonArray a = value.toArray();
    return a.size() == 2 ? QPointF(a.at(0).toDouble(), a.at(1).toDouble()) : QPointF();
}

// Assign align/valign from Qt-like ints: 0 low/left, 1 center, 2 high/right.
class DisplayBuilder
{
public:
    QJsonArray items;

    void addRect(const QRectF &r, const QColor &fill, const QColor &stroke = QColor(),
                 qreal strokeWidth = 0, qreal radius = 0)
    {
        QJsonObject item{{QStringLiteral("type"), QStringLiteral("rect")},
                         {QStringLiteral("x"), r.x()}, {QStringLiteral("y"), r.y()},
                         {QStringLiteral("w"), r.width()}, {QStringLiteral("h"), r.height()}};
        if (fill.alpha() > 0) item.insert(QStringLiteral("fill"), colorJson(fill));
        if (stroke.alpha() > 0 && strokeWidth > 0) {
            item.insert(QStringLiteral("stroke"), colorJson(stroke));
            item.insert(QStringLiteral("stroke_width"), strokeWidth);
        }
        if (radius > 0) item.insert(QStringLiteral("radius"), radius);
        items.append(item);
    }

    void addEllipse(const QPointF &center, qreal rx, qreal ry, const QColor &fill,
                    const QColor &stroke = QColor(), qreal strokeWidth = 0)
    {
        QJsonObject item{{QStringLiteral("type"), QStringLiteral("ellipse")},
                         {QStringLiteral("cx"), center.x()}, {QStringLiteral("cy"), center.y()},
                         {QStringLiteral("rx"), rx}, {QStringLiteral("ry"), ry}};
        if (fill.alpha() > 0) item.insert(QStringLiteral("fill"), colorJson(fill));
        if (stroke.alpha() > 0 && strokeWidth > 0) {
            item.insert(QStringLiteral("stroke"), colorJson(stroke));
            item.insert(QStringLiteral("stroke_width"), strokeWidth);
        }
        items.append(item);
    }

    void addPolygon(const QPolygonF &polygon, const QColor &fill, const QColor &stroke = QColor(),
                    qreal strokeWidth = 0)
    {
        QJsonArray points;
        for (const QPointF &p : polygon) points.append(pointJson(p));
        QJsonObject item{{QStringLiteral("type"), QStringLiteral("polygon")},
                         {QStringLiteral("points"), points}};
        if (fill.alpha() > 0) item.insert(QStringLiteral("fill"), colorJson(fill));
        if (stroke.alpha() > 0 && strokeWidth > 0) {
            item.insert(QStringLiteral("stroke"), colorJson(stroke));
            item.insert(QStringLiteral("stroke_width"), strokeWidth);
        }
        items.append(item);
    }

    void addLine(const QPointF &from, const QPointF &to, const QColor &stroke, qreal width)
    {
        items.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("line")},
                                 {QStringLiteral("x1"), from.x()},
                                 {QStringLiteral("y1"), from.y()},
                                 {QStringLiteral("x2"), to.x()},
                                 {QStringLiteral("y2"), to.y()},
                                 {QStringLiteral("stroke"), colorJson(stroke)},
                                 {QStringLiteral("stroke_width"), width}});
    }

    void addArrow(const QPointF &from, const QPointF &to, const QColor &color)
    {
        items.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("arrow")},
                                 {QStringLiteral("x1"), from.x()},
                                 {QStringLiteral("y1"), from.y()},
                                 {QStringLiteral("x2"), to.x()},
                                 {QStringLiteral("y2"), to.y()},
                                 {QStringLiteral("color"), colorJson(color)}});
    }

    void addLabel(const QRectF &rect, const QString &text, qreal size, const QColor &color,
                  bool bold = false, bool mono = false, int align = 1, int valign = 1,
                  bool wrap = true)
    {
        if (text.isEmpty()) return;
        items.append(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("label")},
            {QStringLiteral("x"), rect.x()}, {QStringLiteral("y"), rect.y()},
            {QStringLiteral("w"), rect.width()}, {QStringLiteral("h"), rect.height()},
            {QStringLiteral("text"), text},
            {QStringLiteral("size"), size},
            {QStringLiteral("color"), colorJson(color)},
            {QStringLiteral("bold"), bold},
            {QStringLiteral("mono"), mono},
            {QStringLiteral("align"), align},
            {QStringLiteral("valign"), valign},
            {QStringLiteral("wrap"), wrap},
        });
    }
};

// timeline: events along a horizontal axis; numeric "at" values are placed
// proportionally, otherwise events are spread evenly in array order.
void buildTimeline(DisplayBuilder &b, const CanvasObject &object, const QRectF &r)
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
    b.addLine(QPointF(area.left(), axisY), QPointF(area.right(), axisY), Theme::BorderHi, 2);
    if (events.isEmpty()) {
        b.addLabel(area, QStringLiteral("Timeline — add events in data"), 12, muted,
                   false, false, 1, 1, true);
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
        b.addLabel(QRectF(area.left(), r.bottom() - pad - 16, area.width(), 16), axisLabel,
                   10, muted, false, true, 0, 1, false);
    }

    const qreal labelH = qMax<qreal>(26, (area.height() - 16) * 0.38);
    const qreal eventFontSize = qMin<qreal>(15, qMax<qreal>(9, r.height() / 14));
    for (int i = 0; i < events.size(); ++i) {
        const QJsonObject event = events.at(i).toObject();
        qreal x = area.left() + (events.size() == 1 ? area.width() / 2
                                  : area.width() * i / qreal(events.size() - 1));
        if (allNumeric && events.size() > 1) {
            x = area.left() + area.width() * (numeric.at(i) - lo) / (hi - lo);
        }
        const bool above = (i % 2) == 0;
        b.addEllipse(QPointF(x, axisY), 6, 6, accent);
        const QRectF textRect(x - qMin<qreal>(86, area.width() / 4),
                              above ? axisY - 14 - labelH : axisY + 14,
                              qMin<qreal>(172, area.width() / 2), labelH);
        const QString label = event.value(QStringLiteral("label")).toString(
            event.value(QStringLiteral("title")).toString());
        b.addLabel(textRect, label, eventFontSize, Theme::Text, false, false, 1,
                   above ? 2 : 0, true);
        const QString atText = textValue(event.value(QStringLiteral("at")));
        if (!atText.isEmpty()) {
            const qreal y = above ? textRect.top() - 16 : textRect.bottom() + 2;
            b.addLabel(QRectF(textRect.left(), y, textRect.width(), 16), atText, 9, dim,
                       false, true, 1, 1, false);
        }
    }
}

// matrix: rows x columns table/heatmap with editable cell values.
void buildMatrix(DisplayBuilder &b, const CanvasObject &object, const QRectF &r)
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
        b.addLabel(area, QStringLiteral("Matrix — add rows, columns and values"), 12,
                   Theme::TextMuted, false, false, 1, 1, true);
        return;
    }
    qreal leftW = 56;
    const qreal rowFont = qMin<qreal>(12, area.height() / (rows.size() + 3));
    const QFontMetricsF rowMetrics(labelFont(rowFont));
    for (const QJsonValue &row : rows) {
        leftW = qMax(leftW, rowMetrics.horizontalAdvance(textValue(row)) + 12);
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
        b.addLabel(QRectF(grid.left() + c * cellW, area.top(), cellW, headerH),
                   textValue(columns.at(c)), qMin<qreal>(11, cellW / 5.2), Theme::TextDim,
                   false, true, 1, 1, false);
    }
    for (int row = 0; row < rows.size(); ++row) {
        b.addLabel(QRectF(area.left(), grid.top() + row * cellH, leftW - 6, cellH),
                   textValue(rows.at(row)), qMin<qreal>(11, cellH / 2.4), Theme::TextDim,
                   false, false, 2, 1, false);
        const QJsonArray rowValues = values.size() > row ? values.at(row).toArray() : QJsonArray();
        for (int col = 0; col < columns.size(); ++col) {
            const QRectF cell(grid.left() + col * cellW, grid.top() + row * cellH, cellW, cellH);
            const double value = col < rowValues.size() ? rowValues.at(col).toDouble() : 0;
            QColor fill = accent;
            fill.setAlpha(int(qBound<qreal>(0.08, 0.12 + 0.72 * std::abs(value) / hi, 0.86) * 255));
            b.addRect(cell, fill, Theme::BorderHi, 1);
            if (showValues && col < rowValues.size()) {
                b.addLabel(cell, textValue(rowValues.at(col)),
                           qMin<qreal>(11, qMin(cellW, cellH) / 2.4), Theme::Text,
                           false, true, 1, 1, false);
            }
        }
    }
}

// radar: axes around a circle, one polygon per series.
void buildRadar(DisplayBuilder &b, const CanvasObject &object, const QRectF &r)
{
    const QJsonArray axes = object.data.value(QStringLiteral("axes")).toArray();
    const QJsonArray series = object.data.value(QStringLiteral("series")).toArray();
    const QRectF area = r.adjusted(32, 26, -32, -26);
    if (axes.size() < 3 || area.width() < 20 || area.height() < 20) {
        b.addLabel(r.adjusted(10, 10, -10, -10), QStringLiteral("Radar — add axes and series"),
                   12, Theme::TextMuted, false, false, 1, 1, true);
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
    for (int ring = 1; ring <= 4; ++ring) {
        QPolygonF polygon;
        for (int i = 0; i < count; ++i) polygon << pointAt(i, ring / 4.0);
        b.addPolygon(polygon, QColor(), Theme::Border, 1);
    }
    for (int i = 0; i < count; ++i) {
        b.addLine(center, pointAt(i, 1.0), Theme::Border, 1);
        const QPointF labelPoint = center + (pointAt(i, 1.0) - center) * 1.13;
        b.addLabel(QRectF(labelPoint.x() - 48, labelPoint.y() - 10, 96, 20),
                   textValue(axes.at(i)), 10, Theme::TextDim, false, false, 1, 1, false);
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
        b.addPolygon(polygon, fill, color, 2);
        for (const QPointF &p : polygon) b.addEllipse(p, 3, 3, color);
    }
}

// relations: nodes at normalized positions (or a deterministic circle) and
// directed edges with optional relation labels.
void buildRelations(DisplayBuilder &b, const CanvasObject &object, const QRectF &r)
{
    const QJsonArray nodes = object.data.value(QStringLiteral("nodes")).toArray();
    const QJsonArray edges = object.data.value(QStringLiteral("edges")).toArray();
    const QRectF area = r.adjusted(14, 14, -14, -14);
    if (nodes.isEmpty() || area.width() < 20 || area.height() < 20) {
        b.addLabel(area, QStringLiteral("Relations — add nodes and edges"), 12,
                   Theme::TextMuted, false, false, 1, 1, true);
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
    for (const QJsonValue &e : edges) {
        const QJsonObject edge = e.toObject();
        const QString from = edge.value(QStringLiteral("from")).toString();
        const QString to = edge.value(QStringLiteral("to")).toString();
        if (!positions.contains(from) || !positions.contains(to)) continue;
        const QPointF a = positions.value(from);
        const QPointF c = positions.value(to);
        b.addArrow(a, c, edgeColor);
        const QString label = edge.value(QStringLiteral("label")).toString();
        if (!label.isEmpty()) {
            const QPointF mid = (a + c) / 2;
            b.addLabel(QRectF(mid.x() - 44, mid.y() - 9, 88, 18), label, 9, Theme::TextDim,
                       false, true, 1, 1, false);
        }
    }
    const QFont nodeFont = labelFont(11);
    const QFontMetricsF fm(nodeFont);
    for (const QString &id : ids) {
        const QPointF p = positions.value(id);
        const QString label = labels.value(id);
        const qreal w = qBound<qreal>(42, fm.horizontalAdvance(label) + 20, 130);
        const QRectF box(p.x() - w / 2, p.y() - 13, w, 26);
        b.addRect(box, nodeFill, Theme::BorderHi, 1, 5);
        b.addLabel(box.adjusted(4, 0, -4, 0),
                   fm.elidedText(label, Qt::ElideRight, int(w - 8)), 11, Theme::Text,
                   false, false, 1, 1, false);
    }
}

// map: normalized geographic polygons from data, coloured by a numeric value.
void buildMap(DisplayBuilder &b, const CanvasObject &object, const QRectF &r)
{
    const QJsonArray features = object.data.value(QStringLiteral("features")).toArray();
    const QRectF area = r.adjusted(10, 10, -10, -10);
    if (features.isEmpty() || area.width() < 20 || area.height() < 20) {
        b.addLabel(area, QStringLiteral("Map — add polygon features"), 12, Theme::TextMuted,
                   false, false, 1, 1, true);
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
        QPointF labelAt;
        bool haveLabelAt = false;
        for (const QJsonValue &pv : feature.value(QStringLiteral("polygons")).toArray()) {
            const QJsonArray ring = pv.toArray();
            if (ring.size() < 3) continue;
            QPolygonF polygon;
            for (const QJsonValue &pt : ring) polygon << mapPoint(pt);
            b.addPolygon(polygon, fill, Theme::TextDim, 1);
            const QPointF c = polygon.isEmpty() ? QPointF() : polygon.boundingRect().center();
            labelAt = haveLabelAt ? (labelAt + c) / 2 : c;
            haveLabelAt = true;
        }
        const QString name = feature.value(QStringLiteral("name")).toString();
        if (showLabels && haveLabelAt && !name.isEmpty()) {
            b.addLabel(QRectF(labelAt.x() - 48, labelAt.y() - 9, 96, 18), name, 10,
                       Theme::Text, false, true, 1, 1, false);
        }
    }
}

void buildDisplay(DisplayBuilder &b, const CanvasObject &object)
{
    const QRectF bounds = object.bounds();
    if (object.kind != QLatin1String("visual") || bounds.width() <= 1 || bounds.height() <= 1) {
        return;
    }
    if (object.visualKind == QLatin1String("timeline")) buildTimeline(b, object, bounds);
    else if (object.visualKind == QLatin1String("matrix")) buildMatrix(b, object, bounds);
    else if (object.visualKind == QLatin1String("radar")) buildRadar(b, object, bounds);
    else if (object.visualKind == QLatin1String("relations")) buildRelations(b, object, bounds);
    else if (object.visualKind == QLatin1String("map")) buildMap(b, object, bounds);
    else {
        b.addLabel(bounds, QStringLiteral("Visual — choose timeline, matrix, radar, map or relations"),
                   12, Theme::TextMuted, false, false, 1, 1, true);
    }
}

int labelAlignment(int align, int valign)
{
    int flags = 0;
    flags |= align == 0 ? int(Qt::AlignLeft) : align == 2 ? int(Qt::AlignRight)
                                                          : int(Qt::AlignHCenter);
    flags |= valign == 0 ? int(Qt::AlignTop) : valign == 2 ? int(Qt::AlignBottom)
                                                             : int(Qt::AlignVCenter);
    return flags;
}

} // namespace

namespace CanvasVisuals {

QJsonObject display(const CanvasObject &object)
{
    DisplayBuilder builder;
    buildDisplay(builder, object);
    return QJsonObject{
        {QStringLiteral("kind"), object.visualKind},
        {QStringLiteral("items"), builder.items},
    };
}

void paintDisplay(QPainter &painter, const QJsonObject &display)
{
    const QJsonArray items = display.value(QStringLiteral("items")).toArray();
    for (const QJsonValue &value : items) {
        const QJsonObject item = value.toObject();
        const QString type = item.value(QStringLiteral("type")).toString();
        const QColor fill = colorFromJson(item.value(QStringLiteral("fill")));
        const QColor stroke = colorFromJson(item.value(QStringLiteral("stroke")));
        const QColor color = colorFromJson(item.value(QStringLiteral("color")));
        const qreal strokeWidth = item.value(QStringLiteral("stroke_width")).toDouble(1.0);
        if (type == QLatin1String("rect")) {
            const QRectF rect(item.value(QStringLiteral("x")).toDouble(),
                              item.value(QStringLiteral("y")).toDouble(),
                              item.value(QStringLiteral("w")).toDouble(),
                              item.value(QStringLiteral("h")).toDouble());
            const qreal radius = item.value(QStringLiteral("radius")).toDouble(0.0);
            painter.setPen(stroke.alpha() > 0 ? QPen(stroke, strokeWidth) : QPen(Qt::NoPen));
            painter.setBrush(fill.alpha() > 0 ? QBrush(fill) : QBrush(Qt::NoBrush));
            if (radius > 0) painter.drawRoundedRect(rect, radius, radius);
            else painter.drawRect(rect);
        } else if (type == QLatin1String("ellipse")) {
            const QPointF center(item.value(QStringLiteral("cx")).toDouble(),
                                 item.value(QStringLiteral("cy")).toDouble());
            const qreal rx = item.value(QStringLiteral("rx")).toDouble();
            const qreal ry = item.value(QStringLiteral("ry")).toDouble();
            painter.setPen(stroke.alpha() > 0 ? QPen(stroke, strokeWidth) : QPen(Qt::NoPen));
            painter.setBrush(fill.alpha() > 0 ? QBrush(fill) : QBrush(Qt::NoBrush));
            painter.drawEllipse(center, rx, ry);
        } else if (type == QLatin1String("polygon")) {
            QPolygonF polygon;
            for (const QJsonValue &point : item.value(QStringLiteral("points")).toArray()) {
                polygon << pointFromJson(point);
            }
            painter.setPen(stroke.alpha() > 0 ? QPen(stroke, strokeWidth) : QPen(Qt::NoPen));
            painter.setBrush(fill.alpha() > 0 ? QBrush(fill) : QBrush(Qt::NoBrush));
            painter.drawPolygon(polygon);
        } else if (type == QLatin1String("line")) {
            if (stroke.alpha() <= 0) continue;
            const QPointF p1(item.value(QStringLiteral("x1")).toDouble(),
                             item.value(QStringLiteral("y1")).toDouble());
            const QPointF p2(item.value(QStringLiteral("x2")).toDouble(),
                             item.value(QStringLiteral("y2")).toDouble());
            painter.setPen(QPen(stroke, strokeWidth));
            painter.setBrush(Qt::NoBrush);
            painter.drawLine(p1, p2);
        } else if (type == QLatin1String("arrow")) {
            const QPointF from(item.value(QStringLiteral("x1")).toDouble(),
                               item.value(QStringLiteral("y1")).toDouble());
            const QPointF to(item.value(QStringLiteral("x2")).toDouble(),
                             item.value(QStringLiteral("y2")).toDouble());
            painter.setPen(QPen(color, 1.5));
            painter.setBrush(Qt::NoBrush);
            painter.drawLine(from, to);
            const QPointF d = to - from;
            const qreal len = std::hypot(d.x(), d.y());
            if (len < 0.1) continue;
            const QPointF u(d.x() / len, d.y() / len);
            const QPointF n(-u.y(), u.x());
            const qreal size = qMin<qreal>(10.0, len * 0.35);
            const QPointF base = to - u * size;
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawPolygon(QPolygonF{to, base + n * (size * 0.45), base - n * (size * 0.45)});
        } else if (type == QLatin1String("label")) {
            const QRectF rect(item.value(QStringLiteral("x")).toDouble(),
                              item.value(QStringLiteral("y")).toDouble(),
                              item.value(QStringLiteral("w")).toDouble(),
                              item.value(QStringLiteral("h")).toDouble());
            const QFont font = labelFont(item.value(QStringLiteral("size")).toDouble(10),
                                         item.value(QStringLiteral("mono")).toBool(false),
                                         item.value(QStringLiteral("bold")).toBool(false));
            painter.setFont(font);
            painter.setPen(color.alpha() > 0 ? color : QColor(Theme::Text));
            painter.setBrush(Qt::NoBrush);
            int flags = labelAlignment(item.value(QStringLiteral("align")).toInt(1),
                                       item.value(QStringLiteral("valign")).toInt(1));
            if (item.value(QStringLiteral("wrap")).toBool(true)) flags |= int(Qt::TextWordWrap);
            painter.drawText(rect, flags, item.value(QStringLiteral("text")).toString());
        }
    }
}

bool paint(QPainter &painter, const CanvasObject &object)
{
    if (object.kind != QLatin1String("visual")) return false;
    const QRectF bounds = object.bounds();
    if (bounds.width() <= 1 || bounds.height() <= 1) return true;
    painter.save();
    painter.setClipRect(bounds);
    painter.setRenderHint(QPainter::Antialiasing, true);
    paintDisplay(painter, display(object));
    painter.restore();
    return true;
}

} // namespace CanvasVisuals


namespace {

qreal strokeRound(qreal value)
{
    return qRound64(value * 10000.0) / 10000.0;
}

QJsonArray strokePointJson(const QPointF &p)
{
    return QJsonArray{strokeRound(p.x()), strokeRound(p.y())};
}

QRectF strokeBounds(const QVector<QPointF> &points, qreal maxWidth)
{
    qreal minX = points.first().x(), maxX = minX;
    qreal minY = points.first().y(), maxY = minY;
    for (const QPointF &p : points) {
        minX = qMin(minX, p.x());
        maxX = qMax(maxX, p.x());
        minY = qMin(minY, p.y());
        maxY = qMax(maxY, p.y());
    }
    const qreal pad = qMax<qreal>(0.5, maxWidth) * 0.5 + 1.0;
    return QRectF(QPointF(strokeRound(minX - pad), strokeRound(minY - pad)),
                  QPointF(strokeRound(maxX + pad), strokeRound(maxY + pad)));
}

QJsonArray boundsJson(const QRectF &r)
{
    return QJsonArray{strokeRound(r.x()), strokeRound(r.y()),
                      strokeRound(r.width()), strokeRound(r.height())};
}

} // namespace

namespace CanvasStrokes {

QJsonObject display(const CanvasObject &object)
{
    QJsonArray outStrokes;
    if (object.kind == QLatin1String("drawing") && object.w > 0 && object.h > 0) {
        for (const CanvasStroke &stroke : object.strokes) {
            if (stroke.points.isEmpty()) continue;
            const QColor color = colorFrom(stroke.color, Theme::AccentInk);
            const qreal opacity = qBound<qreal>(0.0, stroke.opacity, 1.0);
            if (color.alpha() <= 0 || opacity <= 0.0) continue;
            const qreal baseWidth = qMax<qreal>(0.5, stroke.width);

            QVector<QPointF> local;
            local.reserve(stroke.points.size());
            for (const QPointF &p : stroke.points) {
                local.append(QPointF(p.x() * object.w, p.y() * object.h));
            }
            const bool hasPressure = stroke.pressures.size() == stroke.points.size();
            QVector<qreal> factors;
            factors.reserve(local.size());
            qreal minFactor = 1.0, maxFactor = 1.0;
            if (hasPressure) {
                minFactor = 1.0;
                maxFactor = 0.0;
                for (qreal pressure : stroke.pressures) {
                    const qreal factor = qBound<qreal>(0.02, pressure, 1.0);
                    factors.append(factor);
                    minFactor = qMin(minFactor, factor);
                    maxFactor = qMax(maxFactor, factor);
                }
                if (factors.isEmpty()) minFactor = maxFactor = 1.0;
            } else {
                factors.fill(1.0, local.size());
                minFactor = maxFactor = 1.0;
            }

            QJsonObject out{
                {QStringLiteral("color"), colorJson(color)},
                {QStringLiteral("opacity"), strokeRound(opacity)},
            };
            if (local.size() == 1) {
                const qreal radius = strokeRound(qMax<qreal>(0.25,
                                                             baseWidth * factors.first() / 2.0));
                out.insert(QStringLiteral("kind"), QStringLiteral("dot"));
                out.insert(QStringLiteral("x"), strokeRound(local.first().x()));
                out.insert(QStringLiteral("y"), strokeRound(local.first().y()));
                out.insert(QStringLiteral("radius"), radius);
                out.insert(QStringLiteral("bounds"),
                          boundsJson(QRectF(local.first().x() - radius,
                                            local.first().y() - radius,
                                            radius * 2.0, radius * 2.0)));
            } else if (!hasPressure || maxFactor - minFactor <= 0.01) {
                const qreal factor = hasPressure ? (minFactor + maxFactor) / 2.0 : 1.0;
                const qreal width = strokeRound(qMax<qreal>(0.5, baseWidth * factor));
                QJsonArray points;
                for (const QPointF &p : local) points.append(strokePointJson(p));
                out.insert(QStringLiteral("kind"), QStringLiteral("path"));
                out.insert(QStringLiteral("width"), width);
                out.insert(QStringLiteral("points"), points);
                out.insert(QStringLiteral("bounds"), boundsJson(strokeBounds(local, width)));
            } else {
                constexpr int kBuckets = 8;
                struct Bucket
                {
                    QJsonArray segments;
                    qreal factorSum = 0;
                    int factorCount = 0;
                    qreal maxWidth = 0;
                };
                QVector<Bucket> buckets(kBuckets);
                const qreal range = maxFactor - minFactor;
                for (int i = 1; i < local.size(); ++i) {
                    const qreal factor = (factors.at(i - 1) + factors.at(i)) / 2.0;
                    int bucket = int(std::floor((factor - minFactor) / range * kBuckets));
                    bucket = qBound(0, bucket, kBuckets - 1);
                    Bucket &b = buckets[bucket];
                    b.segments.append(QJsonArray{
                        strokeRound(local.at(i - 1).x()), strokeRound(local.at(i - 1).y()),
                        strokeRound(local.at(i).x()), strokeRound(local.at(i).y())});
                    b.factorSum += factor;
                    ++b.factorCount;
                }
                QJsonArray bucketArray;
                qreal largestWidth = 0;
                for (const Bucket &b : buckets) {
                    if (b.factorCount == 0) continue;
                    const qreal width = strokeRound(qMax<qreal>(
                        0.5, baseWidth * (b.factorSum / b.factorCount)));
                    largestWidth = qMax(largestWidth, width);
                    bucketArray.append(QJsonObject{
                        {QStringLiteral("width"), width},
                        {QStringLiteral("segments"), b.segments},
                    });
                }
                out.insert(QStringLiteral("kind"), QStringLiteral("segments"));
                out.insert(QStringLiteral("buckets"), bucketArray);
                out.insert(QStringLiteral("bounds"), boundsJson(strokeBounds(local, largestWidth)));
            }
            outStrokes.append(out);
        }
    }
    return QJsonObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("width"), strokeRound(object.w)},
        {QStringLiteral("height"), strokeRound(object.h)},
        {QStringLiteral("strokes"), outStrokes},
    };
}

void paintDisplay(QPainter &painter, const QJsonObject &display, const QRectF &cullRect)
{
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    for (const QJsonValue &value : display.value(QStringLiteral("strokes")).toArray()) {
        const QJsonObject stroke = value.toObject();
        const QJsonArray boundsArray = stroke.value(QStringLiteral("bounds")).toArray();
        if (!cullRect.isNull() && boundsArray.size() == 4) {
            const QRectF bounds(boundsArray.at(0).toDouble(), boundsArray.at(1).toDouble(),
                                boundsArray.at(2).toDouble(), boundsArray.at(3).toDouble());
            if (!bounds.intersects(cullRect)) continue;
        }
        const QColor color = colorFromJson(stroke.value(QStringLiteral("color")));
        if (color.alpha() <= 0) continue;
        const qreal opacity = qBound<qreal>(0.0, stroke.value(QStringLiteral("opacity")).toDouble(1.0), 1.0);
        if (opacity <= 0.0) continue;
        painter.save();
        painter.setOpacity(qBound<qreal>(0.0, painter.opacity() * opacity, 1.0));
        const QString kind = stroke.value(QStringLiteral("kind")).toString();
        if (kind == QLatin1String("dot")) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawEllipse(QPointF(stroke.value(QStringLiteral("x")).toDouble(),
                                        stroke.value(QStringLiteral("y")).toDouble()),
                                stroke.value(QStringLiteral("radius")).toDouble(),
                                stroke.value(QStringLiteral("radius")).toDouble());
        } else if (kind == QLatin1String("path")) {
            QVector<QPointF> points;
            for (const QJsonValue &p : stroke.value(QStringLiteral("points")).toArray()) {
                const QJsonArray a = p.toArray();
                if (a.size() == 2) points.append(QPointF(a.at(0).toDouble(), a.at(1).toDouble()));
            }
            if (!points.isEmpty()) {
                QPainterPath path;
                path.moveTo(points.first());
                for (int i = 1; i < points.size(); ++i) {
                    if (i + 1 < points.size()) {
                        path.quadTo(points.at(i), (points.at(i) + points.at(i + 1)) / 2.0);
                    } else {
                        path.lineTo(points.at(i));
                    }
                }
                painter.setBrush(Qt::NoBrush);
                painter.setPen(QPen(color, qMax<qreal>(0.5, stroke.value(QStringLiteral("width")).toDouble()),
                                    Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter.drawPath(path);
            }
        } else if (kind == QLatin1String("segments")) {
            for (const QJsonValue &bucketValue : stroke.value(QStringLiteral("buckets")).toArray()) {
                const QJsonObject bucket = bucketValue.toObject();
                QPainterPath path;
                for (const QJsonValue &segValue : bucket.value(QStringLiteral("segments")).toArray()) {
                    const QJsonArray seg = segValue.toArray();
                    if (seg.size() != 4) continue;
                    path.moveTo(seg.at(0).toDouble(), seg.at(1).toDouble());
                    path.lineTo(seg.at(2).toDouble(), seg.at(3).toDouble());
                }
                if (path.isEmpty()) continue;
                painter.setBrush(Qt::NoBrush);
                painter.setPen(QPen(color, qMax<qreal>(0.5, bucket.value(QStringLiteral("width")).toDouble()),
                                    Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter.drawPath(path);
            }
        }
        painter.restore();
    }
    painter.restore();
}

} // namespace CanvasStrokes
