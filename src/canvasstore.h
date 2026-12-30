#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QStringList>
#include <QObject>
#include <QPointF>
#include <QPolygonF>
#include <QRectF>
#include <QString>
#include <QVector>

#include "canvasmigrations.h"

// One freehand brush stroke inside a drawing object. Points are normalized to
// the owning object's bounds (0..1), so moving/resizing the Drawing transforms
// the whole illustration without rasterizing it. Pressures are optional
// per-point pen values (0..1) for pressure-sensitive input; empty means 1.0.
struct CanvasStroke
{
    QString id;
    QVector<QPointF> points;
    QVector<qreal> pressures;
    QString color = QStringLiteral("#b4c2dc");
    qreal width = 4.0;
    qreal opacity = 1.0;

    QJsonObject toJson() const;
    static CanvasStroke fromJson(const QJsonObject &json);
};

// A placed object on a Canvas Work. Coordinates are logical canvas units on
// a 1080-wide sheet; height is unlimited. Every object kind stays editable:
//  - text/label: real text (+ optional numbered callout badge)
//  - source: live source identity + crop region + mask + treatment
//  - shape/connector: vector geometry
//  - visual: structured data + visual recipe (timeline/matrix/radar/map/relations)
//  - drawing: native freehand brush strokes (illustration / storyboard panels)
// Nothing native is ever flattened into a bitmap.
struct CanvasObject
{
    QString id;
    QString kind;            // "text" | "label" | "source" | "shape" | "connector" | "visual" | "drawing"
    qreal x = 0;
    qreal y = 0;
    qreal w = 360;
    qreal h = 240;
    QString text;
    qreal fontSize = 28;
    bool bold = false;
    bool italic = false;
    int align = 0;           // 0 left, 1 center, 2 right
    QString textColor;       // text/label "#rrggbb"; empty = the scheme's text colour
    QString fontFamily;      // text/label family; empty = the interface face
    qreal rotation = 0;      // degrees clockwise about the box centre, 0..360
    int callout = 0;         // >0: numbered callout badge for text/label
    QString sourcePath;      // imported private copy inside the canvas folder
    QByteArray sourceSha256; // 32-byte hash of this private copy's bytes
    QString sourceId;        // Source-library identity (SourceInfo.id when known; else content-addressed)
    QString sourceRelatedId; // known-library relationship hint when bytes differ; never an identity
    QString sourceKind;      // SourceInfo.kind when known (doi | arxiv | local_file)
    QString sourceRevision;  // immutable revision identifier (sha256 hex of the bytes)
    int page = 0;            // PDF page (0-based); images have one surface
    QRectF sourceRect;       // PDF points / image pixels; empty = whole source
    qreal opacity = 1.0;     // 0..1
    bool grayscale = false;  // source treatment
    QString mask = QStringLiteral("none"); // none | rect | ellipse | polygon
    QRectF maskRect = QRectF(0, 0, 1, 1);   // normalized 0..1 (rect/ellipse)
    QVector<QPointF> maskPolygon;           // normalized 0..1 (polygon)
    QString shape;           // rect | ellipse | frame | line | arrow | polygon
    QString fill;            // color name/hex; empty = transparent
    QString stroke;          // color name/hex; empty = transparent
    qreal strokeWidth = 2.0;
    QVector<QPointF> points; // normalized 0..1 geometry (polygon/line/arrow)
    QString fromId;          // connector endpoints (empty = use points)
    QString toId;
    QPointF fromPort = QPointF(0.5, 0.5);
    QPointF toPort = QPointF(0.5, 0.5);
    QString visualKind;      // timeline | matrix | radar | map | relations
    QJsonObject data;        // structured input records
    QJsonObject recipe;      // visual recipe (axes, columns, palette, ...)
    QVector<CanvasStroke> strokes; // native drawing payload (drawing objects)
    bool canvasBoard = false; // drawing object is the whole-canvas ink surface

    bool isTextLike() const
    {
        return kind == QLatin1String("text") || kind == QLatin1String("label");
    }
    // The upright box. Content is laid out in it and turned about its centre,
    // so the pivot never depends on fonts or on how tall text wraps.
    QRectF bounds() const { return QRectF(x, y, w, h); }
    bool canRotate() const { return kind != QLatin1String("connector") && !canvasBoard; }
    bool isRotated() const { return rotation != 0.0 && canRotate(); }
    QPointF pivot() const { return QPointF(x + w / 2, y + h / 2); }
    QPointF toWorld(const QPointF &local) const; // upright box -> sheet
    QPointF toLocal(const QPointF &world) const; // sheet -> upright box
    QPolygonF worldPolygon(const QRectF &local) const;
    QRectF worldRect(const QRectF &local) const; // what the turned rect covers
    QRectF localRect(const QRectF &world) const;
    QRectF worldBounds() const { return worldRect(bounds()); }
    static qreal normalizedRotation(qreal degrees); // 0..360
    QJsonObject toJson() const;
    static CanvasObject fromJson(const QJsonObject &json);
};

// An explicit editable group: members keep their own object data and the
// relationships between them stay link IDs, never a rasterized plate.
struct CanvasGroup
{
    QString id;
    QString name;
    QVector<QString> objectIds;
    QVector<QString> linkIds;
    QString displayName() const;
    QJsonObject toJson() const;
    static CanvasGroup fromJson(const QJsonObject &json);
};

// A directed camera position over the same canvas. Scroll in Read mode moves
// the canvas physically between these positions; nothing is duplicated or
// cropped out of the canvas.
struct CanvasView
{
    QString id;
    QString name;            // optional author label ("Detail 3"); empty = "View N"
    qreal centerX = 540;
    qreal centerY = 360;
    qreal zoom = 1.0;        // 1.0 = the full 1080 logical width fits the viewport
    // Intended framing and invalidation. New views record the visible world
    // rectangle, reference aspect, focused object IDs and a scene signature.
    // When target objects move/resize/disappear the view is marked stale (never
    // silently rerouted). Legacy views with no intent keep their camera.
    QRectF frame;            // world rect intended to be visible; empty = legacy
    QString fit = QStringLiteral("width"); // "width" | "frame"
    qreal referenceAspect = 0.0; // viewport w/h when authored
    QVector<QString> targetIds;  // intended objects (empty = objects in frame)
    QString frameSignature;      // SHA-256 of frame geometry/targets/source revision
    QString sceneSignature;      // SHA-256 of content (text, colour, crop, data+recipe, links)
    // Derived diagnostics (never persisted): recomputed from the signatures by
    // CanvasRoute and kept on the struct only as an in-memory warning cache.
    bool frameBroken = false;    // missing/moved targets or incompatible source revision
    bool sceneChanged = false;   // content changed; camera retained, needs acknowledgement
    bool stale = false;
    QString staleReason;
    QJsonObject toJson() const;
    static CanvasView fromJson(const QJsonObject &json);
};

// A directed observation -> decision relation: the source object is the
// observation, the text object is the design decision it supports. Links
// are explicit so a reader can see the support relation without guessing
// from proximity on the canvas.
struct CanvasLink
{
    QString id;
    QString fromId; // text/visual object (claim/decision)
    QString toId;   // source object (observation)
    QString label;  // short relation label, default "supports"
    // Evidence identity. Whole-object links are explicit *associations*, not
    // verified support. Exact evidence carries an existing note anchor ID or
    // a visual-region locator bound to the source's immutable revision; the
    // presentation camera stays separate (CanvasView).
    QString evidenceKind = QStringLiteral("association"); // association | anchor | region
    QString evidenceNoteId;    // note containing the referenced anchor
    QString evidenceAnchorId;  // stable anchor ID in that note
    QString evidenceSourceId;  // Source-library identity of the observation
    QString evidenceRevision;  // sha256 hex of the observation revision
    int evidencePage = -1;     // visual-region locator page (0-based)
    QRectF evidenceRegion;     // PDF points or image pixels
    QVector<QPointF> evidencePolygon; // optional source-unit polygon
    bool isVerifiedEvidence() const
    {
        return evidenceKind == QLatin1String("anchor") || evidenceKind == QLatin1String("region");
    }
    QJsonObject toJson() const;
    static CanvasLink fromJson(const QJsonObject &json);
};

// A curated, named revision of the whole Work, pinned by the author for the
// reader-facing process view. The snapshot is native CanvasWork JSON stored
// content-addressed outside the work JSON and outside undo history, so
// deleting history cannot destroy a retained stage.
struct CanvasStage
{
    QString id;
    QString name;
    QString role = QStringLiteral("process"); // process | draft | final
    QString decision;                          // authored explanation
    QString snapshot;                          // sha256 hex of curated snapshot
    bool showInProcess = true;
    int order = 0;
    QDateTime created;
    QDateTime modified;

    QString displayName() const;
    QJsonObject toJson() const;
    static CanvasStage fromJson(const QJsonObject &json);
};

// A retained native state of one CanvasGroup (a panel, plate, figure...).
// The live group is the selected state; alternatives keep rejected or
// exploratory states with their own status, explanation and comparison
// framing. The payload is a native subset of objects/links in group-local
// coordinates, never a flattened image.
struct CanvasAlternative
{
    QString id;
    QString groupId;
    QString name;
    QString status = QStringLiteral("rejected"); // rejected | exploration | candidate | selected
    QString decision;
    QString snapshot;                            // sha256 hex of curated snapshot
    QRectF frame;                                // comparison framing, group-local
    bool showInProcess = true;
    int order = 0;
    QDateTime created;
    QDateTime modified;

    QString displayName() const;
    QJsonObject toJson() const;
    static CanvasAlternative fromJson(const QJsonObject &json);
};

struct CanvasWork
{
    static constexpr qreal kWidth = 1080.0;
    int schemaVersion = CanvasMigrations::kCurrentSchemaVersion;
    QString id;
    QString title;
    QDateTime created;
    QDateTime modified;
    QVector<CanvasObject> objects; // vector order is explicit reading / z order
    QVector<CanvasGroup> groups;   // editable groups of objects + links
    QVector<CanvasView> views;     // ordered camera path
    QVector<CanvasLink> links;     // explicit observation -> decision support
    QVector<CanvasStage> stages;             // curated complete-work revisions
    QVector<CanvasAlternative> alternatives; // retained group versions
    QVector<QString> sources;      // private source copies owned by this canvas
    QHash<QString, QByteArray> sourceHashes; // source manifest: path -> 32-byte SHA-256

    QString displayTitle() const;
    qreal contentHeight() const;
    QJsonObject toJson() const;
    static CanvasWork fromJson(const QJsonObject &json);
};

// One JSON file per canvas, saved atomically, with its own private source
// copies (the original files are never modified or referenced in place).
class CanvasStore : public QObject
{
    Q_OBJECT
public:
    explicit CanvasStore(QObject *parent = nullptr);

    QString canvasesDirectory() const;
    const QVector<CanvasWork> &canvases() const;
    const CanvasWork *canvas(const QString &id) const;

    CanvasWork createCanvas();
    bool save(CanvasWork canvas, bool touch = true);
    bool remove(const QString &id);
    QString sourcesDirectory(const QString &id) const;
    QString canvasDirectory(const QString &id) const;
    QString curatedDirectory(const QString &id) const;
    bool ownsSource(const QString &id, const QString &path) const;
    QString importSource(const QString &id, const QString &path) const;

    // Content-addressed native snapshots for stages/alternatives. These live
    // under the Work's own folder, are written atomically, are verified by
    // SHA-256 on read, and are not touched by history deletion.
    QString writeCuratedSnapshot(const QString &canvasId, const QByteArray &json,
                                 QString *error = nullptr) const;
    QByteArray readCuratedSnapshot(const QString &canvasId, const QString &hash,
                                   QString *error = nullptr) const;

    // Source identity: fill missing hashes from the existing bytes (legacy
    // canvases) and verify recorded hashes against the actual bytes. Never
    // silently accepts replaced bytes or inconsistent manifest/object hashes.
    void ensureSourceHashes(CanvasWork &canvas);
    // The first canvases recorded no source hashes at all, so they can't pass
    // validation until each source is bound to bytes: the `known` hash of its
    // path, or the private copy on disk. Runs before migration, which stays
    // file-free; does nothing to records that carry a schema version. Returns
    // whether anything was bound.
    static bool bindLegacySources(QJsonObject &json, const QHash<QString, QByteArray> &known = {});
    bool verifySourceManifest(const CanvasWork &canvas, QStringList *errors = nullptr) const;
    // Stable Source-library identity for a content hash (persisted in the
    // source-library registry; revisions share library identity only when
    // explicitly linked through the registry).
    QString sourceLibraryId(const QByteArray &sha, const QString &preferredId = QString());
    QString sourceLibraryRegistryPath() const { return m_sourceLibraryPath; }

signals:
    void canvasesChanged();
    void canvasSaved(const QString &id);

private:
    void load();
    void loadSourceLibrary();
    void saveSourceLibrary() const;
    QString filePath(const QString &id) const;
    int indexOf(const QString &id) const;

    QString m_directory;
    QString m_sourceLibraryPath;
    QHash<QByteArray, QString> m_sourceLibraryIds;
    QVector<CanvasWork> m_canvases;
};
