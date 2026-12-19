#pragma once

#include <QJsonObject>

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
