#pragma once

#include <QJsonObject>
#include <QRectF>

class QPainter;
struct CanvasObject;

// Structured visual objects: every one is painted from its data + recipe at
// any size and remains editable JSON on the canvas. The display list is the
// single calculation layer shared by desktop painting and exported readers:
// geometry, value scaling, colours and label placement are computed once here
// and serialized for the web instead of being recalculated in JavaScript.
namespace CanvasVisuals {

// JSON display list in Canvas world coordinates: {"kind":..., "items":[...]}.
QJsonObject display(const CanvasObject &object);

// Paint a serialized display list (used by the desktop painter and golden
// geometry tests).
void paintDisplay(QPainter &painter, const QJsonObject &display);

bool paint(QPainter &painter, const CanvasObject &object);

} // namespace CanvasVisuals

// Native freehand stroke display list. One deterministic calculation owns
// pressure mapping, width bucketing, path geometry and dot radii; the desktop
// painter and exported web reader both paint this same serialized list.
namespace CanvasStrokes {

// Display list in object-local coordinates (0..w, 0..h):
// {"version":1,"width":w,"height":h,"strokes":[...]}.
QJsonObject display(const CanvasObject &object);

// Paint a serialized display list; when cullRect is non-empty, strokes whose
// local bounds miss it are skipped (tile cache).
void paintDisplay(QPainter &painter, const QJsonObject &display,
                  const QRectF &cullRect = QRectF());

} // namespace CanvasStrokes
