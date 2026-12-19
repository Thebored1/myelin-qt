#pragma once

// Pinch-to-zoom shared by every zoomable surface (canvas, PDF, Liquid,
// source excursion). Touchpads report a pinch either as a native zoom
// gesture (XInput 2.4 / Wayland / macOS) or as a Ctrl+wheel stream with
// small fractional deltas. Both map to a multiplicative zoom factor here so
// each surface keeps its own clamping and anchoring. O(1) per event.

#include <QEvent>
#include <QNativeGestureEvent>
#include <QWheelEvent>

#include <cmath>

namespace PinchZoom {

// Zoom factor for a native pinch event, or 0 when `event` is not a pinch.
// Each event carries a small scale delta (e.g. +0.02); one event never
// zooms by more than 2x either way.
inline qreal gestureFactor(const QEvent *event)
{
    if (!event || event->type() != QEvent::NativeGesture) return 0;
    const auto *gesture = static_cast<const QNativeGestureEvent *>(event);
    if (gesture->gestureType() != Qt::ZoomNativeGesture) return 0;
    const qreal value = gesture->value();
    if (!std::isfinite(value) || qFuzzyIsNull(value)) return 0;
    return qBound<qreal>(0.5, 1.0 + value, 2.0);
}

// Position (widget coordinates of the receiver) the pinch is centred on.
inline QPointF gesturePosition(const QEvent *event)
{
    return static_cast<const QNativeGestureEvent *>(event)->position();
}

// Fractional wheel steps (120 = one notch). Touchpad pinches synthesised as
// Ctrl+wheel send deltas far below one notch; integer division drops them.
inline qreal wheelSteps(const QWheelEvent *event)
{
    return event->angleDelta().y() / 120.0;
}

// Zoom factor for Ctrl+wheel with `perNotch` per full notch; 1 = no change.
inline qreal wheelFactor(const QWheelEvent *event, qreal perNotch)
{
    return std::pow(perNotch, wheelSteps(event));
}

} // namespace PinchZoom
