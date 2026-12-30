#include "canvaswidget.h"

#include "canvasvisuals.h"
#include "pinchzoom.h"
#include "theme.h"

#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QLineF>
#include <QImageReader>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfPageRenderer>
#include <QPolygonF>
#include <QTextLayout>
#include <QTextOption>
#include <QTabletEvent>
#include <QUuid>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>


#include "canvaswidget_p.h"

using namespace CanvasDetail;

void CanvasWidget::wheelEvent(QWheelEvent *event)
{
    const QPoint angle = event->angleDelta();
    if (m_mode == Mode::Read) {
        if (!m_exploring && !(event->modifiers() & Qt::ControlModifier)
            && m_canvas.views.size() >= 2) {
            const qreal steps = angle.y() / 120.0;
            if (!qFuzzyIsNull(steps)) {
                setRoutePosition(m_routePos - steps * kRouteStep);
            }
            event->accept();
            return;
        }
        // Stop following the route and inspect freely; wheel now pans (or
        // zooms with Ctrl) without moving the route position.
        setExploring(true);
    }
    if (event->modifiers() & Qt::ControlModifier) {
        zoomAround(event->position(), PinchZoom::wheelFactor(event, 1.12));
        event->accept();
        return;
    }
    const qreal s = currentScale();
    const qreal dx = (event->modifiers() & Qt::ShiftModifier ? angle.y() : angle.x()) / 120.0;
    const qreal dy = (event->modifiers() & Qt::ShiftModifier ? 0 : angle.y()) / 120.0;
    m_centerX -= dx * 80.0 / s;
    m_centerY -= dy * 80.0 / s;
    update();
    event->accept();
}

void CanvasWidget::zoomAround(const QPointF &cursor, qreal factor)
{
    if (qFuzzyCompare(factor, 1.0) || factor <= 0) return;
    stopCameraAnimation();
    const QPointF before = viewportToWorld(cursor);
    m_zoom = qBound<qreal>(kMinZoom, m_zoom * factor, kMaxZoom);
    const qreal s = currentScale();
    // Keep the world point under the cursor fixed while zooming.
    m_centerX = before.x() - (cursor.x() - width() / 2.0) / s;
    m_centerY = before.y() - (cursor.y() - height() / 2.0) / s;
    update();
}

bool CanvasWidget::beginDraftStroke(const QPointF &world, qreal pressure, bool straight)
{
    if (m_mode != Mode::Edit || m_tool != Tool::Draw) return false;
    if (world.x() < 0 || world.x() > CanvasWork::kWidth || world.y() < 0) return false;
    m_drawTargetId.clear();
    const int primary = primaryIndex();
    if (primary >= 0 && m_canvas.objects.at(primary).kind == QLatin1String("drawing")
        && !m_canvas.objects.at(primary).canvasBoard) {
        m_drawTargetId = m_canvas.objects.at(primary).id;
    }
    m_draftStraight = straight;
    m_draftStrokePoints = {world};
    const qreal mapped = mappedPressure(pressure);
    m_draftStrokePressures = {mapped};
    m_draftUsesPressure = qAbs(mapped - 1.0) > 0.001;
    m_drag = Drag::DrawStroke;
    m_dragBefore = currentHistoryEntry();
    pushUndoSnapshot(QStringLiteral("Draw stroke"), true);
    update();
    return true;
}

void CanvasWidget::extendDraftStroke(const QPointF &world, qreal pressure)
{
    if (m_draftStrokePoints.isEmpty()) return;
    const QPointF clamped(qBound<qreal>(0.0, world.x(), CanvasWork::kWidth),
                          qMax<qreal>(0.0, world.y()));
    const qreal mapped = mappedPressure(pressure);
    if (m_draftStraight) {
        if (m_draftStrokePoints.size() < 2) {
            m_draftStrokePoints.append(clamped);
            m_draftStrokePressures.append(mapped);
        } else {
            m_draftStrokePoints[1] = clamped;
            m_draftStrokePressures[1] = mapped;
        }
        if (qAbs(mapped - 1.0) > 0.001) m_draftUsesPressure = true;
        update();
        return;
    }
    const QPointF last = m_draftStrokePoints.constLast();
    QPointF next = clamped;
    if (m_smoothing > 0.0) {
        const qreal alpha = 1.0 - m_smoothing;
        next = last + (clamped - last) * alpha;
    }
    const qreal minDistance = 1.2 / qMax<qreal>(0.25, currentScale());
    if (QLineF(last, next).length() < minDistance) return;
    m_draftStrokePoints.append(next);
    qreal smoothPressure = mapped;
    if (!m_draftStrokePressures.isEmpty()) {
        const qreal alpha = qMax<qreal>(0.25, 1.0 - m_smoothing);
        smoothPressure = m_draftStrokePressures.constLast()
            + (mapped - m_draftStrokePressures.constLast()) * alpha;
    }
    m_draftStrokePressures.append(smoothPressure);
    if (qAbs(smoothPressure - 1.0) > 0.001) m_draftUsesPressure = true;
    update();
}

void remapStrokePoints(CanvasObject &object, const QRectF &oldBounds,
                       const QRectF &newBounds)
{
    const qreal oldW = qMax<qreal>(0.001, oldBounds.width());
    const qreal oldH = qMax<qreal>(0.001, oldBounds.height());
    const qreal newW = qMax<qreal>(0.001, newBounds.width());
    const qreal newH = qMax<qreal>(0.001, newBounds.height());
    for (CanvasStroke &existing : object.strokes) {
        for (QPointF &point : existing.points) {
            point.setX(qBound<qreal>(0.0, (oldBounds.x() + point.x() * oldW - newBounds.x()) / newW, 1.0));
            point.setY(qBound<qreal>(0.0, (oldBounds.y() + point.y() * oldH - newBounds.y()) / newH, 1.0));
        }
    }
}

CanvasWidget::DraftTargetPlan CanvasWidget::planDraftTarget() const
{
    DraftTargetPlan plan;
    if (m_draftStrokePoints.isEmpty()) return plan;
    const QVector<QPointF> points = draftPoints();
    const QPointF first = points.first();
    qreal minX = first.x(), maxX = first.x(), minY = first.y(), maxY = first.y();
    for (const QPointF &point : points) {
        minX = qMin(minX, point.x());
        maxX = qMax(maxX, point.x());
        minY = qMin(minY, point.y());
        maxY = qMax(maxY, point.y());
    }
    const QRectF strokeRect(QPointF(minX, minY), QPointF(maxX, maxY));
    const qreal padding = qMax<qreal>(2.0, m_brushWidth * 0.75);
    const QRectF padded = strokeRect.adjusted(-padding, -padding, padding, padding);

    int targetIndex = objectIndexForId(m_drawTargetId);
    bool panelTarget = targetIndex >= 0
        && m_canvas.objects.at(targetIndex).kind == QLatin1String("drawing")
        && !m_canvas.objects.at(targetIndex).canvasBoard;
    if (!panelTarget) {
        targetIndex = canvasBoardIndex();
        if (targetIndex >= 0 && m_canvas.objects.at(targetIndex).kind != QLatin1String("drawing")) {
            targetIndex = -1;
        }
    }
    plan.index = targetIndex;
    plan.board = !panelTarget;
    if (plan.board) {
        if (targetIndex >= 0) {
            plan.oldBounds = m_canvas.objects.at(targetIndex).bounds();
            const qreal height = qMax<qreal>(plan.oldBounds.height(), padded.bottom());
            plan.newBounds = QRectF(0, 0, CanvasWork::kWidth, qMax<qreal>(20.0, height));
        } else {
            plan.newBounds = QRectF(0, 0, CanvasWork::kWidth,
                                    qMax<qreal>(1440.0, qMax<qreal>(20.0, padded.bottom())));
        }
    } else if (targetIndex >= 0) {
        plan.oldBounds = m_canvas.objects.at(targetIndex).bounds();
        const QRectF expanded = plan.oldBounds.united(padded);
        if (m_canvas.objects.at(targetIndex).isRotated()) {
            // Upright coordinates of a turned panel: the sheet's edges do not
            // apply to them.
            plan.newBounds = expanded;
            return plan;
        }
        const qreal left = qBound<qreal>(0.0, expanded.left(), CanvasWork::kWidth);
        const qreal right = qMin<qreal>(CanvasWork::kWidth, expanded.right());
        const qreal width = qMin<qreal>(CanvasWork::kWidth, qMax<qreal>(20.0, right - left));
        const qreal x = qBound<qreal>(0.0, left, CanvasWork::kWidth - width);
        const qreal top = qMax<qreal>(0.0, expanded.top());
        const qreal height = qMax<qreal>(20.0, expanded.bottom() - top);
        plan.newBounds = QRectF(x, top, width, height);
    }
    return plan;
}

QVector<QPointF> CanvasWidget::draftPoints() const
{
    const int target = objectIndexForId(m_drawTargetId);
    if (target < 0 || !m_canvas.objects.at(target).isRotated()) return m_draftStrokePoints;
    const CanvasObject &object = m_canvas.objects.at(target);
    QVector<QPointF> out;
    out.reserve(m_draftStrokePoints.size());
    for (const QPointF &point : m_draftStrokePoints) out.append(object.toLocal(point));
    return out;
}

CanvasStroke CanvasWidget::draftStrokeForBounds(const QRectF &bounds) const
{
    CanvasStroke stroke;
    stroke.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    stroke.color = m_brushColor.alpha() < 255 ? m_brushColor.name(QColor::HexArgb)
                                              : m_brushColor.name(QColor::HexRgb);
    stroke.width = m_brushWidth;
    stroke.opacity = m_brushOpacity;
    const QVector<QPointF> points = draftPoints();
    stroke.points.reserve(points.size());
    for (const QPointF &point : points) {
        stroke.points.append(QPointF(
            qBound<qreal>(0.0, (point.x() - bounds.x()) / qMax<qreal>(0.001, bounds.width()), 1.0),
            qBound<qreal>(0.0, (point.y() - bounds.y()) / qMax<qreal>(0.001, bounds.height()), 1.0)));
    }
    if (m_draftUsesPressure && m_draftStrokePressures.size() == m_draftStrokePoints.size()) {
        stroke.pressures = m_draftStrokePressures;
    }
    return stroke;
}

CanvasObject CanvasWidget::draftPreviewObject() const
{
    if (m_draftStrokePoints.isEmpty()) return {};
    const DraftTargetPlan plan = planDraftTarget();
    if (plan.newBounds.width() <= 0 || plan.newBounds.height() <= 0) return {};
    CanvasObject preview;
    preview.id = QStringLiteral("__draft-stroke__");
    preview.kind = QStringLiteral("drawing");
    preview.x = plan.newBounds.x();
    preview.y = plan.newBounds.y();
    preview.w = plan.newBounds.width();
    preview.h = plan.newBounds.height();
    preview.canvasBoard = plan.board;
    preview.strokes.append(draftStrokeForBounds(plan.newBounds));
    return preview;
}

QJsonObject CanvasWidget::activeStrokeDisplay() const
{
    if (m_draftStrokePoints.isEmpty()) return {};
    return CanvasStrokes::display(draftPreviewObject());
}

void CanvasWidget::endDraftStroke()
{
    if (m_draftStrokePoints.isEmpty()) return;
    const DraftTargetPlan plan = planDraftTarget();
    const int targetIndex = plan.index;
    const bool boardTarget = plan.board;
    const QRectF oldBounds = plan.oldBounds;
    const QRectF newBounds = plan.newBounds;
    CanvasObject created;
    if (targetIndex < 0) {
        created.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        created.kind = QStringLiteral("drawing");
        created.canvasBoard = boardTarget;
    }
    const CanvasStroke stroke = draftStrokeForBounds(newBounds);

    if (targetIndex >= 0) {
        unindexObject(targetIndex, objectBounds(targetIndex));
        CanvasObject &object = m_canvas.objects[targetIndex];
        const QPointF centre = object.toWorld(newBounds.center());
        // Board growth and panel expansion remap every existing stroke from
        // old bounds into the new bounds so world-space ink never moves.
        remapStrokePoints(object, oldBounds, newBounds);
        object.x = newBounds.x();
        object.y = newBounds.y();
        object.w = newBounds.width();
        object.h = newBounds.height();
        if (object.isRotated()) {
            // Growing moves the pivot: put the centre back where it was on the
            // sheet, so ink already drawn does not move.
            object.x = centre.x() - object.w / 2;
            object.y = centre.y() - object.h / 2;
        }
        if (boardTarget) object.canvasBoard = true;
        object.strokes.append(stroke);
        clearVisualCache(object.id);
        indexObject(targetIndex, objectBounds(targetIndex));
        rebuildSpatialIndex();
        recomputeContentHeight();
        if (m_selectionIds.contains(object.id)) emit selectionChanged();
    } else {
        created.x = newBounds.x();
        created.y = newBounds.y();
        created.w = newBounds.width();
        created.h = newBounds.height();
        created.strokes.append(stroke);
        m_canvas.objects.append(created);
        const int index = m_canvas.objects.size() - 1;
        m_objectIndexById.insert(created.id, index);
        indexObject(index, objectBounds(index));
        recomputeContentHeight();
        if (!created.canvasBoard) selectOnly(index);
    }
    m_draftStrokePoints.clear();
    m_draftStrokePressures.clear();
    m_draftUsesPressure = false;
    m_draftStraight = false;
    m_drawTargetId.clear();
    emit edited();
    update();
}

void CanvasWidget::eraseStrokeAt(const QPointF &world)
{
    if (world.x() < 0 || world.x() > CanvasWork::kWidth || world.y() < 0) return;
    const qreal radius = qMax<qreal>(8.0, m_brushWidth * 1.8);
    auto hitsStroke = [&world, radius](const CanvasObject &object, const CanvasStroke &stroke) {
        return strokeHitTest(object, stroke, object.toLocal(world), radius);
    };
    bool anyHit = false;
    for (const CanvasObject &object : std::as_const(m_canvas.objects)) {
        if (object.kind != QLatin1String("drawing")) continue;
        for (const CanvasStroke &stroke : object.strokes) {
            if (hitsStroke(object, stroke)) { anyHit = true; break; }
        }
        if (anyHit) break;
    }
    if (!anyHit) return;
    if (!m_dragChanged) {
        if (m_history) pushUndoSnapshot(QStringLiteral("Erase strokes"), true);
        else pushHistoryState(m_dragBefore);
        m_dragChanged = true;
    }
    for (CanvasObject &object : m_canvas.objects) {
        if (object.kind != QLatin1String("drawing")) continue;
        bool removed = false;
        for (int i = int(object.strokes.size()) - 1; i >= 0; --i) {
            if (hitsStroke(object, object.strokes.at(i))) {
                object.strokes.removeAt(i);
                removed = true;
            }
        }
        if (removed) clearVisualCache(object.id);
    }
    emit edited();
    update();
}

bool CanvasWidget::event(QEvent *event)
{
    const qreal factor = PinchZoom::gestureFactor(event);
    if (factor > 0) {
        // Like Ctrl+wheel: in Read mode a pinch leaves the route (Esc /
        // Return to route restores the reader's place).
        if (m_mode == Mode::Read) setExploring(true);
        zoomAround(PinchZoom::gesturePosition(event), factor);
        event->accept();
        return true;
    }
    return QWidget::event(event);
}

void CanvasWidget::mousePressEvent(QMouseEvent *event)
{
    setFocus();
    if (m_mode == Mode::Edit && m_tool != Tool::Select) {
        m_hoverView = event->position();
        m_hoverInside = true;
    }
    if (m_mode == Mode::Edit && m_tool != Tool::Select && event->button() == Qt::LeftButton) {
        if (m_tabletActive) {
            event->accept();
            return;
        }
        stopCameraAnimation();
        const QPointF world = viewportToWorld(event->position());
        if (m_tool == Tool::Draw) {
            beginDraftStroke(world, 1.0, event->modifiers() & Qt::ShiftModifier);
        } else if (m_tool == Tool::Erase) {
            m_drag = Drag::EraseStroke;
            m_dragBefore = currentHistoryEntry();
            m_dragChanged = false;
            eraseStrokeAt(world);
        }
        event->accept();
        return;
    }
    if (m_captureView && m_mode == Mode::Edit && event->button() == Qt::LeftButton) {
        stopCameraAnimation();
        m_capturingView = true;
        m_captureStartWorld = viewportToWorld(event->position());
        m_captureCurrentWorld = m_captureStartWorld;
        update();
        event->accept();
        return;
    }
    if (event->button() == Qt::RightButton && m_mode == Mode::Edit && m_drag == Drag::None) {
        // Right-click targets what is under the cursor (keeping an existing
        // multi-selection that contains it) so the context menu acts on it.
        const int hit = hitTestObject(viewportToWorld(event->position()));
        if (hit >= 0 && !m_selectionIds.contains(m_canvas.objects.at(hit).id)) {
            selectGroupOf(hit);
        } else if (hit < 0 && (!m_selectionIds.isEmpty() || m_selected >= 0)) {
            m_selected = -1;
            m_selectionIds.clear();
            emit selectionChanged();
            update();
        }
    }
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_pressView = event->position();
    m_pressWorld = viewportToWorld(m_pressView);
    m_pressCameraCenter = QPointF(m_centerX, m_centerY);
    m_pressCameraZoom = m_zoom;
    m_pressWasExploring = m_exploring;
    m_pressFocusId = m_focusedLinkObject;
    m_linkActivatedOnPress = false;
    stopCameraAnimation();
    if (m_mode == Mode::Edit) {
        const QVector<int> selected = selectionIndices();
        const int primary = primaryIndex();
        if (primary >= 0 && selected.size() == 1
            && !m_canvas.objects.at(primary).canvasBoard) {
            const CanvasObject &object = m_canvas.objects.at(primary);
            if (object.canRotate()
                && QLineF(rotateHandle(primary), m_pressView).length() <= kHandlePx) {
                m_drag = Drag::RotateObject;
                m_dragStartRotation = object.rotation;
                const QPointF arm = m_pressWorld - object.pivot();
                m_dragStartAngle = std::atan2(arm.y(), arm.x()) * 180.0 / M_PI;
                m_dragOldBounds = objectBounds(primary);
                m_dragBefore = currentHistoryEntry();
                m_dragChanged = false;
                event->accept();
                return;
            }
            const QRectF bounds = objectBounds(primary);
            const QPointF handle = object.isRotated()
                ? worldToViewport(object.toWorld(objectLocalRect(primary).bottomRight()))
                : worldToViewport(bounds.bottomRight());
            if (QLineF(handle, m_pressView).length() <= kHandlePx) {
                m_drag = Drag::ResizeObject;
                m_dragStartW = m_canvas.objects.at(primary).w;
                m_dragStartH = m_canvas.objects.at(primary).h;
                m_dragOldBounds = bounds;
                m_dragObjectStart = QPointF(m_canvas.objects.at(primary).x,
                                            m_canvas.objects.at(primary).y);
                m_dragBefore = currentHistoryEntry();
                m_dragChanged = false;
                event->accept();
                return;
            }
        }
        const int hit = hitTestObject(m_pressWorld);
        if (hit >= 0) {
            const bool additive = event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
            if (additive) {
                toggleSelection(hit);
                if (!m_selectionIds.contains(m_canvas.objects.at(hit).id)) {
                    event->accept();
                    return;
                }
            } else if (!m_selectionIds.contains(m_canvas.objects.at(hit).id)) {
                selectGroupOf(hit);
            }
            m_selected = hit;
            if (m_canvas.objects.at(hit).canvasBoard) {
                // The whole-canvas ink board is a layer, not a draggable box.
                m_drag = Drag::None;
                m_dragStartPositions.clear();
                m_dragBefore = currentHistoryEntry();
                m_dragChanged = false;
                emit selectionChanged();
                update();
                event->accept();
                return;
            }
            m_drag = Drag::MoveObject;
            m_dragStartPositions.clear();
            m_dragOldBounds = QRectF();
            for (int index : selectionIndices()) {
                if (m_canvas.objects.at(index).canvasBoard) continue;
                m_dragStartPositions.insert(index, QPointF(m_canvas.objects.at(index).x,
                                                           m_canvas.objects.at(index).y));
                m_dragOldBounds = m_dragOldBounds.united(objectBounds(index));
            }
            m_dragObjectStart = QPointF(m_canvas.objects.at(hit).x, m_canvas.objects.at(hit).y);
            m_dragBefore = currentHistoryEntry();
            m_dragChanged = false;
            emit selectionChanged();
            update();
            event->accept();
            return;
        }
        if (!m_selectionIds.isEmpty() || m_selected >= 0) {
            m_selected = -1;
            m_selectionIds.clear();
            m_dragStartPositions.clear();
            emit selectionChanged();
        }
        m_drag = Drag::Pan;
        m_dragStartCenter = QPointF(m_centerX, m_centerY);
        event->accept();
        return;
    }
    // Read mode: clicking a linked object reveals its exact supporting
    // observation(s); any other press pauses the route and explores freely.
    const int hit = hitTestObject(m_pressWorld);
    if (hit >= 0 && activateLinkInRead(hit)) {
        m_linkActivatedOnPress = !m_pressWasExploring
            || m_pressFocusId != m_canvas.objects.at(hit).id;
        event->accept();
        return;
    }
    m_focusedLinkObject.clear();
    setExploring(true);
    m_drag = Drag::Pan;
    m_dragStartCenter = QPointF(m_centerX, m_centerY);
    update();
    event->accept();
}

void CanvasWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (m_mode == Mode::Edit && m_tool != Tool::Select) {
        m_hoverView = event->position();
        m_hoverInside = true;
        update();
    }
    if (m_drag == Drag::DrawStroke) {
        extendDraftStroke(viewportToWorld(event->position()), 1.0);
        event->accept();
        return;
    }
    if (m_drag == Drag::EraseStroke) {
        eraseStrokeAt(viewportToWorld(event->position()));
        event->accept();
        return;
    }
    if (m_capturingView && m_captureView) {
        m_captureCurrentWorld = viewportToWorld(event->position());
        update();
        event->accept();
        return;
    }
    if (m_drag == Drag::None) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    const QPointF pos = event->position();
    if (m_drag == Drag::Pan) {
        const qreal s = currentScale();
        m_centerX = m_dragStartCenter.x() - (pos.x() - m_pressView.x()) / s;
        m_centerY = m_dragStartCenter.y() - (pos.y() - m_pressView.y()) / s;
        update();
        return;
    }
    if (!hasSelection()) {
        m_drag = Drag::None;
        return;
    }
    const QPointF world = viewportToWorld(pos);
    if (m_drag == Drag::MoveObject) {
        if (!m_dragChanged && m_history) {
            pushUndoSnapshot(QStringLiteral("Move objects"), true);
        }
        m_dragChanged = true;
        qreal dx = world.x() - m_pressWorld.x();
        qreal dy = world.y() - m_pressWorld.y();
        QVector<int> selected;
        for (int index : selectionIndices()) {
            if (!m_canvas.objects.at(index).canvasBoard) selected.append(index);
        }
        if (selected.isEmpty()) { m_drag = Drag::None; return; }
        QSet<int> moving;
        for (int index : selected) moving.insert(index);
        QRectF proposed;
        for (int index : selected) {
            const QPointF start = m_dragStartPositions.value(index, QPointF(m_canvas.objects.at(index).x,
                                                                          m_canvas.objects.at(index).y));
            const CanvasObject &object = m_canvas.objects.at(index);
            const QRectF b = object.isRotated() ? object.worldRect(objectLocalRect(index))
                                                : objectLocalRect(index);
            proposed = proposed.united(b.translated(start.x() + dx - object.x,
                                                    start.y() + dy - object.y));
        }
        const QPointF snap = snappedMoveDelta(proposed, moving);
        dx += snap.x();
        dy += snap.y();
        // Enforce the 1080-unit Work width (and top boundary); vertical
        // height remains unlimited. Multi-selections wider than the sheet
        // (legacy data) cannot be clamped horizontally.
        if (m_dragOldBounds.width() <= CanvasWork::kWidth) {
            const QRectF moved = m_dragOldBounds.translated(dx, dy);
            if (moved.left() < 0) dx += -moved.left();
            else if (moved.right() > CanvasWork::kWidth) dx -= moved.right() - CanvasWork::kWidth;
        }
        const QRectF movedVertical = m_dragOldBounds.translated(0, dy);
        if (movedVertical.top() < 0) dy += -movedVertical.top();
        qreal oldBottom = 0;
        for (int index : selected) {
            oldBottom = qMax(oldBottom, objectBounds(index).bottom());
            unindexObject(index, objectBounds(index));
            const QPointF start = m_dragStartPositions.value(index, QPointF(m_canvas.objects.at(index).x,
                                                                          m_canvas.objects.at(index).y));
            CanvasObject &object = m_canvas.objects[index];
            object.x = start.x() + dx;
            object.y = start.y() + dy;
            const QRectF newBounds = objectBounds(index);
            indexObject(index, newBounds);
            if (newBounds.bottom() > oldBottom) {
                m_contentHeight = qMax(m_contentHeight, newBounds.bottom() + 160);
            }
        }
        update();
        event->accept();
        return;
    }
    const int index = primaryIndex();
    if (index < 0 || m_canvas.objects.at(index).canvasBoard) {
        m_drag = Drag::None;
        return;
    }
    const bool rotating = m_drag == Drag::RotateObject;
    if (!m_dragChanged && m_history) {
        pushUndoSnapshot(rotating ? QStringLiteral("Rotate object")
                                  : QStringLiteral("Resize object"), true);
    }
    m_dragChanged = true;
    const qreal oldBottom = objectBounds(index).bottom();
    unindexObject(index, m_dragOldBounds);
    CanvasObject &object = m_canvas.objects[index];
    auto finishDrag = [&] {
        const QRectF newBounds = objectBounds(index);
        m_dragOldBounds = newBounds;
        indexObject(index, newBounds);
        if (newBounds.bottom() > oldBottom) {
            m_contentHeight = qMax(m_contentHeight, newBounds.bottom() + 160);
        }
        update();
        event->accept();
    };
    if (rotating) {
        const QPointF arm = world - object.pivot();
        const qreal angle = std::atan2(arm.y(), arm.x()) * 180.0 / M_PI;
        qreal next = m_dragStartRotation + angle - m_dragStartAngle;
        if (event->modifiers() & Qt::ShiftModifier) {
            next = std::round(next / 15.0) * 15.0;
        } else {
            // Settle on upright and quarter turns when close.
            const qreal quarter = std::round(next / 90.0) * 90.0;
            next = qAbs(next - quarter) <= 2.0 ? quarter : std::round(next * 2.0) / 2.0;
        }
        object.rotation = CanvasObject::normalizedRotation(next);
        finishDrag();
        return;
    }
    if (object.isRotated()) {
        // The pointer moves the corner along the object's own axes and the
        // opposite corner stays where it is on the sheet. No edge snapping:
        // the edges are not parallel to anything they could snap to.
        const QPointF delta = object.toLocal(world) - object.toLocal(m_pressWorld);
        const QPointF anchor = object.toWorld(object.bounds().topLeft());
        object.w = qBound<qreal>(40, m_dragStartW + delta.x(), CanvasWork::kWidth);
        if (!object.isTextLike()) object.h = qMax<qreal>(30, m_dragStartH + delta.y());
        const QPointF moved = object.toWorld(object.bounds().topLeft());
        object.x += anchor.x() - moved.x();
        object.y += anchor.y() - moved.y();
        if (object.isTextLike()) m_textCaches.remove(object.id);
        finishDrag();
        return;
    }
    qreal nextW = qMax<qreal>(40, m_dragStartW + (world.x() - m_pressWorld.x()));
    qreal nextH = qMax<qreal>(30, m_dragStartH + (world.y() - m_pressWorld.y()));
    // Snap the resized right/bottom edges to the canvas and nearby objects.
    const qreal threshold = 6.0;
    const qreal right = object.x + nextW;
    const qreal bottom = object.y + nextH;
    qreal bestX = threshold + 1, bestY = threshold + 1;
    for (qreal line : {0.0, CanvasWork::kWidth / 2, CanvasWork::kWidth}) {
        const qreal d = line - right;
        if (qAbs(d) < bestX && qAbs(d) <= threshold) { bestX = qAbs(d); nextW += d; }
    }
    for (int i = 0; i < m_canvas.objects.size(); ++i) {
        if (i == index) continue;
        const QRectF other = objectBounds(i);
        if (other.isEmpty()) continue;
        for (qreal line : {other.left(), other.center().x(), other.right()}) {
            const qreal d = line - right;
            if (qAbs(d) < bestX && qAbs(d) <= threshold) { bestX = qAbs(d); nextW += d; }
        }
        for (qreal line : {other.top(), other.center().y(), other.bottom()}) {
            const qreal d = line - bottom;
            if (qAbs(d) < bestY && qAbs(d) <= threshold) { bestY = qAbs(d); nextH += d; }
        }
    }
    object.x = qBound<qreal>(0, object.x, CanvasWork::kWidth - 40);
    nextW = qBound<qreal>(40, nextW, CanvasWork::kWidth - object.x);
    object.w = nextW;
    if (object.kind != QLatin1String("text") && object.kind != QLatin1String("label")) {
        object.h = qMax<qreal>(30, nextH);
    }
    if (object.isTextLike()) m_textCaches.remove(object.id);
    finishDrag();
}

void CanvasWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (m_mode == Mode::Edit && m_tool != Tool::Select) {
        m_hoverView = event->position();
        m_hoverInside = true;
    }
    if (event->button() == Qt::LeftButton && m_drag == Drag::DrawStroke) {
        extendDraftStroke(viewportToWorld(event->position()), 1.0);
        m_drag = Drag::None;
        endDraftStroke();
        if (m_history) flushPendingHistory();
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_drag == Drag::EraseStroke) {
        eraseStrokeAt(viewportToWorld(event->position()));
        const bool changed = m_dragChanged;
        m_drag = Drag::None;
        m_dragChanged = false;
        if (changed) {
            if (m_history) flushPendingHistory();
            emit selectionChanged();
            emit edited();
        }
        update();
        event->accept();
        return;
    }
    if (m_capturingView && event->button() == Qt::LeftButton) {
        m_capturingView = false;
        m_captureCurrentWorld = viewportToWorld(event->position());
        const QRectF frame = QRectF(m_captureStartWorld, m_captureCurrentWorld).normalized();
        addViewFromWorldRect(frame);
        if (m_captureView) update();
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_drag != Drag::None) {
        const Drag finished = m_drag;
        m_drag = Drag::None;
        if (finished == Drag::MoveObject || finished == Drag::ResizeObject
            || finished == Drag::RotateObject) {
            const bool changed = m_dragChanged;
            m_dragChanged = false;
            if (changed) {
                const int turned = primaryIndex();
                if (finished != Drag::MoveObject && turned >= 0) {
                    if (m_canvas.objects.at(turned).isRotated()) {
                        clampObjectToSheet(m_canvas.objects[turned]);
                    }
                    // The panel shows the angle and size the drag ended on.
                    if (finished == Drag::RotateObject) emit selectionChanged();
                }
                rebuildSpatialIndex(); // anchored connectors follow their endpoints
                recomputeContentHeight();
                if (m_history) flushPendingHistory();
                else pushHistoryState(m_dragBefore);
                // A plain click only selects: it must not dirty/rewrite the work.
                emit edited();
            }
        }
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void CanvasWidget::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (m_captureView || (m_mode == Mode::Edit && m_tool != Tool::Select)) {
        event->accept();
        return;
    }
    if (m_captureView) {
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton) return;
    const QPointF world = viewportToWorld(event->position());
    if (m_mode == Mode::Edit) {
        const int hit = hitTestObject(world);
        if (hit >= 0) {
            if (m_selected != hit || m_selectionIds.size() != 1
                || !m_selectionIds.contains(m_canvas.objects.at(hit).id)) {
                selectOnly(hit);
            }
            const CanvasObject &object = m_canvas.objects.at(hit);
            update();
            event->accept();
            if (object.kind == QLatin1String("source")) {
                emit followSourceRequested(object.sourcePath, object.page, object.sourceRect);
            } else {
                emit editRequested(); // text, labels, shapes, visuals: open the editor
            }
            return;
        }
    } else {
        // Read mode: double-click opens the live source window full-screen;
        // closing it returns to this exact canvas camera. The first click of
        // the double-click may have revealed a support link and moved the
        // camera, so undo that camera move before opening the source.
        const QPointF world = viewportToWorld(event->position());
        const int hit = hitTestObject(world);
        if (hit >= 0) {
            const CanvasObject &object = m_canvas.objects.at(hit);
            if (object.kind == QLatin1String("source")) {
                if (m_linkActivatedOnPress) {
                    stopCameraAnimation();
                    m_focusedLinkObject = m_pressFocusId;
                    m_exploring = m_pressWasExploring;
                    setCamera(m_pressCameraCenter.x(), m_pressCameraCenter.y(),
                              m_pressCameraZoom);
                    emit exploringChanged(m_exploring);
                    m_linkActivatedOnPress = false;
                }
                emit followSourceRequested(object.sourcePath, object.page, object.sourceRect);
                event->accept();
                return;
            }
        }
    }
}

void CanvasWidget::leaveEvent(QEvent *event)
{
    if (m_hoverInside) {
        m_hoverInside = false;
        if (m_tool != Tool::Select) update();
    }
    QWidget::leaveEvent(event);
}

void CanvasWidget::tabletEvent(QTabletEvent *event)
{
    if (m_mode != Mode::Edit || m_tool == Tool::Select) {
        QWidget::tabletEvent(event);
        return;
    }
    m_hoverView = event->position();
    m_hoverInside = true;
    const QPointF world = viewportToWorld(event->position());
    const qreal pressure = qBound<qreal>(0.0, event->pressure(), 1.0);
    if (event->type() == QEvent::TabletPress) {
        if (m_tabletActive || m_drag != Drag::None) {
            event->accept();
            return;
        }
        stopCameraAnimation();
        if (m_tool == Tool::Draw) {
            if (beginDraftStroke(world, pressure, event->modifiers() & Qt::ShiftModifier)) {
                m_tabletActive = true;
            }
        } else if (m_tool == Tool::Erase) {
            m_tabletActive = true;
            m_drag = Drag::EraseStroke;
            m_dragBefore = currentHistoryEntry();
            m_dragChanged = false;
            eraseStrokeAt(world);
        }
        event->accept();
        return;
    }
    if (!m_tabletActive) {
        event->ignore();
        return;
    }
    if (event->type() == QEvent::TabletMove) {
        if (m_drag == Drag::DrawStroke) extendDraftStroke(world, pressure);
        else if (m_drag == Drag::EraseStroke) eraseStrokeAt(world);
        event->accept();
        return;
    }
    if (event->type() == QEvent::TabletRelease) {
        m_tabletActive = false;
        if (m_drag == Drag::DrawStroke) {
            extendDraftStroke(world, pressure);
            m_drag = Drag::None;
            endDraftStroke();
            if (m_history) flushPendingHistory();
        } else if (m_drag == Drag::EraseStroke) {
            eraseStrokeAt(world);
            const bool changed = m_dragChanged;
            m_drag = Drag::None;
            m_dragChanged = false;
            if (changed) {
                if (m_history) flushPendingHistory();
                emit selectionChanged();
                emit edited();
            }
            update();
        }
        event->accept();
        return;
    }
    QWidget::tabletEvent(event);
}

void CanvasWidget::keyPressEvent(QKeyEvent *event)
{
    if (m_mode == Mode::Edit && m_tool != Tool::Select && event->key() == Qt::Key_Escape) {
        setTool(Tool::Select);
        event->accept();
        return;
    }
    if (m_captureView && event->key() == Qt::Key_Escape) {
        setViewCaptureEnabled(false);
        event->accept();
        return;
    }
    const bool ctrl = event->modifiers() == Qt::ControlModifier;
    const bool ctrlShift = event->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier);
    if (event->matches(QKeySequence::Undo) || (ctrl && event->key() == Qt::Key_Z)) {
        undo();
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Redo) || (ctrlShift && event->key() == Qt::Key_Z)
        || (ctrl && event->key() == Qt::Key_Y)) {
        redo();
        event->accept();
        return;
    }
    if (m_mode == Mode::Read) {
        if (event->key() == Qt::Key_PageDown || event->key() == Qt::Key_Space) {
            const int next = qMin(int(m_canvas.views.size()) - 1, int(std::floor(m_routePos)) + 1);
            if (next >= 0) goToView(next, true);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_PageUp) {
            const int prev = qMax(0, int(std::ceil(m_routePos)) - 1);
            if (!m_canvas.views.isEmpty()) goToView(prev, true);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Home && !m_canvas.views.isEmpty()) {
            goToView(0, true);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_End && !m_canvas.views.isEmpty()) {
            goToView(int(m_canvas.views.size()) - 1, true);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape && m_exploring) {
            resumeRoute();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal) {
            setExploring(true);
            startCameraAnimation(QPointF(m_centerX, m_centerY), m_zoom * 1.15, 160);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Minus) {
            setExploring(true);
            startCameraAnimation(QPointF(m_centerX, m_centerY), m_zoom / 1.15, 160);
            event->accept();
            return;
        }
    }
    if (m_captureView && (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace
                          || event->key() == Qt::Key_Left || event->key() == Qt::Key_Right
                          || event->key() == Qt::Key_Up || event->key() == Qt::Key_Down)) {
        event->accept();
        return;
    }
    if (m_mode == Mode::Edit && hasSelection()) {
        if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            removeSelectedObject();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape) {
            m_selected = -1;
            m_selectionIds.clear();
            emit selectionChanged();
            update();
            event->accept();
            return;
        }
        qreal dx = 0, dy = 0;
        const qreal step = (event->modifiers() & Qt::ShiftModifier) ? 10.0 : 1.0;
        if (event->key() == Qt::Key_Left) dx = -step;
        else if (event->key() == Qt::Key_Right) dx = step;
        else if (event->key() == Qt::Key_Up) dy = -step;
        else if (event->key() == Qt::Key_Down) dy = step;
        if (dx != 0 || dy != 0) {
            QVector<int> selected;
            for (int index : selectionIndices()) {
                if (!m_canvas.objects.at(index).canvasBoard) selected.append(index);
            }
            if (selected.isEmpty()) return;
            QRectF bounds;
            for (int index : selected) bounds = bounds.united(objectBounds(index));
            if (bounds.width() <= CanvasWork::kWidth) {
                if (bounds.left() + dx < 0) dx = -bounds.left();
                else if (bounds.right() + dx > CanvasWork::kWidth) dx = CanvasWork::kWidth - bounds.right();
            }
            if (bounds.top() + dy < 0) dy = -bounds.top();
            if (qFuzzyIsNull(dx) && qFuzzyIsNull(dy)) return;
            pushUndoSnapshot(QStringLiteral("Move objects"));
            for (int index : selected) {
                unindexObject(index, objectBounds(index));
                m_canvas.objects[index].x += dx;
                m_canvas.objects[index].y += dy;
                indexObject(index, objectBounds(index));
            }
            rebuildSpatialIndex();
            recomputeContentHeight();
            emit edited();
            update();
            event->accept();
            return;
        }
    }
    QWidget::keyPressEvent(event);
}
