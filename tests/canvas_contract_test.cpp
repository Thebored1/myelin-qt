// Behavioral Canvas contract tests (schema migration, source/evidence identity,
// route policy, curation survival, reader completeness). UI layout smoke tests
// remain separate in regression_test.cpp.
#include "anchor.h"
#include "canvascuration.h"
#include "canvasmigrations.h"
#include "canvasroute.h"
#include "canvasstore.h"
#include "canvasvalidation.h"
#include "canvasvisuals.h"
#include "canvaswidget.h"
#include "exporter.h"
#include "ocr.h"
#include "ocrindex.h"
#include "sourceblock.h"
#include "historystore.h"
#include "sourceidentitybinder.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFont>
#include <QImage>
#include <QPainter>
#include <QPdfDocument>
#include <QPageSize>
#include <QPdfWriter>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

#include <cstdio>

static int failures = 0;
static void check(bool ok, const char *what)
{
    if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}
static bool near(qreal a, qreal b, qreal eps = 0.05) { return qAbs(a - b) <= eps; }
static void settle(int ms = 40)
{
    QElapsedTimer t; t.start();
    while (t.elapsed() < ms) {
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
}
static QByteArray readFile(const QString &path)
{
    QFile f(path); if (!f.open(QIODevice::ReadOnly)) return {}; return f.readAll();
}

int main(int argc, char **argv)
{
    QTemporaryDir sandbox;
    qputenv("XDG_DATA_HOME", sandbox.filePath(QStringLiteral("data")).toUtf8());
    qputenv("XDG_CONFIG_HOME", sandbox.filePath(QStringLiteral("config")).toUtf8());
    qputenv("HOME", sandbox.filePath(QStringLiteral("home")).toUtf8());
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("Myelin Notes"));
    QCoreApplication::setOrganizationName(QStringLiteral("Myelin"));

    // 1. Schema versioning + pure migration + golden legacy fixture.
    {
        QFile fixture(QStringLiteral(MYELIN_SOURCE_DIR) +
                      QStringLiteral("/tests/fixtures/canvas_v1_legacy.json"));
        check(fixture.open(QIODevice::ReadOnly), "legacy fixture opens");
        const QJsonObject raw = QJsonDocument::fromJson(fixture.readAll()).object();
        QJsonObject migrated = raw;
        QString error;
        check(CanvasMigrations::migrateAndValidate(migrated, &error),
              "legacy v1 fixture migrates and validates");
        check(migrated.value(QStringLiteral("schema_version")).toInt()
                  == CanvasMigrations::kCurrentSchemaVersion,
              "migration sets current schema version");
        const QJsonObject src = migrated.value(QStringLiteral("objects")).toArray()
                                    .at(1).toObject();
        check(src.value(QStringLiteral("source_revision")).toString()
                  == QString(64, QLatin1Char('a'))
                  && src.value(QStringLiteral("source_id")).toString()
                         == QStringLiteral("sha256:") + QString(64, QLatin1Char('a')),
              "migration derives source revision and deterministic library identity");
        const QJsonObject view = migrated.value(QStringLiteral("views")).toArray()
                                     .at(0).toObject();
        check(!view.contains(QStringLiteral("stale"))
                  && !view.contains(QStringLiteral("stale_reason"))
                  && !view.contains(QStringLiteral("frame_broken")),
              "migration strips derived persisted route diagnostics");
        const CanvasWork parsed = CanvasWork::fromJson(raw);
        check(!parsed.id.isEmpty() && parsed.schemaVersion == CanvasMigrations::kCurrentSchemaVersion
                  && parsed.objects.size() == 2,
              "CanvasWork::fromJson migrates legacy fixture");
        const QJsonObject canonical = parsed.toJson();
        const CanvasWork reloaded = CanvasWork::fromJson(canonical);
        check(!reloaded.id.isEmpty() && reloaded.toJson() == canonical,
              "loading an old schema and saving produces the same migrated model");
        // Strict in-memory model invariants beyond JSON shape.
        {
            QJsonObject bad = migrated;
            QJsonArray objects = bad.value(QStringLiteral("objects")).toArray();
            QJsonObject object = objects.at(0).toObject();
            object.insert(QStringLiteral("kind"), QStringLiteral("bogus"));
            objects[0] = object; bad.insert(QStringLiteral("objects"), objects);
            check(!CanvasMigrations::validate(bad, nullptr),
                  "validation rejects unknown object kinds");
        }
        {
            QJsonObject bad = migrated;
            QJsonArray objects = bad.value(QStringLiteral("objects")).toArray();
            QJsonObject sourceObj = objects.at(1).toObject();
            sourceObj.insert(QStringLiteral("source_revision"), QString(64, QLatin1Char('b')));
            objects[1] = sourceObj; bad.insert(QStringLiteral("objects"), objects);
            check(!CanvasMigrations::validate(bad, nullptr),
                  "validation rejects mismatched Source revision identity");
        }
        {
            QJsonObject bad = migrated;
            QJsonArray views = bad.value(QStringLiteral("views")).toArray();
            QJsonObject viewObj = views.at(0).toObject();
            viewObj.insert(QStringLiteral("targets"), QJsonArray{QStringLiteral("missing-target")});
            views[0] = viewObj; bad.insert(QStringLiteral("views"), views);
            check(!CanvasMigrations::validate(bad, nullptr),
                  "validation rejects view target references that do not exist");
        }
        {
            QJsonObject bad = migrated;
            QJsonArray groups = bad.value(QStringLiteral("groups")).toArray();
            groups.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("g")},
                                      {QStringLiteral("name"), QStringLiteral("Bad")},
                                      {QStringLiteral("objects"),
                                       QJsonArray{QStringLiteral("missing-object")}},
                                      {QStringLiteral("links"), QJsonArray{}}});
            bad.insert(QStringLiteral("groups"), groups);
            check(!CanvasMigrations::validate(bad, nullptr),
                  "validation rejects group member references that do not exist");
        }
        QJsonObject future = raw;
        future.insert(QStringLiteral("schema_version"), 99);
        error.clear();
        check(!CanvasMigrations::migrateAndValidate(future, &error)
                  && error.contains(QStringLiteral("newer")),
              "future schema version is rejected");
    }

    // 1a. The first canvases recorded no source hashes. Loading binds them to
    // the private copy once; history from that time restores; a snapshot that
    // can't be read never blanks the canvas.
    {
        const QString id = QStringLiteral("5b7b1a52-0c5e-4f0f-9a55-0d6a3c0f7e11");
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
            + QStringLiteral("/canvases");
        const QString source = dir + QLatin1Char('/') + id + QStringLiteral("/sources/photo.png");
        check(QDir().mkpath(QFileInfo(source).absolutePath()), "legacy canvas folder is writable");
        QImage photo(40, 30, QImage::Format_RGB32);
        photo.fill(Qt::darkCyan);
        check(photo.save(source), "legacy canvas source is writable");
        QFile fixture(QStringLiteral(MYELIN_SOURCE_DIR) +
                      QStringLiteral("/tests/fixtures/canvas_v1_unhashed.json"));
        check(fixture.open(QIODevice::ReadOnly), "unhashed v1 fixture opens");
        const QByteArray record = fixture.readAll().replace("@SOURCE@", source.toUtf8());
        const QString path = dir + QLatin1Char('/') + id + QStringLiteral(".json");
        {
            QFile file(path);
            check(file.open(QIODevice::WriteOnly) && file.write(record) == record.size(),
                  "unhashed v1 canvas is writable");
        }
        const QByteArray sha = AnchorResolver::fileSha256(source);
        CanvasWork loaded;
        {
            CanvasStore store;
            if (const CanvasWork *canvas = store.canvas(id)) loaded = *canvas;
        }
        check(loaded.id == id && loaded.objects.size() == 2 && loaded.views.size() == 1,
              "a canvas without source hashes loads whole");
        check(loaded.sourceHashes.value(source) == sha
                  && loaded.modified == QDateTime::fromString(
                         QStringLiteral("2026-12-18T17:25:07.485"), Qt::ISODateWithMs),
              "its source is bound to the private copy, keeping its modified time");
        check(QJsonDocument::fromJson(readFile(path)).object()
                      .value(QStringLiteral("source_hashes")).toObject().value(source).toString()
                  == QString::fromLatin1(sha.toHex()),
              "the binding is saved, so it happens once");

        HistoryStore history(sandbox.filePath(QStringLiteral("legacy-history.sqlite")));
        check(history.open(), "legacy history opens");
        const QString kind = QStringLiteral("canvas");
        QJsonObject old = QJsonDocument::fromJson(record).object();
        history.record(kind, id, "{\"id\":\"\",\"objects\":5}", QStringLiteral("Unreadable"));
        const qint64 unreadable = history.currentId(kind, id);
        history.record(kind, id, QJsonDocument(old).toJson(QJsonDocument::Compact),
                       QStringLiteral("Before hashes"));
        const qint64 beforeHashes = history.currentId(kind, id);
        CanvasWidget widget;
        widget.setHistoryStore(&history);
        widget.setCanvas(loaded);
        QFile::rename(source, source + QStringLiteral(".away")); // hash comes from the canvas
        for (int step = 0; step < 5 && history.currentId(kind, id) > beforeHashes; ++step) {
            widget.undo();
        }
        QFile::rename(source + QStringLiteral(".away"), source);
        check(history.currentId(kind, id) == beforeHashes
                  && widget.canvas().id == id && widget.canvas().objects.size() == 2
                  && widget.canvas().sourceHashes.value(source) == sha,
              "undo reaches a revision from before source hashes");
        const qint64 shown = history.currentId(kind, id);
        widget.undo();
        check(widget.canvas().id == id && widget.canvas().objects.size() == 2
                  && history.currentId(kind, id) == shown,
              "undo to an unreadable revision leaves the canvas and history as they are");
        check(!widget.restoreHistoryRevision(unreadable) && widget.canvas().objects.size() == 2
                  && history.currentId(kind, id) == shown,
              "restoring an unreadable revision changes nothing");
        QFile::remove(path);
        QDir(dir + QLatin1Char('/') + id).removeRecursively();
    }

    // 1b. v2 golden fixture migrates purely to v3; native drawing strokes
    // stay structured, editable and validated at persistence/export borders.
    {
        QFile v3Fixture(QStringLiteral(MYELIN_SOURCE_DIR) +
                        QStringLiteral("/tests/fixtures/canvas_v3_legacy.json"));
        check(v3Fixture.open(QIODevice::ReadOnly), "legacy v3 fixture opens");
        const QJsonObject v3Raw = QJsonDocument::fromJson(v3Fixture.readAll()).object();
        QJsonObject v3Migrated = v3Raw;
        QString v3Error;
        check(CanvasMigrations::migrateAndValidate(v3Migrated, &v3Error)
                  && v3Migrated.value(QStringLiteral("schema_version")).toInt()
                         == CanvasMigrations::kCurrentSchemaVersion,
              "legacy v3 drawing fixture migrates to current schema");
        const CanvasWork v3Parsed = CanvasWork::fromJson(v3Raw);
        check(v3Parsed.objects.size() == 1
                  && v3Parsed.objects.first().kind == QLatin1String("drawing")
                  && v3Parsed.objects.first().strokes.size() == 1
                  && !v3Parsed.objects.first().canvasBoard,
              "v3 drawing loads with the board flag defaulting off");

        QFile fixture(QStringLiteral(MYELIN_SOURCE_DIR) +
                      QStringLiteral("/tests/fixtures/canvas_v2_legacy.json"));
        check(fixture.open(QIODevice::ReadOnly), "legacy v2 fixture opens");
        const QJsonObject raw = QJsonDocument::fromJson(fixture.readAll()).object();
        QJsonObject migrated = raw;
        QString error;
        check(CanvasMigrations::migrateAndValidate(migrated, &error)
                  && migrated.value(QStringLiteral("schema_version")).toInt()
                         == CanvasMigrations::kCurrentSchemaVersion,
              "legacy v2 fixture migrates to current schema");
        const CanvasWork parsed = CanvasWork::fromJson(raw);
        check(parsed.id == QStringLiteral("canvas-v2-legacy") && parsed.objects.size() == 1
                  && parsed.schemaVersion == CanvasMigrations::kCurrentSchemaVersion,
              "v2 fixture loads into a current CanvasWork");

        CanvasObject drawing;
        drawing.id = QStringLiteral("drawing");
        drawing.kind = QStringLiteral("drawing");
        drawing.x = 100;
        drawing.y = 80;
        drawing.w = 240;
        drawing.h = 160;
        CanvasStroke stroke;
        stroke.id = QStringLiteral("stroke-1");
        stroke.points = {QPointF(0.1, 0.2), QPointF(0.4, 0.6), QPointF(0.9, 0.8)};
        stroke.pressures = {0.3, 0.7, 1.0};
        stroke.color = QStringLiteral("#ff8800");
        stroke.width = 7.5;
        stroke.opacity = 0.65;
        drawing.strokes = {stroke};
        CanvasWork art;
        art.id = QStringLiteral("drawing-contract");
        art.objects = {drawing};
        const QJsonObject serialized = art.toJson();
        QString drawingError;
        check(CanvasMigrations::validate(serialized, &drawingError),
              "native drawing payload validates");
        const CanvasWork roundTrip = CanvasWork::fromJson(serialized);
        check(roundTrip.objects.size() == 1 && roundTrip.objects.first().strokes.size() == 1
                  && roundTrip.objects.first().strokes.first().points.size() == 3
                  && roundTrip.objects.first().strokes.first().pressures.size() == 3
                  && qAbs(roundTrip.objects.first().strokes.first().width - 7.5) < 1e-6,
              "drawing strokes/pressures round-trip as native structured data");
        CanvasWork boardWork = art;
        boardWork.objects[0].x = 0;
        boardWork.objects[0].y = 0;
        boardWork.objects[0].w = 1080;
        boardWork.objects[0].h = 1440;
        boardWork.objects[0].canvasBoard = true;
        const QJsonObject boardJson = boardWork.toJson();
        check(CanvasMigrations::validate(boardJson, &drawingError)
                  && boardJson.value(QStringLiteral("objects")).toArray().at(0).toObject()
                         .value(QStringLiteral("canvas_board")).toBool(),
              "whole-canvas drawing board persists its explicit flag");
        check(CanvasWork::fromJson(boardJson).objects.first().canvasBoard
                  && near(boardWork.contentHeight(), 1440.0, 0.01),
              "canvas board round-trips without recursive sheet-height growth");
        QJsonObject badBoard = boardJson;
        QJsonArray boardObjects = badBoard.value(QStringLiteral("objects")).toArray();
        QJsonObject badBoardObject = boardObjects.at(0).toObject();
        badBoardObject.insert(QStringLiteral("kind"), QStringLiteral("text"));
        badBoardObject.insert(QStringLiteral("text"), QStringLiteral("not a drawing"));
        boardObjects[0] = badBoardObject;
        badBoard.insert(QStringLiteral("objects"), boardObjects);
        check(!CanvasMigrations::validate(badBoard, nullptr),
              "non-drawing object cannot claim the canvas board flag");
        QJsonObject duplicateBoard = boardJson;
        boardObjects = duplicateBoard.value(QStringLiteral("objects")).toArray();
        QJsonObject secondBoard = boardObjects.at(0).toObject();
        secondBoard.insert(QStringLiteral("id"), QStringLiteral("drawing-2"));
        boardObjects.append(secondBoard);
        duplicateBoard.insert(QStringLiteral("objects"), boardObjects);
        check(!CanvasMigrations::validate(duplicateBoard, nullptr),
              "a canvas admits only one whole-canvas drawing board");

        const QByteArray curated = CanvasCuration::stageSnapshotBytes(art);
        const CanvasWork curatedWork = CanvasWork::fromJson(
            QJsonDocument::fromJson(curated).object());
        check(curatedWork.objects.size() == 1
                  && curatedWork.objects.first().strokes.size() == 1
                  && curatedWork.objects.first().strokes.first().points.size() == 3,
              "curated stage snapshots preserve native drawing strokes");

        QJsonObject bad = serialized;
        QJsonArray objects = bad.value(QStringLiteral("objects")).toArray();
        QJsonObject badObject = objects.at(0).toObject();
        QJsonArray strokes = badObject.value(QStringLiteral("strokes")).toArray();
        QJsonObject badStroke = strokes.at(0).toObject();
        badStroke.insert(QStringLiteral("points"), QJsonArray{QJsonArray{1.4, 0.2}});
        strokes[0] = badStroke;
        badObject.insert(QStringLiteral("strokes"), strokes);
        objects[0] = badObject;
        bad.insert(QStringLiteral("objects"), objects);
        check(!CanvasMigrations::validate(bad, nullptr),
              "normalized stroke points out of bounds are rejected");
        QJsonObject badPressure = serialized;
        objects = badPressure.value(QStringLiteral("objects")).toArray();
        badObject = objects.at(0).toObject();
        strokes = badObject.value(QStringLiteral("strokes")).toArray();
        badStroke = strokes.at(0).toObject();
        badStroke.insert(QStringLiteral("pressures"), QJsonArray{0.5, 0.6});
        strokes[0] = badStroke; badObject.insert(QStringLiteral("strokes"), strokes);
        objects[0] = badObject; badPressure.insert(QStringLiteral("objects"), objects);
        check(!CanvasMigrations::validate(badPressure, nullptr),
              "mismatched pressure samples are rejected");
        QJsonObject badKind = serialized;
        objects = badKind.value(QStringLiteral("objects")).toArray();
        badObject = objects.at(0).toObject();
        badObject.insert(QStringLiteral("kind"), QStringLiteral("shape"));
        badObject.insert(QStringLiteral("shape"), QStringLiteral("rect"));
        objects[0] = badObject; badKind.insert(QStringLiteral("objects"), objects);
        check(!CanvasMigrations::validate(badKind, nullptr),
              "non-drawing objects may not carry stroke payloads");

        const QString out = sandbox.filePath(QStringLiteral("drawing-export"));
        QDir().mkpath(out);
        QString exportError;
        check(exportCanvas(art, sandbox.filePath(QStringLiteral("dc")),
                           sandbox.filePath(QStringLiteral("dcur")), out, &exportError),
              "native drawing canvas exports");
        QFile wf(out + QStringLiteral("/work.json"));
        check(wf.open(QIODevice::ReadOnly), "drawing export work.json opens");
        const QJsonObject workJson = QJsonDocument::fromJson(wf.readAll()).object();
        const QJsonObject exportedObject = workJson.value(QStringLiteral("work")).toObject()
            .value(QStringLiteral("objects")).toArray().at(0).toObject();
        check(exportedObject.value(QStringLiteral("kind")).toString() == QStringLiteral("drawing")
                  && exportedObject.value(QStringLiteral("strokes")).toArray().size() == 1,
              "export keeps vector drawing strokes instead of flattening");
        QFile html(out + QStringLiteral("/work.html"));
        const QByteArray readerHtml = html.open(QIODevice::ReadOnly) ? html.readAll() : QByteArray();
        check(readerHtml.contains("function drawDrawingObject")
                  && readerHtml.contains("drawDrawingObject(o)"),
              "exported reader carries drawing renderer");
    }

    // 1c. One canonical freehand-stroke display list: golden geometry covers
    // low pressure, tapering, constant low pressure, smooth path and single-
    // point dots. Desktop paintDisplay and the exported web reader both paint
    // this payload instead of implementing separate pressure algorithms.
    {
        QFile fixture(QStringLiteral(MYELIN_SOURCE_DIR) +
                      QStringLiteral("/tests/fixtures/stroke_display_v1.json"));
        check(fixture.open(QIODevice::ReadOnly), "stroke display golden fixture opens");
        const QJsonObject golden = QJsonDocument::fromJson(fixture.readAll()).object();
        CanvasObject drawing;
        drawing.id = QStringLiteral("golden-strokes");
        drawing.kind = QStringLiteral("drawing");
        drawing.x = 10;
        drawing.y = 20;
        drawing.w = 200;
        drawing.h = 100;
        CanvasStroke low;
        low.id = QStringLiteral("low-pressure");
        low.color = QStringLiteral("#ff8800"); low.width = 8; low.opacity = 0.8;
        low.points = {QPointF(0.1,0.5), QPointF(0.5,0.2), QPointF(0.9,0.6)};
        low.pressures = {0.25, 0.5, 1.0};
        CanvasStroke taper;
        taper.id = QStringLiteral("taper");
        taper.color = QStringLiteral("#33aa66"); taper.width = 5; taper.opacity = 1.0;
        taper.points = {QPointF(0.05,0.8), QPointF(0.3,0.4), QPointF(0.6,0.7), QPointF(0.95,0.2)};
        taper.pressures = {0.1, 0.45, 1.0, 0.2};
        CanvasStroke dot;
        dot.id = QStringLiteral("single-dot");
        dot.color = QStringLiteral("#b4c2dc"); dot.width = 12; dot.opacity = 0.9;
        dot.points = {QPointF(0.5,0.5)};
        dot.pressures = {0.35};
        CanvasStroke constantLow;
        constantLow.id = QStringLiteral("constant-low-pressure");
        constantLow.color = QStringLiteral("#f2c94c"); constantLow.width = 6;
        constantLow.opacity = 0.35;
        constantLow.points = {QPointF(0.2,0.9), QPointF(0.5,0.75), QPointF(0.8,0.9)};
        constantLow.pressures = {0.4, 0.4, 0.4};
        CanvasStroke smooth;
        smooth.id = QStringLiteral("mouse-smooth");
        smooth.color = QStringLiteral("#9fb4d8"); smooth.width = 4; smooth.opacity = 1.0;
        smooth.points = {QPointF(0.15,0.15), QPointF(0.4,0.35), QPointF(0.8,0.15)};
        drawing.strokes = {low, taper, dot, constantLow, smooth};
        const QJsonObject display = CanvasStrokes::display(drawing);
        check(display == golden,
              "canonical stroke display matches golden low-pressure/taper/dot fixture");
        check(display.value(QStringLiteral("strokes")).toArray().at(2).toObject()
                  .value(QStringLiteral("radius")).toDouble() == 2.1,
              "single-point pressure stroke produces deterministic dot radius");

        QImage image(200, 100, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        {
            QPainter painter(&image);
            CanvasStrokes::paintDisplay(painter, display);
        }
        check(qAlpha(image.pixel(100, 50)) > 0 && qAlpha(image.pixel(60, 35)) > 0,
              "desktop paintDisplay paints canonical dot and tapered strokes");
        CanvasObject dotOnly = drawing;
        dotOnly.id = QStringLiteral("dot-only");
        dotOnly.w = 200; dotOnly.h = 100;
        dotOnly.strokes = {dot};
        const QJsonObject dotDisplay = CanvasStrokes::display(dotOnly);
        QImage culled(200, 100, QImage::Format_ARGB32_Premultiplied);
        culled.fill(Qt::transparent);
        {
            QPainter painter(&culled);
            CanvasStrokes::paintDisplay(painter, dotDisplay, QRectF(0, 0, 40, 40));
        }
        check(qAlpha(culled.pixel(100, 50)) == 0,
              "tile culling skips strokes outside the requested rect");
        {
            QPainter painter(&culled);
            CanvasStrokes::paintDisplay(painter, dotDisplay, QRectF(80, 30, 40, 40));
        }
        check(qAlpha(culled.pixel(100, 50)) > 0,
              "tile culling paints strokes intersecting the requested rect");

        CanvasWork goldenWork;
        goldenWork.id = QStringLiteral("strokes-export");
        goldenWork.title = QStringLiteral("Stroke export");
        goldenWork.objects = {drawing};
        const QString strokeOut = sandbox.filePath(QStringLiteral("stroke-export"));
        QDir().mkpath(strokeOut);
        QString strokeError;
        check(exportCanvas(goldenWork, sandbox.filePath(QStringLiteral("sc")),
                           sandbox.filePath(QStringLiteral("scur")), strokeOut, &strokeError),
              "canonical stroke canvas exports");
        QFile exportedWork(strokeOut + QStringLiteral("/work.json"));
        const QJsonObject workData = exportedWork.open(QIODevice::ReadOnly)
            ? QJsonDocument::fromJson(exportedWork.readAll()).object() : QJsonObject();
        const QJsonObject exportedDrawing = workData.value(QStringLiteral("work")).toObject()
            .value(QStringLiteral("objects")).toArray().at(0).toObject();
        check(exportedDrawing.value(QStringLiteral("drawing_display")).toObject() == display,
              "export serializes the exact canonical drawing display list");
        const QString node = QStandardPaths::findExecutable(QStringLiteral("node"));
        if (!node.isEmpty()) {
            QProcess process;
            process.start(node, {QStringLiteral(MYELIN_SOURCE_DIR) +
                                     QStringLiteral("/tests/canvas_reader_stroke_test.js"),
                                 strokeOut,
                                 QStringLiteral(MYELIN_SOURCE_DIR) +
                                     QStringLiteral("/resources/canvas_reader.js")});
            check(process.waitForFinished(10000) && process.exitStatus() == QProcess::NormalExit
                      && process.exitCode() == 0,
                  "exported web reader paints the canonical drawing display list");
        }
    }

    // 1d. Committed proving storyboard fixture: sanitized export with six
    // independently addressable native panel drawings, retained rejected
    // alternative and a verified Shot 1 → script anchor link. Reconstruct the
    // Work with local source paths and independently hash/verify the bundled
    // script, offsets, quote and all evidence instead of trusting export flags.
    {
        const QString folder = QDir(QStringLiteral(MYELIN_SOURCE_DIR)).absoluteFilePath(
            QStringLiteral("tests/fixtures/storyboard-last-bearing"));
        const QByteArray fixtureBytes = readFile(folder + QStringLiteral("/work.json"));
        const QJsonObject root = QJsonDocument::fromJson(fixtureBytes).object();
        const QJsonObject rawWork = root.value(QStringLiteral("work")).toObject();
        const auto localize = [&folder](const QString &relative) {
            return QDir(folder).absoluteFilePath(relative);
        };
        QJsonObject mapped = rawWork;
        QJsonArray mappedObjects;
        for (const QJsonValue &v : rawWork.value(QStringLiteral("objects")).toArray()) {
            QJsonObject object = v.toObject();
            const QString path = object.value(QStringLiteral("source_path")).toString();
            if (!path.isEmpty() && !QDir::isAbsolutePath(path)) {
                object.insert(QStringLiteral("source_path"), localize(path));
            }
            mappedObjects.append(object);
        }
        mapped.insert(QStringLiteral("objects"), mappedObjects);
        QJsonArray mappedSources;
        for (const QJsonValue &v : rawWork.value(QStringLiteral("sources")).toArray()) {
            const QString path = v.toString();
            mappedSources.append(QDir::isAbsolutePath(path) ? path : localize(path));
        }
        mapped.insert(QStringLiteral("sources"), mappedSources);
        QJsonObject mappedHashes;
        const QJsonObject rawHashes = rawWork.value(QStringLiteral("source_hashes")).toObject();
        for (auto it = rawHashes.constBegin(); it != rawHashes.constEnd(); ++it) {
            const QString key = it.key();
            mappedHashes.insert(QDir::isAbsolutePath(key) ? key : localize(key), it.value());
        }
        mapped.insert(QStringLiteral("source_hashes"), mappedHashes);
        QString fixtureError;
        check(CanvasMigrations::migrateAndValidate(mapped, &fixtureError),
              "storyboard fixture Work reconstructs and validates with shared schema rules");
        CanvasWork work = CanvasWork::fromJson(mapped);
        work.stages.clear();
        work.alternatives.clear();

        int panelDrawings = 0;
        int displayCount = 0;
        bool globalBoard = false;
        for (const QJsonValue &v : rawWork.value(QStringLiteral("objects")).toArray()) {
            const QJsonObject object = v.toObject();
            if (object.value(QStringLiteral("kind")).toString() != QLatin1String("drawing")) continue;
            ++panelDrawings;
            if (object.value(QStringLiteral("drawing_display")).toObject()
                    .value(QStringLiteral("strokes")).isArray()) ++displayCount;
            if (object.value(QStringLiteral("canvas_board")).toBool()) globalBoard = true;
        }
        check(panelDrawings == 6 && displayCount == 6 && !globalBoard,
              "storyboard fixture has six independent native drawing panels and no global board");
        check(work.groups.size() == 6 && work.views.size() == 6,
              "storyboard fixture keeps six panel groups and six directed views");
        bool rejectedAlternative = false;
        for (const QJsonValue &v : root.value(QStringLiteral("alternatives")).toArray()) {
            const QJsonObject alt = v.toObject();
            if (alt.value(QStringLiteral("status")).toString() == QLatin1String("rejected")
                && !alt.value(QStringLiteral("payload")).toObject()
                        .value(QStringLiteral("objects")).toArray().isEmpty()) {
                rejectedAlternative = true;
            }
        }
        check(rejectedAlternative, "storyboard fixture retains the rejected Shot 4 alternative");
        check(!fixtureBytes.contains("/home/") && !fixtureBytes.contains("/tmp/"),
              "storyboard fixture is sanitized of absolute local paths");

        QStringList sourceErrors;
        check(CanvasValidation::verifyWorkSources(work, &sourceErrors) && sourceErrors.isEmpty(),
              "storyboard fixture bundled source bytes verify against recorded revisions");
        CanvasLink scriptLink;
        for (const CanvasLink &link : work.links) {
            if (link.id == QLatin1String("link-shot-1-script")) scriptLink = link;
        }
        const CanvasObject *scriptSource = nullptr;
        for (const CanvasObject &object : work.objects) {
            if (object.id == scriptLink.toId) scriptSource = &object;
        }
        check(scriptSource != nullptr && scriptSource->kind == QLatin1String("source")
                  && scriptSource->sourcePath.endsWith(QStringLiteral("the-last-bearing-script.txt")),
              "storyboard fixture script link targets the bundled script source");
        if (scriptSource) {
            const QByteArray actualSha = AnchorResolver::fileSha256(scriptSource->sourcePath);
            const QString actualHex = QString::fromLatin1(actualSha.toHex());
            const QString scriptText = QString::fromUtf8(readFile(scriptSource->sourcePath));
            const QString expectedQuote = QStringLiteral("Storm shadow swallows the coast.");
            const int expectedStart = scriptText.indexOf(expectedQuote);
            check(actualSha.size() == 32
                      && scriptSource->sourceRevision == actualHex
                      && scriptLink.evidenceRevision == actualHex
                      && scriptLink.evidenceSourceId == scriptSource->sourceId
                      && scriptSource->sourceSha256 == actualSha,
                  "storyboard fixture script bytes hash to its source/revision identity");
            check(expectedStart >= 0, "storyboard script contains the anchored sentence");
            Anchor anchor = AnchorResolver::make(scriptText, 0, expectedStart,
                                                 expectedStart + expectedQuote.size(),
                                                 actualSha, scriptSource->sourcePath);
            anchor.id = QStringLiteral("shot1script");
            anchor.sourceKind = scriptSource->sourceKind;
            anchor.sourceId = scriptSource->sourceId;
            const CanvasValidation::AnchorLookup lookup =
                [&anchor, &scriptLink](const QString &noteId, const QString &anchorId,
                                       Anchor *out) {
                    if (noteId != scriptLink.evidenceNoteId || anchorId != anchor.id) return false;
                    if (out) *out = anchor;
                    return true;
                };
            const CanvasValidation::EvidenceResult evidence =
                CanvasValidation::verifyEvidence(work, scriptLink, lookup);
            check(evidence.ok && evidence.verified
                      && evidence.anchorId == QLatin1String("shot1script")
                      && evidence.quote == expectedQuote
                      && evidence.start == expectedStart
                      && evidence.end == expectedStart + expectedQuote.size()
                      && evidence.revision == actualHex,
                  "shared evidence validator resolves the script anchor offsets/quote independently");
            const QJsonObject exportedLink = rawWork.value(QStringLiteral("links")).toArray()
                .at([&] {
                    int index = -1;
                    const QJsonArray links = rawWork.value(QStringLiteral("links")).toArray();
                    for (int i = 0; i < links.size(); ++i) {
                        if (links.at(i).toObject().value(QStringLiteral("id")).toString()
                            == QLatin1String("link-shot-1-script")) index = i;
                    }
                    return index;
                }()).toObject();
            const QJsonObject resolved = exportedLink.value(QStringLiteral("evidence_resolved")).toObject();
            check(resolved.value(QStringLiteral("start")).toInt() == expectedStart
                      && resolved.value(QStringLiteral("end")).toInt()
                             == expectedStart + expectedQuote.size()
                      && resolved.value(QStringLiteral("text")).toString() == expectedQuote
                      && resolved.value(QStringLiteral("anchor_id")).toString()
                             == QLatin1String("shot1script"),
                  "exported evidence_resolved offsets and quote match independent script slicing");
            QStringList evidenceErrors;
            check(CanvasValidation::verifyAllEvidence(work, &evidenceErrors, lookup)
                      && evidenceErrors.isEmpty(),
                  "all storyboard fixture evidence links verify through the shared validator");
        }
        check(QFileInfo::exists(folder + QStringLiteral("/work.html"))
                  && QFileInfo::exists(folder + QStringLiteral("/phone-view-01.png")),
              "storyboard fixture bundles exported reader and phone captures");
    }

    // 1e. Committed artistic proving Work: all three storyboard panels are
    // built primarily from native pressure strokes (no imported images), and
    // Panel 1 retains a rejected *drawn* alternative, not a crop decision.
    {
        const QString folder = QDir(QStringLiteral(MYELIN_SOURCE_DIR)).absoluteFilePath(
            QStringLiteral("tests/fixtures/storyboard-artistic"));
        const QByteArray fixtureBytes = readFile(folder + QStringLiteral("/work.json"));
        const QJsonObject root = QJsonDocument::fromJson(fixtureBytes).object();
        const QJsonObject work = root.value(QStringLiteral("work")).toObject();
        int drawingCount = 0;
        int sourceCount = 0;
        int totalStrokes = 0;
        QHash<QString, QJsonObject> liveDrawings;
        for (const QJsonValue &v : work.value(QStringLiteral("objects")).toArray()) {
            const QJsonObject object = v.toObject();
            if (object.value(QStringLiteral("kind")).toString() == QLatin1String("source")) {
                ++sourceCount;
            }
            if (object.value(QStringLiteral("kind")).toString() != QLatin1String("drawing")) continue;
            ++drawingCount;
            totalStrokes += object.value(QStringLiteral("strokes")).toArray().size();
            check(object.value(QStringLiteral("drawing_display")).toObject()
                      .value(QStringLiteral("strokes")).toArray().size()
                      == object.value(QStringLiteral("strokes")).toArray().size(),
                  "artistic panel export carries canonical display strokes for every live stroke");
            check(!object.value(QStringLiteral("canvas_board")).toBool(),
                  "artistic panel drawings are independent panels, not a global board");
            liveDrawings.insert(object.value(QStringLiteral("id")).toString(), object);
        }
        check(drawingCount == 3 && sourceCount == 0,
              "artistic proving Work has three native-drawn panels and no imported imagery");
        check(totalStrokes >= 300,
              "artistic proving Work contains substantial native stroke work");
        const QJsonObject lantern = liveDrawings.value(QStringLiteral("drawn-panel-1-sketch"));
        check(lantern.value(QStringLiteral("strokes")).toArray().size() >= 100,
              "lantern panel is primarily built from native pressure strokes");
        bool panelGrouped = false;
        for (const QJsonValue &v : work.value(QStringLiteral("groups")).toArray()) {
            const QJsonObject group = v.toObject();
            if (group.value(QStringLiteral("id")).toString()
                    == QLatin1String("group-drawn-panel-1")
                && group.value(QStringLiteral("objects")).toArray().contains(
                       QJsonValue(QStringLiteral("drawn-panel-1-sketch")))) {
                panelGrouped = true;
            }
        }
        check(panelGrouped, "drawn lantern panel is an addressable group member");
        bool rejectedDrawnAlternative = false;
        for (const QJsonValue &v : root.value(QStringLiteral("alternatives")).toArray()) {
            const QJsonObject alt = v.toObject();
            if (alt.value(QStringLiteral("status")).toString() != QLatin1String("rejected")
                || alt.value(QStringLiteral("id")).toString()
                       != QLatin1String("alt-lantern-resketch")) continue;
            const QJsonObject payload = alt.value(QStringLiteral("payload")).toObject();
            for (const QJsonValue &ov : payload.value(QStringLiteral("objects")).toArray()) {
                const QJsonObject object = ov.toObject();
                if (object.value(QStringLiteral("id")).toString()
                    != QLatin1String("drawn-panel-1-sketch")) continue;
                const QJsonObject altDisplay = object.value(QStringLiteral("drawing_display")).toObject();
                rejectedDrawnAlternative =
                    object.value(QStringLiteral("kind")).toString() == QLatin1String("drawing")
                    && object.value(QStringLiteral("strokes")).toArray().size() >= 30
                    && altDisplay.value(QStringLiteral("strokes")).toArray().size()
                           == object.value(QStringLiteral("strokes")).toArray().size()
                    && altDisplay != lantern.value(QStringLiteral("drawing_display")).toObject();
            }
        }
        check(rejectedDrawnAlternative,
              "retained rejected alternative is a different native drawn stroke set");
        check(!fixtureBytes.contains("/home/") && !fixtureBytes.contains("/tmp/"),
              "artistic storyboard fixture is sanitized of absolute local paths");
        check(QFileInfo::exists(folder + QStringLiteral("/work.html"))
                  && QFileInfo::exists(folder + QStringLiteral("/phone-view-01.png"))
                  && QFileInfo::exists(folder + QStringLiteral("/phone-view-03.png")),
              "artistic fixture bundles exported reader and 390x844 route captures");
    }

    // Shared text Source used by verification/evidence tests.
    const QString sourcePath = sandbox.filePath(QStringLiteral("evidence.txt"));
    {
        QFile f(sourcePath);
        f.open(QIODevice::WriteOnly);
        f.write("Alpha establish Beta.\n");
        f.close();
    }
    const QByteArray sourceSha = AnchorResolver::fileSha256(sourcePath);
    const QString sourceHex = QString::fromLatin1(sourceSha.toHex());

    // 2. Actual-byte Source verification (preserved size+mtime still fails).
    {
        CanvasObject source;
        source.id = QStringLiteral("src");
        source.kind = QStringLiteral("source");
        source.sourcePath = sourcePath;
        source.sourceSha256 = sourceSha;
        source.sourceRevision = sourceHex;
        source.sourceId = QStringLiteral("10.1234/contract");
        CanvasWork work;
        work.id = QStringLiteral("verify");
        work.objects = {source};
        work.sources = {sourcePath};
        work.sourceHashes.insert(sourcePath, sourceSha);
        QStringList errors;
        check(CanvasValidation::verifyWorkSources(work, &errors) && errors.isEmpty(),
              "unchanged Source bytes verify");
        const QDateTime originalMtime = QFileInfo(sourcePath).lastModified();
        QFile::setPermissions(sourcePath, QFile::permissions(sourcePath) | QFileDevice::WriteOwner);
        QByteArray bytes = readFile(sourcePath);
        bytes[0] = bytes[0] == 'A' ? 'B' : 'A';
        QFile f(sourcePath);
        f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        f.write(bytes);
        f.close();
        QFile t(sourcePath); t.open(QIODevice::ReadWrite);
        t.setFileTime(originalMtime, QFileDevice::FileModificationTime);
        t.close();
        errors.clear();
        check(!CanvasValidation::verifyWorkSources(work, &errors)
                  && errors.join(QStringLiteral(" ")).contains(QStringLiteral("changed")),
              "replaced bytes fail verification despite unchanged size/mtime");
        QFile restore(sourcePath);
        restore.open(QIODevice::WriteOnly | QIODevice::Truncate);
        restore.write("Alpha establish Beta.\n");
        restore.close();
        t.open(QIODevice::ReadWrite);
        t.setFileTime(originalMtime, QFileDevice::FileModificationTime);
        t.close();
    }

    // 3. Exact anchor resolution, corrupt offsets rejected, resolved export.
    {
        CanvasObject claim;
        claim.id = QStringLiteral("claim"); claim.kind = QStringLiteral("text");
        claim.x = 20; claim.y = 20; claim.w = 240; claim.h = 60; claim.text = QStringLiteral("Claim");
        CanvasObject source;
        source.id = QStringLiteral("src"); source.kind = QStringLiteral("source");
        source.sourcePath = sourcePath; source.sourceSha256 = sourceSha;
        source.sourceRevision = sourceHex; source.sourceId = QStringLiteral("10.1234/contract");
        source.x = 500; source.y = 20; source.w = 180; source.h = 120;
        CanvasWork work;
        work.id = QStringLiteral("anchor-contract");
        work.objects = {claim, source};
        work.sources = {sourcePath};
        work.sourceHashes.insert(sourcePath, sourceSha);
        CanvasLink link;
        link.id = QStringLiteral("l-anchor");
        link.fromId = claim.id; link.toId = source.id; link.label = QStringLiteral("quote");
        link.evidenceKind = QStringLiteral("anchor");
        link.evidenceNoteId = QStringLiteral("note");
        link.evidenceAnchorId = QStringLiteral("anchor");
        link.evidenceSourceId = source.sourceId;
        link.evidenceRevision = sourceHex;
        link.evidencePage = 0;
        work.links = {link};
        Anchor anchor;
        anchor.id = QStringLiteral("anchor");
        anchor.text = QStringLiteral("establish");
        anchor.sourceSha256 = sourceSha;
        anchor.page = 0; anchor.start = 6; anchor.end = 15;
        CanvasValidation::AnchorLookup lookup =
            [&anchor](const QString &noteId, const QString &id, Anchor *out) {
                if (noteId != QLatin1String("note") || id != QLatin1String("anchor")) return false;
                if (out) *out = anchor;
                return true;
            };
        const CanvasValidation::EvidenceResult ok =
            CanvasValidation::verifyEvidence(work, link, lookup);
        check(ok.ok && ok.verified && ok.start == 6 && ok.end == 15
                  && ok.quote == QStringLiteral("establish"),
              "anchor evidence resolves exact characters at recorded offsets");
        Anchor corrupt = anchor;
        corrupt.start = 5; corrupt.end = 14;
        const CanvasValidation::AnchorLookup badLookup =
            [&corrupt](const QString &, const QString &, Anchor *out) {
                if (out) *out = corrupt;
                return true;
            };
        check(!CanvasValidation::verifyEvidence(work, link, badLookup).ok,
              "corrupt anchor offsets rejected despite hash and lookup match");
        const QString out = sandbox.filePath(QStringLiteral("anchor-export"));
        QDir().mkpath(out);
        QString exportError;
        check(!exportCanvas(work, sandbox.filePath(QStringLiteral("c")),
                            sandbox.filePath(QStringLiteral("cur")), out,
                            &exportError, {}),
              "anchor evidence blocks export without note resolver");
        check(exportCanvas(work, sandbox.filePath(QStringLiteral("c")),
                           sandbox.filePath(QStringLiteral("cur")), out,
                           &exportError, lookup),
              "verified anchor evidence exports");
        QFile wf(out + QStringLiteral("/work.json")); wf.open(QIODevice::ReadOnly);
        const QJsonObject exported = QJsonDocument::fromJson(wf.readAll()).object();
        const QJsonObject l = exported.value(QStringLiteral("work")).toObject()
            .value(QStringLiteral("links")).toArray().first().toObject();
        const QJsonObject resolved = l.value(QStringLiteral("evidence_resolved")).toObject();
        check(l.value(QStringLiteral("evidence_verified")).toBool()
                  && resolved.value(QStringLiteral("start")).toInt() == 6
                  && resolved.value(QStringLiteral("end")).toInt() == 15
                  && resolved.value(QStringLiteral("text")).toString() == QStringLiteral("establish"),
              "export carries resolved exact anchor locator");
    }

    // 3b. Mixed native/scanned PDF: OCR body text is searchable/Liquid data,
    // but it must never silently become an ordinary verified anchor/evidence
    // locator against the native page text.
    {
        const QString mixedPath = sandbox.filePath(QStringLiteral("mixed-source.pdf"));
        QString nativeHeader;
        for (int i = 0; i < 60; ++i) nativeHeader += QStringLiteral("Native Header Text ");
        QImage body(1600, 1400, QImage::Format_RGB32);
        body.fill(Qt::white);
        {
            QPainter p(&body);
            p.setPen(Qt::black);
            QFont f(QStringLiteral("DejaVu Sans"));
            f.setPixelSize(64);
            p.setFont(f);
            p.drawText(QRect(80, 180, 1440, 1000),
                       Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                       QStringLiteral("Mixed scanned body with unique mixedbodyword "
                                      "phrase for OCR, plus enough prose to form paragraphs "
                                      "in the Liquid view of this placed Source page."));
        }
        {
            QPdfWriter writer(mixedPath);
            writer.setResolution(72);
            writer.setPageSize(QPageSize(QPageSize::A4));
            QPainter p(&writer);
            QFont nf(QStringLiteral("DejaVu Sans"));
            nf.setPointSizeF(4.5);
            p.setFont(nf);
            p.setPen(Qt::black);
            p.drawText(QRectF(20, 5, 555, 70), Qt::TextWordWrap, nativeHeader);
            p.drawImage(QRectF(25, 130, 545, 480), body);
            p.end();
        }
        QPdfDocument nativeDoc;
        check(nativeDoc.load(mixedPath) == QPdfDocument::Error::None,
              "mixed contract PDF loads");
        const QString nativeText = nativeDoc.getAllText(0).text();
        check(!Ocr::needsOcr(nativeText) && !nativeText.contains(QStringLiteral("mixedbodyword")),
              "mixed contract PDF has native header text but no native body text");
        const QByteArray mixedSha = AnchorResolver::fileSha256(mixedPath);
        const QString mixedHex = QString::fromLatin1(mixedSha.toHex());
        OcrCache::instance().setDatabasePath(sandbox.filePath(QStringLiteral("ocr-contract.sqlite")));
        {
            OcrIndex ocr;
            bool done = false;
            QObject::connect(&ocr, &OcrIndex::finished,
                             [&](const QString &path, const QByteArray &) {
                if (path == mixedPath) done = true;
            });
            ocr.request(mixedPath);
            QElapsedTimer timer;
            timer.start();
            while (!done && timer.elapsed() < 20000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            check(done, "mixed contract PDF OCR finishes");
        }
        OcrPage ocrPage;
        check(OcrCache::instance().page(mixedSha, 0, &ocrPage)
                  && ocrPage.text.contains(QStringLiteral("mixedbodyword")),
              "mixed contract PDF OCR produces derived body text");
        const QVector<SourceBlock> mixedBlocks = SourceBlockExtractor::extract(mixedPath, mixedSha, {}, nullptr);
        bool hasOcrBlock = false;
        for (const SourceBlock &block : mixedBlocks) {
            if (block.recipe == QLatin1String("ocr")
                && block.text.contains(QStringLiteral("mixedbodyword"))) {
                hasOcrBlock = true;
            }
        }
        check(hasOcrBlock, "mixed contract PDF blocks carry the explicit ocr recipe");
        if (ocrPage.valid()) {
            const int at = int(ocrPage.text.indexOf(QStringLiteral("mixedbodyword")));
            check(at >= 0, "mixed OCR text contains the body marker");
            if (at >= 0) {
                const Anchor ocrAnchor = AnchorResolver::make(
                    ocrPage.text, 0, at, at + 13, mixedSha, mixedPath);
                check(AnchorResolver::resolvePdf(ocrAnchor, &nativeDoc, mixedSha).status
                          != AnchorStatus::Exact,
                      "OCR text does not resolve as an ordinary native anchor");
                CanvasObject claim;
                claim.id = QStringLiteral("ocr-claim");
                claim.kind = QStringLiteral("text");
                claim.text = QStringLiteral("Claim citing OCR body");
                claim.x = 20; claim.y = 20; claim.w = 240; claim.h = 60;
                CanvasObject source;
                source.id = QStringLiteral("ocr-source");
                source.kind = QStringLiteral("source");
                source.sourcePath = mixedPath;
                source.sourceSha256 = mixedSha;
                source.sourceRevision = mixedHex;
                source.sourceId = QStringLiteral("sha256:") + mixedHex;
                source.x = 500; source.y = 20; source.w = 180; source.h = 120;
                CanvasWork work;
                work.id = QStringLiteral("ocr-evidence-contract");
                work.objects = {claim, source};
                work.sources = {mixedPath};
                work.sourceHashes.insert(mixedPath, mixedSha);
                CanvasLink link;
                link.id = QStringLiteral("ocr-link");
                link.fromId = claim.id;
                link.toId = source.id;
                link.evidenceKind = QStringLiteral("anchor");
                link.evidenceNoteId = QStringLiteral("note");
                link.evidenceAnchorId = QStringLiteral("ocr-anchor");
                link.evidenceSourceId = source.sourceId;
                link.evidenceRevision = mixedHex;
                link.evidencePage = 0;
                work.links = {link};
                const CanvasValidation::AnchorLookup lookup =
                    [&ocrAnchor](const QString &, const QString &, Anchor *out) {
                        if (out) *out = ocrAnchor;
                        return true;
                    };
                const CanvasValidation::EvidenceResult evidence =
                    CanvasValidation::verifyEvidence(work, link, lookup);
                check(!evidence.ok && !evidence.verified,
                      "OCR body text cannot silently become verified anchor evidence");
            }
        }
    }

    // 4. Source identity binding and revision dedup.
    {
        const QString ext = sandbox.filePath(QStringLiteral("binder-source.txt"));
        QFile f(ext); f.open(QIODevice::WriteOnly); f.write("same revision\n"); f.close();
        CanvasStore store;
        CanvasWork a = store.createCanvas();
        const QString copyA = store.importSource(a.id, ext);
        const QString copyA2 = store.importSource(a.id, ext);
        check(!copyA.isEmpty() && copyA == copyA2,
              "identical revisions dedupe to one private copy in a canvas");
        const QByteArray sha = AnchorResolver::fileSha256(copyA);
        const QString fallback = store.sourceLibraryId(sha);
        check(fallback == QStringLiteral("sha256:") + QString::fromLatin1(sha.toHex()),
              "unknown local Source gets deterministic content-addressed library id");
        SourceInfo known;
        known.kind = QStringLiteral("doi");
        known.id = QStringLiteral("10.5555/known");
        const QByteArray knownSha = AnchorResolver::fileSha256(copyA);
        const QVector<SourceIdentityBinder::KnownSource> knowns{{copyA, known, knownSha}};
        const SourceIdentityBinder::Binding bound =
            SourceIdentityBinder::bindSource(copyA2, knowns, QString());
        check(bound.info.id == known.id && bound.info.kind == known.kind
                  && bound.sha256 == sha && bound.revision == QString::fromLatin1(sha.toHex()),
              "SourceIdentityBinder binds private copy to existing SourceInfo.id");
        check(store.sourceLibraryId(sha, known.id) == known.id
                  && store.sourceLibraryId(sha) == known.id,
              "bound library identity persists for the revision hash");
        // Same locator path with replaced bytes must not inherit the old identity.
        const QString replacedOriginal = sandbox.filePath(QStringLiteral("binder-replaced.txt"));
        QFile rf(replacedOriginal); rf.open(QIODevice::WriteOnly); rf.write("different bytes\n"); rf.close();
        const QString replacedCopy = sandbox.filePath(QStringLiteral("binder-replaced-copy.txt"));
        QFile cf(replacedCopy); cf.open(QIODevice::WriteOnly); cf.write("new revision bytes\n"); cf.close();
        // KnownSource carries the old recorded revision hash; the path hint
        // matches replacedOriginal but actual bytes differ.
        const QVector<SourceIdentityBinder::KnownSource> mismatched{
            {replacedOriginal, known, AnchorResolver::fileSha256(replacedOriginal)}};
        const SourceIdentityBinder::Binding wrong =
            SourceIdentityBinder::bindSource(replacedCopy, mismatched, replacedOriginal);
        check(wrong.info.id != known.id && wrong.relatedLibraryId == known.id
                  && wrong.sha256 != AnchorResolver::fileSha256(replacedOriginal),
              "path hint with different bytes keeps relationship separate from identity");
    }

    // 5. Route policy: broken frame blocks export; scene change retains camera
    // and requires acknowledgement.
    {
        CanvasWork work;
        work.id = QStringLiteral("route-contract");
        CanvasObject shape;
        shape.id = QStringLiteral("shape"); shape.kind = QStringLiteral("shape");
        shape.shape = QStringLiteral("rect"); shape.x = 100; shape.y = 100;
        shape.w = 200; shape.h = 140; shape.fill = QStringLiteral("#112233");
        work.objects = {shape};
        CanvasView view;
        view.id = QStringLiteral("v"); view.name = QStringLiteral("View");
        view.frame = QRectF(0, 0, 1080, 2000); view.fit = QStringLiteral("frame");
        view.centerX = 540; view.centerY = 1000; view.zoom = 1.0;
        view.targetIds = {shape.id};
        view.frameSignature = CanvasRoute::frameSignature(work, view);
        view.sceneSignature = CanvasRoute::contentSignature(work, view);
        work.views = {view};
        CanvasRoute::Status status = CanvasRoute::evaluate(work, view);
        check(!status.frameBroken && !status.sceneChanged && !status.stale(),
              "untouched route view is clean");
        const CanvasRoute::Camera cam1 = CanvasRoute::effectiveCamera(view, QSize(900, 600));
        const CanvasRoute::Camera cam2 = CanvasRoute::effectiveCamera(view, QSize(600, 900));
        check(cam1.center == cam2.center && cam1.zoom != cam2.zoom,
              "effective camera fits intended frame across aspect ratios");

        CanvasWork moved = work;
        moved.objects[0].x = 220;
        status = CanvasRoute::evaluate(moved, moved.views.first());
        check(status.frameBroken && !status.sceneChanged,
              "moving a target marks a broken frame, not just scene content");
        const QString out = sandbox.filePath(QStringLiteral("route-export"));
        QDir().mkpath(out);
        QString err;
        check(!exportCanvas(moved, sandbox.filePath(QStringLiteral("c")),
                            sandbox.filePath(QStringLiteral("cur")), out, &err)
                  && err.contains(QStringLiteral("stale")),
              "broken frame blocks export until reframed");

        CanvasWork recolored = work;
        recolored.objects[0].fill = QStringLiteral("#ff5500");
        status = CanvasRoute::evaluate(recolored, recolored.views.first());
        check(!status.frameBroken && status.sceneChanged,
              "content change marks scene changed while retaining frame");
        err.clear();
        check(!exportCanvas(recolored, sandbox.filePath(QStringLiteral("c")),
                            sandbox.filePath(QStringLiteral("cur")), out, &err)
                  && err.contains(QStringLiteral("acknowledgement")),
              "unacknowledged scene change blocks export");
        recolored.views[0].sceneSignature =
            CanvasRoute::contentSignature(recolored, recolored.views.first());
        status = CanvasRoute::evaluate(recolored, recolored.views.first());
        check(!status.stale()
                  && CanvasRoute::effectiveCamera(recolored.views.first(), QSize(900, 600)).center
                         == CanvasRoute::effectiveCamera(work.views.first(), QSize(900, 600)).center,
              "acknowledging scene change keeps camera and clears warning");
        check(exportCanvas(recolored, sandbox.filePath(QStringLiteral("c")),
                           sandbox.filePath(QStringLiteral("cur")), out, &err),
              "acknowledged scene change exports");
        const CanvasValidation::PublicationResult clean =
            CanvasValidation::checkPublication(recolored, {});
        check(clean.ok(), "publication check reports a clean acknowledged Work");
        const CanvasValidation::PublicationResult routeBad =
            CanvasValidation::checkPublication(moved, {});
        check(!routeBad.ok() && !routeBad.routeErrors.isEmpty()
                  && routeBad.sourceErrors.isEmpty() && routeBad.evidenceErrors.isEmpty(),
              "publication check separates broken-frame route errors");
        const CanvasValidation::PublicationResult sceneBad =
            CanvasValidation::checkPublication(recolored, {});
        recolored.views[0].sceneSignature =
            CanvasRoute::contentSignature(recolored, recolored.views.first());
        CanvasWork unack = work;
        unack.objects[0].fill = QStringLiteral("#00ff00");
        const CanvasValidation::PublicationResult unackResult =
            CanvasValidation::checkPublication(unack, {});
        check(!unackResult.ok() && !unackResult.routeErrors.isEmpty()
                  && unackResult.routeErrors.join(QStringLiteral(" ")).contains(
                         QStringLiteral("acknowledgement")),
              "publication check reports scene changes requiring acknowledgement");
    }

    // 5b. Publication entry point: violate one independent condition per
    // phase and confirm every phase bucket and allErrors() preserves all five
    // concrete failures (no early exit / phase swallowing).
    {
        const QString pubSource = sandbox.filePath(QStringLiteral("publication-source.txt"));
        QFile pf(pubSource);
        pf.open(QIODevice::WriteOnly | QIODevice::Truncate);
        pf.write("Alpha establish Beta.\n");
        pf.close();
        const QByteArray bogusSha(32, 'a');
        const QString bogusHex = QString::fromLatin1(bogusSha.toHex());

        CanvasObject claim;
        claim.id = QStringLiteral("pub-claim");
        claim.kind = QStringLiteral("text");
        claim.x = 20; claim.y = 20; claim.w = 220; claim.h = 60;
        claim.text = QStringLiteral("Claim");
        CanvasObject source;
        source.id = QStringLiteral("pub-source");
        source.kind = QStringLiteral("source");
        source.sourcePath = pubSource;
        source.sourceSha256 = bogusSha; // actual bytes deliberately differ
        source.sourceRevision = bogusHex;
        source.sourceId = QStringLiteral("sha256:") + bogusHex;
        source.x = 500; source.y = 20; source.w = 160; source.h = 120;

        CanvasWork work;
        work.id = QStringLiteral("publication-all-phases");
        work.objects = {claim, source};
        work.sources = {pubSource};
        work.sourceHashes.insert(pubSource, bogusSha);

        CanvasLink anchorLink;
        anchorLink.id = QStringLiteral("pub-evidence");
        anchorLink.fromId = claim.id;
        anchorLink.toId = source.id;
        anchorLink.label = QStringLiteral("quote");
        anchorLink.evidenceKind = QStringLiteral("anchor");
        anchorLink.evidenceNoteId = QStringLiteral("missing-note");
        anchorLink.evidenceAnchorId = QStringLiteral("missing-anchor");
        anchorLink.evidenceSourceId = source.sourceId;
        anchorLink.evidenceRevision = bogusHex;
        anchorLink.evidencePage = 0;
        work.links = {anchorLink};

        CanvasView view;
        view.id = QStringLiteral("pub-view");
        view.name = QStringLiteral("Intended frame");
        view.frame = QRectF(0, 0, 1080, 600);
        view.fit = QStringLiteral("frame");
        view.centerX = 540; view.centerY = 300; view.zoom = 1.0;
        view.targetIds = {claim.id};
        view.frameSignature = CanvasRoute::frameSignature(work, view);
        view.sceneSignature = CanvasRoute::contentSignature(work, view);
        work.views = {view};

        // Five independent deliberate violations:
        // structure: Canvas id missing (schema/model validation).
        work.id.clear();
        // source: recorded bytes hash differs from the actual file bytes.
        // evidence: note anchor cannot be resolved (empty lookup).
        // route: target geometry moved after the view was authored.
        work.objects[0].x = 120;
        // asset: explicitly supplied published asset is missing.
        const QStringList missingPublished{
            sandbox.filePath(QStringLiteral("missing-published-asset.png"))};

        const CanvasValidation::PublicationResult result =
            CanvasValidation::checkPublication(work, {}, {}, missingPublished);
        check(!result.ok(), "all-phase publication violation fails");
        check(result.structuralErrors.size() == 1
                  && result.sourceErrors.size() == 1
                  && result.evidenceErrors.size() == 1
                  && result.routeErrors.size() == 1
                  && result.assetErrors.size() == 1,
              "each publication phase reports its own single deliberate failure");
        const QStringList all = result.allErrors();
        check(all.size() == 5
                  && all.contains(QStringLiteral("structure: ") + result.structuralErrors.first())
                  && all.contains(QStringLiteral("source: ") + result.sourceErrors.first())
                  && all.contains(QStringLiteral("evidence: ") + result.evidenceErrors.first())
                  && all.contains(QStringLiteral("route: ") + result.routeErrors.first())
                  && all.contains(QStringLiteral("asset: ") + result.assetErrors.first()),
              "allErrors() preserves every individual phase failure with its phase label");
    }

    // 6. Curated snapshot survives deleting all undo history.
    {
        CanvasStore store;
        CanvasWork work = store.createCanvas();
        work.title = QStringLiteral("Curated contract");
        check(store.save(work), "curated canvas saves");
        CanvasWidget widget;
        widget.resize(800, 600); widget.show(); settle(20);
        widget.setCanvasStore(&store);
        widget.setCanvas(work);
        QString error;
        check(widget.captureStage(QStringLiteral("Retained stage"),
                                  QStringLiteral("process"),
                                  QStringLiteral("Decision text"),
                                  true, {}, &error),
              "stage captured");
        const CanvasStage stage = widget.canvas().stages.first();
        const QByteArray before = store.readCuratedSnapshot(work.id, stage.snapshot);
        HistoryStore history(sandbox.filePath(QStringLiteral("contract-history.sqlite")));
        check(history.open(), "history opens");
        history.record(QStringLiteral("canvas"), work.id, QByteArrayLiteral("{}"),
                       QStringLiteral("Initial"));
        history.deleteAll();
        const QByteArray after = store.readCuratedSnapshot(work.id, stage.snapshot);
        QStringList errors;
        check(!before.isEmpty() && before == after
                  && CanvasValidation::verifyCuratedSnapshot(after, QStringLiteral("stage"),
                                                             {}, &errors) && errors.isEmpty(),
              "curated stage survives history deletion and validates as native snapshot");
    }

    // 7. Reader completeness: missing bundled Source asset surfaces an explicit
    // Incomplete publication banner (executed with Node when available).
    {
        const QString img = sandbox.filePath(QStringLiteral("reader-source.png"));
        QImage im(40, 30, QImage::Format_RGB32); im.fill(QColor(40, 120, 180));
        check(im.save(img), "reader source png writes");
        CanvasStore store;
        CanvasWork work = store.createCanvas();
        const QString copy = store.importSource(work.id, img);
        CanvasObject src;
        src.id = QStringLiteral("src"); src.kind = QStringLiteral("source");
        src.sourcePath = copy;
        check(store.save(work), "reader canvas saves");
        CanvasWidget widget;
        widget.resize(800, 600); widget.show(); settle(20);
        widget.setCanvasStore(&store); widget.setCanvas(work);
        check(widget.addSourceObject(copy), "reader source object added");
        check(store.save(widget.canvas()), "reader source canvas saves");
        const QString out = sandbox.filePath(QStringLiteral("reader-export"));
        QDir().mkpath(out);
        QString error;
        check(exportCanvas(widget.canvas(), store.canvasDirectory(work.id),
                           store.curatedDirectory(work.id), out, &error),
              "reader export succeeds");
        QFile::remove(out + QStringLiteral("/sources/reader-source.png"));
        QDir(out + QStringLiteral("/sources")).removeRecursively();
        const QString node = QStandardPaths::findExecutable(QStringLiteral("node"));
        if (!node.isEmpty()) {
            QProcess process;
            process.start(node, {QStringLiteral(MYELIN_SOURCE_DIR) +
                                     QStringLiteral("/tests/canvas_reader_missing_asset.js"),
                                 out,
                                 QStringLiteral(MYELIN_SOURCE_DIR) +
                                     QStringLiteral("/resources/canvas_reader.js")});
            check(process.waitForFinished(10000) && process.exitStatus() == QProcess::NormalExit
                      && process.exitCode() == 0,
                  "web reader shows Incomplete publication for missing source asset");
        }
        // 8. Reader prose is real text: same lines as painted, reading order,
        // find/focus moves the camera, previews paint their own canvas.
        if (!node.isEmpty()) {
            const QString root = QStringLiteral(MYELIN_SOURCE_DIR);
            QProcess process;
            process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
            process.start(node, {root + QStringLiteral("/tests/canvas_reader_text_test.js"),
                                 root + QStringLiteral("/resources/canvas_reader.js"),
                                 root + QStringLiteral("/resources/canvas_reader.html")});
            check(process.waitForFinished(10000) && process.exitStatus() == QProcess::NormalExit
                      && process.exitCode() == 0,
                  "web reader exposes its prose as real selectable text");
        }
    }

    std::printf("%s (%d failures)\n",
                failures ? "canvas contract tests FAILED" : "canvas contract tests ok", failures);
    return failures ? 1 : 0;
}
