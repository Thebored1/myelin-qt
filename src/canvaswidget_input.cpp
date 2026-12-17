#include "canvaswidget.h"

#include "theme.h"

#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QFontMetricsF>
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
        const qreal steps = angle.y() / 120.0;
        if (!qFuzzyIsNull(steps)) {
            const QPointF cursor = event->position();
            const QPointF before = viewportToWorld(cursor);
            const qreal nextZoom = qBound<qreal>(kMinZoom, m_zoom * std::pow(1.12, steps), kMaxZoom);
            m_zoom = nextZoom;
            const qreal s = currentScale();
            // Keep the world point under the cursor fixed while zooming.
            m_centerX = before.x() - (cursor.x() - width() / 2.0) / s;
            m_centerY = before.y() - (cursor.y() - height() / 2.0) / s;
            update();
        }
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

void CanvasWidget::mousePressEvent(QMouseEvent *event)
{
    setFocus();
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
        if (hasSelection()) {
            const QRectF bounds = objectBounds(m_selected);
            const QPointF handle = worldToViewport(bounds.bottomRight());
            if (QLineF(handle, m_pressView).length() <= kHandlePx) {
                m_drag = Drag::ResizeObject;
                m_dragStartW = m_canvas.objects.at(m_selected).w;
                m_dragStartH = m_canvas.objects.at(m_selected).h;
                m_dragOldBounds = bounds;
                m_dragObjectStart = QPointF(m_canvas.objects.at(m_selected).x,
                                            m_canvas.objects.at(m_selected).y);
                event->accept();
                return;
            }
        }
        const int hit = hitTestObject(m_pressWorld);
        if (hit >= 0) {
            m_selected = hit;
            m_drag = Drag::MoveObject;
            m_dragOldBounds = objectBounds(hit);
            m_dragObjectStart = QPointF(m_canvas.objects.at(hit).x, m_canvas.objects.at(hit).y);
            emit selectionChanged();
            update();
            event->accept();
            return;
        }
        if (m_selected >= 0) {
            m_selected = -1;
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
    const int index = m_selected;
    const QPointF world = viewportToWorld(pos);
    const qreal oldBottom = objectBounds(index).bottom();
    unindexObject(index, m_dragOldBounds);
    CanvasObject &object = m_canvas.objects[index];
    if (m_drag == Drag::MoveObject) {
        object.x = m_dragObjectStart.x() + (world.x() - m_pressWorld.x());
        object.y = m_dragObjectStart.y() + (world.y() - m_pressWorld.y());
    } else {
        const qreal nextW = qMax<qreal>(40, m_dragStartW + (world.x() - m_pressWorld.x()));
        object.w = nextW;
        if (object.kind == QLatin1String("source")) {
            object.h = qMax<qreal>(30, m_dragStartH + (world.y() - m_pressWorld.y()));
        } else {
            m_textCaches.remove(object.id);
        }
    }
    const QRectF newBounds = objectBounds(index);
    m_dragOldBounds = newBounds;
    indexObject(index, newBounds);
    if (newBounds.bottom() > oldBottom) m_contentHeight = qMax(m_contentHeight, newBounds.bottom() + 160);
    update();
    event->accept();
}

void CanvasWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_drag != Drag::None) {
        const Drag finished = m_drag;
        m_drag = Drag::None;
        if (finished == Drag::MoveObject || finished == Drag::ResizeObject) {
            recomputeContentHeight();
            emit edited();
        }
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void CanvasWidget::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) return;
    const QPointF world = viewportToWorld(event->position());
    if (m_mode == Mode::Edit) {
        const int hit = hitTestObject(world);
        if (hit >= 0) {
            if (m_selected != hit) {
                m_selected = hit;
                emit selectionChanged();
            }
            const CanvasObject &object = m_canvas.objects.at(hit);
            if (object.kind == QLatin1String("source")) {
                emit followSourceRequested(object.sourcePath, object.page, object.sourceRect);
            }
            update();
            event->accept();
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
    if (m_mode == Mode::Edit && hasSelection()) {
        if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            removeSelectedObject();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape) {
            m_selected = -1;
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
            const int index = m_selected;
            const QRectF oldBounds = objectBounds(index);
            unindexObject(index, oldBounds);
            m_canvas.objects[index].x += dx;
            m_canvas.objects[index].y += dy;
            indexObject(index, objectBounds(index));
            recomputeContentHeight();
            emit edited();
            update();
            event->accept();
            return;
        }
    }
    QWidget::keyPressEvent(event);
}
