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

void CanvasWidget::addTextObject()
{
    CanvasObject object;
    object.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    object.kind = QStringLiteral("text");
    object.text = QStringLiteral("New text");
    object.fontSize = 30;
    // Drop near the middle of what the author is looking at.
    const QPointF center = viewportToWorld(QPointF(width() / 2.0, height() / 2.0));
    object.w = qMin<qreal>(520, CanvasWork::kWidth - 80);
    object.x = qBound<qreal>(-200, center.x() - object.w / 2, CanvasWork::kWidth - 40);
    object.y = qMax<qreal>(0, center.y() - 60);
    object.h = 80;
    m_canvas.objects.append(object);
    m_selected = m_canvas.objects.size() - 1;
    m_objectIndexById.insert(object.id, m_selected);
    const QRectF bounds = objectBounds(m_selected);
    indexObject(m_selected, bounds);
    recomputeContentHeight();
    emit selectionChanged();
    emit edited();
    update();
}

bool CanvasWidget::addSourceObject(const QString &path)
{
    if (path.isEmpty() || !QFileInfo(path).isFile()) return false;
    if ((isImageSource(path) || isPdfSource(path)) && sourcePageCount(path) <= 0) {
        emit statusMessage(tr("Could not read that source."));
        return false;
    }
    CanvasObject object;
    object.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    object.kind = QStringLiteral("source");
    object.sourcePath = path;
    object.page = 0;
    const QSizeF extent = sourceExtent(path, 0);
    const qreal aspect = extent.height() > 0 ? extent.width() / extent.height() : 1.0;
    object.w = qMin<qreal>(560, CanvasWork::kWidth - 80);
    object.h = qMax<qreal>(120, object.w / qMax<qreal>(0.1, aspect));
    const QPointF center = viewportToWorld(QPointF(width() / 2.0, height() / 2.0));
    object.x = qBound<qreal>(-200, center.x() - object.w / 2, CanvasWork::kWidth - 40);
    object.y = qMax<qreal>(0, center.y() - object.h / 2);
    m_canvas.objects.append(object);
    if (!m_canvas.sources.contains(path)) m_canvas.sources.append(path);
    m_selected = m_canvas.objects.size() - 1;
    m_objectIndexById.insert(object.id, m_selected);
    indexObject(m_selected, objectBounds(m_selected));
    recomputeContentHeight();
    emit selectionChanged();
    emit edited();
    update();
    return true;
}

void CanvasWidget::removeSelectedObject()
{
    if (!hasSelection()) return;
    const int index = m_selected;
    const QString removedId = m_canvas.objects.at(index).id;
    unindexObject(index, objectBounds(index));
    m_textCaches.remove(removedId);
    for (int i = int(m_canvas.links.size()) - 1; i >= 0; --i) {
        const CanvasLink &link = m_canvas.links.at(i);
        if (link.fromId == removedId || link.toId == removedId) m_canvas.links.removeAt(i);
    }
    if (m_focusedLinkObject == removedId) m_focusedLinkObject.clear();
    m_canvas.objects.removeAt(index);
    m_selected = -1;
    // Indices after the removed object shifted: rebuild the strip table and
    // object-id lookup.
    rebuildSpatialIndex();
    recomputeContentHeight();
    emit selectionChanged();
    emit edited();
    update();
}

void CanvasWidget::updateSelectedObject(const CanvasObject &object)
{
    if (!hasSelection()) return;
    const int index = m_selected;
    const QRectF oldBounds = objectBounds(index);
    unindexObject(index, oldBounds);
    const QString id = m_canvas.objects.at(index).id;
    CanvasObject next = object;
    next.id = id;
    next.w = qMax<qreal>(40, next.w);
    next.h = qMax<qreal>(30, next.h);
    m_canvas.objects[index] = next;
    if (next.kind == QLatin1String("text")) {
        ensureTextCache(next);
    } else {
        m_textCaches.remove(id);
    }
    indexObject(index, objectBounds(index));
    recomputeContentHeight();
    emit edited();
    update();
}


bool CanvasWidget::addSupportLink(const QString &fromId, const QString &toId, const QString &label)
{
    if (fromId.isEmpty() || toId.isEmpty() || fromId == toId) return false;
    const int fromIndex = objectIndexForId(fromId);
    const int toIndex = objectIndexForId(toId);
    if (fromIndex < 0 || toIndex < 0) return false;
    if (m_canvas.objects.at(fromIndex).kind != QLatin1String("text")
        || m_canvas.objects.at(toIndex).kind != QLatin1String("source")) {
        return false;
    }
    for (const CanvasLink &existing : std::as_const(m_canvas.links)) {
        if (existing.fromId == fromId && existing.toId == toId) return false;
    }
    CanvasLink link;
    link.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    link.fromId = fromId;
    link.toId = toId;
    link.label = label.trimmed().isEmpty() ? QStringLiteral("supports") : label.trimmed();
    m_canvas.links.append(link);
    emit edited();
    update();
    return true;
}

int CanvasWidget::removeLinksForSelected()
{
    if (!hasSelection()) return 0;
    const QString id = m_canvas.objects.at(m_selected).id;
    int removed = 0;
    for (int i = int(m_canvas.links.size()) - 1; i >= 0; --i) {
        const CanvasLink &link = m_canvas.links.at(i);
        if (link.fromId == id || link.toId == id) {
            m_canvas.links.removeAt(i);
            ++removed;
        }
    }
    if (m_focusedLinkObject == id) m_focusedLinkObject.clear();
    if (removed > 0) {
        emit edited();
        update();
    }
    return removed;
}

bool CanvasWidget::selectedHasLinks() const
{
    if (!hasSelection()) return false;
    const QString id = m_canvas.objects.at(m_selected).id;
    for (const CanvasLink &link : m_canvas.links) {
        if (link.fromId == id || link.toId == id) return true;
    }
    return false;
}

bool CanvasWidget::selectedCanLink() const
{
    if (!hasSelection()) return false;
    const QString selectedKind = m_canvas.objects.at(m_selected).kind;
    const QString otherKind = selectedKind == QLatin1String("text")
        ? QStringLiteral("source") : QStringLiteral("text");
    if (selectedKind != QLatin1String("text") && selectedKind != QLatin1String("source")) {
        return false;
    }
    for (const CanvasObject &object : m_canvas.objects) {
        if (object.id != m_canvas.objects.at(m_selected).id && object.kind == otherKind) {
            return true;
        }
    }
    return false;
}

bool CanvasWidget::activateLinkInRead(int index)
{
    if (index < 0 || index >= m_canvas.objects.size()) return false;
    const CanvasObject &object = m_canvas.objects.at(index);
    bool hasLink = false;
    QRectF reveal = objectBounds(index);
    for (const CanvasLink &link : m_canvas.links) {
        if (link.fromId != object.id && link.toId != object.id) continue;
        hasLink = true;
        const int otherIndex = objectIndexForId(link.fromId == object.id ? link.toId
                                                                         : link.fromId);
        if (otherIndex >= 0) reveal = reveal.united(objectBounds(otherIndex));
    }
    if (!hasLink) return false;
    m_focusedLinkObject = object.id;
    setExploring(true);
    if (width() > 0 && height() > 0 && reveal.width() > 0 && reveal.height() > 0) {
        const qreal pad = 64.0;
        const qreal availW = qMax<qreal>(120.0, width() - 2.0 * pad);
        const qreal availH = qMax<qreal>(120.0, height() - 2.0 * pad);
        const qreal targetScale = qMin(availW / reveal.width(), availH / reveal.height());
        const qreal zoom = qBound<qreal>(kMinZoom,
            targetScale * CanvasWork::kWidth / qMax(1, width()), kMaxZoom);
        startCameraAnimation(reveal.center(), zoom, 300);
    }
    update();
    return true;
}

