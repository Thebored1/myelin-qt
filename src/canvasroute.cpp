#include "canvasroute.h"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace {

QString objectHash(const QJsonObject &object)
{
    return QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(object).toJson(QJsonDocument::Compact),
        QCryptographicHash::Sha256).toHex());
}

void collectViewScope(const CanvasWork &work, const CanvasView &view,
                      QVector<const CanvasObject *> *objects, QSet<QString> *ids,
                      QStringList *missing)
{
    if (!view.targetIds.isEmpty()) {
        for (const QString &id : view.targetIds) {
            const CanvasObject *found = nullptr;
            for (const CanvasObject &object : work.objects) {
                if (object.id == id) { found = &object; break; }
            }
            if (!found) {
                if (missing) missing->append(id + QStringLiteral("=missing"));
                continue;
            }
            if (objects) objects->append(found);
            if (ids) ids->insert(id);
        }
        return;
    }
    if (view.frame.isEmpty()) return;
    for (const CanvasObject &object : work.objects) {
        // The whole-canvas drawing board is a global layer: it participates in
        // every view's content signature, but its bounds grow without breaking
        // frames. Other objects join a view only when they intersect its frame.
        if (!object.canvasBoard && !object.worldBounds().intersects(view.frame)) continue;
        if (objects) objects->append(&object);
        if (ids) ids->insert(object.id);
    }
}

QJsonObject frameObjectJson(const CanvasObject &object)
{
    if (object.canvasBoard) {
        // Board geometry grows as ink is added; frame compatibility follows the
        // stable layer identity, not its current sheet height.
        return QJsonObject{
            {QStringLiteral("id"), object.id},
            {QStringLiteral("kind"), object.kind},
            {QStringLiteral("canvas_board"), true},
        };
    }
    QJsonObject frame{
        {QStringLiteral("id"), object.id},
        {QStringLiteral("kind"), object.kind},
        {QStringLiteral("x"), object.x}, {QStringLiteral("y"), object.y},
        {QStringLiteral("w"), object.w}, {QStringLiteral("h"), object.h},
    };
    // Only when turned, so signatures of upright objects stay as they were.
    if (object.isRotated()) frame.insert(QStringLiteral("rotation"), object.rotation);
    if (object.kind == QLatin1String("source")) {
        frame.insert(QStringLiteral("source_id"), object.sourceId);
        frame.insert(QStringLiteral("source_revision"), object.sourceRevision);
        frame.insert(QStringLiteral("source_sha256"),
                     QString::fromLatin1(object.sourceSha256.toHex()));
    }
    return frame;
}

QJsonObject sceneObjectJson(const CanvasObject &object)
{
    QJsonObject json = object.toJson();
    for (const char *key : {"x", "y", "w", "h", "rotation", "source_path", "source_sha256",
                            "source_id", "source_revision", "source_kind"}) {
        json.remove(QLatin1String(key));
    }
    return json;
}

} // namespace

namespace CanvasRoute {

QString frameSignature(const CanvasWork &work, const CanvasView &view)
{
    QStringList lines;
    collectViewScope(work, view, nullptr, nullptr, &lines);
    if (!view.targetIds.isEmpty()) {
        for (const QString &id : view.targetIds) {
            const CanvasObject *found = nullptr;
            for (const CanvasObject &object : work.objects) {
                if (object.id == id) { found = &object; break; }
            }
            if (found) {
                lines.append(id + QLatin1Char('=') + objectHash(frameObjectJson(*found)));
            }
        }
    } else if (!view.frame.isEmpty()) {
        for (const CanvasObject &object : work.objects) {
            if (!object.canvasBoard && !object.worldBounds().intersects(view.frame)) continue;
            lines.append(object.id + QLatin1Char('=') + objectHash(frameObjectJson(object)));
        }
    } else {
        return {};
    }
    std::sort(lines.begin(), lines.end());
    return QString::fromLatin1(QCryptographicHash::hash(
        lines.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256).toHex());
}

QString contentSignature(const CanvasWork &work, const CanvasView &view)
{
    QStringList lines;
    QVector<const CanvasObject *> objects;
    QSet<QString> ids;
    QStringList missing;
    collectViewScope(work, view, &objects, &ids, &missing);
    lines += missing;
    for (const CanvasObject *object : std::as_const(objects)) {
        lines.append(object->id + QLatin1Char('=') + objectHash(sceneObjectJson(*object)));
    }
    if (view.targetIds.isEmpty() && view.frame.isEmpty()) return {};
    for (const CanvasLink &link : work.links) {
        if (!ids.contains(link.fromId) || !ids.contains(link.toId)) continue;
        lines.append(QStringLiteral("link:") + link.id + QLatin1Char('=')
                     + objectHash(link.toJson()));
    }
    for (const CanvasGroup &group : work.groups) {
        bool touches = false;
        for (const QString &id : group.objectIds) {
            if (ids.contains(id)) { touches = true; break; }
        }
        if (touches) {
            lines.append(QStringLiteral("group:") + group.id + QLatin1Char('=')
                         + objectHash(group.toJson()));
        }
    }
    std::sort(lines.begin(), lines.end());
    return QString::fromLatin1(QCryptographicHash::hash(
        lines.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256).toHex());
}

Status evaluate(const CanvasWork &work, const CanvasView &view)
{
    Status status;
    if (view.frameSignature.isEmpty() && view.sceneSignature.isEmpty()) return status; // legacy view
    const QString frameSig = frameSignature(work, view);
    const QString contentSig = contentSignature(work, view);
    status.frameBroken = !view.frameSignature.isEmpty() && frameSig != view.frameSignature;
    status.sceneChanged = !view.sceneSignature.isEmpty() && contentSig != view.sceneSignature;
    if (status.frameBroken) {
        status.reason = QStringLiteral("Target objects moved, resized or disappeared, or the Source "
                                       "revision changed. Reframe the view before publishing.");
    } else if (status.sceneChanged) {
        status.reason = QStringLiteral("Scene content (text, colour, crop or visual data/recipe) changed. "
                                       "The camera is retained; acknowledge the change or reframe.");
    }
    return status;
}

Camera effectiveCamera(const CanvasView &view, const QSize &viewport)
{
    Camera camera;
    if (view.fit == QLatin1String("frame") && !view.frame.isEmpty()) {
        camera.center = view.frame.center();
        if (viewport.width() > 0 && viewport.height() > 0
            && view.frame.width() > 0 && view.frame.height() > 0) {
            const qreal fitScale = qMin(viewport.width() / view.frame.width(),
                                        viewport.height() / view.frame.height());
            camera.zoom = qBound<qreal>(0.25,
                fitScale * CanvasWork::kWidth / qMax(1, viewport.width()), 6.0);
            return camera;
        }
    }
    camera.center = QPointF(view.centerX, view.centerY);
    camera.zoom = view.zoom;
    return camera;
}

} // namespace CanvasRoute
