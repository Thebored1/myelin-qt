#include "canvaswidget.h"

#include "theme.h"

#include <QFileInfo>
#include <QCryptographicHash>
#include <QFont>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QLineF>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSet>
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

qreal CanvasWidget::cameraScale() const
{
    if (width() <= 0) return 1.0;
    return width() * m_zoom / CanvasWork::kWidth;
}

qreal CanvasWidget::currentScale() const
{
    return qMax<qreal>(0.001, cameraScale());
}

QPointF CanvasWidget::worldToViewport(const QPointF &world) const
{
    const qreal s = currentScale();
    return QPointF((world.x() - m_centerX) * s + width() / 2.0,
                   (world.y() - m_centerY) * s + height() / 2.0);
}

QPointF CanvasWidget::viewportToWorld(const QPointF &view) const
{
    const qreal s = currentScale();
    return QPointF((view.x() - width() / 2.0) / s + m_centerX,
                   (view.y() - height() / 2.0) / s + m_centerY);
}

void CanvasWidget::fitWorldRect(const QRectF &worldRect)
{
    if (worldRect.isEmpty() || width() <= 0 || height() <= 0) return;
    const qreal pad = 20.0;
    const qreal availW = qMax<qreal>(40.0, width() - 2.0 * pad);
    const qreal availH = qMax<qreal>(40.0, height() - 2.0 * pad);
    const qreal desired = qMin(availW / qMax<qreal>(1.0, worldRect.width()),
                               availH / qMax<qreal>(1.0, worldRect.height()));
    const qreal zoom = qBound<qreal>(kMinZoom,
        desired * CanvasWork::kWidth / qMax(1, width()), kMaxZoom);
    m_centerX = worldRect.center().x();
    m_centerY = worldRect.center().y();
    m_zoom = zoom;
    m_cameraSet = true;
    stopCameraAnimation();
    update();
}

QPointF CanvasWidget::viewCenter(const CanvasView &view) const
{
    if (view.fit == QLatin1String("frame") && !view.frame.isEmpty()) return view.frame.center();
    return QPointF(view.centerX, view.centerY);
}

qreal CanvasWidget::effectiveViewZoom(const CanvasView &view) const
{
    if (view.fit == QLatin1String("frame") && !view.frame.isEmpty()
        && view.frame.width() > 0 && view.frame.height() > 0 && width() > 0 && height() > 0) {
        const qreal fitScale = qMin(width() / view.frame.width(),
                                    height() / view.frame.height());
        return qBound<qreal>(kMinZoom,
            fitScale * CanvasWork::kWidth / qMax(1, width()), kMaxZoom);
    }
    return view.zoom;
}

QRectF CanvasWidget::currentVisibleWorldRect() const
{
    if (width() <= 0 || height() <= 0) return {};
    return QRectF(viewportToWorld(QPointF(0, 0)),
                  viewportToWorld(QPointF(width(), height()))).normalized();
}

QString CanvasWidget::computeViewFrameSignature(const CanvasView &view)
{
    QStringList lines;
    auto contentHash = [](const QJsonObject &object) {
        return QString::fromLatin1(QCryptographicHash::hash(
            QJsonDocument(object).toJson(QJsonDocument::Compact),
            QCryptographicHash::Sha256).toHex());
    };
    auto frameObject = [](const CanvasObject &object) {
        QJsonObject f{
            {QStringLiteral("id"), object.id},
            {QStringLiteral("kind"), object.kind},
            {QStringLiteral("x"), object.x}, {QStringLiteral("y"), object.y},
            {QStringLiteral("w"), object.w}, {QStringLiteral("h"), object.h},
        };
        if (object.kind == QLatin1String("source")) {
            f.insert(QStringLiteral("source_id"), object.sourceId);
            f.insert(QStringLiteral("source_revision"), object.sourceRevision);
            f.insert(QStringLiteral("source_sha256"),
                     QString::fromLatin1(object.sourceSha256.toHex()));
        }
        return f;
    };
    if (!view.targetIds.isEmpty()) {
        for (const QString &id : view.targetIds) {
            const int index = objectIndexForId(id);
            if (index < 0) {
                lines.append(id + QStringLiteral("=missing"));
                continue;
            }
            lines.append(id + QLatin1Char('=') + contentHash(frameObject(m_canvas.objects.at(index))));
        }
    } else if (!view.frame.isEmpty()) {
        for (int i = 0; i < m_canvas.objects.size(); ++i) {
            if (!objectBounds(i).intersects(view.frame)) continue;
            const CanvasObject &object = m_canvas.objects.at(i);
            lines.append(object.id + QLatin1Char('=') + contentHash(frameObject(object)));
        }
    } else {
        return {};
    }
    std::sort(lines.begin(), lines.end());
    return QString::fromLatin1(QCryptographicHash::hash(
        lines.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256).toHex());
}

QString CanvasWidget::computeViewContentSignature(const CanvasView &view)
{
    QStringList lines;
    QSet<QString> scopeIds;
    auto contentHash = [](const QJsonObject &object) {
        return QString::fromLatin1(QCryptographicHash::hash(
            QJsonDocument(object).toJson(QJsonDocument::Compact),
            QCryptographicHash::Sha256).toHex());
    };
    auto sceneObject = [](const CanvasObject &object) {
        QJsonObject json = object.toJson();
        // Geometry and source-revision identity belong to the frame signature.
        for (const char *key : {"x", "y", "w", "h", "source_path", "source_sha256",
                                "source_id", "source_revision", "source_kind"}) {
            json.remove(QLatin1String(key));
        }
        return json;
    };
    if (!view.targetIds.isEmpty()) {
        for (const QString &id : view.targetIds) {
            const int index = objectIndexForId(id);
            if (index < 0) {
                lines.append(id + QStringLiteral("=missing"));
                continue;
            }
            scopeIds.insert(id);
            lines.append(id + QLatin1Char('=') + contentHash(sceneObject(m_canvas.objects.at(index))));
        }
    } else if (!view.frame.isEmpty()) {
        for (int i = 0; i < m_canvas.objects.size(); ++i) {
            if (!objectBounds(i).intersects(view.frame)) continue;
            const QString id = m_canvas.objects.at(i).id;
            scopeIds.insert(id);
            lines.append(id + QLatin1Char('=') + contentHash(sceneObject(m_canvas.objects.at(i))));
        }
    } else {
        return {};
    }
    for (const CanvasLink &link : m_canvas.links) {
        if (!scopeIds.contains(link.fromId) || !scopeIds.contains(link.toId)) continue;
        lines.append(QStringLiteral("link:") + link.id + QLatin1Char('=')
                     + contentHash(link.toJson()));
    }
    for (const CanvasGroup &group : m_canvas.groups) {
        bool touches = false;
        for (const QString &id : group.objectIds) {
            if (scopeIds.contains(id)) { touches = true; break; }
        }
        if (touches) {
            lines.append(QStringLiteral("group:") + group.id + QLatin1Char('=')
                         + contentHash(group.toJson()));
        }
    }
    std::sort(lines.begin(), lines.end());
    return QString::fromLatin1(QCryptographicHash::hash(
        lines.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256).toHex());
}

void CanvasWidget::populateViewIntent(CanvasView &view)
{
    view.frame = currentVisibleWorldRect();
    view.referenceAspect = height() > 0 ? width() / qreal(height()) : 0.0;
    view.fit = view.frame.isEmpty() ? QStringLiteral("width") : QStringLiteral("frame");
    view.targetIds.clear();
    for (int index : selectionIndices()) {
        if (index >= 0 && index < m_canvas.objects.size()) {
            view.targetIds.append(m_canvas.objects.at(index).id);
        }
    }
    view.frameSignature = computeViewFrameSignature(view);
    view.sceneSignature = computeViewContentSignature(view);
    view.frameBroken = false;
    view.sceneChanged = false;
    view.stale = false;
    view.staleReason.clear();
}

void CanvasWidget::refreshViewStaleness()
{
    bool changed = false;
    for (CanvasView &view : m_canvas.views) {
        if (view.frameSignature.isEmpty() && view.sceneSignature.isEmpty()) continue; // legacy
        const QString frameSig = computeViewFrameSignature(view);
        const QString contentSig = computeViewContentSignature(view);
        const bool frameBroken = !view.frameSignature.isEmpty()
            && frameSig != view.frameSignature;
        const bool sceneChanged = !view.sceneSignature.isEmpty()
            && contentSig != view.sceneSignature;
        const bool stale = frameBroken || sceneChanged;
        QString reason;
        if (frameBroken) {
            reason = tr("Target objects moved, resized or disappeared, or the Source revision changed. "
                        "Reframe the view before publishing.");
        } else if (sceneChanged) {
            reason = tr("Scene content (text, colour, crop or visual data/recipe) changed. "
                        "The camera is retained; acknowledge the change or reframe.");
        }
        if (frameBroken != view.frameBroken || sceneChanged != view.sceneChanged
            || stale != view.stale || reason != view.staleReason) {
            view.frameBroken = frameBroken;
            view.sceneChanged = sceneChanged;
            view.stale = stale;
            view.staleReason = reason;
            changed = true;
        }
    }
    if (changed) emit viewsChanged();
}

void CanvasWidget::resetCamera()
{
    if (width() <= 0) return;
    m_cameraSet = true;
    m_zoom = 1.0;
    m_centerX = CanvasWork::kWidth / 2;
    const qreal s = currentScale();
    const qreal visibleHeight = height() / qMax<qreal>(0.001, s);
    m_centerY = visibleHeight / 2.0; // top of the canvas at the top of the viewport
    update();
}

void CanvasWidget::setCamera(qreal centerX, qreal centerY, qreal zoom)
{
    m_centerX = centerX;
    m_centerY = centerY;
    m_zoom = qBound<qreal>(kMinZoom, zoom, kMaxZoom);
    m_cameraSet = true;
    update();
}

void CanvasWidget::startCameraAnimation(const QPointF &center, qreal zoom, int durationMs)
{
    if (durationMs <= 0) {
        stopCameraAnimation();
        setCamera(center.x(), center.y(), zoom);
        return;
    }
    m_animating = true;
    m_animDuration = durationMs;
    m_animFromX = m_centerX;
    m_animFromY = m_centerY;
    m_animFromZoom = m_zoom;
    m_animToX = center.x();
    m_animToY = center.y();
    m_animToZoom = qBound<qreal>(kMinZoom, zoom, kMaxZoom);
    m_animClock.restart();
    if (!m_animTimer->isActive()) m_animTimer->start();
}

void CanvasWidget::stopCameraAnimation()
{
    if (m_animTimer) m_animTimer->stop();
    m_animating = false;
}

void CanvasWidget::tickCameraAnimation()
{
    if (!m_animating) {
        m_animTimer->stop();
        return;
    }
    const qreal t = m_animDuration > 0
        ? qBound<qreal>(0.0, qreal(m_animClock.elapsed()) / m_animDuration, 1.0)
        : 1.0;
    const qreal e = t * t * (3.0 - 2.0 * t);
    m_centerX = m_animFromX + (m_animToX - m_animFromX) * e;
    m_centerY = m_animFromY + (m_animToY - m_animFromY) * e;
    m_zoom = qBound<qreal>(kMinZoom,
        std::exp(std::log(m_animFromZoom) + (std::log(m_animToZoom) - std::log(m_animFromZoom)) * e),
        kMaxZoom);
    if (t >= 1.0) {
        m_centerX = m_animToX;
        m_centerY = m_animToY;
        m_zoom = m_animToZoom;
        m_animating = false;
        m_animTimer->stop();
    }
    update();
}

void CanvasWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (!m_cameraSet && width() > 0) resetCamera();
    update();
}


void CanvasWidget::setExploring(bool exploring)
{
    if (m_mode != Mode::Read) exploring = false;
    if (m_exploring == exploring) return;
    m_exploring = exploring;
    emit exploringChanged(m_exploring);
    update();
}

void CanvasWidget::pauseRoute()
{
    if (m_mode != Mode::Read) return;
    setExploring(true);
}

void CanvasWidget::addView()
{
    pushUndoSnapshot(QStringLiteral("Add view"));
    CanvasView view;
    view.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    view.centerX = m_centerX;
    view.centerY = m_centerY;
    view.zoom = m_zoom;
    populateViewIntent(view);
    m_canvas.views.append(view);
    m_routePos = m_canvas.views.size() - 1;
    m_focusedLinkObject.clear();
    setExploring(false);
    recomputeContentHeight();
    emit viewsChanged();
    emit edited();
    emit statusMessage(tr("Recorded view %1").arg(m_canvas.views.size()));
    update();
}

void CanvasWidget::removeView(int index)
{
    if (index < 0 || index >= m_canvas.views.size()) return;
    pushUndoSnapshot(QStringLiteral("Remove view"));
    m_canvas.views.removeAt(index);
    m_routePos = m_canvas.views.isEmpty() ? 0
        : qBound<qreal>(0, m_routePos, qreal(m_canvas.views.size() - 1));
    if (m_mode == Mode::Read && !m_exploring && !m_canvas.views.isEmpty()) applyRouteCamera();
    emit viewsChanged();
    emit edited();
    update();
}

void CanvasWidget::moveView(int from, int to)
{
    if (from < 0 || from >= m_canvas.views.size()) return;
    to = qBound(0, to, int(m_canvas.views.size()) - 1);
    if (from == to) return;
    pushUndoSnapshot(QStringLiteral("Move view"));
    m_canvas.views.move(from, to);
    if (m_mode == Mode::Read && !m_exploring && !m_canvas.views.isEmpty()) applyRouteCamera();
    emit viewsChanged();
    emit edited();
    update();
}

bool CanvasWidget::renameView(int index, const QString &name)
{
    if (index < 0 || index >= m_canvas.views.size()) return false;
    const QString clean = name.simplified();
    if (m_canvas.views.at(index).name == clean) return false;
    pushUndoSnapshot(QStringLiteral("Rename view"));
    m_canvas.views[index].name = clean;
    emit viewsChanged();
    emit edited();
    update(); // the Read HUD shows the name
    return true;
}

bool CanvasWidget::reframeView(int index)
{
    if (index < 0 || index >= m_canvas.views.size()) return false;
    stopCameraAnimation(); // record where the camera is now, not mid-flight
    CanvasView updated = m_canvas.views.at(index);
    updated.centerX = m_centerX;
    updated.centerY = m_centerY;
    updated.zoom = m_zoom;
    populateViewIntent(updated);
    const CanvasView &old = m_canvas.views.at(index);
    if (updated.name == old.name && updated.frame == old.frame
        && updated.targetIds == old.targetIds
        && updated.frameSignature == old.frameSignature
        && updated.sceneSignature == old.sceneSignature
        && qAbs(updated.centerX - old.centerX) < 1e-6
        && qAbs(updated.centerY - old.centerY) < 1e-6
        && qAbs(updated.zoom - old.zoom) < 1e-9 && !old.stale) {
        return false;
    }
    pushUndoSnapshot(QStringLiteral("Reframe view"));
    m_canvas.views[index] = updated;
    recomputeContentHeight();
    emit viewsChanged();
    emit edited();
    emit statusMessage(tr("Updated view %1 to the current camera").arg(index + 1));
    update();
    return true;
}

bool CanvasWidget::acknowledgeViewScene(int index)
{
    if (index < 0 || index >= m_canvas.views.size()) return false;
    CanvasView &view = m_canvas.views[index];
    if (view.frameBroken) return false; // framing must be repaired first
    const QString contentSig = computeViewContentSignature(view);
    if (contentSig == view.sceneSignature && !view.sceneChanged) return false;
    pushUndoSnapshot(QStringLiteral("Acknowledge view content"));
    view.sceneSignature = contentSig;
    view.sceneChanged = false;
    view.stale = view.frameBroken;
    view.staleReason = view.frameBroken
        ? tr("Target objects moved, resized or disappeared, or the Source revision changed.")
        : QString();
    emit viewsChanged();
    emit edited();
    emit statusMessage(tr("Acknowledged content changes for view %1; camera retained").arg(index + 1));
    update();
    return true;
}

int CanvasWidget::currentRouteView() const
{
    if (m_canvas.views.isEmpty()) return -1;
    return qBound(0, qRound(m_routePos), int(m_canvas.views.size()) - 1);
}

void CanvasWidget::notifyRouteView()
{
    const int index = currentRouteView();
    if (index == m_lastRouteView) return;
    m_lastRouteView = index;
    emit routeViewChanged(index);
}

void CanvasWidget::goToView(int index, bool animate)
{
    if (index < 0 || index >= m_canvas.views.size()) return;
    stopCameraAnimation();
    m_routePos = index;
    notifyRouteView();
    const bool wasExploring = m_exploring;
    m_exploring = false;
    m_focusedLinkObject.clear();
    if (wasExploring) emit exploringChanged(false);
    const CanvasView &view = m_canvas.views.at(index);
    const QPointF center = viewCenter(view);
    const qreal zoom = effectiveViewZoom(view);
    if (animate) {
        startCameraAnimation(center, zoom);
    } else {
        setCamera(center.x(), center.y(), zoom);
    }
    update();
}

void CanvasWidget::overview()
{
    const qreal h = qMax<qreal>(1, contentHeight());
    const qreal padding = 36;
    const qreal cropW = qMax<qreal>(100, width() - padding * 2);
    const qreal cropH = qMax<qreal>(100, height() - padding * 2);
    const qreal scale = qMin(cropW / CanvasWork::kWidth, cropH / h);
    const qreal zoom = qBound<qreal>(kMinZoom, scale * CanvasWork::kWidth / qMax(1, width()), kMaxZoom);
    if (m_mode == Mode::Read) {
        m_focusedLinkObject.clear();
        setExploring(true);
    }
    startCameraAnimation(QPointF(CanvasWork::kWidth / 2, h / 2), zoom);
    emit statusMessage(tr("Canvas overview"));
}

void CanvasWidget::resumeRoute()
{
    if (m_mode != Mode::Read) return;
    const bool wasExploring = m_exploring;
    m_exploring = false;
    m_focusedLinkObject.clear();
    if (wasExploring) emit exploringChanged(false);
    if (m_canvas.views.isEmpty()) {
        resetCamera();
        return;
    }
    const int index = qBound(0, qRound(m_routePos), int(m_canvas.views.size()) - 1);
    m_routePos = index;
    notifyRouteView();
    const CanvasView &view = m_canvas.views.at(index);
    startCameraAnimation(viewCenter(view), effectiveViewZoom(view));
    update();
}

void CanvasWidget::applyRouteCamera()
{
    if (m_canvas.views.isEmpty()) return;
    const int n = int(m_canvas.views.size());
    const qreal pos = qBound<qreal>(0, m_routePos, qreal(n - 1));
    const int i = qMin(int(std::floor(pos)), n - 1);
    const int j = qMin(i + 1, n - 1);
    const qreal f = pos - i;
    const CanvasView &a = m_canvas.views.at(i);
    const CanvasView &b = m_canvas.views.at(j);
    const QPointF ca = viewCenter(a);
    const QPointF cb = viewCenter(b);
    const qreal za = effectiveViewZoom(a);
    const qreal zb = effectiveViewZoom(b);
    m_centerX = ca.x() + (cb.x() - ca.x()) * f;
    m_centerY = ca.y() + (cb.y() - ca.y()) * f;
    m_zoom = qBound<qreal>(kMinZoom,
        std::exp(std::log(za) + (std::log(zb) - std::log(za)) * f), kMaxZoom);
    m_cameraSet = true;
    update();
}

void CanvasWidget::setRoutePosition(qreal position)
{
    const qreal maxPos = m_canvas.views.isEmpty() ? 0 : qreal(m_canvas.views.size() - 1);
    m_routePos = qBound<qreal>(0, position, maxPos);
    notifyRouteView();
    stopCameraAnimation();
    if (m_mode == Mode::Read) {
        const bool wasExploring = m_exploring;
        m_exploring = false;
        m_focusedLinkObject.clear();
        if (wasExploring) emit exploringChanged(false);
        applyRouteCamera();
    }
    update();
}

