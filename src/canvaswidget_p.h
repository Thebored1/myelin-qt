#pragma once

#include <QtGlobal>

// Shared drawing/camera constants for the CanvasWidget implementation units.
namespace CanvasDetail {
inline constexpr qreal kMinZoom = 0.25;
inline constexpr qreal kMaxZoom = 6.0;
inline constexpr qreal kPageRenderScale = 2.0;
inline constexpr int kMaxPageDimension = 2200;
inline constexpr qreal kHandlePx = 11.0;
inline constexpr qreal kRouteStep = 0.35;
inline constexpr int kHistoryLimit = 64;
} // namespace CanvasDetail
