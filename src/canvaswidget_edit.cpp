#include "canvaswidget.h"

#include "anchor.h"

#include "theme.h"

#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineF>
#include <QImageReader>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfPageRenderer>
#include <QPolygonF>
#include <QTextLayout>
#include <QTextOption>
#include <QUuid>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

#include "canvaswidget_p.h"

using namespace CanvasDetail;

namespace {

QVector<QPointF> regularPolygon(int sides = 5, qreal radius = 0.42)
{
    QVector<QPointF> points;
    points.reserve(sides);
    for (int i = 0; i < sides; ++i) {
        const qreal angle = -M_PI / 2 + 2 * M_PI * i / sides;
        points.append(QPointF(0.5 + radius * std::cos(angle),
                              0.5 + radius * std::sin(angle)));
    }
    return points;
}

QJsonObject timelineTemplate()
{
    QJsonArray events;
    events.append(QJsonObject{{QStringLiteral("at"), QStringLiteral("2024")},
                              {QStringLiteral("label"), QStringLiteral("First milestone")}});
    events.append(QJsonObject{{QStringLiteral("at"), QStringLiteral("2025")},
                              {QStringLiteral("label"), QStringLiteral("Second milestone")}});
    return QJsonObject{{QStringLiteral("events"), events}};
}

QJsonObject matrixTemplate()
{
    return QJsonObject{
        {QStringLiteral("rows"), QJsonArray{QStringLiteral("Row A"), QStringLiteral("Row B")}},
        {QStringLiteral("columns"), QJsonArray{QStringLiteral("Col X"), QStringLiteral("Col Y")}},
        {QStringLiteral("values"), QJsonArray{QJsonArray{1, 0.4}, QJsonArray{0.2, 1}}},
    };
}

QJsonObject radarTemplate()
{
    QJsonArray series;
    series.append(QJsonObject{{QStringLiteral("name"), QStringLiteral("Series 1")},
                              {QStringLiteral("values"), QJsonArray{3, 4, 2, 5}}});
    return QJsonObject{
        {QStringLiteral("axes"), QJsonArray{QStringLiteral("A"), QStringLiteral("B"),
                                            QStringLiteral("C"), QStringLiteral("D")}},
        {QStringLiteral("series"), series},
    };
}

QJsonObject relationsTemplate()
{
    return QJsonObject{
        {QStringLiteral("nodes"), QJsonArray{
             QJsonObject{{QStringLiteral("id"), QStringLiteral("a")},
                         {QStringLiteral("label"), QStringLiteral("Observation")},
                         {QStringLiteral("x"), 0.2}, {QStringLiteral("y"), 0.5}},
             QJsonObject{{QStringLiteral("id"), QStringLiteral("b")},
                         {QStringLiteral("label"), QStringLiteral("Decision")},
                         {QStringLiteral("x"), 0.8}, {QStringLiteral("y"), 0.5}},
         }},
        {QStringLiteral("edges"), QJsonArray{
             QJsonObject{{QStringLiteral("from"), QStringLiteral("a")},
                         {QStringLiteral("to"), QStringLiteral("b")},
                         {QStringLiteral("label"), QStringLiteral("supports")}},
         }},
    };
}

QJsonObject mapTemplate()
{
    QJsonArray features;
    features.append(QJsonObject{
        {QStringLiteral("name"), QStringLiteral("A")},
        {QStringLiteral("value"), 0.8},
        {QStringLiteral("polygons"), QJsonArray{QJsonArray{
             QJsonArray{1, 1}, QJsonArray{4, 1}, QJsonArray{4.5, 4}, QJsonArray{1, 4.5}}}}});
    features.append(QJsonObject{
        {QStringLiteral("name"), QStringLiteral("B")},
        {QStringLiteral("value"), 0.3},
        {QStringLiteral("polygons"), QJsonArray{QJsonArray{
             QJsonArray{5.5, 1.5}, QJsonArray{9, 1}, QJsonArray{9, 5}, QJsonArray{6, 5}}}}});
    return QJsonObject{
        {QStringLiteral("bounds"), QJsonArray{0, 0, 10, 10}},
        {QStringLiteral("features"), features},
    };
}

QJsonObject defaultDataFor(const QString &visualKind)
{
    if (visualKind == QLatin1String("timeline")) return timelineTemplate();
    if (visualKind == QLatin1String("matrix")) return matrixTemplate();
    if (visualKind == QLatin1String("radar")) return radarTemplate();
    if (visualKind == QLatin1String("relations")) return relationsTemplate();
    if (visualKind == QLatin1String("map")) return mapTemplate();
    return {};
}

} // namespace

void CanvasWidget::addTextObject()
{
    CanvasObject object;
    object.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    object.kind = QStringLiteral("text");
    object.text = QStringLiteral("New text");
    object.fontSize = 30;
    const QPointF center = viewportToWorld(QPointF(width() / 2.0, height() / 2.0));
    object.w = qMin<qreal>(520, CanvasWork::kWidth - 80);
    object.x = qBound<qreal>(-200, center.x() - object.w / 2, CanvasWork::kWidth - 40);
    object.y = qMax<qreal>(0, center.y() - 60);
    object.h = 80;
    clampObjectToSheet(object);
    pushUndoSnapshot(QStringLiteral("Add text"));
    m_canvas.objects.append(object);
    const int index = m_canvas.objects.size() - 1;
    m_objectIndexById.insert(object.id, index);
    indexObject(index, objectBounds(index));
    recomputeContentHeight();
    selectOnly(index);
    emit edited();
}

void CanvasWidget::addLabelObject()
{
    CanvasObject object;
    object.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    object.kind = QStringLiteral("label");
    object.text = QStringLiteral("Label");
    object.fontSize = 20;
    object.bold = true;
    object.callout = nextCalloutNumber();
    const QPointF center = viewportToWorld(QPointF(width() / 2.0, height() / 2.0));
    object.w = 240;
    object.h = 44;
    object.x = qBound<qreal>(-200, center.x() - object.w / 2, CanvasWork::kWidth - object.w - 20);
    object.y = qMax<qreal>(0, center.y() - object.h / 2);
    clampObjectToSheet(object);
    pushUndoSnapshot(QStringLiteral("Add label"));
    m_canvas.objects.append(object);
    const int index = m_canvas.objects.size() - 1;
    m_objectIndexById.insert(object.id, index);
    indexObject(index, objectBounds(index));
    recomputeContentHeight();
    selectOnly(index);
    emit edited();
}

void CanvasWidget::addShapeObject(const QString &shape)
{
    const QString kindName = shape == QLatin1String("connector")
        ? QStringLiteral("connector") : QStringLiteral("shape");
    CanvasObject object;
    object.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    object.kind = kindName;
    object.shape = shape;
    object.stroke = Theme::DefaultStroke.name();
    object.strokeWidth = 2.0;
    if (shape == QLatin1String("frame")) {
        object.fill.clear();
    } else if (shape == QLatin1String("line") || shape == QLatin1String("arrow")
               || shape == QLatin1String("connector")) {
        object.fill.clear();
    } else {
        object.fill = Theme::DefaultFill.name();
    }
    if (shape == QLatin1String("line") || shape == QLatin1String("arrow")) {
        object.points = {QPointF(0, 0.5), QPointF(1, 0.5)};
    } else if (shape == QLatin1String("polygon")) {
        object.points = regularPolygon();
    }
    const QPointF center = viewportToWorld(QPointF(width() / 2.0, height() / 2.0));
    if (shape == QLatin1String("line") || shape == QLatin1String("arrow")
        || shape == QLatin1String("connector")) {
        object.w = 320;
        object.h = 90;
    } else if (shape == QLatin1String("polygon")) {
        object.w = 220;
        object.h = 190;
    } else {
        object.w = 240;
        object.h = 160;
    }
    object.x = qBound<qreal>(-200, center.x() - object.w / 2, CanvasWork::kWidth - object.w - 20);
    object.y = qMax<qreal>(0, center.y() - object.h / 2);
    clampObjectToSheet(object);
    pushUndoSnapshot(QStringLiteral("Add shape"));
    m_canvas.objects.append(object);
    const int index = m_canvas.objects.size() - 1;
    m_objectIndexById.insert(object.id, index);
    indexObject(index, objectBounds(index));
    recomputeContentHeight();
    selectOnly(index);
    emit edited();
}

void CanvasWidget::addVisualObject(const QString &visualKind)
{
    CanvasObject object;
    object.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    object.kind = QStringLiteral("visual");
    object.visualKind = visualKind;
    object.data = defaultDataFor(visualKind);
    object.recipe = QJsonObject{};
    object.w = 560;
    object.h = 360;
    const QPointF center = viewportToWorld(QPointF(width() / 2.0, height() / 2.0));
    object.x = qBound<qreal>(-200, center.x() - object.w / 2, CanvasWork::kWidth - object.w - 20);
    object.y = qMax<qreal>(0, center.y() - object.h / 2);
    clampObjectToSheet(object);
    pushUndoSnapshot(QStringLiteral("Add visual"));
    m_canvas.objects.append(object);
    const int index = m_canvas.objects.size() - 1;
    m_objectIndexById.insert(object.id, index);
    indexObject(index, objectBounds(index));
    recomputeContentHeight();
    selectOnly(index);
    emit edited();
}

void CanvasWidget::addDrawingObject()
{
    CanvasObject object;
    object.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    object.kind = QStringLiteral("drawing");
    object.w = 360;
    object.h = 220;
    const QPointF center = viewportToWorld(QPointF(width() / 2.0, height() / 2.0));
    object.x = qBound<qreal>(0, center.x() - object.w / 2, CanvasWork::kWidth - object.w);
    object.y = qMax<qreal>(0, center.y() - object.h / 2);
    clampObjectToSheet(object);
    pushUndoSnapshot(QStringLiteral("Add drawing"));
    m_canvas.objects.append(object);
    const int index = m_canvas.objects.size() - 1;
    m_objectIndexById.insert(object.id, index);
    indexObject(index, objectBounds(index));
    recomputeContentHeight();
    selectOnly(index);
    emit edited();
}

void CanvasWidget::clearSelectedStrokes()
{
    const int index = primaryIndex();
    if (index < 0 || m_canvas.objects.at(index).kind != QLatin1String("drawing")
        || m_canvas.objects.at(index).strokes.isEmpty()) {
        return;
    }
    pushUndoSnapshot(QStringLiteral("Clear strokes"));
    m_canvas.objects[index].strokes.clear();
    clearVisualCache(m_canvas.objects.at(index).id);
    emit selectionChanged();
    emit edited();
    update();
}

bool CanvasWidget::addSourceObject(const QString &path, const SourceInfo &info,
                                   const QString &relatedLibraryId)
{
    if (path.isEmpty() || !QFileInfo(path).isFile()) return false;
    if ((isImageSource(path) || isPdfSource(path)) && sourcePageCount(path) <= 0) {
        emit statusMessage(tr("Could not read that source."));
        return false;
    }
    CanvasObject object;
    object.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    object.kind = QStringLiteral("source");
    object.sourcePath = path;
    object.sourceSha256 = AnchorResolver::fileSha256(path);
    if (object.sourceSha256.size() != 32) {
        emit statusMessage(tr("Could not compute the source identity."));
        return false;
    }
    object.sourceRevision = QString::fromLatin1(object.sourceSha256.toHex());
    const QString knownId = info.id.trimmed();
    object.sourceKind = info.kind;
    object.sourceRelatedId = relatedLibraryId;
    object.sourceId = m_canvasStore
        ? m_canvasStore->sourceLibraryId(object.sourceSha256, knownId)
        : (!knownId.isEmpty() ? knownId
                              : QStringLiteral("sha256:") + object.sourceRevision);
    object.page = 0;
    const QSizeF extent = sourceExtent(path, 0);
    const qreal aspect = extent.height() > 0 ? extent.width() / extent.height() : 1.0;
    object.w = qMin<qreal>(560, CanvasWork::kWidth - 80);
    object.h = qMax<qreal>(120, object.w / qMax<qreal>(0.1, aspect));
    const QPointF center = viewportToWorld(QPointF(width() / 2.0, height() / 2.0));
    object.x = qBound<qreal>(-200, center.x() - object.w / 2, CanvasWork::kWidth - 40);
    object.y = qMax<qreal>(0, center.y() - object.h / 2);
    clampObjectToSheet(object);
    pushUndoSnapshot(QStringLiteral("Add source"));
    m_canvas.objects.append(object);
    if (!m_canvas.sources.contains(path)) m_canvas.sources.append(path);
    m_canvas.sourceHashes.insert(path, object.sourceSha256);
    const int index = m_canvas.objects.size() - 1;
    m_objectIndexById.insert(object.id, index);
    indexObject(index, objectBounds(index));
    recomputeContentHeight();
    selectOnly(index);
    emit edited();
    return true;
}

void CanvasWidget::clearCanvasBoard()
{
    const int index = canvasBoardIndex();
    if (index < 0 || m_canvas.objects.at(index).strokes.isEmpty()) return;
    pushUndoSnapshot(QStringLiteral("Clear canvas ink"));
    m_canvas.objects[index].strokes.clear();
    clearVisualCache(m_canvas.objects.at(index).id);
    if (m_selectionIds.contains(m_canvas.objects.at(index).id)) emit selectionChanged();
    emit edited();
    update();
}

void CanvasWidget::removeSelectedObject()
{
    const QVector<int> selected = selectionIndices();
    if (selected.isEmpty()) return;
    pushUndoSnapshot(QStringLiteral("Delete objects"));
    QSet<QString> removedIds;
    for (int index : selected) removedIds.insert(m_canvas.objects.at(index).id);
    // Remove connectors attached to removed objects as well.
    for (const CanvasObject &object : std::as_const(m_canvas.objects)) {
        if (object.kind == QLatin1String("connector")
            && (removedIds.contains(object.fromId) || removedIds.contains(object.toId))) {
            const int attached = objectIndexForId(object.id);
            if (attached >= 0 && !selected.contains(attached)) removedIds.insert(object.id);
        }
    }
    QSet<QString> removedLinkIds;
    for (int i = int(m_canvas.links.size()) - 1; i >= 0; --i) {
        const CanvasLink &link = m_canvas.links.at(i);
        if (removedIds.contains(link.fromId) || removedIds.contains(link.toId)) {
            removedLinkIds.insert(link.id);
            m_canvas.links.removeAt(i);
        }
    }
    for (int i = int(m_canvas.objects.size()) - 1; i >= 0; --i) {
        if (!removedIds.contains(m_canvas.objects.at(i).id)) continue;
        unindexObject(i, objectBounds(i));
        m_textCaches.remove(m_canvas.objects.at(i).id);
        m_visualCache.remove(m_canvas.objects.at(i).id);
        m_canvas.objects.removeAt(i);
    }
    for (int i = int(m_canvas.groups.size()) - 1; i >= 0; --i) {
        CanvasGroup &group = m_canvas.groups[i];
        for (int k = int(group.objectIds.size()) - 1; k >= 0; --k) {
            if (removedIds.contains(group.objectIds.at(k))) group.objectIds.removeAt(k);
        }
        for (int k = int(group.linkIds.size()) - 1; k >= 0; --k) {
            if (removedLinkIds.contains(group.linkIds.at(k))) group.linkIds.removeAt(k);
        }
        if (group.objectIds.isEmpty()) m_canvas.groups.removeAt(i);
    }
    for (const QString &id : removedIds) {
        if (m_focusedLinkObject == id) m_focusedLinkObject.clear();
    }
    m_selected = -1;
    m_selectionIds.clear();
    // Indices after removals shifted: rebuild the strip table and id lookup.
    rebuildSpatialIndex();
    recomputeContentHeight();
    emit selectionChanged();
    emit edited();
    update();
}

void CanvasWidget::updateSelectedObject(const CanvasObject &object)
{
    const int index = primaryIndex();
    if (index < 0) return;
    pushUndoSnapshot(QStringLiteral("Edit object"));
    const QRectF oldBounds = objectBounds(index);
    unindexObject(index, oldBounds);
    const QString id = m_canvas.objects.at(index).id;
    CanvasObject next = object;
    next.id = id;
    next.w = qMax<qreal>(40, next.w);
    next.h = qMax<qreal>(30, next.h);
    if (next.canvasBoard) {
        // Board extent is owned by drawing growth, never by box editing;
        // changing h here without remapping ink would move existing strokes.
        next.x = 0;
        next.y = 0;
        next.w = CanvasWork::kWidth;
        next.h = m_canvas.objects.at(index).h;
    }
    clampObjectToSheet(next);
    next.opacity = qBound<qreal>(0.0, next.opacity, 1.0);
    m_canvas.objects[index] = next;
    if (next.isTextLike()) ensureTextCache(next);
    else m_textCaches.remove(id);
    if (next.kind == QLatin1String("source")) {
        m_grayImages.remove(next.sourcePath);
    }
    clearVisualCache(id);
    indexObject(index, objectBounds(index));
    rebuildSpatialIndex(); // connectors may follow this object's bounds
    recomputeContentHeight();
    emit edited();
    update();
}

bool CanvasWidget::groupSelection()
{
    const QVector<int> selected = selectionIndices();
    if (selected.size() < 2) {
        emit statusMessage(tr("Select two or more objects to group"));
        return false;
    }
    pushUndoSnapshot(QStringLiteral("Group objects"));
    QSet<QString> ids;
    CanvasGroup group;
    group.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    group.name = tr("Group %1").arg(m_canvas.groups.size() + 1);
    for (int index : selected) {
        const QString id = m_canvas.objects.at(index).id;
        ids.insert(id);
        group.objectIds.append(id);
    }
    for (const CanvasLink &link : std::as_const(m_canvas.links)) {
        if (ids.contains(link.fromId) && ids.contains(link.toId)) group.linkIds.append(link.id);
    }
    // An object belongs to one group: replace prior membership.
    for (int i = int(m_canvas.groups.size()) - 1; i >= 0; --i) {
        CanvasGroup &existing = m_canvas.groups[i];
        for (int k = int(existing.objectIds.size()) - 1; k >= 0; --k) {
            if (ids.contains(existing.objectIds.at(k))) existing.objectIds.removeAt(k);
        }
        if (existing.objectIds.isEmpty()) m_canvas.groups.removeAt(i);
    }
    m_canvas.groups.append(group);
    emit edited();
    emit statusMessage(tr("Grouped %1 objects").arg(selected.size()));
    update();
    return true;
}

int CanvasWidget::ungroupSelection()
{
    const QVector<int> selected = selectionIndices();
    if (selected.isEmpty()) return 0;
    QSet<QString> ids;
    for (int index : selected) ids.insert(m_canvas.objects.at(index).id);
    QVector<int> toRemove;
    for (int i = int(m_canvas.groups.size()) - 1; i >= 0; --i) {
        const CanvasGroup &group = m_canvas.groups.at(i);
        bool touches = false;
        for (const QString &id : group.objectIds) touches = touches || ids.contains(id);
        if (touches) toRemove.append(i);
    }
    if (toRemove.isEmpty()) return 0;
    pushUndoSnapshot(QStringLiteral("Ungroup objects"));
    for (int index : toRemove) m_canvas.groups.removeAt(index);
    emit edited();
    emit statusMessage(tr("Ungrouped %1 group(s)").arg(toRemove.size()));
    update();
    return toRemove.size();
}

void CanvasWidget::alignSelection(int mode)
{
    const QVector<int> selected = selectionIndices();
    if (selected.size() < 2) return;
    pushUndoSnapshot(QStringLiteral("Align objects"));
    const QRectF all = selectionBounds();
    for (int index : selected) {
        const QRectF b = objectBounds(index);
        CanvasObject &object = m_canvas.objects[index];
        switch (mode) {
        case 0: object.x += all.left() - b.left(); break;
        case 1: object.x += all.center().x() - b.center().x(); break;
        case 2: object.x += all.right() - b.right(); break;
        case 3: object.y += all.top() - b.top(); break;
        case 4: object.y += all.center().y() - b.center().y(); break;
        case 5: object.y += all.bottom() - b.bottom(); break;
        default: break;
        }
    }
    rebuildSpatialIndex();
    recomputeContentHeight();
    emit edited();
    update();
}

void CanvasWidget::distributeSelection(int axis)
{
    QVector<int> selected = selectionIndices();
    if (selected.size() < 3) return;
    pushUndoSnapshot(QStringLiteral("Distribute objects"));
    std::sort(selected.begin(), selected.end(), [&](int a, int b) {
        const QRectF ra = objectBounds(a);
        const QRectF rb = objectBounds(b);
        return axis == 0 ? ra.center().x() < rb.center().x()
                         : ra.center().y() < rb.center().y();
    });
    const QRectF first = objectBounds(selected.first());
    const QRectF last = objectBounds(selected.last());
    const qreal start = axis == 0 ? first.center().x() : first.center().y();
    const qreal end = axis == 0 ? last.center().x() : last.center().y();
    const qreal step = (end - start) / (selected.size() - 1);
    for (int i = 1; i < selected.size() - 1; ++i) {
        const int index = selected.at(i);
        const QRectF b = objectBounds(index);
        const qreal target = start + step * i;
        CanvasObject &object = m_canvas.objects[index];
        if (axis == 0) object.x += target - b.center().x();
        else object.y += target - b.center().y();
    }
    rebuildSpatialIndex();
    recomputeContentHeight();
    emit edited();
    update();
}

void CanvasWidget::bringToFront()
{
    if (m_selectionIds.isEmpty()) return;
    const QString primaryId = m_selected >= 0 && m_selected < m_canvas.objects.size()
        ? m_canvas.objects.at(m_selected).id : QString();
    QVector<CanvasObject> selected, rest;
    for (const CanvasObject &object : std::as_const(m_canvas.objects)) {
        if (m_selectionIds.contains(object.id)) selected.append(object);
        else rest.append(object);
    }
    if (selected.isEmpty() || rest.isEmpty()) return;
    pushUndoSnapshot(QStringLiteral("Bring to front"));
    m_canvas.objects = rest + selected;
    rebuildSpatialIndex();
    if (!primaryId.isEmpty()) m_selected = objectIndexForId(primaryId);
    emit edited();
    update();
}

void CanvasWidget::sendToBack()
{
    if (m_selectionIds.isEmpty()) return;
    const QString primaryId = m_selected >= 0 && m_selected < m_canvas.objects.size()
        ? m_canvas.objects.at(m_selected).id : QString();
    QVector<CanvasObject> selected, rest;
    for (const CanvasObject &object : std::as_const(m_canvas.objects)) {
        if (m_selectionIds.contains(object.id)) selected.append(object);
        else rest.append(object);
    }
    if (selected.isEmpty() || rest.isEmpty()) return;
    pushUndoSnapshot(QStringLiteral("Send to back"));
    m_canvas.objects = selected + rest;
    rebuildSpatialIndex();
    if (!primaryId.isEmpty()) m_selected = objectIndexForId(primaryId);
    emit edited();
    update();
}

void CanvasWidget::bringForward()
{
    const QString primaryId = m_selected >= 0 && m_selected < m_canvas.objects.size()
        ? m_canvas.objects.at(m_selected).id : QString();
    bool canMove = false;
    for (int i = int(m_canvas.objects.size()) - 2; i >= 0; --i) {
        if (m_selectionIds.contains(m_canvas.objects.at(i).id)
            && !m_selectionIds.contains(m_canvas.objects.at(i + 1).id)) {
            canMove = true;
            break;
        }
    }
    if (!canMove) return;
    pushUndoSnapshot(QStringLiteral("Bring forward"));
    bool moved = false;
    for (int i = int(m_canvas.objects.size()) - 2; i >= 0; --i) {
        if (m_selectionIds.contains(m_canvas.objects.at(i).id)
            && !m_selectionIds.contains(m_canvas.objects.at(i + 1).id)) {
            m_canvas.objects.swapItemsAt(i, i + 1);
            moved = true;
        }
    }
    if (!moved) return;
    rebuildSpatialIndex();
    if (!primaryId.isEmpty()) m_selected = objectIndexForId(primaryId);
    emit edited();
    update();
}

void CanvasWidget::sendBackward()
{
    const QString primaryId = m_selected >= 0 && m_selected < m_canvas.objects.size()
        ? m_canvas.objects.at(m_selected).id : QString();
    bool canMove = false;
    for (int i = 1; i < m_canvas.objects.size(); ++i) {
        if (m_selectionIds.contains(m_canvas.objects.at(i).id)
            && !m_selectionIds.contains(m_canvas.objects.at(i - 1).id)) {
            canMove = true;
            break;
        }
    }
    if (!canMove) return;
    pushUndoSnapshot(QStringLiteral("Send backward"));
    bool moved = false;
    for (int i = 1; i < m_canvas.objects.size(); ++i) {
        if (m_selectionIds.contains(m_canvas.objects.at(i).id)
            && !m_selectionIds.contains(m_canvas.objects.at(i - 1).id)) {
            m_canvas.objects.swapItemsAt(i, i - 1);
            moved = true;
        }
    }
    if (!moved) return;
    rebuildSpatialIndex();
    if (!primaryId.isEmpty()) m_selected = objectIndexForId(primaryId);
    emit edited();
    update();
}

void CanvasWidget::applyMaskToSelection(const QString &mask)
{
    const QVector<int> selected = selectionIndices();
    if (selected.isEmpty()) return;
    pushUndoSnapshot(QStringLiteral("Apply mask"));
    for (int index : selected) {
        CanvasObject &object = m_canvas.objects[index];
        object.mask = (mask == QLatin1String("rect") || mask == QLatin1String("ellipse")
                       || mask == QLatin1String("polygon"))
            ? mask : QStringLiteral("none");
        if (object.mask == QLatin1String("rect") || object.mask == QLatin1String("ellipse")) {
            if (object.maskRect.isEmpty()) object.maskRect = QRectF(0, 0, 1, 1);
        }
        if (object.mask == QLatin1String("polygon") && object.maskPolygon.size() < 3) {
            object.maskPolygon = regularPolygon(6, 0.46);
        }
    }
    emit edited();
    update();
}

int CanvasWidget::nextCalloutNumber() const
{
    int highest = 0;
    for (const CanvasObject &object : m_canvas.objects) {
        if (object.callout > highest) highest = object.callout;
    }
    return highest + 1;
}

bool CanvasWidget::addSupportLink(const QString &fromId, const QString &toId, const QString &label)
{
    CanvasLink association;
    association.fromId = fromId;
    association.toId = toId;
    association.label = label;
    association.evidenceKind = QStringLiteral("association");
    return addCanvasLink(association);
}

bool CanvasWidget::addCanvasLink(const CanvasLink &input)
{
    if (input.fromId.isEmpty() || input.toId.isEmpty() || input.fromId == input.toId) return false;
    const int fromIndex = objectIndexForId(input.fromId);
    const int toIndex = objectIndexForId(input.toId);
    if (fromIndex < 0 || toIndex < 0) return false;
    const CanvasObject &decision = m_canvas.objects.at(fromIndex);
    const CanvasObject &source = m_canvas.objects.at(toIndex);
    if ((!decision.isTextLike() && decision.kind != QLatin1String("visual"))
        || source.kind != QLatin1String("source")) {
        return false;
    }
    for (const CanvasLink &existing : std::as_const(m_canvas.links)) {
        if (existing.fromId != input.fromId || existing.toId != input.toId) continue;
        const QString existingKind = existing.evidenceKind.isEmpty()
            ? QStringLiteral("association") : existing.evidenceKind;
        const QString inputKind = input.evidenceKind.isEmpty()
            ? QStringLiteral("association") : input.evidenceKind;
        if (existingKind != inputKind) continue;
        if (existingKind == QLatin1String("association")) return false;
        if (existingKind == QLatin1String("anchor")
            && existing.evidenceNoteId == input.evidenceNoteId
            && existing.evidenceAnchorId == input.evidenceAnchorId) {
            return false;
        }
        if (existingKind == QLatin1String("region")
            && existing.evidencePage == input.evidencePage
            && existing.evidenceRegion == input.evidenceRegion
            && existing.evidencePolygon == input.evidencePolygon) {
            return false;
        }
    }
    CanvasLink link = input;
    link.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    link.label = input.label.trimmed().isEmpty() ? QStringLiteral("supports") : input.label.trimmed();
    if (link.evidenceKind.isEmpty()) link.evidenceKind = QStringLiteral("association");
    if (link.evidenceKind != QLatin1String("association")
        && link.evidenceKind != QLatin1String("anchor")
        && link.evidenceKind != QLatin1String("region")) {
        return false;
    }
    if (link.evidenceKind == QLatin1String("association")) {
        link.evidenceNoteId.clear();
        link.evidenceAnchorId.clear();
        link.evidenceSourceId.clear();
        link.evidenceRevision.clear();
        link.evidencePage = -1;
        link.evidenceRegion = QRectF();
        link.evidencePolygon.clear();
    } else {
        if (source.sourceSha256.size() != 32) return false;
        const QString revision = QString::fromLatin1(source.sourceSha256.toHex());
        if (link.evidenceRevision.isEmpty()) link.evidenceRevision = revision;
        if (link.evidenceRevision != revision) return false;
        if (link.evidenceSourceId.isEmpty()) link.evidenceSourceId = source.sourceId;
        if (!link.evidenceSourceId.isEmpty() && !source.sourceId.isEmpty()
            && link.evidenceSourceId != source.sourceId) {
            return false;
        }
        if (link.evidenceKind == QLatin1String("anchor")) {
            if (link.evidenceNoteId.isEmpty() || link.evidenceAnchorId.isEmpty()) return false;
            if (link.evidencePage < 0) link.evidencePage = source.page;
        } else {
            if (link.evidencePage < 0) link.evidencePage = source.page;
            if (link.evidenceRegion.isEmpty() && link.evidencePolygon.size() < 3) return false;
        }
    }
    pushUndoSnapshot(QStringLiteral("Link objects"));
    m_canvas.links.append(link);
    const QString fromGroup = groupIdForObject(link.fromId);
    if (!fromGroup.isEmpty() && fromGroup == groupIdForObject(link.toId)) {
        for (CanvasGroup &group : m_canvas.groups) {
            if (group.id == fromGroup && !group.linkIds.contains(link.id)) {
                group.linkIds.append(link.id);
            }
        }
    }
    emit edited();
    update();
    return true;
}

int CanvasWidget::removeLinksForSelected()
{
    const QVector<int> selected = selectionIndices();
    if (selected.isEmpty()) return 0;
    QSet<QString> ids;
    for (int index : selected) ids.insert(m_canvas.objects.at(index).id);
    bool any = false;
    for (const CanvasLink &link : std::as_const(m_canvas.links)) {
        if (ids.contains(link.fromId) || ids.contains(link.toId)) { any = true; break; }
    }
    if (!any) return 0;
    pushUndoSnapshot(QStringLiteral("Remove links"));
    int removed = 0;
    QSet<QString> removedLinkIds;
    for (int i = int(m_canvas.links.size()) - 1; i >= 0; --i) {
        const CanvasLink &link = m_canvas.links.at(i);
        if (ids.contains(link.fromId) || ids.contains(link.toId)) {
            removedLinkIds.insert(link.id);
            m_canvas.links.removeAt(i);
            ++removed;
        }
    }
    if (removed > 0) {
        for (CanvasGroup &group : m_canvas.groups) {
            for (int k = int(group.linkIds.size()) - 1; k >= 0; --k) {
                if (removedLinkIds.contains(group.linkIds.at(k))) group.linkIds.removeAt(k);
            }
        }
        for (const QString &id : std::as_const(ids)) {
            if (m_focusedLinkObject == id) m_focusedLinkObject.clear();
        }
        emit edited();
        update();
    }
    return removed;
}

bool CanvasWidget::selectedHasLinks() const
{
    if (!hasSelection()) return false;
    QSet<QString> ids;
    for (int index : selectionIndices()) ids.insert(m_canvas.objects.at(index).id);
    for (const CanvasLink &link : m_canvas.links) {
        if (ids.contains(link.fromId) || ids.contains(link.toId)) return true;
    }
    return false;
}

bool CanvasWidget::selectedCanLink() const
{
    const int index = primaryIndex();
    if (index < 0) return false;
    const CanvasObject &selected = m_canvas.objects.at(index);
    const bool selectedIsDecision = selected.isTextLike() || selected.kind == QLatin1String("visual");
    if (!selectedIsDecision && selected.kind != QLatin1String("source")) return false;
    for (const CanvasObject &object : m_canvas.objects) {
        if (object.id == selected.id) continue;
        if (selectedIsDecision && object.kind == QLatin1String("source")) return true;
        if (!selectedIsDecision && (object.isTextLike() || object.kind == QLatin1String("visual"))) {
            return true;
        }
    }
    return false;
}

bool CanvasWidget::activateLinkInRead(int index)
{
    if (index < 0 || index >= m_canvas.objects.size()) return false;
    const CanvasObject &object = m_canvas.objects.at(index);
    bool hasLink = false;
    QRectF reveal = objectBounds(index);
    for (const CanvasLink &link : m_canvas.links) {
        if (link.fromId != object.id && link.toId != object.id) continue;
        hasLink = true;
        const int otherIndex = objectIndexForId(link.fromId == object.id ? link.toId
                                                                         : link.fromId);
        if (otherIndex >= 0) reveal = reveal.united(objectBounds(otherIndex));
    }
    if (!hasLink) return false;
    m_focusedLinkObject = object.id;
    bool association = false;
    bool anchor = false;
    bool region = false;
    for (const CanvasLink &link : m_canvas.links) {
        if (link.fromId != object.id && link.toId != object.id) continue;
        association = association || link.evidenceKind == QLatin1String("association")
            || link.evidenceKind.isEmpty();
        anchor = anchor || link.evidenceKind == QLatin1String("anchor");
        region = region || link.evidenceKind == QLatin1String("region");
    }
    const CanvasLink *evidenceLink = nullptr;
    for (const CanvasLink &link : m_canvas.links) {
        if (link.fromId != object.id && link.toId != object.id) continue;
        if (link.evidenceKind == QLatin1String("anchor") || link.evidenceKind == QLatin1String("region")) {
            evidenceLink = &link;
            break;
        }
    }
    if (association && !anchor && !region) {
        emit statusMessage(tr("Loose association (whole objects — not verified evidence); showing pair"));
    } else if (anchor) {
        emit statusMessage(tr("Verified note-anchor evidence; opening exact span"));
    } else if (region) {
        emit statusMessage(tr("Verified visual-region evidence; opening exact region"));
    }
    setExploring(true);
    if (width() > 0 && height() > 0 && reveal.width() > 0 && reveal.height() > 0) {
        const qreal pad = 64.0;
        const qreal availW = qMax<qreal>(120.0, width() - 2.0 * pad);
        const qreal availH = qMax<qreal>(120.0, height() - 2.0 * pad);
        const qreal targetScale = qMin(availW / reveal.width(), availH / reveal.height());
        const qreal zoom = qBound<qreal>(kMinZoom,
            targetScale * CanvasWork::kWidth / qMax(1, width()), kMaxZoom);
        startCameraAnimation(reveal.center(), zoom, 300);
    }
    if (evidenceLink) emit evidenceLinkActivated(*evidenceLink);
    update();
    return true;
}
