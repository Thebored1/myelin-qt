#include "canvaswidget.h"

#include "canvasvisuals.h"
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

namespace {

QColor colorOr(const QString &value, const QColor &fallback)
{
    if (value.isEmpty()) return fallback;
    const QColor c(value);
    return c.isValid() ? Theme::shown(c) : fallback;
}

QImage grayscaleCopy(const QImage &image)
{
    return image.convertToFormat(QImage::Format_Grayscale8).convertToFormat(QImage::Format_RGB32);
}

QPainterPath objectMaskPath(const CanvasObject &object)
{
    QPainterPath path;
    if (object.mask == QLatin1String("none") || object.mask.isEmpty()) return path;
    const QRectF b = object.bounds();
    if (object.mask == QLatin1String("rect") || object.mask == QLatin1String("ellipse")) {
        const QRectF r = QRectF(b.x() + object.maskRect.x() * b.width(),
                                b.y() + object.maskRect.y() * b.height(),
                                object.maskRect.width() * b.width(),
                                object.maskRect.height() * b.height());
        if (object.mask == QLatin1String("ellipse")) path.addEllipse(r);
        else path.addRect(r);
    } else if (object.mask == QLatin1String("polygon") && object.maskPolygon.size() >= 3) {
        QPolygonF polygon;
        for (const QPointF &p : object.maskPolygon) {
            polygon << QPointF(b.x() + p.x() * b.width(), b.y() + p.y() * b.height());
        }
        path.addPolygon(polygon);
        path.closeSubpath();
    }
    return path;
}

void drawVectorArrow(QPainter &painter, const QPointF &from, const QPointF &to)
{
    const QPointF d = to - from;
    const qreal len = std::hypot(d.x(), d.y());
    if (len < 0.1) return;
    const QPointF u(d.x() / len, d.y() / len);
    const QPointF n(-u.y(), u.x());
    const qreal size = qMin<qreal>(14.0, len * 0.3);
    const QPointF base = to - u * size;
    const QPen pen = painter.pen();
    painter.setPen(Qt::NoPen);
    painter.setBrush(pen.color());
    painter.drawPolygon(QPolygonF{to, base + n * (size * 0.45), base - n * (size * 0.45)});
}

// Objects paint upright; the painter turns about the object's centre.
void turnPainter(QPainter &painter, const CanvasObject &object)
{
    if (!object.isRotated()) return;
    const QPointF pivot = object.pivot();
    painter.translate(pivot);
    painter.rotate(object.rotation);
    painter.translate(-pivot);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform
                           | QPainter::TextAntialiasing);
}

QPointF normalizedPoint(const QRectF &b, const QPointF &p)
{
    return QPointF(b.x() + p.x() * b.width(), b.y() + p.y() * b.height());
}

} // namespace

void CanvasWidget::paintCalloutBadge(QPainter &painter, const QRectF &bounds, int number) const
{
    if (number <= 0) return;
    const qreal radius = qMin<qreal>(13, bounds.height() / 2);
    const QPointF center(bounds.left() + radius, bounds.center().y());
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(Theme::Ink, 1.2));
    painter.setBrush(Theme::AccentInk);
    painter.drawEllipse(center, radius, radius);
    QFont font(Theme::InterfaceFamily);
    font.setPixelSize(qMax(8, qRound(radius * 1.15)));
    font.setBold(true);
    painter.setFont(font);
    painter.setPen(Theme::Ink);
    painter.drawText(QRectF(center.x() - radius, center.y() - radius, radius * 2, radius * 2),
                     Qt::AlignCenter, QString::number(number));
    painter.restore();
}

void CanvasWidget::paintTextObject(QPainter &painter, const CanvasObject &object)
{
    const TextCache &cache = ensureTextCache(object);
    if (!cache.layout) return;
    const bool callout = object.callout > 0;
    const qreal offset = callout ? 30 : 0;
    painter.save();
    painter.setPen(colorOr(object.textColor, Theme::Text));
    if (callout) {
        paintCalloutBadge(painter, QRectF(object.x, object.y,
                                          qMin<qreal>(26, object.w),
                                          qMin<qreal>(26, qMax<qreal>(object.h, cache.height))),
                          object.callout);
    }
    cache.layout->draw(&painter, QPointF(object.x + offset, object.y));
    painter.restore();
}

void CanvasWidget::paintShapeObject(QPainter &painter, const CanvasObject &object)
{
    const QRectF b = object.bounds();
    const QColor fill = object.fill.isEmpty() ? QColor(Qt::transparent) : colorOr(object.fill, Qt::transparent);
    const QColor stroke = object.stroke.isEmpty() ? QColor(Qt::transparent) : colorOr(object.stroke, Theme::AccentInk);
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(fill.alpha() > 0 ? QBrush(fill) : QBrush(Qt::NoBrush));
    painter.setPen(stroke.alpha() > 0 ? QPen(stroke, object.strokeWidth, Qt::SolidLine,
                                             Qt::RoundCap, Qt::RoundJoin)
                                      : QPen(Qt::NoPen));
    if (object.shape == QLatin1String("rect") || object.shape == QLatin1String("frame")) {
        painter.drawRect(b);
    } else if (object.shape == QLatin1String("ellipse")) {
        painter.drawEllipse(b);
    } else if (object.shape == QLatin1String("polygon")) {
        QPolygonF polygon;
        const QVector<QPointF> points = object.points.size() >= 3
            ? object.points : QVector<QPointF>{{0.5, 0.02}, {0.98, 0.4}, {0.8, 0.98},
                                                {0.2, 0.98}, {0.02, 0.4}};
        for (const QPointF &p : points) polygon << normalizedPoint(b, p);
        painter.drawPolygon(polygon);
    } else if (object.shape == QLatin1String("line") || object.shape == QLatin1String("arrow")) {
        QVector<QPointF> points = object.points;
        if (points.size() < 2) points = {QPointF(0, 0.5), QPointF(1, 0.5)};
        QPolygonF line;
        for (const QPointF &p : points) line << normalizedPoint(b, p);
        painter.drawPolyline(line);
        if (object.shape == QLatin1String("arrow") && line.size() >= 2) {
            drawVectorArrow(painter, line.at(line.size() - 2), line.constLast());
        }
    }
    painter.restore();
}

void CanvasWidget::paintConnectorObject(QPainter &painter, const CanvasObject &object)
{
    QPointF from, to;
    if (!connectorEndpoints(object, &from, &to)) return;
    const QColor stroke = object.stroke.isEmpty() ? Theme::AccentInk
                                                   : colorOr(object.stroke, Theme::AccentInk);
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(stroke, qMax<qreal>(0.5, object.strokeWidth),
                        object.shape == QLatin1String("connector") ? Qt::SolidLine : Qt::DashLine));
    painter.drawLine(from, to);
    drawVectorArrow(painter, from, to);
    painter.restore();
}

void CanvasWidget::clearVisualCache(const QString &id)
{
    if (id.isEmpty()) m_visualCache.clear();
    else m_visualCache.remove(id);
}

void CanvasWidget::paintVisualObject(QPainter &painter, const CanvasObject &object)
{
    if (object.w <= 1 || object.h <= 1) return;
    const qreal scale = qBound<qreal>(0.5, currentScale() * devicePixelRatioF(), 4.0);
    VisualCacheEntry &entry = m_visualCache[object.id];
    if (entry.image.isNull() || entry.visualKind != object.visualKind
        || !qFuzzyCompare(entry.w, object.w) || !qFuzzyCompare(entry.h, object.h)
        || !qFuzzyCompare(entry.scale, scale)) {
        const int pw = qMax(1, qCeil(object.w * scale));
        const int ph = qMax(1, qCeil(object.h * scale));
        QImage image(pw, ph, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter cachePainter(&image);
        cachePainter.scale(scale, scale);
        CanvasObject local = object;
        local.x = 0;
        local.y = 0;
        CanvasVisuals::paint(cachePainter, local);
        cachePainter.end();
        entry.visualKind = object.visualKind;
        entry.w = object.w;
        entry.h = object.h;
        entry.scale = scale;
        entry.image = std::move(image);
        if (m_visualCache.size() > 128) {
            // Bound memory if a canvas has many distinct visuals.
            QString oldest;
            for (auto it = m_visualCache.cbegin(); it != m_visualCache.cend(); ++it) {
                if (it.key() != object.id) { oldest = it.key(); break; }
            }
            if (!oldest.isEmpty()) m_visualCache.remove(oldest);
        }
    }
    painter.drawImage(QRectF(object.x, object.y, object.w, object.h), entry.image);
}

namespace {

constexpr qreal kDrawingTileSize = 256.0;
constexpr qint64 kDrawingTileBudget = 64 * 1024 * 1024;

qreal drawingRenderScale(qreal required)
{
    // Geometric 1.5x buckets: every tile is rendered at or above the required
    // device resolution, while continuous zoom re-renders only occasionally
    // instead of on every frame.
    qreal scale = 0.75;
    while (scale + 0.001 < required) scale *= 1.5;
    return scale;
}

quint64 drawingTileKey(int split, int tx, int ty)
{
    return (quint64(quint32(split) & 0xFFu) << 56)
        | (quint64(quint32(tx) & 0xFFFFFFu) << 28)
        | quint64(quint32(ty) & 0xFFFFFFu);
}

qint64 imageCacheBytes(const QImage &image)
{
    return image.isNull() ? 0 : qint64(image.width()) * image.height() * 4;
}

} // namespace

void CanvasWidget::paintDrawingObject(QPainter &painter, const CanvasObject &object)
{
    if (object.strokes.isEmpty()) return;
    if (object.w <= 1 || object.h <= 1) return;
    int pointCount = 0;
    for (const CanvasStroke &stroke : object.strokes) pointCount += int(stroke.points.size());
    const CanvasStroke &first = object.strokes.first();
    const CanvasStroke &last = object.strokes.last();
    const QPointF firstPoint = first.points.isEmpty() ? QPointF() : first.points.first();
    const QPointF lastPoint = last.points.isEmpty() ? QPointF() : last.points.last();
    VisualCacheEntry &entry = m_visualCache[object.id];
    const bool metadataValid = entry.visualKind == QLatin1String("drawing-native")
        && entry.drawingDisplay.value(QStringLiteral("version")).toInt() == 1
        && qFuzzyCompare(entry.w, object.w) && qFuzzyCompare(entry.h, object.h)
        && entry.strokeCount == object.strokes.size()
        && entry.pointCount == pointCount
        && entry.firstColor == first.color && entry.firstWidth == first.width
        && entry.firstOpacity == first.opacity
        && entry.firstPoint == firstPoint && entry.lastPoint == lastPoint;
    if (!metadataValid) {
        // One shared deterministic display list owns pressure geometry; both
        // this desktop renderer and the exported reader paint this payload.
        entry.visualKind = QStringLiteral("drawing-native");
        entry.w = object.w;
        entry.h = object.h;
        entry.image = QImage();
        entry.scale = 0;
        entry.strokeCount = int(object.strokes.size());
        entry.pointCount = pointCount;
        entry.firstColor = first.color;
        entry.firstWidth = first.width;
        entry.firstOpacity = first.opacity;
        entry.firstPoint = firstPoint;
        entry.lastPoint = lastPoint;
        entry.drawingDisplay = CanvasStrokes::display(object);
        entry.drawingTiles.clear();
        entry.drawingTileBytes = 0;
    }

    const QRectF visibleWorld = currentVisibleWorldRect();
    if (visibleWorld.isEmpty()) return;
    const QRectF objectLocal(0, 0, object.w, object.h);
    const QRectF localVisible = object.localRect(visibleWorld)
                                    .translated(-object.x, -object.y).intersected(objectLocal);
    if (localVisible.width() <= 0 || localVisible.height() <= 0) return;

    const qreal requiredScale = qMax<qreal>(0.1, currentScale() * devicePixelRatioF());
    const qreal renderScale = drawingRenderScale(requiredScale);
    // Keep tile bitmaps near 1k pixels at any zoom: close inspection gets
    // real device-resolution tiles, never a capped/blurred whole-board image.
    const int split = qMax(1, int(std::ceil(renderScale / 4.0)));
    const qreal tileWorld = kDrawingTileSize / split;

    const int tx0 = int(std::floor(localVisible.left() / tileWorld));
    const int ty0 = int(std::floor(localVisible.top() / tileWorld));
    const int tx1 = int(std::floor(qMin<qreal>(object.w - 0.0001,
                                               localVisible.right() - 0.0001) / tileWorld));
    const int ty1 = int(std::floor(qMin<qreal>(object.h - 0.0001,
                                               localVisible.bottom() - 0.0001) / tileWorld));
    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    for (int ty = ty0; ty <= ty1; ++ty) {
        for (int tx = tx0; tx <= tx1; ++tx) {
            const QRectF tileRect(tx * tileWorld, ty * tileWorld,
                                  qMin(tileWorld, object.w - tx * tileWorld),
                                  qMin(tileWorld, object.h - ty * tileWorld));
            if (tileRect.width() <= 0 || tileRect.height() <= 0) continue;
            const quint64 key = drawingTileKey(split, tx, ty);
            DrawingTile &tile = entry.drawingTiles[key];
            if (tile.image.isNull() || tile.scale + 0.01 < requiredScale) {
                if (!tile.image.isNull()) entry.drawingTileBytes -= imageCacheBytes(tile.image);
                const int pw = qMax(1, qCeil(tileRect.width() * renderScale));
                const int ph = qMax(1, qCeil(tileRect.height() * renderScale));
                QImage image(pw, ph, QImage::Format_ARGB32_Premultiplied);
                image.fill(Qt::transparent);
                QPainter cachePainter(&image);
                cachePainter.scale(renderScale, renderScale);
                cachePainter.translate(-tileRect.x(), -tileRect.y());
                CanvasStrokes::paintDisplay(cachePainter, entry.drawingDisplay, tileRect);
                cachePainter.end();
                tile.image = std::move(image);
                tile.scale = renderScale;
                entry.drawingTileBytes += imageCacheBytes(tile.image);
            }
            tile.lastUsed = ++m_drawingCacheTick;
            painter.drawImage(QRectF(object.x + tileRect.x(), object.y + tileRect.y(),
                                     tileRect.width(), tileRect.height()), tile.image);
        }
    }
    while (entry.drawingTileBytes > kDrawingTileBudget && entry.drawingTiles.size() > 1) {
        auto oldest = entry.drawingTiles.end();
        for (auto it = entry.drawingTiles.begin(); it != entry.drawingTiles.end(); ++it) {
            if (oldest == entry.drawingTiles.end() || it.value().lastUsed < oldest.value().lastUsed) {
                oldest = it;
            }
        }
        if (oldest == entry.drawingTiles.end()) break;
        entry.drawingTileBytes -= imageCacheBytes(oldest.value().image);
        entry.drawingTiles.erase(oldest);
    }
    painter.restore();
}

void CanvasWidget::paintDraftStroke(QPainter &painter)
{
    if (m_draftStrokePoints.isEmpty()) return;
    // Preview is painted from the same canonical display calculation as the
    // finalized stroke, so pressure buckets, clamps and geometry cannot change
    // when the pen lifts.
    const CanvasObject preview = draftPreviewObject();
    if (preview.id.isEmpty()) return;
    const QJsonObject display = CanvasStrokes::display(preview);
    painter.save();
    const int target = objectIndexForId(m_drawTargetId);
    if (target >= 0) turnPainter(painter, m_canvas.objects.at(target));
    painter.translate(preview.x, preview.y);
    CanvasStrokes::paintDisplay(painter, display);
    painter.restore();
}

void CanvasWidget::paintSourceObject(QPainter &painter, const CanvasObject &object)
{
    const QRectF target(object.x, object.y, object.w, object.h);
    const qreal s = currentScale();
    const bool image = isImageSource(object.sourcePath);
    const bool pdf = isPdfSource(object.sourcePath);
    painter.save();
    painter.setPen(Qt::NoPen);
    painter.setBrush(image || pdf ? QColor(250, 250, 248) : Theme::Raised);
    painter.drawRect(target);

    if (image) {
        const QImage *img = ensureImage(object.sourcePath);
        if (img && !img->isNull()) {
            const QImage *shown = img;
            if (object.grayscale) {
                auto gray = m_grayImages.constFind(object.sourcePath);
                if (gray == m_grayImages.cend()) {
                    gray = m_grayImages.insert(object.sourcePath, grayscaleCopy(*img));
                }
                shown = &gray.value();
            }
            const QRectF whole(QPointF(0, 0), QSizeF(img->size()));
            const QRectF crop = object.sourceRect.isEmpty() ? whole : object.sourceRect;
            painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
            painter.setClipRect(target, Qt::IntersectClip);
            painter.drawImage(target, *shown, crop);
        } else {
            QFont font(Theme::InterfaceFamily);
            font.setPixelSize(16);
            painter.setFont(font);
            painter.setPen(Theme::TextMuted);
            painter.drawText(target, Qt::AlignCenter, tr("Image unavailable"));
        }
    } else if (pdf) {
        ensureSourceDoc(object.sourcePath);
        auto docIt = m_docs.constFind(object.sourcePath);
        bool drawn = false;
        if (docIt != m_docs.cend() && docIt.value().document
            && docIt.value().document->status() == QPdfDocument::Status::Ready) {
            QPdfDocument *document = docIt.value().document;
            const int page = qBound(0, object.page, qMax(0, document->pageCount() - 1));
            const QSizeF points = document->pagePointSize(page);
            if (!points.isEmpty()) {
                const QRectF crop = object.sourceRect.isEmpty()
                    ? QRectF(QPointF(0, 0), points) : object.sourceRect;
                const QString key = pageKey(object.sourcePath, page);
                auto imageIt = m_pageImages.constFind(key);
                if (imageIt != m_pageImages.cend() && !imageIt.value().isNull()) {
                    const QImage &pageImage = imageIt.value();
                    const QImage *shown = &pageImage;
                    if (object.grayscale) {
                        auto gray = m_grayPageImages.constFind(key);
                        if (gray == m_grayPageImages.cend()) {
                            gray = m_grayPageImages.insert(key, grayscaleCopy(pageImage));
                        }
                        shown = &gray.value();
                    }
                    const QRectF src(crop.x() * shown->width() / points.width(),
                                     crop.y() * shown->height() / points.height(),
                                     crop.width() * shown->width() / points.width(),
                                     crop.height() * shown->height() / points.height());
                    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
                    painter.setClipRect(target, Qt::IntersectClip);
                    painter.drawImage(target, *shown, src);
                    drawn = true;
                } else {
                    requestPageImage(object.sourcePath, page);
                }
            }
        }
        if (!drawn) {
            QFont font(Theme::InterfaceFamily);
            font.setPixelSize(16);
            painter.setFont(font);
            painter.setPen(Theme::TextMuted);
            painter.drawText(target, Qt::AlignCenter,
                             object.sourcePath.isEmpty() ? tr("No source")
                                                         : tr("Rendering p. %1…").arg(object.page + 1));
        }
    } else if (!object.sourcePath.isEmpty()) {
        const QString name = QFileInfo(object.sourcePath).fileName();
        QFont font(Theme::InterfaceFamily);
        font.setPixelSize(18);
        font.setBold(true);
        painter.setFont(font);
        painter.setPen(Theme::Text);
        const QFontMetrics fm(font);
        const QRectF inner = target.adjusted(16, 16, -16, -16);
        painter.drawText(QRectF(inner.left(), inner.top(), inner.width(), 28),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         fm.elidedText(name, Qt::ElideMiddle, int(inner.width())));
        QFont sub(Theme::InterfaceFamily);
        sub.setPixelSize(11);
        painter.setFont(sub);
        painter.setPen(Theme::TextMuted);
        painter.drawText(QRectF(inner.left(), inner.top() + 34, inner.width(),
                                qMax<qreal>(20, inner.height() - 34)),
                         Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                         tr("External source\nDouble-click to open the original ↗"));
    }

    painter.setPen(QPen(image || pdf ? Theme::BorderHi : Theme::Border, 1.0 / s));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(target);
    painter.restore();
}

void CanvasWidget::paintBrushCursor(QPainter &painter)
{
    if (m_mode != Mode::Edit || m_tool == Tool::Select || !m_hoverInside) return;
    const qreal s = currentScale();
    qreal radius = m_brushWidth * 0.5 * s;
    if (m_tool == Tool::Erase) radius = qMax<qreal>(8.0, m_brushWidth * 1.8) * s;
    radius = qMax<qreal>(2.0, radius);
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    if (m_tool == Tool::Draw) {
        QColor fill = Theme::shown(m_brushColor);
        fill.setAlphaF(qBound<qreal>(0.0, m_brushOpacity * 0.22, 0.5));
        painter.setBrush(fill);
    } else {
        painter.setBrush(Qt::NoBrush);
    }
    painter.setPen(QPen(Theme::chip(170), 3.0));
    painter.drawEllipse(m_hoverView, radius, radius);
    painter.setPen(QPen(m_tool == Tool::Erase ? Theme::Warning : Theme::Text, 1.3));
    painter.drawEllipse(m_hoverView, radius, radius);
    painter.restore();
}

void CanvasWidget::paintLinks(QPainter &painter)
{
    QString activeId;
    if (m_mode == Mode::Edit) {
        if (hasSelection()) activeId = m_canvas.objects.at(m_selected).id;
    } else if (!m_exploring || !m_focusedLinkObject.isEmpty()) {
        activeId = m_focusedLinkObject;
    }
    if (activeId.isEmpty()) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    QFont font(Theme::InterfaceFamily);
    font.setPixelSize(11);
    painter.setFont(font);
    const QFontMetrics fm(font);
    for (const CanvasLink &link : m_canvas.links) {
        if (link.fromId != activeId && link.toId != activeId) continue;
        const int decisionIndex = objectIndexForId(link.fromId);
        const int observationIndex = objectIndexForId(link.toId);
        if (decisionIndex < 0 || observationIndex < 0) continue;
        const QRectF decisionWorld = objectBounds(decisionIndex);
        const QRectF observationWorld = objectBounds(observationIndex);
        const QPointF decisionTL = worldToViewport(decisionWorld.topLeft());
        const QPointF decisionBR = worldToViewport(decisionWorld.bottomRight());
        const QPointF obsTL = worldToViewport(observationWorld.topLeft());
        const QPointF obsBR = worldToViewport(observationWorld.bottomRight());
        const QRectF decisionView(QPointF(decisionTL.x(), decisionTL.y()),
                                  QPointF(decisionBR.x(), decisionBR.y()));
        const QRectF obsView(QPointF(obsTL.x(), obsTL.y()), QPointF(obsBR.x(), obsBR.y()));

        // Always mark both ends so the exact observation and decision stand out.
        QPen endPen(Theme::Warning, 1.5);
        painter.setPen(endPen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(decisionView.adjusted(-2, -2, 2, 2));
        painter.drawRect(obsView.adjusted(-2, -2, 2, 2));

        // Arrow points from the observation toward the decision it supports.
        const QPointF start = obsView.center();
        const QPointF finish = decisionView.center();
        const QLineF direct(start, finish);
        if (direct.length() > 1.0) {
            const QPointF normal((finish.y() - start.y()) / direct.length(),
                                 -(finish.x() - start.x()) / direct.length());
            const QPointF control((start.x() + finish.x()) / 2.0 + normal.x() * 34.0,
                                  (start.y() + finish.y()) / 2.0 + normal.y() * 34.0);
            QPainterPath path(start);
            path.quadTo(control, finish);
            const QString evidence = link.evidenceKind.isEmpty()
                ? QStringLiteral("association") : link.evidenceKind;
            QPen linkPen(Theme::AccentInk, 1.6,
                         evidence == QLatin1String("association") ? Qt::DashLine : Qt::SolidLine);
            painter.setPen(linkPen);
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(path);
            const QPointF dir = (finish - control);
            const qreal len = std::hypot(dir.x(), dir.y());
            if (len > 0.1) {
                const QPointF unit(dir.x() / len, dir.y() / len);
                const QPointF side(-unit.y(), unit.x());
                const QPointF tip = finish;
                const QPointF base(tip.x() - unit.x() * 10.0, tip.y() - unit.y() * 10.0);
                painter.setPen(Qt::NoPen);
                painter.setBrush(Theme::AccentInk);
                painter.drawPolygon(QPolygonF{tip, base + side * 4.0, base - side * 4.0});
            }
            const QString status = evidence == QLatin1String("anchor") ? tr("anchor")
                : evidence == QLatin1String("region") ? tr("region") : tr("association");
            const QString label = (link.label.isEmpty() ? tr("supports") : link.label)
                + QStringLiteral(" · ") + status;
            const QSize textSize(fm.horizontalAdvance(label) + 14, fm.height() + 6);
            const QPointF mid((start.x() + 2.0 * control.x() + finish.x()) / 4.0,
                              (start.y() + 2.0 * control.y() + finish.y()) / 4.0);
            const QRectF pill(mid.x() - textSize.width() / 2.0,
                              mid.y() - textSize.height() / 2.0,
                              textSize.width(), textSize.height());
            painter.setPen(QPen(Theme::BorderHi, 1));
            painter.setBrush(Theme::chip(230));
            painter.drawRoundedRect(pill, Theme::RadiusPill, Theme::RadiusPill);
            painter.setPen(Theme::TextDim);
            painter.drawText(pill, Qt::AlignCenter, label);
        }
    }
    painter.restore();
}

void CanvasWidget::paintSelection(QPainter &painter)
{
    const QVector<int> selected = selectionIndices();
    if (selected.isEmpty()) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(Theme::AccentInk, 1.5));
    painter.setBrush(Qt::NoBrush);
    for (int index : selected) {
        if (m_canvas.objects.at(index).canvasBoard) continue;
        const CanvasObject &object = m_canvas.objects.at(index);
        if (object.isRotated()) {
            QPolygonF outline;
            for (const QPointF &p : object.worldPolygon(objectLocalRect(index))) {
                outline << worldToViewport(p);
            }
            painter.drawPolygon(outline);
            continue;
        }
        const QRectF bounds = objectBounds(index);
        const QPointF tl = worldToViewport(bounds.topLeft());
        const QPointF br = worldToViewport(bounds.bottomRight());
        const QRectF viewRect(QPointF(tl.x(), tl.y()), QPointF(br.x(), br.y()));
        painter.drawRect(viewRect.adjusted(-1, -1, 1, 1));
    }
    const int primary = primaryIndex();
    if (m_mode == Mode::Edit && selected.size() == 1 && primary >= 0
        && !m_canvas.objects.at(primary).canvasBoard) {
        const CanvasObject &object = m_canvas.objects.at(primary);
        const QRectF local = objectLocalRect(primary);
        const QPointF br = object.kind == QLatin1String("connector")
            ? worldToViewport(objectBounds(primary).bottomRight())
            : worldToViewport(object.toWorld(local.bottomRight()));
        if (object.canRotate()) {
            QPointF edge;
            const QPointF handle = rotateHandle(primary, &edge);
            painter.drawLine(edge, handle);
            painter.setPen(QPen(Theme::Canvas, 1.5));
            painter.setBrush(Theme::AccentInk);
            painter.drawEllipse(handle, kHandlePx / 2, kHandlePx / 2);
        }
        painter.setPen(QPen(Theme::Canvas, 1.5));
        painter.setBrush(Theme::AccentInk);
        painter.drawRect(QRectF(br.x() - kHandlePx / 2, br.y() - kHandlePx / 2,
                                kHandlePx, kHandlePx));
    }
    painter.restore();
}

void CanvasWidget::paintRouteHud(QPainter &painter)
{
    if (m_mode != Mode::Read) {
        if (m_tool != Tool::Select) {
            const QString hint = m_tool == Tool::Draw
                ? tr("Draw on the canvas · Shift constrains straight · Esc finishes")
                : tr("Eraser · drag over ink · Esc finishes");
            QFont font(Theme::InterfaceFamily);
            font.setPixelSize(11);
            painter.save();
            painter.setFont(font);
            const QFontMetrics fm(font);
            const QSize size(fm.horizontalAdvance(hint) + 24, fm.height() + 14);
            const QRectF pill(16, 16, size.width(), size.height());
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.setPen(QPen(Theme::BorderHi, 1));
            painter.setBrush(Theme::chip(225));
            painter.drawRoundedRect(pill, Theme::RadiusCard, Theme::RadiusCard);
            painter.setPen(Theme::TextDim);
            painter.drawText(pill, Qt::AlignCenter, hint);
            painter.restore();
        } else if (!m_captureView) {
            // Sheet dimensions and zoom make the composition frame legible
            // even when the fitted 1080-unit sheet fills the viewport exactly.
            const QString label = tr("Sheet 1080 × %1 · %2%")
                .arg(qRound(contentHeight()))
                .arg(qRound(m_zoom * 100.0));
            QFont font(Theme::InterfaceFamily);
            font.setPixelSize(11);
            painter.save();
            painter.setFont(font);
            const QFontMetrics fm(font);
            const QSize size(fm.horizontalAdvance(label) + 24, fm.height() + 14);
            const QRectF pill(16, 16, size.width(), size.height());
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.setPen(QPen(Theme::BorderHi, 1));
            painter.setBrush(Theme::chip(225));
            painter.drawRoundedRect(pill, Theme::RadiusCard, Theme::RadiusCard);
            painter.setPen(Theme::TextDim);
            painter.drawText(pill, Qt::AlignCenter, label);
            painter.restore();
        }
        return;
    }
    QString label;
    const int n = int(m_canvas.views.size());
    if (n == 0) {
        label = tr("No views yet — add views in Edit mode");
    } else {
        const int shown = qBound(1, qRound(m_routePos) + 1, n);
        const QString &name = m_canvas.views.at(shown - 1).name;
        const QString where = name.isEmpty() ? tr("View %1 / %2").arg(shown).arg(n)
                                             : tr("%1 · %2 / %3").arg(name).arg(shown).arg(n);
        label = m_exploring ? tr("Exploring · %1 · Esc returns").arg(where)
                            : tr("%1 · scroll to move · drag to explore").arg(where);
    }
    QFont font(Theme::InterfaceFamily);
    font.setPixelSize(11);
    painter.save();
    painter.setFont(font);
    const QFontMetrics fm(font);
    const QSize size(fm.horizontalAdvance(label) + 24, fm.height() + 14);
    const QRectF pill(width() - size.width() - 16, 16, size.width(), size.height());
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(Theme::BorderHi, 1));
    painter.setBrush(Theme::chip(225));
    painter.drawRoundedRect(pill, Theme::RadiusCard, Theme::RadiusCard);
    painter.setPen(Theme::TextDim);
    painter.drawText(pill, Qt::AlignCenter, label);
    painter.restore();
}

void CanvasWidget::paintViewCapture(QPainter &painter)
{
    if (!m_captureView || m_mode != Mode::Edit) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    if (m_capturingView) {
        const QRectF world = QRectF(m_captureStartWorld, m_captureCurrentWorld).normalized();
        const QPointF tl = worldToViewport(world.topLeft());
        const QPointF br = worldToViewport(world.bottomRight());
        const QRectF viewRect(tl, br);
        QColor fill = Theme::AccentInk;
        fill.setAlpha(40);
        painter.fillRect(viewRect, fill);
        painter.setPen(QPen(Theme::AccentInk, 1.5, Qt::DashLine));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(viewRect);
        QFont font(Theme::InterfaceFamily);
        font.setPixelSize(11);
        painter.setFont(font);
        const QFontMetrics fm(font);
        const QString size = tr("%1 × %2").arg(qRound(world.width())).arg(qRound(world.height()));
        const int w = fm.horizontalAdvance(size) + 14;
        const QRectF pill(qMax<qreal>(4, viewRect.left() + 6), qMax<qreal>(4, viewRect.top() - fm.height() - 10),
                          w, fm.height() + 6);
        painter.setPen(QPen(Theme::BorderHi, 1));
        painter.setBrush(Theme::chip(225));
        painter.drawRoundedRect(pill, Theme::RadiusPill, Theme::RadiusPill);
        painter.setPen(Theme::Text);
        painter.drawText(pill, Qt::AlignCenter, size);
    } else {
        QFont font(Theme::InterfaceFamily);
        font.setPixelSize(11);
        painter.setFont(font);
        const QFontMetrics fm(font);
        const QString hint = tr("VIEWS · drag a region to capture · click Views to finish");
        const int w = fm.horizontalAdvance(hint) + 20;
        const QRectF pill(16, 16, w, fm.height() + 12);
        painter.setPen(QPen(Theme::BorderHi, 1));
        painter.setBrush(Theme::chip(225));
        painter.drawRoundedRect(pill, Theme::RadiusCard, Theme::RadiusCard);
        painter.setPen(Theme::TextDim);
        painter.drawText(pill, Qt::AlignCenter, hint);
    }
    painter.restore();
}

void CanvasWidget::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.fillRect(rect(), Theme::SourceBg);
    const qreal s = currentScale();
    const QRectF worldRect = QRectF(viewportToWorld(QPointF(0, 0)),
                                    viewportToWorld(QPointF(width(), height())))
                                 .normalized();

    // Canvas sheet: fixed 1080 logical width, height grows with the work.
    painter.save();
    painter.translate(width() / 2.0 - m_centerX * s, height() / 2.0 - m_centerY * s);
    painter.scale(s, s);
    const QRectF sheet(0, 0, CanvasWork::kWidth, contentHeight());
    painter.setPen(Qt::NoPen);
    painter.setBrush(Theme::Surface);
    painter.drawRect(sheet);
    painter.setPen(QPen(Theme::BorderHi, 1.0 / s));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(sheet);

    const QVector<int> indices = visibleObjects(worldRect);
    for (int index : indices) {
        const CanvasObject &object = m_canvas.objects.at(index);
        painter.save();
        if (object.opacity < 0.999) {
            painter.setOpacity(qBound<qreal>(0.0, painter.opacity() * object.opacity, 1.0));
        }
        turnPainter(painter, object);
        if (object.mask != QLatin1String("none") && !object.mask.isEmpty()) {
            const QPainterPath clip = objectMaskPath(object);
            if (!clip.isEmpty()) painter.setClipPath(clip, Qt::IntersectClip);
        }
        if (object.isTextLike()) {
            paintTextObject(painter, object);
        } else if (object.kind == QLatin1String("source")) {
            paintSourceObject(painter, object);
        } else if (object.kind == QLatin1String("shape")) {
            paintShapeObject(painter, object);
        } else if (object.kind == QLatin1String("connector")) {
            paintConnectorObject(painter, object);
        } else if (object.kind == QLatin1String("visual")) {
            paintVisualObject(painter, object);
        } else if (object.kind == QLatin1String("drawing")) {
            paintDrawingObject(painter, object);
        }
        painter.restore();
    }
    painter.restore();

    if (m_tool == Tool::Draw && m_drag == Drag::DrawStroke) paintDraftStroke(painter);
    paintBrushCursor(painter);
    paintLinks(painter);
    paintSelection(painter);
    paintRouteHud(painter);
    paintViewCapture(painter);
    if (m_verificationState == SourceVerificationState::Failed || !m_sourceProblems.isEmpty()) {
        QFont font(Theme::InterfaceFamily);
        font.setPixelSize(12);
        font.setBold(true);
        painter.save();
        painter.setFont(font);
        const QFontMetrics fm(font);
        const QString first = m_sourceProblems.value(0);
        const QString text = tr("⚠ Source verification failed — export blocked · %1").arg(first);
        const QString elided = fm.elidedText(text, Qt::ElideRight, qMax(120, width() - 72));
        const int top = m_mode == Mode::Read ? 52 : 14;
        const QRectF banner(16, top, width() - 32, fm.height() + 14);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(QPen(Theme::Danger, 1));
        painter.setBrush(QColor(60, 22, 24, 235));
        painter.drawRoundedRect(banner, Theme::RadiusCard, Theme::RadiusCard);
        painter.setPen(QColor(255, 226, 226));
        painter.drawText(banner.adjusted(10, 0, -10, 0), Qt::AlignVCenter | Qt::AlignLeft, elided);
        painter.restore();
    } else if (m_verificationState == SourceVerificationState::Verifying) {
        QFont font(Theme::InterfaceFamily);
        font.setPixelSize(11);
        painter.save();
        painter.setFont(font);
        const QRectF banner(16, m_mode == Mode::Read ? 52 : 14, 190, 26);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(QPen(Theme::BorderHi, 1));
        painter.setBrush(Theme::chip(220));
        painter.drawRoundedRect(banner, Theme::RadiusCard, Theme::RadiusCard);
        painter.setPen(Theme::TextDim);
        painter.drawText(banner, Qt::AlignCenter, tr("Verifying Sources…"));
        painter.restore();
    }

    if (m_canvas.objects.isEmpty()) {
        QFont font(Theme::InterfaceFamily);
        font.setPixelSize(15);
        painter.setFont(font);
        painter.setPen(Theme::TextMuted);
        painter.drawText(rect(), Qt::AlignCenter,
                         m_mode == Mode::Edit
                             ? tr("Add text or a source to this canvas")
                             : tr("This canvas is empty"));
    }
}
