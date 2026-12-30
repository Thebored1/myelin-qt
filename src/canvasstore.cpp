#include "canvasstore.h"

#include "anchor.h"
#include "canvasvalidation.h"

#include <QDebug>
#include <QDir>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>
#include <cmath>

namespace {
QJsonArray rectArray(const QRectF &r)
{
    return QJsonArray{r.x(), r.y(), r.width(), r.height()};
}

QRectF rectFromArray(const QJsonArray &a)
{
    if (a.size() != 4) return {};
    return QRectF(a.at(0).toDouble(), a.at(1).toDouble(), a.at(2).toDouble(), a.at(3).toDouble());
}

QJsonArray pointArray(const QVector<QPointF> &points)
{
    QJsonArray out;
    for (const QPointF &p : points) out.append(QJsonArray{p.x(), p.y()});
    return out;
}

QString shaToHex(const QByteArray &sha)
{
    return QString::fromLatin1(sha.toHex());
}

QByteArray shaFromHex(const QJsonValue &value)
{
    const QByteArray sha = QByteArray::fromHex(value.toString().toLatin1());
    return sha.size() == 32 ? sha : QByteArray();
}

QVector<QPointF> pointsFromArray(const QJsonArray &a)
{
    QVector<QPointF> out;
    for (const QJsonValue &v : a) {
        const QJsonArray pair = v.toArray();
        if (pair.size() == 2) out.append(QPointF(pair.at(0).toDouble(), pair.at(1).toDouble()));
    }
    return out;
}
} // namespace

QJsonObject CanvasStroke::toJson() const
{
    QJsonObject json{
        {QStringLiteral("id"), id},
        {QStringLiteral("points"), pointArray(points)},
        {QStringLiteral("color"), color},
        {QStringLiteral("width"), width},
    };
    if (qAbs(opacity - 1.0) > 0.0001) json.insert(QStringLiteral("opacity"), opacity);
    if (!pressures.isEmpty()) {
        QJsonArray values;
        for (qreal pressure : pressures) values.append(qBound<qreal>(0.0, pressure, 1.0));
        json.insert(QStringLiteral("pressures"), values);
    }
    return json;
}

CanvasStroke CanvasStroke::fromJson(const QJsonObject &json)
{
    CanvasStroke stroke;
    stroke.id = json.value(QStringLiteral("id")).toString();
    stroke.points = pointsFromArray(json.value(QStringLiteral("points")).toArray());
    stroke.color = json.value(QStringLiteral("color")).toString(QStringLiteral("#b4c2dc"));
    stroke.width = qBound<qreal>(0.5, json.value(QStringLiteral("width")).toDouble(4.0), 512.0);
    stroke.opacity = qBound<qreal>(0.0, json.value(QStringLiteral("opacity")).toDouble(1.0), 1.0);
    const QJsonArray pressures = json.value(QStringLiteral("pressures")).toArray();
    if (pressures.size() == stroke.points.size()) {
        stroke.pressures.reserve(pressures.size());
        for (const QJsonValue &value : pressures) {
            stroke.pressures.append(qBound<qreal>(0.0, value.toDouble(1.0), 1.0));
        }
    }
    return stroke;
}

namespace {
QPointF turned(const QPointF &point, const QPointF &pivot, qreal degrees)
{
    const qreal angle = degrees * M_PI / 180.0;
    const qreal c = std::cos(angle), s = std::sin(angle);
    const QPointF d = point - pivot;
    return QPointF(pivot.x() + d.x() * c - d.y() * s, pivot.y() + d.x() * s + d.y() * c);
}
} // namespace

qreal CanvasObject::normalizedRotation(qreal degrees)
{
    if (!std::isfinite(degrees)) return 0;
    qreal value = std::fmod(degrees, 360.0);
    if (value < 0) value += 360.0;
    value = std::round(value * 100.0) / 100.0;
    return value >= 360.0 ? 0.0 : value;
}

QPointF CanvasObject::toWorld(const QPointF &local) const
{
    return isRotated() ? turned(local, pivot(), rotation) : local;
}

QPointF CanvasObject::toLocal(const QPointF &world) const
{
    return isRotated() ? turned(world, pivot(), -rotation) : world;
}

QPolygonF CanvasObject::worldPolygon(const QRectF &local) const
{
    return QPolygonF{toWorld(local.topLeft()), toWorld(local.topRight()),
                     toWorld(local.bottomRight()), toWorld(local.bottomLeft())};
}

QRectF CanvasObject::worldRect(const QRectF &local) const
{
    return isRotated() ? worldPolygon(local).boundingRect() : local;
}

QRectF CanvasObject::localRect(const QRectF &world) const
{
    if (!isRotated()) return world;
    return QPolygonF{toLocal(world.topLeft()), toLocal(world.topRight()),
                     toLocal(world.bottomRight()), toLocal(world.bottomLeft())}.boundingRect();
}

QJsonObject CanvasObject::toJson() const
{
    QJsonObject o{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("x"), x},
        {QStringLiteral("y"), y},
        {QStringLiteral("w"), w},
        {QStringLiteral("h"), h},
        {QStringLiteral("text"), text},
        {QStringLiteral("font_size"), fontSize},
        {QStringLiteral("bold"), bold},
        {QStringLiteral("italic"), italic},
        {QStringLiteral("align"), align},
        {QStringLiteral("page"), page},
    };
    if (!sourcePath.isEmpty()) o.insert(QStringLiteral("source_path"), sourcePath);
    if (sourceSha256.size() == 32) o.insert(QStringLiteral("source_sha256"), shaToHex(sourceSha256));
    if (!sourceId.isEmpty()) o.insert(QStringLiteral("source_id"), sourceId);
    if (!sourceRelatedId.isEmpty()) o.insert(QStringLiteral("source_related_id"), sourceRelatedId);
    if (!sourceKind.isEmpty()) o.insert(QStringLiteral("source_kind"), sourceKind);
    if (!sourceRevision.isEmpty()) o.insert(QStringLiteral("source_revision"), sourceRevision);
    if (!sourceRect.isNull() && sourceRect.width() > 0 && sourceRect.height() > 0) {
        o.insert(QStringLiteral("source_rect"), rectArray(sourceRect));
    }
    if (callout > 0) o.insert(QStringLiteral("callout"), callout);
    if (!textColor.isEmpty()) o.insert(QStringLiteral("text_color"), textColor);
    if (!fontFamily.isEmpty()) o.insert(QStringLiteral("font_family"), fontFamily);
    if (isRotated()) o.insert(QStringLiteral("rotation"), rotation);
    if (!qFuzzyCompare(opacity, 1.0)) o.insert(QStringLiteral("opacity"), opacity);
    if (grayscale) o.insert(QStringLiteral("grayscale"), true);
    if (mask != QLatin1String("none")) o.insert(QStringLiteral("mask"), mask);
    if (maskRect != QRectF(0, 0, 1, 1)) o.insert(QStringLiteral("mask_rect"), rectArray(maskRect));
    if (!maskPolygon.isEmpty()) o.insert(QStringLiteral("mask_polygon"), pointArray(maskPolygon));
    if (!shape.isEmpty()) o.insert(QStringLiteral("shape"), shape);
    if (!fill.isEmpty()) o.insert(QStringLiteral("fill"), fill);
    if (!stroke.isEmpty()) o.insert(QStringLiteral("stroke"), stroke);
    if (!qFuzzyCompare(strokeWidth, 2.0)) o.insert(QStringLiteral("stroke_width"), strokeWidth);
    if (!points.isEmpty()) o.insert(QStringLiteral("points"), pointArray(points));
    if (!fromId.isEmpty()) o.insert(QStringLiteral("from_id"), fromId);
    if (!toId.isEmpty()) o.insert(QStringLiteral("to_id"), toId);
    if (fromPort != QPointF(0.5, 0.5)) o.insert(QStringLiteral("from_port"), pointArray({fromPort}).at(0));
    if (toPort != QPointF(0.5, 0.5)) o.insert(QStringLiteral("to_port"), pointArray({toPort}).at(0));
    if (!visualKind.isEmpty()) o.insert(QStringLiteral("visual_kind"), visualKind);
    if (!data.isEmpty()) o.insert(QStringLiteral("data"), data);
    if (!recipe.isEmpty()) o.insert(QStringLiteral("recipe"), recipe);
    if (kind == QLatin1String("drawing") || !strokes.isEmpty()) {
        QJsonArray array;
        for (const CanvasStroke &stroke : strokes) array.append(stroke.toJson());
        o.insert(QStringLiteral("strokes"), array);
    }
    if (canvasBoard) o.insert(QStringLiteral("canvas_board"), true);
    return o;
}

CanvasObject CanvasObject::fromJson(const QJsonObject &json)
{
    CanvasObject o;
    o.id = json.value(QStringLiteral("id")).toString();
    o.kind = json.value(QStringLiteral("kind")).toString();
    o.x = json.value(QStringLiteral("x")).toDouble();
    o.y = json.value(QStringLiteral("y")).toDouble();
    o.w = qMax<qreal>(20, json.value(QStringLiteral("w")).toDouble(360));
    o.h = qMax<qreal>(20, json.value(QStringLiteral("h")).toDouble(240));
    o.text = json.value(QStringLiteral("text")).toString();
    o.fontSize = qBound<qreal>(8, json.value(QStringLiteral("font_size")).toDouble(28), 240);
    o.bold = json.value(QStringLiteral("bold")).toBool();
    o.italic = json.value(QStringLiteral("italic")).toBool();
    o.align = qBound(0, json.value(QStringLiteral("align")).toInt(), 2);
    o.textColor = json.value(QStringLiteral("text_color")).toString();
    o.fontFamily = json.value(QStringLiteral("font_family")).toString();
    o.sourcePath = json.value(QStringLiteral("source_path")).toString();
    o.sourceSha256 = shaFromHex(json.value(QStringLiteral("source_sha256")));
    o.sourceId = json.value(QStringLiteral("source_id")).toString();
    o.sourceRelatedId = json.value(QStringLiteral("source_related_id")).toString();
    o.sourceKind = json.value(QStringLiteral("source_kind")).toString();
    o.sourceRevision = json.value(QStringLiteral("source_revision")).toString();
    o.page = qMax(0, json.value(QStringLiteral("page")).toInt());
    o.sourceRect = rectFromArray(json.value(QStringLiteral("source_rect")).toArray());
    if (o.sourceRect.width() <= 0 || o.sourceRect.height() <= 0) o.sourceRect = QRectF();
    o.callout = qMax(0, json.value(QStringLiteral("callout")).toInt());
    o.opacity = qBound<qreal>(0.0, json.value(QStringLiteral("opacity")).toDouble(1.0), 1.0);
    o.grayscale = json.value(QStringLiteral("grayscale")).toBool();
    o.mask = json.value(QStringLiteral("mask")).toString(QStringLiteral("none"));
    if (o.mask != QLatin1String("rect") && o.mask != QLatin1String("ellipse")
        && o.mask != QLatin1String("polygon")) {
        o.mask = QStringLiteral("none");
    }
    o.maskRect = rectFromArray(json.value(QStringLiteral("mask_rect")).toArray());
    if (o.maskRect.isEmpty()) o.maskRect = QRectF(0, 0, 1, 1);
    o.maskPolygon = pointsFromArray(json.value(QStringLiteral("mask_polygon")).toArray());
    o.shape = json.value(QStringLiteral("shape")).toString();
    o.fill = json.value(QStringLiteral("fill")).toString();
    o.stroke = json.value(QStringLiteral("stroke")).toString();
    o.strokeWidth = qBound<qreal>(0.0, json.value(QStringLiteral("stroke_width")).toDouble(2.0), 64.0);
    o.points = pointsFromArray(json.value(QStringLiteral("points")).toArray());
    o.fromId = json.value(QStringLiteral("from_id")).toString();
    o.toId = json.value(QStringLiteral("to_id")).toString();
    const auto portFromJson = [](const QJsonValue &v) {
        const QJsonArray a = v.toArray();
        return a.size() == 2 ? QPointF(a.at(0).toDouble(), a.at(1).toDouble())
                             : QPointF(0.5, 0.5);
    };
    o.fromPort = portFromJson(json.value(QStringLiteral("from_port")));
    o.toPort = portFromJson(json.value(QStringLiteral("to_port")));
    o.visualKind = json.value(QStringLiteral("visual_kind")).toString();
    o.data = json.value(QStringLiteral("data")).toObject();
    o.recipe = json.value(QStringLiteral("recipe")).toObject();
    o.canvasBoard = json.value(QStringLiteral("canvas_board")).toBool(false);
    if (o.canRotate()) {
        o.rotation = normalizedRotation(json.value(QStringLiteral("rotation")).toDouble());
    }
    for (const QJsonValue &value : json.value(QStringLiteral("strokes")).toArray()) {
        o.strokes.append(CanvasStroke::fromJson(value.toObject()));
    }
    return o;
}

QString CanvasGroup::displayName() const
{
    const QString trimmed = name.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("Group") : trimmed;
}

QJsonObject CanvasGroup::toJson() const
{
    QJsonArray objects;
    for (const QString &id : objectIds) objects.append(id);
    QJsonArray links;
    for (const QString &id : linkIds) links.append(id);
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), name},
        {QStringLiteral("objects"), objects},
        {QStringLiteral("links"), links},
    };
}

CanvasGroup CanvasGroup::fromJson(const QJsonObject &json)
{
    CanvasGroup group;
    group.id = json.value(QStringLiteral("id")).toString();
    group.name = json.value(QStringLiteral("name")).toString();
    for (const QJsonValue &v : json.value(QStringLiteral("objects")).toArray()) {
        const QString id = v.toString();
        if (!id.isEmpty() && !group.objectIds.contains(id)) group.objectIds.append(id);
    }
    for (const QJsonValue &v : json.value(QStringLiteral("links")).toArray()) {
        const QString id = v.toString();
        if (!id.isEmpty() && !group.linkIds.contains(id)) group.linkIds.append(id);
    }
    return group;
}

QJsonObject CanvasView::toJson() const
{
    QJsonObject json{
        {QStringLiteral("id"), id},
        {QStringLiteral("center_x"), centerX},
        {QStringLiteral("center_y"), centerY},
        {QStringLiteral("zoom"), zoom},
    };
    // Optional: omitted when empty so unnamed views keep their old encoding
    // (and old history snapshots keep deduplicating).
    if (!name.isEmpty()) json.insert(QStringLiteral("name"), name);
    if (!frame.isEmpty()) json.insert(QStringLiteral("frame"), rectArray(frame));
    if (fit != QLatin1String("width")) json.insert(QStringLiteral("fit"), fit);
    if (referenceAspect > 0) json.insert(QStringLiteral("reference_aspect"), referenceAspect);
    if (!targetIds.isEmpty()) {
        QJsonArray targets;
        for (const QString &id : targetIds) targets.append(id);
        json.insert(QStringLiteral("targets"), targets);
    }
    if (!frameSignature.isEmpty()) json.insert(QStringLiteral("frame_signature"), frameSignature);
    if (!sceneSignature.isEmpty()) json.insert(QStringLiteral("scene_signature"), sceneSignature);
    // Broken/scene/stale diagnostics are derived from the signatures, never persisted.
    return json;
}

CanvasView CanvasView::fromJson(const QJsonObject &json)
{
    CanvasView v;
    v.id = json.value(QStringLiteral("id")).toString();
    v.name = json.value(QStringLiteral("name")).toString().simplified();
    v.centerX = json.value(QStringLiteral("center_x")).toDouble(540);
    v.centerY = json.value(QStringLiteral("center_y")).toDouble(360);
    v.zoom = qBound<qreal>(0.2, json.value(QStringLiteral("zoom")).toDouble(1.0), 8.0);
    v.frame = rectFromArray(json.value(QStringLiteral("frame")).toArray());
    if (v.frame.width() <= 0 || v.frame.height() <= 0) v.frame = QRectF();
    v.fit = json.value(QStringLiteral("fit")).toString(QStringLiteral("width"));
    if (v.fit != QLatin1String("frame") || v.frame.isEmpty()) v.fit = QStringLiteral("width");
    v.referenceAspect = json.value(QStringLiteral("reference_aspect")).toDouble(0.0);
    if (v.referenceAspect <= 0) v.referenceAspect = 0;
    for (const QJsonValue &target : json.value(QStringLiteral("targets")).toArray()) {
        const QString id = target.toString();
        if (!id.isEmpty() && !v.targetIds.contains(id)) v.targetIds.append(id);
    }
    v.frameSignature = json.value(QStringLiteral("frame_signature")).toString();
    v.sceneSignature = json.value(QStringLiteral("scene_signature")).toString();
    // Diagnostics are derived after load by CanvasRoute / CanvasWidget.
    v.frameBroken = false;
    v.sceneChanged = false;
    v.stale = false;
    v.staleReason.clear();
    return v;
}

QJsonObject CanvasLink::toJson() const
{
    QJsonObject json{
        {QStringLiteral("id"), id},
        {QStringLiteral("from"), fromId},
        {QStringLiteral("to"), toId},
        {QStringLiteral("label"), label},
    };
    // Loose associations keep the legacy encoding. Evidence locators are
    // serialized explicitly so they survive snapshots, curation and export.
    if (evidenceKind != QLatin1String("association")) {
        json.insert(QStringLiteral("evidence"), evidenceKind);
        if (!evidenceNoteId.isEmpty()) json.insert(QStringLiteral("evidence_note_id"), evidenceNoteId);
        if (!evidenceAnchorId.isEmpty()) json.insert(QStringLiteral("evidence_anchor_id"), evidenceAnchorId);
        if (!evidenceSourceId.isEmpty()) json.insert(QStringLiteral("evidence_source_id"), evidenceSourceId);
        if (!evidenceRevision.isEmpty()) json.insert(QStringLiteral("evidence_revision"), evidenceRevision);
        if (evidencePage >= 0) json.insert(QStringLiteral("evidence_page"), evidencePage);
        if (!evidenceRegion.isEmpty()) json.insert(QStringLiteral("evidence_region"), rectArray(evidenceRegion));
        if (evidencePolygon.size() >= 3) {
            json.insert(QStringLiteral("evidence_polygon"), pointArray(evidencePolygon));
        }
    }
    return json;
}

CanvasLink CanvasLink::fromJson(const QJsonObject &json)
{
    CanvasLink link;
    link.id = json.value(QStringLiteral("id")).toString();
    link.fromId = json.value(QStringLiteral("from")).toString();
    link.toId = json.value(QStringLiteral("to")).toString();
    link.label = json.value(QStringLiteral("label")).toString();
    if (link.label.trimmed().isEmpty()) link.label = QStringLiteral("supports");
    const QString evidence = json.value(QStringLiteral("evidence")).toString();
    if (evidence == QLatin1String("anchor") || evidence == QLatin1String("region")) {
        link.evidenceKind = evidence;
        link.evidenceNoteId = json.value(QStringLiteral("evidence_note_id")).toString();
        link.evidenceAnchorId = json.value(QStringLiteral("evidence_anchor_id")).toString();
        link.evidenceSourceId = json.value(QStringLiteral("evidence_source_id")).toString();
        link.evidenceRevision = json.value(QStringLiteral("evidence_revision")).toString();
        link.evidencePage = json.value(QStringLiteral("evidence_page")).toInt(-1);
        link.evidenceRegion = rectFromArray(json.value(QStringLiteral("evidence_region")).toArray());
        link.evidencePolygon = pointsFromArray(json.value(QStringLiteral("evidence_polygon")).toArray());
        if (link.evidenceKind == QLatin1String("anchor")
            && (link.evidenceNoteId.isEmpty() || link.evidenceAnchorId.isEmpty())) {
            link = CanvasLink();
            link.id = json.value(QStringLiteral("id")).toString();
            link.fromId = json.value(QStringLiteral("from")).toString();
            link.toId = json.value(QStringLiteral("to")).toString();
            link.label = json.value(QStringLiteral("label")).toString();
            if (link.label.trimmed().isEmpty()) link.label = QStringLiteral("supports");
        } else if (link.evidenceKind == QLatin1String("region")
                   && (link.evidencePage < 0
                       || (link.evidenceRegion.isEmpty() && link.evidencePolygon.size() < 3))) {
            link = CanvasLink();
            link.id = json.value(QStringLiteral("id")).toString();
            link.fromId = json.value(QStringLiteral("from")).toString();
            link.toId = json.value(QStringLiteral("to")).toString();
            link.label = json.value(QStringLiteral("label")).toString();
            if (link.label.trimmed().isEmpty()) link.label = QStringLiteral("supports");
        }
    }
    return link;
}

QString CanvasStage::displayName() const
{
    const QString trimmed = name.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("Stage") : trimmed;
}

QJsonObject CanvasStage::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), name},
        {QStringLiteral("role"), role},
        {QStringLiteral("decision"), decision},
        {QStringLiteral("snapshot"), snapshot},
        {QStringLiteral("show_in_process"), showInProcess},
        {QStringLiteral("order"), order},
        {QStringLiteral("created"), created.toString(Qt::ISODateWithMs)},
        {QStringLiteral("modified"), modified.toString(Qt::ISODateWithMs)},
    };
}

CanvasStage CanvasStage::fromJson(const QJsonObject &json)
{
    CanvasStage stage;
    stage.id = json.value(QStringLiteral("id")).toString();
    stage.name = json.value(QStringLiteral("name")).toString();
    stage.role = json.value(QStringLiteral("role")).toString(QStringLiteral("process"));
    if (stage.role != QLatin1String("process") && stage.role != QLatin1String("draft")
        && stage.role != QLatin1String("final")) {
        stage.role = QStringLiteral("process");
    }
    stage.decision = json.value(QStringLiteral("decision")).toString();
    stage.snapshot = json.value(QStringLiteral("snapshot")).toString();
    stage.showInProcess = json.value(QStringLiteral("show_in_process")).toBool(true);
    stage.order = json.value(QStringLiteral("order")).toInt(0);
    stage.created = QDateTime::fromString(json.value(QStringLiteral("created")).toString(),
                                          Qt::ISODateWithMs);
    stage.modified = QDateTime::fromString(json.value(QStringLiteral("modified")).toString(),
                                           Qt::ISODateWithMs);
    if (!stage.created.isValid()) stage.created = stage.modified;
    if (!stage.modified.isValid()) stage.modified = stage.created;
    return stage;
}

QString CanvasAlternative::displayName() const
{
    const QString trimmed = name.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("Alternative") : trimmed;
}

QJsonObject CanvasAlternative::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("group_id"), groupId},
        {QStringLiteral("name"), name},
        {QStringLiteral("status"), status},
        {QStringLiteral("decision"), decision},
        {QStringLiteral("snapshot"), snapshot},
        {QStringLiteral("frame"), rectArray(frame)},
        {QStringLiteral("show_in_process"), showInProcess},
        {QStringLiteral("order"), order},
        {QStringLiteral("created"), created.toString(Qt::ISODateWithMs)},
        {QStringLiteral("modified"), modified.toString(Qt::ISODateWithMs)},
    };
}

CanvasAlternative CanvasAlternative::fromJson(const QJsonObject &json)
{
    CanvasAlternative alt;
    alt.id = json.value(QStringLiteral("id")).toString();
    alt.groupId = json.value(QStringLiteral("group_id")).toString();
    alt.name = json.value(QStringLiteral("name")).toString();
    alt.status = json.value(QStringLiteral("status")).toString(QStringLiteral("rejected"));
    if (alt.status != QLatin1String("rejected") && alt.status != QLatin1String("exploration")
        && alt.status != QLatin1String("candidate") && alt.status != QLatin1String("selected")) {
        alt.status = QStringLiteral("rejected");
    }
    alt.decision = json.value(QStringLiteral("decision")).toString();
    alt.snapshot = json.value(QStringLiteral("snapshot")).toString();
    alt.frame = rectFromArray(json.value(QStringLiteral("frame")).toArray());
    if (alt.frame.width() <= 0 || alt.frame.height() <= 0) alt.frame = QRectF(0, 0, 320, 220);
    alt.showInProcess = json.value(QStringLiteral("show_in_process")).toBool(true);
    alt.order = json.value(QStringLiteral("order")).toInt(0);
    alt.created = QDateTime::fromString(json.value(QStringLiteral("created")).toString(),
                                         Qt::ISODateWithMs);
    alt.modified = QDateTime::fromString(json.value(QStringLiteral("modified")).toString(),
                                          Qt::ISODateWithMs);
    if (!alt.created.isValid()) alt.created = alt.modified;
    if (!alt.modified.isValid()) alt.modified = alt.created;
    return alt;
}

QString CanvasWork::displayTitle() const
{
    const QString trimmed = title.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("Untitled canvas") : trimmed;
}

qreal CanvasWork::contentHeight() const
{
    qreal bottom = 1440.0;
    for (const CanvasObject &object : objects) {
        bottom = qMax(bottom, object.y + object.h + (object.canvasBoard ? 0.0 : 160.0));
    }
    for (const CanvasView &view : views) {
        bottom = qMax(bottom, view.centerY + 300.0);
    }
    return bottom;
}

QJsonObject CanvasWork::toJson() const
{
    QJsonArray objectArray;
    for (const CanvasObject &object : objects) objectArray.append(object.toJson());
    QJsonArray groupArray;
    for (const CanvasGroup &group : groups) groupArray.append(group.toJson());
    QJsonArray viewArray;
    for (const CanvasView &view : views) viewArray.append(view.toJson());
    QJsonArray linkArray;
    for (const CanvasLink &link : links) linkArray.append(link.toJson());
    QJsonArray stageArray;
    for (const CanvasStage &stage : stages) stageArray.append(stage.toJson());
    QJsonArray alternativeArray;
    for (const CanvasAlternative &alt : alternatives) alternativeArray.append(alt.toJson());
    QJsonArray sourceArray;
    for (const QString &source : sources) sourceArray.append(source);
    QJsonObject sourceHashObject;
    for (auto it = sourceHashes.cbegin(); it != sourceHashes.cend(); ++it) {
        if (it.value().size() == 32 && !it.key().isEmpty()) {
            sourceHashObject.insert(it.key(), shaToHex(it.value()));
        }
    }
    return QJsonObject{
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("id"), id},
        {QStringLiteral("title"), title},
        {QStringLiteral("created"), created.toString(Qt::ISODateWithMs)},
        {QStringLiteral("modified"), modified.toString(Qt::ISODateWithMs)},
        {QStringLiteral("objects"), objectArray},
        {QStringLiteral("groups"), groupArray},
        {QStringLiteral("views"), viewArray},
        {QStringLiteral("links"), linkArray},
        {QStringLiteral("stages"), stageArray},
        {QStringLiteral("alternatives"), alternativeArray},
        {QStringLiteral("sources"), sourceArray},
        {QStringLiteral("source_hashes"), sourceHashObject},
    };
}

CanvasWork CanvasWork::fromJson(const QJsonObject &json)
{
    QJsonObject migrated = json;
    QString migrationError;
    if (!CanvasMigrations::migrateAndValidate(migrated, &migrationError)) {
        qWarning().noquote() << "canvas store: invalid Canvas schema:" << migrationError;
        return {};
    }
    CanvasWork canvas;
    canvas.schemaVersion = migrated.value(QStringLiteral("schema_version"))
                               .toInt(CanvasMigrations::kCurrentSchemaVersion);
    canvas.id = migrated.value(QStringLiteral("id")).toString();
    canvas.title = migrated.value(QStringLiteral("title")).toString();
    canvas.created = QDateTime::fromString(migrated.value(QStringLiteral("created")).toString(),
                                           Qt::ISODateWithMs);
    canvas.modified = QDateTime::fromString(migrated.value(QStringLiteral("modified")).toString(),
                                            Qt::ISODateWithMs);
    for (const QJsonValue &value : migrated.value(QStringLiteral("objects")).toArray()) {
        const CanvasObject object = CanvasObject::fromJson(value.toObject());
        if (object.id.isEmpty()) continue;
        const bool known = object.kind == QLatin1String("text")
            || object.kind == QLatin1String("label") || object.kind == QLatin1String("source")
            || object.kind == QLatin1String("shape") || object.kind == QLatin1String("connector")
            || object.kind == QLatin1String("visual") || object.kind == QLatin1String("drawing");
        if (!known) continue;
        if (object.kind == QLatin1String("source") && object.sourcePath.isEmpty()) continue;
        canvas.objects.append(object);
    }
    QSet<QString> objectIds;
    for (const CanvasObject &object : canvas.objects) objectIds.insert(object.id);
    for (const QJsonValue &value : migrated.value(QStringLiteral("groups")).toArray()) {
        CanvasGroup group = CanvasGroup::fromJson(value.toObject());
        if (group.id.isEmpty()) group.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVector<QString> kept;
        for (const QString &id : group.objectIds) {
            if (objectIds.contains(id) && !kept.contains(id)) kept.append(id);
        }
        group.objectIds = kept;
        if (!group.objectIds.isEmpty()) canvas.groups.append(group);
    }
    // Remove stale link ids from groups.
    QSet<QString> linkIds;
    for (const QJsonValue &value : migrated.value(QStringLiteral("links")).toArray()) {
        CanvasLink link = CanvasLink::fromJson(value.toObject());
        if (link.id.isEmpty()) link.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (!link.fromId.isEmpty() && !link.toId.isEmpty() && link.fromId != link.toId) {
            canvas.links.append(link);
            linkIds.insert(link.id);
        }
    }
    for (CanvasGroup &group : canvas.groups) {
        QVector<QString> keptLinks;
        for (const QString &id : group.linkIds) {
            if (linkIds.contains(id) && !keptLinks.contains(id)) keptLinks.append(id);
        }
        group.linkIds = keptLinks;
    }
    for (const QJsonValue &value : migrated.value(QStringLiteral("views")).toArray()) {
        CanvasView view = CanvasView::fromJson(value.toObject());
        if (view.id.isEmpty()) view.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        canvas.views.append(view);
    }

    for (const QJsonValue &value : migrated.value(QStringLiteral("stages")).toArray()) {
        CanvasStage stage = CanvasStage::fromJson(value.toObject());
        if (stage.id.isEmpty()) stage.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (stage.snapshot.isEmpty()) continue;
        canvas.stages.append(stage);
    }
    std::sort(canvas.stages.begin(), canvas.stages.end(),
              [](const CanvasStage &a, const CanvasStage &b) {
                  return a.order == b.order ? a.id < b.id : a.order < b.order;
              });
    for (int i = 0; i < canvas.stages.size(); ++i) canvas.stages[i].order = i;

    for (const QJsonValue &value : migrated.value(QStringLiteral("alternatives")).toArray()) {
        CanvasAlternative alt = CanvasAlternative::fromJson(value.toObject());
        if (alt.id.isEmpty()) alt.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (alt.groupId.isEmpty() || alt.snapshot.isEmpty()) continue;
        canvas.alternatives.append(alt);
    }
    std::sort(canvas.alternatives.begin(), canvas.alternatives.end(),
              [](const CanvasAlternative &a, const CanvasAlternative &b) {
                  return a.order == b.order ? a.id < b.id : a.order < b.order;
              });
    for (int i = 0; i < canvas.alternatives.size(); ++i) canvas.alternatives[i].order = i;

    for (const QJsonValue &value : migrated.value(QStringLiteral("sources")).toArray()) {
        const QString path = value.toString();
        if (!path.isEmpty() && !canvas.sources.contains(path)) canvas.sources.append(path);
    }
    const QJsonObject hashObject = migrated.value(QStringLiteral("source_hashes")).toObject();
    for (auto it = hashObject.constBegin(); it != hashObject.constEnd(); ++it) {
        const QByteArray sha = shaFromHex(it.value());
        if (sha.size() == 32) canvas.sourceHashes.insert(it.key(), sha);
    }
    // Reconcile the source manifest with object-level identities. A conflict
    // is preserved for verification to report rather than silently rewritten.
    for (CanvasObject &object : canvas.objects) {
        if (object.kind != QLatin1String("source") || object.sourcePath.isEmpty()) continue;
        if (!canvas.sources.contains(object.sourcePath)) canvas.sources.append(object.sourcePath);
        if (object.sourceSha256.size() == 32) {
            if (!canvas.sourceHashes.contains(object.sourcePath)) {
                canvas.sourceHashes.insert(object.sourcePath, object.sourceSha256);
            }
        } else if (canvas.sourceHashes.contains(object.sourcePath)) {
            object.sourceSha256 = canvas.sourceHashes.value(object.sourcePath);
        }
    }
    if (!canvas.created.isValid()) canvas.created = canvas.modified;
    if (!canvas.modified.isValid()) canvas.modified = canvas.created;
    if (!canvas.created.isValid()) canvas.created = canvas.modified = QDateTime::currentDateTime();
    return canvas;
}

CanvasStore::CanvasStore(QObject *parent)
    : QObject(parent)
    , m_directory(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                  + QStringLiteral("/canvases"))
{
    QDir().mkpath(m_directory);
    m_sourceLibraryPath = m_directory + QStringLiteral("/_library/identities.json");
    loadSourceLibrary();
    load();
}

QString CanvasStore::canvasesDirectory() const
{
    return m_directory;
}

const QVector<CanvasWork> &CanvasStore::canvases() const
{
    return m_canvases;
}

const CanvasWork *CanvasStore::canvas(const QString &id) const
{
    const int index = indexOf(id);
    return index >= 0 ? &m_canvases.at(index) : nullptr;
}

CanvasWork CanvasStore::createCanvas()
{
    CanvasWork canvas;
    canvas.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    canvas.title = QStringLiteral("Untitled canvas");
    canvas.created = canvas.modified = QDateTime::currentDateTime();
    m_canvases.append(canvas);
    save(canvas, false);
    emit canvasesChanged();
    return canvas;
}

bool CanvasStore::save(CanvasWork canvas, bool touch)
{
    const int index = indexOf(canvas.id);
    if (index < 0) return false;
    ensureSourceHashes(canvas);
    if (touch) canvas.modified = QDateTime::currentDateTime();
    QJsonObject serialized = canvas.toJson();
    QString validationError;
    if (!CanvasMigrations::migrateAndValidate(serialized, &validationError)) {
        qWarning().noquote() << "canvas store: refusing to save invalid Canvas" << canvas.id
                             << ":" << validationError;
        return false;
    }
    QSaveFile file(filePath(canvas.id));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    file.write(QJsonDocument(serialized).toJson(QJsonDocument::Indented));
    if (!file.commit()) return false;
    m_canvases[index] = canvas;
    emit canvasSaved(canvas.id);
    return true;
}

bool CanvasStore::remove(const QString &id)
{
    const int index = indexOf(id);
    if (index < 0) return false;
    if (!QFile::remove(filePath(id))) return false;
    QDir(m_directory + QLatin1Char('/') + id).removeRecursively();
    m_canvases.removeAt(index);
    emit canvasesChanged();
    return true;
}

QString CanvasStore::canvasDirectory(const QString &id) const
{
    return m_directory + QLatin1Char('/') + id;
}

QString CanvasStore::sourcesDirectory(const QString &id) const
{
    return canvasDirectory(id) + QStringLiteral("/sources");
}

QString CanvasStore::curatedDirectory(const QString &id) const
{
    return canvasDirectory(id) + QStringLiteral("/curated");
}

QString CanvasStore::writeCuratedSnapshot(const QString &canvasId, const QByteArray &json,
                                          QString *error) const
{
    if (canvasId.isEmpty() || json.isEmpty()) {
        if (error) *error = QStringLiteral("Empty curated snapshot.");
        return {};
    }
    // Only valid JSON is ever accepted; keep the exact bytes that were hashed.
    QJsonParseError parseError;
    const QJsonDocument parsed = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError || (!parsed.isObject() && !parsed.isArray())) {
        if (error) *error = QStringLiteral("Curated snapshot is not valid JSON.");
        return {};
    }
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(json, QCryptographicHash::Sha256).toHex());
    const QDir dir(curatedDirectory(canvasId));
    if (!dir.mkpath(QStringLiteral("."))) {
        if (error) *error = QStringLiteral("Could not create curated snapshot folder.");
        return {};
    }
    const QString path = dir.filePath(hash + QStringLiteral(".json.gz"));
    if (QFileInfo::exists(path)) {
        // Reuse an existing payload only if it verifies byte-for-byte.
        if (readCuratedSnapshot(canvasId, hash) == json) return hash;
    }
    const QByteArray compressed = qCompress(json, 6);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)
        || file.write(compressed) != compressed.size() || !file.commit()) {
        if (error) *error = QStringLiteral("Could not write curated snapshot.");
        return {};
    }
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::ReadUser
                                  | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    return hash;
}

QByteArray CanvasStore::readCuratedSnapshot(const QString &canvasId, const QString &hash,
                                            QString *error) const
{
    if (canvasId.isEmpty() || hash.size() != 64) {
        if (error) *error = QStringLiteral("Invalid curated snapshot reference.");
        return {};
    }
    for (QChar c : hash) {
        if (!((c >= QLatin1Char('0') && c <= QLatin1Char('9'))
              || (c >= QLatin1Char('a') && c <= QLatin1Char('f')))) {
            if (error) *error = QStringLiteral("Invalid curated snapshot reference.");
            return {};
        }
    }
    QFile file(QDir(curatedDirectory(canvasId)).filePath(hash + QStringLiteral(".json.gz")));
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Curated snapshot is missing.");
        return {};
    }
    const QByteArray raw = qUncompress(file.readAll());
    if (raw.isEmpty()) {
        if (error) *error = QStringLiteral("Curated snapshot is corrupt.");
        return {};
    }
    const QString actual = QString::fromLatin1(
        QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex());
    if (actual != hash) {
        if (error) *error = QStringLiteral("Curated snapshot failed its SHA-256 check.");
        return {};
    }
    return raw;
}

bool CanvasStore::ownsSource(const QString &id, const QString &path) const
{
    const QString dir = QDir(sourcesDirectory(id)).absolutePath() + QLatin1Char('/');
    return QFileInfo(path).absoluteFilePath().startsWith(dir);
}

QString CanvasStore::importSource(const QString &id, const QString &path) const
{
    if (ownsSource(id, path)) return path;
    const QFileInfo info(path);
    if (!info.isFile()) return {};
    QDir dir(sourcesDirectory(id));
    if (!dir.mkpath(QStringLiteral("."))) return {};
    // A canvas keeps private copies, but never duplicates an identical
    // revision already present in its source folder: dedupe by actual bytes.
    const QByteArray incomingSha = AnchorResolver::fileSha256(path);
    if (incomingSha.size() == 32) {
        for (const QFileInfo &existing : dir.entryInfoList(QDir::Files)) {
            if (AnchorResolver::fileSha256(existing.absoluteFilePath()) == incomingSha) {
                return existing.absoluteFilePath();
            }
        }
    }
    QString name = info.fileName();
    for (int n = 2; dir.exists(name); ++n) {
        name = QStringLiteral("%1-%2%3").arg(info.completeBaseName()).arg(n)
                   .arg(info.suffix().isEmpty() ? QString() : QStringLiteral(".") + info.suffix());
    }
    const QString target = dir.filePath(name);
    if (!QFile::copy(path, target)) return {};
    QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::ReadUser
                                  | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    return target;
}

void CanvasStore::loadSourceLibrary()
{
    m_sourceLibraryIds.clear();
    QFile file(m_sourceLibraryPath);
    if (!file.open(QIODevice::ReadOnly)) return;
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        qWarning().noquote() << "canvas store: skipping corrupt source-library registry"
                             << m_sourceLibraryPath << ":" << parseError.errorString();
        return;
    }
    const QJsonObject ids = doc.object().value(QStringLiteral("identities")).toObject();
    for (auto it = ids.constBegin(); it != ids.constEnd(); ++it) {
        const QByteArray sha = shaFromHex(it.key());
        const QString id = it.value().toString();
        if (sha.size() == 32 && !id.isEmpty()) m_sourceLibraryIds.insert(sha, id);
    }
}

void CanvasStore::saveSourceLibrary() const
{
    QDir dir(QFileInfo(m_sourceLibraryPath).absolutePath());
    if (!dir.mkpath(QStringLiteral("."))) return;
    QJsonObject ids;
    for (auto it = m_sourceLibraryIds.cbegin(); it != m_sourceLibraryIds.cend(); ++it) {
        ids.insert(QString::fromLatin1(it.key().toHex()), it.value());
    }
    const QJsonDocument doc(QJsonObject{{QStringLiteral("format"), 1},
                                        {QStringLiteral("identities"), ids}});
    QSaveFile file(m_sourceLibraryPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    const QByteArray bytes = doc.toJson(QJsonDocument::Indented);
    if (file.write(bytes) == bytes.size()) file.commit();
}

QString CanvasStore::sourceLibraryId(const QByteArray &sha, const QString &preferredId)
{
    if (sha.size() != 32) return {};
    const QString fallback = QStringLiteral("sha256:") + QString::fromLatin1(sha.toHex());
    const auto existing = m_sourceLibraryIds.constFind(sha);
    if (!preferredId.isEmpty()) {
        // Bind the revision to the existing SourceInfo identity (DOI/arXiv
        // id) when known. Conflicting aliases for the same bytes keep the
        // first explicit library binding rather than minting another ID.
        if (existing == m_sourceLibraryIds.cend() || existing.value() == preferredId
            || existing.value() == fallback) {
            if (existing == m_sourceLibraryIds.cend() || existing.value() != preferredId) {
                m_sourceLibraryIds.insert(sha, preferredId);
                saveSourceLibrary();
            }
            return preferredId;
        }
        return existing.value();
    }
    if (existing != m_sourceLibraryIds.cend()) return existing.value();
    return fallback;
}

void CanvasStore::ensureSourceHashes(CanvasWork &canvas)
{
    for (CanvasObject &object : canvas.objects) {
        if (object.kind != QLatin1String("source") || object.sourcePath.isEmpty()) continue;
        if (!canvas.sources.contains(object.sourcePath)) canvas.sources.append(object.sourcePath);
        QByteArray expected = object.sourceSha256;
        if (expected.size() != 32 && canvas.sourceHashes.contains(object.sourcePath)) {
            expected = canvas.sourceHashes.value(object.sourcePath);
        }
        if (expected.size() != 32 && QFileInfo::exists(object.sourcePath)) {
            // Legacy Work: bind the current bytes once; export verification
            // always recalculates the actual bytes without a metadata cache.
            expected = AnchorResolver::fileSha256(object.sourcePath);
        }
        if (expected.size() == 32) {
            if (object.sourceSha256.size() != 32) object.sourceSha256 = expected;
            if (!canvas.sourceHashes.contains(object.sourcePath)) {
                canvas.sourceHashes.insert(object.sourcePath, object.sourceSha256);
            }
        }
        const QString hex = object.sourceSha256.size() == 32
            ? QString::fromLatin1(object.sourceSha256.toHex()) : QString();
        if (!hex.isEmpty()) {
            if (object.sourceRevision.isEmpty()) object.sourceRevision = hex;
            const QString libraryId = sourceLibraryId(object.sourceSha256);
            if (object.sourceId.isEmpty()
                || (object.sourceId.startsWith(QStringLiteral("sha256:"))
                    && libraryId != object.sourceId)) {
                object.sourceId = libraryId;
            }
        }
    }
}

bool CanvasStore::bindLegacySources(QJsonObject &json, const QHash<QString, QByteArray> &known)
{
    if (json.value(QStringLiteral("schema_version")).toInt(1) > 1) return false;
    QJsonObject manifest = json.value(QStringLiteral("source_hashes")).toObject();
    bool bound = false;
    for (const QJsonValue &value : json.value(QStringLiteral("objects")).toArray()) {
        const QJsonObject object = value.toObject();
        const QString path = object.value(QStringLiteral("source_path")).toString();
        if (object.value(QStringLiteral("kind")).toString() != QLatin1String("source")
            || path.isEmpty() || manifest.contains(path)
            || !object.value(QStringLiteral("source_sha256")).toString().isEmpty()) {
            continue;
        }
        QByteArray sha = known.value(path);
        if (sha.size() != 32 && QFileInfo::exists(path)) sha = AnchorResolver::fileSha256(path);
        if (sha.size() != 32) continue; // missing file: validation reports it
        manifest.insert(path, QString::fromLatin1(sha.toHex()));
        bound = true;
    }
    if (bound) json.insert(QStringLiteral("source_hashes"), manifest);
    return bound;
}

bool CanvasStore::verifySourceManifest(const CanvasWork &canvas, QStringList *errors) const
{
    return CanvasValidation::verifyWorkSources(canvas, errors);
}

void CanvasStore::load()
{
    m_canvases.clear();
    QVector<CanvasWork> bound;
    const QDir dir(m_directory);
    for (const QFileInfo &info : dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning().noquote() << "canvas store: cannot read" << info.filePath() << ":"
                                 << file.errorString() << "(skipped)";
            continue;
        }
        QJsonParseError error;
        const QJsonDocument json = QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error != QJsonParseError::NoError || !json.isObject()) {
            qWarning().noquote() << "canvas store: skipping corrupt record"
                                 << info.filePath() << ":" << error.errorString();
            continue;
        }
        QJsonObject migrated = json.object();
        const bool newlyBound = bindLegacySources(migrated);
        QString schemaError;
        if (!CanvasMigrations::migrateAndValidate(migrated, &schemaError)) {
            qWarning().noquote() << "canvas store: skipping invalid record"
                                 << info.filePath() << ":" << schemaError;
            continue;
        }
        CanvasWork canvas = CanvasWork::fromJson(migrated);
        if (canvas.id.isEmpty() || canvas.id != info.completeBaseName()) {
            qWarning().noquote() << "canvas store: skipping record with mismatched id"
                                 << info.filePath();
            continue;
        }
        ensureSourceHashes(canvas);
        m_canvases.append(canvas);
        if (newlyBound) bound.append(canvas);
    }
    // Bind once: from now on replaced bytes are noticed.
    for (const CanvasWork &canvas : std::as_const(bound)) save(canvas, false);
}

QString CanvasStore::filePath(const QString &id) const
{
    return m_directory + QLatin1Char('/') + id + QStringLiteral(".json");
}

int CanvasStore::indexOf(const QString &id) const
{
    for (int i = 0; i < m_canvases.size(); ++i) {
        if (m_canvases.at(i).id == id) return i;
    }
    return -1;
}
