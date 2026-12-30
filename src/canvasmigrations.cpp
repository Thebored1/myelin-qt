#include "canvasmigrations.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QJsonArray>
#include <cmath>
#include <QSet>
#include <QStringList>

namespace {

bool fail(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}

QString shaFromObject(const QJsonObject &object, const QJsonObject &manifest)
{
    const QString direct = object.value(QStringLiteral("source_sha256")).toString().toLower();
    if (direct.size() == 64) return direct;
    const QString path = object.value(QStringLiteral("source_path")).toString();
    if (!path.isEmpty()) {
        const QString manifestSha = manifest.value(path).toString().toLower();
        if (manifestSha.size() == 64) return manifestSha;
    }
    return {};
}

bool migrateV1ToV2(QJsonObject &json, QString *error)
{
    QJsonObject manifest = json.value(QStringLiteral("source_hashes")).toObject();
    QJsonArray objects = json.value(QStringLiteral("objects")).toArray();
    for (int i = 0; i < objects.size(); ++i) {
        QJsonObject object = objects.at(i).toObject();
        if (object.value(QStringLiteral("kind")).toString() == QLatin1String("source")) {
            const QString sha = shaFromObject(object, manifest);
            const QString path = object.value(QStringLiteral("source_path")).toString();
            if (!sha.isEmpty()) {
                if (!manifest.contains(path)) manifest.insert(path, sha);
                object.insert(QStringLiteral("source_sha256"), sha);
                if (object.value(QStringLiteral("source_revision")).toString().isEmpty()) {
                    object.insert(QStringLiteral("source_revision"), sha);
                }
                if (object.value(QStringLiteral("source_id")).toString().isEmpty()) {
                    object.insert(QStringLiteral("source_id"), QStringLiteral("sha256:") + sha);
                }
                objects[i] = object;
            }
        }
    }
    json.insert(QStringLiteral("objects"), objects);
    json.insert(QStringLiteral("source_hashes"), manifest);

    // Route diagnostics are derived from signatures, never authoritative.
    QJsonArray views = json.value(QStringLiteral("views")).toArray();
    for (int i = 0; i < views.size(); ++i) {
        QJsonObject view = views.at(i).toObject();
        for (const char *key : {"frame_broken", "scene_changed", "stale", "stale_reason"}) {
            view.remove(QLatin1String(key));
        }
        views[i] = view;
    }
    json.insert(QStringLiteral("views"), views);

    // Explicit evidence kind; missing means a loose whole-object association.
    QJsonArray links = json.value(QStringLiteral("links")).toArray();
    for (int i = 0; i < links.size(); ++i) {
        QJsonObject link = links.at(i).toObject();
        if (link.value(QStringLiteral("evidence")).toString().isEmpty()) {
            for (const char *key : {"evidence_note_id", "evidence_anchor_id", "evidence_source_id",
                                    "evidence_revision", "evidence_page", "evidence_region",
                                    "evidence_polygon"}) {
                link.remove(QLatin1String(key));
            }
        } else if (link.value(QStringLiteral("evidence")).toString() != QLatin1String("anchor")
                   && link.value(QStringLiteral("evidence")).toString() != QLatin1String("region")) {
            link.remove(QStringLiteral("evidence"));
        }
        links[i] = link;
    }
    json.insert(QStringLiteral("links"), links);
    json.insert(QStringLiteral("schema_version"), 2);
    Q_UNUSED(error);
    return true;
}

bool migrateV2ToV3(QJsonObject &json, QString *error)
{
    // v3 adds native drawing objects with freehand strokes. v2 objects have no
    // drawing payload; drop any stray stroke field deterministically so old
    // Works normalize to the v3 shape. Drawing kind itself remains invalid if
    // hand-authored into a v2 record without going through authoring.
    QJsonArray objects = json.value(QStringLiteral("objects")).toArray();
    bool changed = false;
    for (int i = 0; i < objects.size(); ++i) {
        QJsonObject object = objects.at(i).toObject();
        if (object.contains(QStringLiteral("strokes"))) {
            object.remove(QStringLiteral("strokes"));
            objects[i] = object;
            changed = true;
        }
    }
    if (changed) json.insert(QStringLiteral("objects"), objects);
    json.insert(QStringLiteral("schema_version"), 3);
    Q_UNUSED(error);
    return true;
}

bool migrateV3ToV4(QJsonObject &json, QString *error)
{
    // v4 adds the optional whole-canvas drawing board flag. v3 Works have no
    // board; normalize by stamping the version while leaving all objects as-is.
    json.insert(QStringLiteral("schema_version"), 4);
    Q_UNUSED(error);
    return true;
}

bool migrateV4ToV5(QJsonObject &json, QString *error)
{
    // v5 adds optional text colour, font family and rotation. v4 objects have
    // none of them; drop any stray field so an old Work looks as it did.
    QJsonArray objects = json.value(QStringLiteral("objects")).toArray();
    bool changed = false;
    for (int i = 0; i < objects.size(); ++i) {
        QJsonObject object = objects.at(i).toObject();
        for (const char *key : {"text_color", "font_family", "rotation"}) {
            if (!object.contains(QLatin1String(key))) continue;
            object.remove(QLatin1String(key));
            objects[i] = object;
            changed = true;
        }
    }
    if (changed) json.insert(QStringLiteral("objects"), objects);
    json.insert(QStringLiteral("schema_version"), 5);
    Q_UNUSED(error);
    return true;
}

} // namespace

namespace CanvasMigrations {

bool migrate(QJsonObject &json, QString *error)
{
    int version = json.value(QStringLiteral("schema_version")).toInt(1);
    if (version <= 0) version = 1;
    if (version > kCurrentSchemaVersion) {
        return fail(error, QStringLiteral("Canvas schema version %1 is newer than this build (%2)")
                               .arg(version).arg(kCurrentSchemaVersion));
    }
    if (version < 1) version = 1;
    while (version < kCurrentSchemaVersion) {
        if (version == 1) {
            if (!migrateV1ToV2(json, error)) return false;
        } else if (version == 2) {
            if (!migrateV2ToV3(json, error)) return false;
        } else if (version == 3) {
            if (!migrateV3ToV4(json, error)) return false;
        } else if (version == 4) {
            if (!migrateV4ToV5(json, error)) return false;
        }
        ++version;
        json.insert(QStringLiteral("schema_version"), version);
    }
    return true;
}

bool validate(const QJsonObject &json, QString *error)
{
    if (json.value(QStringLiteral("schema_version")).toInt(0) != kCurrentSchemaVersion) {
        return fail(error, QStringLiteral("Canvas schema_version must be %1")
                               .arg(kCurrentSchemaVersion));
    }
    if (json.value(QStringLiteral("id")).toString().isEmpty()) {
        return fail(error, QStringLiteral("Canvas id is required"));
    }
    for (const char *key : {"objects", "groups", "views", "links", "sources"}) {
        if (json.contains(QLatin1String(key)) && !json.value(QLatin1String(key)).isArray()) {
            return fail(error, QStringLiteral("Canvas %1 must be an array").arg(QLatin1String(key)));
        }
    }
    if (json.contains(QStringLiteral("source_hashes"))
        && !json.value(QStringLiteral("source_hashes")).isObject()) {
        return fail(error, QStringLiteral("Canvas source_hashes must be an object"));
    }
    auto finiteNumber = [](const QJsonValue &value) {
        return value.isDouble() && std::isfinite(value.toDouble());
    };
    auto finiteRect = [&finiteNumber](const QJsonValue &value, qreal minW, qreal minH) {
        const QJsonArray a = value.toArray();
        if (a.size() != 4) return false;
        for (const QJsonValue &v : a) if (!finiteNumber(v)) return false;
        return a.at(2).toDouble() >= minW && a.at(3).toDouble() >= minH;
    };
    auto isHex64 = [](const QString &text) {
        if (text.size() != 64) return false;
        for (QChar c : text) {
            const ushort u = c.unicode();
            if (!((u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F')))
                return false;
        }
        return true;
    };
    // "#rrggbb", so every reader paints the same colour.
    auto isHexColor = [](const QString &text) {
        if (text.size() != 7 || text.at(0) != QLatin1Char('#')) return false;
        for (int i = 1; i < 7; ++i) {
            const ushort u = text.at(i).toLower().unicode();
            if (!((u >= '0' && u <= '9') || (u >= 'a' && u <= 'f'))) return false;
        }
        return true;
    };
    // A plain family name: it ends up inside a quoted CSS font in exports.
    auto isFontFamily = [](const QString &text) {
        if (text.trimmed().isEmpty() || text.size() > 128) return false;
        for (QChar c : text) {
            if (c.unicode() < 0x20 || c == QLatin1Char('"') || c == QLatin1Char('\\')
                || c == QLatin1Char(';')) return false;
        }
        return true;
    };
    auto validNormalizedPoints = [&finiteNumber](const QJsonValue &value, int minCount) {
        const QJsonArray points = value.toArray();
        if (points.size() < minCount) return false;
        for (const QJsonValue &p : points) {
            const QJsonArray pair = p.toArray();
            if (pair.size() != 2 || !finiteNumber(pair.at(0)) || !finiteNumber(pair.at(1))) return false;
            const qreal x = pair.at(0).toDouble(), y = pair.at(1).toDouble();
            if (x < -0.001 || x > 1.001 || y < -0.001 || y > 1.001) return false;
        }
        return true;
    };
    const QJsonObject manifest = json.value(QStringLiteral("source_hashes")).toObject();
    const QJsonArray sources = json.value(QStringLiteral("sources")).toArray();
    QSet<QString> sourceSet;
    for (const QJsonValue &v : sources) {
        const QString path = v.toString();
        if (path.isEmpty()) return fail(error, QStringLiteral("Canvas source list has empty path"));
        sourceSet.insert(path);
    }

    QSet<QString> objectIds;
    bool canvasBoardSeen = false;
    QVector<QJsonObject> objects;
    for (const QJsonValue &value : json.value(QStringLiteral("objects")).toArray()) {
        if (!value.isObject()) return fail(error, QStringLiteral("Canvas object must be an object"));
        const QJsonObject object = value.toObject();
        objects.append(object);
        const QString id = object.value(QStringLiteral("id")).toString();
        if (id.isEmpty()) return fail(error, QStringLiteral("Canvas object lacks id"));
        if (objectIds.contains(id)) return fail(error, QStringLiteral("Duplicate Canvas object id %1").arg(id));
        objectIds.insert(id);
        const QString kind = object.value(QStringLiteral("kind")).toString();
        static const QSet<QString> kinds{
            QStringLiteral("text"), QStringLiteral("label"), QStringLiteral("source"),
            QStringLiteral("shape"), QStringLiteral("connector"), QStringLiteral("visual"),
            QStringLiteral("drawing")};
        if (!kinds.contains(kind)) return fail(error, QStringLiteral("Canvas object %1 has unknown kind %2").arg(id, kind));
        if (object.contains(QStringLiteral("canvas_board"))) {
            if (!object.value(QStringLiteral("canvas_board")).isBool()) {
                return fail(error, QStringLiteral("Canvas object %1 has invalid canvas_board flag").arg(id));
            }
            if (object.value(QStringLiteral("canvas_board")).toBool()
                && kind != QLatin1String("drawing")) {
                return fail(error, QStringLiteral("Canvas object %1 is not a drawing but claims the canvas board").arg(id));
            }
            if (object.value(QStringLiteral("canvas_board")).toBool()) {
                if (canvasBoardSeen) {
                    return fail(error, QStringLiteral("Canvas has more than one canvas drawing board"));
                }
                canvasBoardSeen = true;
            }
        }
        if (kind != QLatin1String("drawing") && object.contains(QStringLiteral("strokes"))) {
            return fail(error, QStringLiteral("Canvas object %1 has strokes but is not a drawing").arg(id));
        }
        for (const char *f : {"x", "y", "w", "h"}) {
            if (!finiteNumber(object.value(QLatin1String(f)))) {
                return fail(error, QStringLiteral("Canvas object %1 has invalid geometry %2").arg(id, QLatin1String(f)));
            }
        }
        if (object.value(QStringLiteral("w")).toDouble() <= 0
            || object.value(QStringLiteral("h")).toDouble() <= 0) {
            return fail(error, QStringLiteral("Canvas object %1 must have positive size").arg(id));
        }
        if (object.contains(QStringLiteral("rotation"))) {
            const QJsonValue rotation = object.value(QStringLiteral("rotation"));
            if (!finiteNumber(rotation) || std::abs(rotation.toDouble()) > 360.0) {
                return fail(error, QStringLiteral("Canvas object %1 has invalid rotation").arg(id));
            }
            if (rotation.toDouble() != 0.0
                && (kind == QLatin1String("connector")
                    || object.value(QStringLiteral("canvas_board")).toBool())) {
                return fail(error, QStringLiteral("Canvas object %1 cannot be rotated").arg(id));
            }
        }
        const QJsonValue textColor = object.value(QStringLiteral("text_color"));
        if (!textColor.isUndefined() && !isHexColor(textColor.toString())) {
            return fail(error, QStringLiteral("Canvas object %1 has invalid text_color").arg(id));
        }
        const QJsonValue fontFamily = object.value(QStringLiteral("font_family"));
        if (!fontFamily.isUndefined() && !isFontFamily(fontFamily.toString())) {
            return fail(error, QStringLiteral("Canvas object %1 has invalid font_family").arg(id));
        }
        if (object.contains(QStringLiteral("opacity"))) {
            const QJsonValue op = object.value(QStringLiteral("opacity"));
            if (!finiteNumber(op) || op.toDouble() < 0.0 || op.toDouble() > 1.0) {
                return fail(error, QStringLiteral("Canvas object %1 has invalid opacity").arg(id));
            }
        }
        if (kind == QLatin1String("source")) {
            const QString path = object.value(QStringLiteral("source_path")).toString();
            const QString sha = object.value(QStringLiteral("source_sha256")).toString();
            const QString revision = object.value(QStringLiteral("source_revision")).toString();
            const QString sourceId = object.value(QStringLiteral("source_id")).toString();
            if (path.isEmpty() || !sourceSet.contains(path)) {
                return fail(error, QStringLiteral("Canvas Source object %1 lacks a recorded source_path").arg(id));
            }
            if (!isHex64(sha) || revision.compare(sha, Qt::CaseInsensitive) != 0) {
                return fail(error, QStringLiteral("Canvas Source object %1 lacks a matching immutable revision").arg(id));
            }
            if (sourceId.isEmpty()) {
                return fail(error, QStringLiteral("Canvas Source object %1 lacks a Source-library identity").arg(id));
            }
            if (manifest.value(path).toString().compare(sha, Qt::CaseInsensitive) != 0) {
                return fail(error, QStringLiteral("Canvas Source manifest disagrees with object %1").arg(id));
            }
            if (object.contains(QStringLiteral("source_rect"))
                && !finiteRect(object.value(QStringLiteral("source_rect")), 0.0001, 0.0001)) {
                return fail(error, QStringLiteral("Canvas Source object %1 has invalid source_rect").arg(id));
            }
        } else if (kind == QLatin1String("shape") || kind == QLatin1String("connector")) {
            static const QSet<QString> shapes{
                QStringLiteral("rect"), QStringLiteral("ellipse"), QStringLiteral("frame"),
                QStringLiteral("line"), QStringLiteral("arrow"), QStringLiteral("polygon"),
                QStringLiteral("connector")};
            const QString shape = object.value(QStringLiteral("shape")).toString();
            if (!shape.isEmpty() && !shapes.contains(shape)) {
                return fail(error, QStringLiteral("Canvas object %1 has unknown shape %2").arg(id, shape));
            }
            if (object.contains(QStringLiteral("points"))
                && !validNormalizedPoints(object.value(QStringLiteral("points")), 0)) {
                return fail(error, QStringLiteral("Canvas object %1 has invalid normalized points").arg(id));
            }
        } else if (kind == QLatin1String("visual")) {
            static const QSet<QString> visuals{
                QStringLiteral("timeline"), QStringLiteral("matrix"), QStringLiteral("radar"),
                QStringLiteral("map"), QStringLiteral("relations")};
            const QString visual = object.value(QStringLiteral("visual_kind")).toString();
            if (!visuals.contains(visual)) {
                return fail(error, QStringLiteral("Canvas visual %1 has unknown visual_kind %2").arg(id, visual));
            }
            if ((object.contains(QStringLiteral("data"))
                 && !object.value(QStringLiteral("data")).isObject())
                || (object.contains(QStringLiteral("recipe"))
                    && !object.value(QStringLiteral("recipe")).isObject())) {
                return fail(error, QStringLiteral("Canvas visual %1 must keep data and recipe objects").arg(id));
            }
        } else if (kind == QLatin1String("drawing")) {
            if (!object.contains(QStringLiteral("strokes"))
                || !object.value(QStringLiteral("strokes")).isArray()) {
                return fail(error, QStringLiteral("Canvas drawing %1 must carry a strokes array").arg(id));
            }
            const QJsonArray strokes = object.value(QStringLiteral("strokes")).toArray();
            if (strokes.size() > 4096) {
                return fail(error, QStringLiteral("Canvas drawing %1 has too many strokes").arg(id));
            }
            QSet<QString> strokeIds;
            for (const QJsonValue &strokeValue : strokes) {
                if (!strokeValue.isObject()) {
                    return fail(error, QStringLiteral("Canvas drawing %1 has a non-object stroke").arg(id));
                }
                const QJsonObject stroke = strokeValue.toObject();
                const QString strokeId = stroke.value(QStringLiteral("id")).toString();
                if (strokeId.isEmpty() || strokeIds.contains(strokeId)) {
                    return fail(error, QStringLiteral("Canvas drawing %1 has missing/duplicate stroke id").arg(id));
                }
                strokeIds.insert(strokeId);
                const QJsonValue pointsValue = stroke.value(QStringLiteral("points"));
                if (!pointsValue.isArray() || !validNormalizedPoints(pointsValue, 1)
                    || pointsValue.toArray().size() > 8192) {
                    return fail(error, QStringLiteral("Canvas drawing %1 stroke %2 has invalid points")
                                           .arg(id, strokeId));
                }
                const int pointCount = pointsValue.toArray().size();
                if (stroke.contains(QStringLiteral("pressures"))) {
                    const QJsonArray pressures = stroke.value(QStringLiteral("pressures")).toArray();
                    if (!stroke.value(QStringLiteral("pressures")).isArray()
                        || pressures.size() != pointCount) {
                        return fail(error, QStringLiteral("Canvas drawing %1 stroke %2 has mismatched pressures")
                                               .arg(id, strokeId));
                    }
                    for (const QJsonValue &pressure : pressures) {
                        if (!finiteNumber(pressure) || pressure.toDouble() < 0.0
                            || pressure.toDouble() > 1.0) {
                            return fail(error, QStringLiteral("Canvas drawing %1 stroke %2 has invalid pressure")
                                                   .arg(id, strokeId));
                        }
                    }
                }
                const QJsonValue color = stroke.value(QStringLiteral("color"));
                if (!color.isString() || color.toString().isEmpty() || color.toString().size() > 64) {
                    return fail(error, QStringLiteral("Canvas drawing %1 stroke %2 has invalid color")
                                           .arg(id, strokeId));
                }
                const QJsonValue width = stroke.value(QStringLiteral("width"));
                if (!finiteNumber(width) || width.toDouble() <= 0.0 || width.toDouble() > 512.0) {
                    return fail(error, QStringLiteral("Canvas drawing %1 stroke %2 has invalid width")
                                           .arg(id, strokeId));
                }
                if (stroke.contains(QStringLiteral("opacity"))) {
                    const QJsonValue opacity = stroke.value(QStringLiteral("opacity"));
                    if (!finiteNumber(opacity) || opacity.toDouble() < 0.0
                        || opacity.toDouble() > 1.0) {
                        return fail(error, QStringLiteral("Canvas drawing %1 stroke %2 has invalid opacity")
                                               .arg(id, strokeId));
                    }
                }
            }
        }
        if (kind == QLatin1String("text") || kind == QLatin1String("label")) {
            if (!object.value(QStringLiteral("text")).isString()) {
                return fail(error, QStringLiteral("Canvas text object %1 lacks text").arg(id));
            }
            if (object.contains(QStringLiteral("font_size"))
                && (!finiteNumber(object.value(QStringLiteral("font_size")))
                    || object.value(QStringLiteral("font_size")).toDouble() <= 0)) {
                return fail(error, QStringLiteral("Canvas text object %1 has invalid font size").arg(id));
            }
        }
        if (object.contains(QStringLiteral("mask"))) {
            const QString mask = object.value(QStringLiteral("mask")).toString();
            if (!mask.isEmpty() && mask != QLatin1String("none")
                && mask != QLatin1String("rect") && mask != QLatin1String("ellipse")
                && mask != QLatin1String("polygon")) {
                return fail(error, QStringLiteral("Canvas object %1 has unknown mask").arg(id));
            }
        }
        if (object.contains(QStringLiteral("mask_rect"))
            && !finiteRect(object.value(QStringLiteral("mask_rect")), 0.0, 0.0)) {
            return fail(error, QStringLiteral("Canvas object %1 has invalid mask_rect").arg(id));
        }
        if (object.contains(QStringLiteral("mask_polygon"))
            && !validNormalizedPoints(object.value(QStringLiteral("mask_polygon")), 3)) {
            return fail(error, QStringLiteral("Canvas object %1 has invalid mask_polygon").arg(id));
        }
    }
    for (const QJsonObject &object : std::as_const(objects)) {
        if (object.value(QStringLiteral("kind")).toString() != QLatin1String("connector")) continue;
        for (const char *endpoint : {"from_id", "to_id"}) {
            const QString ref = object.value(QLatin1String(endpoint)).toString();
            if (!ref.isEmpty() && !objectIds.contains(ref)) {
                return fail(error, QStringLiteral("Canvas connector %1 references missing object %2")
                                       .arg(object.value(QStringLiteral("id")).toString(), ref));
            }
        }
    }

    QSet<QString> linkIds;
    QVector<QJsonObject> links;
    for (const QJsonValue &value : json.value(QStringLiteral("links")).toArray()) {
        if (!value.isObject()) return fail(error, QStringLiteral("Canvas link must be an object"));
        const QJsonObject link = value.toObject();
        links.append(link);
        const QString id = link.value(QStringLiteral("id")).toString();
        if (id.isEmpty()) return fail(error, QStringLiteral("Canvas link lacks id"));
        if (linkIds.contains(id)) return fail(error, QStringLiteral("Duplicate Canvas link id %1").arg(id));
        linkIds.insert(id);
        if (!objectIds.contains(link.value(QStringLiteral("from")).toString())
            || !objectIds.contains(link.value(QStringLiteral("to")).toString())) {
            return fail(error, QStringLiteral("Canvas link %1 references a missing endpoint").arg(id));
        }
        const QString evidence = link.value(QStringLiteral("evidence")).toString();
        if (!evidence.isEmpty() && evidence != QLatin1String("anchor")
            && evidence != QLatin1String("region")) {
            return fail(error, QStringLiteral("Canvas link %1 has unknown evidence kind").arg(id));
        }
        if (evidence == QLatin1String("anchor")) {
            if (link.value(QStringLiteral("evidence_note_id")).toString().isEmpty()
                || link.value(QStringLiteral("evidence_anchor_id")).toString().isEmpty()
                || !isHex64(link.value(QStringLiteral("evidence_revision")).toString())) {
                return fail(error, QStringLiteral("Canvas anchor evidence link %1 lacks locator identity").arg(id));
            }
        } else if (evidence == QLatin1String("region")) {
            const bool rectOk = link.contains(QStringLiteral("evidence_region"))
                && finiteRect(link.value(QStringLiteral("evidence_region")), 0.0001, 0.0001);
            const bool polyOk = link.contains(QStringLiteral("evidence_polygon"))
                && validNormalizedPoints(link.value(QStringLiteral("evidence_polygon")), 3);
            if (!link.value(QStringLiteral("evidence_page")).isDouble()
                || link.value(QStringLiteral("evidence_page")).toInt(-1) < 0
                || !isHex64(link.value(QStringLiteral("evidence_revision")).toString())
                || (!rectOk && !polyOk)) {
                return fail(error, QStringLiteral("Canvas region evidence link %1 has invalid locator").arg(id));
            }
        }
    }

    QSet<QString> groupIds;
    for (const QJsonValue &value : json.value(QStringLiteral("groups")).toArray()) {
        if (!value.isObject()) return fail(error, QStringLiteral("Canvas group must be an object"));
        const QJsonObject group = value.toObject();
        const QString id = group.value(QStringLiteral("id")).toString();
        if (id.isEmpty() || groupIds.contains(id)) {
            return fail(error, QStringLiteral("Canvas group has missing/duplicate id"));
        }
        groupIds.insert(id);
        const QJsonArray members = group.value(QStringLiteral("objects")).toArray();
        if (members.isEmpty()) return fail(error, QStringLiteral("Canvas group %1 is empty").arg(id));
        for (const QJsonValue &m : members) {
            if (!objectIds.contains(m.toString())) {
                return fail(error, QStringLiteral("Canvas group %1 references missing object %2")
                                       .arg(id, m.toString()));
            }
        }
        for (const QJsonValue &l : group.value(QStringLiteral("links")).toArray()) {
            if (!linkIds.contains(l.toString())) {
                return fail(error, QStringLiteral("Canvas group %1 references missing link %2")
                                       .arg(id, l.toString()));
            }
        }
    }

    QSet<QString> viewIds;
    for (const QJsonValue &value : json.value(QStringLiteral("views")).toArray()) {
        if (!value.isObject()) return fail(error, QStringLiteral("Canvas view must be an object"));
        const QJsonObject view = value.toObject();
        const QString id = view.value(QStringLiteral("id")).toString();
        if (id.isEmpty() || viewIds.contains(id)) {
            return fail(error, QStringLiteral("Canvas view has missing/duplicate id"));
        }
        viewIds.insert(id);
        for (const char *f : {"center_x", "center_y", "zoom"}) {
            if (!finiteNumber(view.value(QLatin1String(f)))) {
                return fail(error, QStringLiteral("Canvas view %1 has invalid %2").arg(id, QLatin1String(f)));
            }
        }
        if (view.value(QStringLiteral("zoom")).toDouble() <= 0) {
            return fail(error, QStringLiteral("Canvas view %1 has non-positive zoom").arg(id));
        }
        if (view.contains(QStringLiteral("frame"))
            && !finiteRect(view.value(QStringLiteral("frame")), 0.0001, 0.0001)) {
            return fail(error, QStringLiteral("Canvas view %1 has invalid intended frame").arg(id));
        }
        if (view.contains(QStringLiteral("reference_aspect"))) {
            const QJsonValue a = view.value(QStringLiteral("reference_aspect"));
            if (!finiteNumber(a) || a.toDouble() < 0) {
                return fail(error, QStringLiteral("Canvas view %1 has invalid reference_aspect").arg(id));
            }
        }
        for (const QJsonValue &t : view.value(QStringLiteral("targets")).toArray()) {
            if (!objectIds.contains(t.toString())) {
                return fail(error, QStringLiteral("Canvas view %1 references missing target %2")
                                       .arg(id, t.toString()));
            }
        }
        for (const char *sig : {"frame_signature", "scene_signature"}) {
            if (view.contains(QLatin1String(sig))
                && !isHex64(view.value(QLatin1String(sig)).toString())) {
                return fail(error, QStringLiteral("Canvas view %1 has invalid %2")
                                       .arg(id, QLatin1String(sig)));
            }
        }
        for (const char *derived : {"frame_broken", "scene_changed", "stale", "stale_reason"}) {
            if (view.contains(QLatin1String(derived))) {
                return fail(error, QStringLiteral("Canvas view %1 persists derived route state %2")
                                       .arg(id, QLatin1String(derived)));
            }
        }
    }

    for (auto it = manifest.constBegin(); it != manifest.constEnd(); ++it) {
        if (!isHex64(it.value().toString())) {
            return fail(error, QStringLiteral("Canvas source manifest has invalid hash for %1").arg(it.key()));
        }
    }
    return true;
}

bool migrateAndValidate(QJsonObject &json, QString *error)
{
    return migrate(json, error) && validate(json, error);
}

} // namespace CanvasMigrations
