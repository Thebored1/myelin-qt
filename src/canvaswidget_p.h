#pragma once

#include "canvasstore.h"

#include <QPointF>
#include <QtGlobal>

// Shared drawing/camera constants for the CanvasWidget implementation units.
namespace CanvasDetail {
inline constexpr qreal kMinZoom = 0.25;
inline constexpr qreal kMaxZoom = 6.0;
inline constexpr qreal kPageRenderScale = 2.0;
inline constexpr int kMaxPageDimension = 2200;
inline constexpr qreal kHandlePx = 11.0;
inline constexpr qreal kRotateHandleGapPx = 26.0;
inline constexpr qreal kRouteStep = 0.35;
inline constexpr int kHistoryLimit = 64;

inline qreal distanceToSegmentSquared(const QPointF &p, const QPointF &a, const QPointF &b)
{
    const QPointF ab = b - a;
    const qreal length2 = ab.x() * ab.x() + ab.y() * ab.y();
    if (length2 <= 0.000001) {
        const QPointF d = p - a;
        return d.x() * d.x() + d.y() * d.y();
    }
    qreal t = ((p.x() - a.x()) * ab.x() + (p.y() - a.y()) * ab.y()) / length2;
    t = qBound<qreal>(0.0, t, 1.0);
    const QPointF closest = a + ab * t;
    const QPointF d = p - closest;
    return d.x() * d.x() + d.y() * d.y();
}

inline QPointF strokeWorldPoint(const QRectF &bounds, const QPointF &normalized)
{
    return QPointF(bounds.x() + normalized.x() * bounds.width(),
                   bounds.y() + normalized.y() * bounds.height());
}

inline bool strokeHitTest(const CanvasObject &object, const CanvasStroke &stroke,
                          const QPointF &world, qreal extraTolerance)
{
    if (stroke.points.isEmpty()) return false;
    const QRectF b = object.bounds();
    const qreal limit = qMax<qreal>(0.5, extraTolerance)
        + qMax<qreal>(0.5, stroke.width) * 0.75;
    const qreal limit2 = limit * limit;
    if (stroke.points.size() == 1) {
        const QPointF p = strokeWorldPoint(b, stroke.points.first());
        const QPointF d = world - p;
        return d.x() * d.x() + d.y() * d.y() <= limit2;
    }
    for (int i = 1; i < stroke.points.size(); ++i) {
        const QPointF a = strokeWorldPoint(b, stroke.points.at(i - 1));
        const QPointF c = strokeWorldPoint(b, stroke.points.at(i));
        if (distanceToSegmentSquared(world, a, c) <= limit2) return true;
    }
    return false;
}

inline bool drawingHitTest(const CanvasObject &object, const QPointF &world,
                           qreal extraTolerance)
{
    if (object.kind != QLatin1String("drawing")) return false;
    for (const CanvasStroke &stroke : object.strokes) {
        if (strokeHitTest(object, stroke, world, extraTolerance)) return true;
    }
    return false;
}

} // namespace CanvasDetail
