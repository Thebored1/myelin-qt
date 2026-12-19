#pragma once

#include "canvasstore.h"

#include <QPointF>
#include <QSize>

// Pure Canvas route evaluation (no widgets or caches): intended frame/scene
// signatures, derived stale diagnostics, and viewport-aware camera fitting.
// Derived warnings are computed from persisted intent/signatures; they are
// never stored as authoritative Work data.
namespace CanvasRoute {

struct Status
{
    bool frameBroken = false;
    bool sceneChanged = false;
    QString reason;
    bool stale() const { return frameBroken || sceneChanged; }
};

struct Camera
{
    QPointF center;
    qreal zoom = 1.0;
};

QString frameSignature(const CanvasWork &work, const CanvasView &view);
QString contentSignature(const CanvasWork &work, const CanvasView &view);
Status evaluate(const CanvasWork &work, const CanvasView &view);
Camera effectiveCamera(const CanvasView &view, const QSize &viewport);

} // namespace CanvasRoute
