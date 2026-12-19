#include "canvaswidget.h"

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
        if (primary >= 0 && selected.size() == 1) {
            const QRectF bounds = objectBounds(primary);
            const QPointF handle = worldToViewport(bounds.bottomRight());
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
            m_drag = Drag::MoveObject;
            m_dragStartPositions.clear();
            m_dragOldBounds = QRectF();
            for (int index : selectionIndices()) {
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
        const QVector<int> selected = selectionIndices();
        if (selected.isEmpty()) { m_drag = Drag::None; return; }
        QSet<int> moving;
        for (int index : selected) moving.insert(index);
        QRectF proposed;
        for (int index : selected) {
            const QPointF start = m_dragStartPositions.value(index, QPointF(m_canvas.objects.at(index).x,
                                                                          m_canvas.objects.at(index).y));
            const CanvasObject &object = m_canvas.objects.at(index);
            const QRectF b = object.isTextLike()
                ? QRectF(start.x() + dx, start.y() + dy, object.w,
                         qMax<qreal>(object.h, objectBounds(index).height()))
                : QRectF(start.x() + dx, start.y() + dy, object.w, object.h);
            proposed = proposed.united(b);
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
    if (index < 0) { m_drag = Drag::None; return; }
    if (!m_dragChanged && m_history) {
        pushUndoSnapshot(QStringLiteral("Resize object"), true);
    }
    m_dragChanged = true;
    const qreal oldBottom = objectBounds(index).bottom();
    unindexObject(index, m_dragOldBounds);
    CanvasObject &object = m_canvas.objects[index];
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
    const QRectF newBounds = objectBounds(index);
    m_dragOldBounds = newBounds;
    indexObject(index, newBounds);
    if (newBounds.bottom() > oldBottom) m_contentHeight = qMax(m_contentHeight, newBounds.bottom() + 160);
    update();
    event->accept();
}

void CanvasWidget::mouseReleaseEvent(QMouseEvent *event)
{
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
        if (finished == Drag::MoveObject || finished == Drag::ResizeObject) {
            const bool changed = m_dragChanged;
            m_dragChanged = false;
            if (changed) {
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

void CanvasWidget::keyPressEvent(QKeyEvent *event)
{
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
            const QVector<int> selected = selectionIndices();
            if (selected.isEmpty()) return;
            const QRectF bounds = selectionBounds();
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
