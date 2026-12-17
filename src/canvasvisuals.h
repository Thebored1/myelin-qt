#pragma once

class QPainter;
struct CanvasObject;

// Structured visual objects: every one is painted from its data + recipe at
// any size and remains editable JSON on the canvas. Nothing here rasterizes
// or bakes geometry into the object.
namespace CanvasVisuals {

bool paint(QPainter &painter, const CanvasObject &object);

} // namespace CanvasVisuals
