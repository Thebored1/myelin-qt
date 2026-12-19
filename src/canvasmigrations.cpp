#include "canvasmigrations.h"

#include <QJsonArray>
#include <QJsonValue>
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
    for (const char *key : {"objects", "groups", "views", "links"}) {
        if (json.contains(QLatin1String(key)) && !json.value(QLatin1String(key)).isArray()) {
            return fail(error, QStringLiteral("Canvas %1 must be an array").arg(QLatin1String(key)));
        }
    }
    if (json.contains(QStringLiteral("sources")) && !json.value(QStringLiteral("sources")).isArray()) {
        return fail(error, QStringLiteral("Canvas sources must be an array"));
    }
    if (json.contains(QStringLiteral("source_hashes"))
        && !json.value(QStringLiteral("source_hashes")).isObject()) {
        return fail(error, QStringLiteral("Canvas source_hashes must be an object"));
    }
    QSet<QString> objectIds;
    for (const QJsonValue &value : json.value(QStringLiteral("objects")).toArray()) {
        if (!value.isObject()) return fail(error, QStringLiteral("Canvas object must be an object"));
        const QJsonObject object = value.toObject();
        const QString id = object.value(QStringLiteral("id")).toString();
        if (id.isEmpty()) return fail(error, QStringLiteral("Canvas object lacks id"));
        if (objectIds.contains(id)) return fail(error, QStringLiteral("Duplicate Canvas object id %1").arg(id));
        objectIds.insert(id);
        const QString kind = object.value(QStringLiteral("kind")).toString();
        if (kind.isEmpty()) return fail(error, QStringLiteral("Canvas object %1 lacks kind").arg(id));
        if (kind == QLatin1String("source")
            && object.value(QStringLiteral("source_path")).toString().isEmpty()) {
            return fail(error, QStringLiteral("Canvas Source object %1 lacks source_path").arg(id));
        }
    }
    for (const QJsonValue &value : json.value(QStringLiteral("views")).toArray()) {
        if (!value.isObject()) return fail(error, QStringLiteral("Canvas view must be an object"));
        const QJsonObject view = value.toObject();
        if (view.value(QStringLiteral("id")).toString().isEmpty()) {
            return fail(error, QStringLiteral("Canvas view lacks id"));
        }
    }
    QSet<QString> linkIds;
    for (const QJsonValue &value : json.value(QStringLiteral("links")).toArray()) {
        if (!value.isObject()) return fail(error, QStringLiteral("Canvas link must be an object"));
        const QJsonObject link = value.toObject();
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
    }
    return true;
}

bool migrateAndValidate(QJsonObject &json, QString *error)
{
    return migrate(json, error) && validate(json, error);
}

} // namespace CanvasMigrations
