// Text colour, font family and rotation on Canvas objects: the v4 -> v5 step,
// validation, geometry, painting, pointer editing, the properties panel and
// the exported reader.
#include "canvasinspector.h"
#include "canvasmigrations.h"
#include "canvasroute.h"
#include "canvasstore.h"
#include "canvaswidget.h"
#include "theme.h"

#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineF>
#include <QMouseEvent>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>

#include <cmath>
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char *what)
{
    if (!ok) ++failures;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}

static bool near(const QPointF &a, const QPointF &b, qreal tolerance = 0.6)
{
    return QLineF(a, b).length() <= tolerance;
}

static void mouse(QWidget *w, QEvent::Type type, const QPointF &at,
                  Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    const bool move = type == QEvent::MouseMove;
    QMouseEvent event(type, at, w->mapToGlobal(at), move ? Qt::NoButton : Qt::LeftButton,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, modifiers);
    QApplication::sendEvent(w, &event);
}

static void drag(QWidget *w, const QPointF &from, const QPointF &to,
                 Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    mouse(w, QEvent::MouseButtonPress, from, modifiers);
    mouse(w, QEvent::MouseMove, (from + to) / 2, modifiers);
    mouse(w, QEvent::MouseMove, to, modifiers);
    mouse(w, QEvent::MouseButtonRelease, to, modifiers);
}

static CanvasObject shape(const QString &id, const QRectF &r)
{
    CanvasObject o;
    o.id = id;
    o.kind = QStringLiteral("shape");
    o.shape = QStringLiteral("rect");
    o.x = r.x(); o.y = r.y(); o.w = r.width(); o.h = r.height();
    o.fill = QStringLiteral("#ff0000");
    return o;
}

static QImage painted(CanvasWidget &canvas)
{
    QImage image(canvas.size(), QImage::Format_RGB32);
    canvas.render(&image);
    return image;
}

int main(int argc, char **argv)
{
    QStandardPaths::setTestModeEnabled(true);
    QApplication app(argc, argv);
    Theme::apply(app);
    const QString root = QStringLiteral(MYELIN_SOURCE_DIR);

    { // ---- file format
        QFile file(root + QStringLiteral("/tests/fixtures/canvas_v4_legacy.json"));
        check(file.open(QIODevice::ReadOnly), "v4 fixture opens");
        const QJsonObject raw = QJsonDocument::fromJson(file.readAll()).object();
        QJsonObject migrated = raw;
        QString error;
        check(CanvasMigrations::migrateAndValidate(migrated, &error)
                  && migrated.value(QStringLiteral("schema_version")).toInt() == CanvasMigrations::kCurrentSchemaVersion,
              "v4 canvas migrates and validates");
        QJsonObject expected = raw;
        QJsonArray objects = expected.value(QStringLiteral("objects")).toArray();
        QJsonObject words = objects.at(0).toObject();
        for (const char *key : {"rotation", "text_color", "font_family"}) words.remove(QLatin1String(key));
        objects[0] = words;
        expected.insert(QStringLiteral("objects"), objects);
        expected.insert(QStringLiteral("schema_version"), 5);
        check(migrated == expected, "the step only stamps the version and drops stray style fields");

        CanvasWork work = CanvasWork::fromJson(raw);
        CanvasObject &text = work.objects[0];
        const QJsonObject plain = text.toJson();
        check(!plain.contains(QStringLiteral("rotation")) && !plain.contains(QStringLiteral("text_color"))
                  && !plain.contains(QStringLiteral("font_family")),
              "objects without a style of their own are saved as before");
        text.rotation = 30; text.textColor = QStringLiteral("#2a26b6"); text.fontFamily = QStringLiteral("EB Garamond");
        const CanvasWork again = CanvasWork::fromJson(work.toJson());
        check(again.objects.at(0).rotation == 30 && again.objects.at(0).textColor == QLatin1String("#2a26b6")
                  && again.objects.at(0).fontFamily == QLatin1String("EB Garamond"),
              "colour, font and rotation survive saving and loading");
        auto rejects = [&](int index, const char *key, const QJsonValue &value) {
            QJsonObject bad = work.toJson();
            QJsonArray list = bad.value(QStringLiteral("objects")).toArray();
            QJsonObject o = list.at(index).toObject();
            o.insert(QLatin1String(key), value);
            list[index] = o;
            bad.insert(QStringLiteral("objects"), list);
            return !CanvasMigrations::validate(bad);
        };
        check(rejects(0, "rotation", QStringLiteral("x")) && rejects(0, "rotation", 900)
                  && rejects(1, "rotation", 10) && rejects(0, "text_color", QStringLiteral("url(x)"))
                  && rejects(0, "text_color", QStringLiteral("#12")) && rejects(0, "font_family", QStringLiteral("a\";b")),
              "bad angles, colours and font names, and a turned ink board, are refused");
        check(CanvasObject::normalizedRotation(-90) == 270 && CanvasObject::normalizedRotation(725) == 5
                  && CanvasObject::normalizedRotation(360) == 0 && CanvasObject::normalizedRotation(NAN) == 0,
              "angles are kept between 0 and 360");
    }

    { // ---- geometry and route signatures
        CanvasObject o = shape(QStringLiteral("a"), QRectF(100, 200, 200, 40));
        check(o.worldBounds() == o.bounds(), "an upright object covers its own box");
        o.rotation = 90;
        const QRectF covered = o.worldBounds();
        check(near(covered.topLeft(), QPointF(180, 120)) && near(covered.bottomRight(), QPointF(220, 320)),
              "a quarter turn swaps width and height about the centre");
        check(near(o.toWorld(QPointF(100, 200)), QPointF(220, 120), 0.01), "turning is clockwise");
        o.rotation = 37;
        check(near(o.toLocal(o.toWorld(QPointF(12, 345))), QPointF(12, 345), 0.001), "to the sheet and back");

        CanvasWork work;
        work.id = QStringLiteral("route");
        work.objects = {shape(QStringLiteral("a"), QRectF(100, 200, 200, 40))};
        CanvasView view;
        view.targetIds = {QStringLiteral("a")};
        view.frame = QRectF(0, 0, 400, 400);
        view.frameSignature = CanvasRoute::frameSignature(work, view);
        view.sceneSignature = CanvasRoute::contentSignature(work, view);
        check(!CanvasRoute::evaluate(work, view).frameBroken, "an untouched view stays valid");
        work.objects[0].rotation = 20;
        const CanvasRoute::Status turned = CanvasRoute::evaluate(work, view);
        check(turned.frameBroken && !turned.sceneChanged, "turning a target asks for the view to be reframed");
        work.objects[0].rotation = 0;
        work.objects[0].textColor = QStringLiteral("#ff0000");
        const CanvasRoute::Status coloured = CanvasRoute::evaluate(work, view);
        check(!coloured.frameBroken && coloured.sceneChanged, "a new colour is a content change");
    }

    // ---- painting and editing
    CanvasWidget canvas;
    canvas.resize(1080, 900);
    canvas.show();
    CanvasWork work;
    work.id = QStringLiteral("style");
    work.objects = {shape(QStringLiteral("box"), QRectF(300, 300, 300, 60))};
    canvas.setCanvas(work);
    app.processEvents();
    auto view = [&](qreal x, qreal y) { return canvas.worldToViewport(QPointF(x, y)); };
    auto object = [&] { return canvas.canvas().objects.at(0); };
    auto red = [](QRgb c) { return qRed(c) > 200 && qGreen(c) < 60 && qBlue(c) < 60; };
    canvas.selectObjects({QStringLiteral("box")});
    // The handle hangs 26 px above the top edge; a quarter turn takes it right.
    const QPointF handle = view(450, 300) - QPointF(0, 26);
    const QPointF centre = view(450, 330);
    drag(&canvas, handle, centre + QPointF(180, 1));
    check(object().rotation == 90, "dragging the handle turns, settling on a quarter turn");
    QImage image = painted(canvas);
    check(red(image.pixel(view(450, 220).toPoint())) && !red(image.pixel(view(320, 330).toPoint())),
          "the turned box is painted turned");
    check(near(QPointF(object().x, object().y), QPointF(300, 300)), "turning does not move the object");
    canvas.undo();
    check(object().rotation == 0, "undo turns it back");
    canvas.redo();
    canvas.selectObjects({});
    mouse(&canvas, QEvent::MouseButtonPress, view(320, 330));
    mouse(&canvas, QEvent::MouseButtonRelease, view(320, 330));
    check(!canvas.hasSelection(), "a click where the box no longer is misses it");
    mouse(&canvas, QEvent::MouseButtonPress, view(450, 220));
    mouse(&canvas, QEvent::MouseButtonRelease, view(450, 220));
    check(canvas.hasSelection(), "a click on the turned box selects it");

    canvas.selectObjects({QStringLiteral("box")});
    const QPointF pivotView = view(450, 330);
    { // Shift: steps of 15 degrees. The handle of a 90 degree box points right.
        const QPointF from = canvas.worldToViewport(object().toWorld(QPointF(450, 300))) + QPointF(26, 0);
        const qreal radius = QLineF(pivotView, from).length();
        const qreal angle = 52 * M_PI / 180;
        drag(&canvas, from, pivotView + QPointF(std::cos(angle), std::sin(angle)) * radius, Qt::ShiftModifier);
        check(object().rotation == 135 || object().rotation == 150, "Shift turns in steps of 15 degrees");
        check(std::fmod(object().rotation, 15.0) == 0, "the step is exact");
    }
    { // Resizing a turned box: the opposite corner stays on the sheet.
        CanvasObject turned = object();
        turned.rotation = 30;
        canvas.updateSelectedObject(turned);
        const QPointF anchor = object().toWorld(object().bounds().topLeft());
        const qreal w = object().w, h = object().h;
        const QPointF corner = canvas.worldToViewport(object().toWorld(object().bounds().bottomRight()));
        const qreal a = 30 * M_PI / 180;
        const qreal s = view(1, 0).x() - view(0, 0).x();
        drag(&canvas, corner, corner + QPointF(std::cos(a) * 60 - std::sin(a) * 20,
                                               std::sin(a) * 60 + std::cos(a) * 20) * s);
        check(qAbs(object().w - w - 60) < 1 && qAbs(object().h - h - 20) < 1,
              "dragging the corner sizes along the turned axes");
        check(near(object().toWorld(object().bounds().topLeft()), anchor), "the opposite corner stays put");
    }
    { // Moving keeps the turned box on the sheet.
        drag(&canvas, canvas.worldToViewport(object().pivot()), view(20, 330));
        check(object().worldBounds().left() > -0.6, "a turned box stops at the sheet's edge");
    }

    { // ---- drawing into a turned panel
        CanvasWork ink;
        ink.id = QStringLiteral("ink");
        CanvasObject panel;
        panel.id = QStringLiteral("panel");
        panel.kind = QStringLiteral("drawing");
        panel.x = 300; panel.y = 300; panel.w = 300; panel.h = 200; panel.rotation = 40;
        CanvasStroke first;
        first.id = QStringLiteral("first");
        first.points = {QPointF(0.2, 0.2), QPointF(0.4, 0.4)};
        panel.strokes = {first};
        ink.objects = {panel};
        canvas.setCanvas(ink);
        canvas.selectObjects({QStringLiteral("panel")});
        const QPointF before = panel.toWorld(QPointF(panel.x + 0.2 * panel.w, panel.y + 0.2 * panel.h));
        canvas.setSmoothing(0);
        canvas.setTool(CanvasWidget::Tool::Draw);
        drag(&canvas, view(450, 400), view(700, 400)); // leaves the panel: it grows
        canvas.setTool(CanvasWidget::Tool::Select);
        const CanvasObject now = object();
        check(now.strokes.size() == 2 && now.w > panel.w, "ink goes into the turned panel, which grows");
        auto at = [&](const QPointF &p) { return now.toWorld(QPointF(now.x + p.x() * now.w, now.y + p.y() * now.h)); };
        check(near(at(now.strokes.at(0).points.first()), before, 1), "ink already drawn does not move");
        check(near(at(now.strokes.at(1).points.last()), QPointF(700, 400), 2), "new ink lands under the pen");
    }

    { // ---- text colour, font and the properties panel
        CanvasWork words;
        words.id = QStringLiteral("words");
        CanvasObject text;
        text.id = QStringLiteral("t");
        text.kind = QStringLiteral("text");
        text.x = 200; text.y = 200; text.w = 500; text.h = 80;
        text.text = QStringLiteral("MMMMMM");
        text.fontSize = 80;
        words.objects = {text};
        canvas.setCanvas(words);
        canvas.selectObjects({QStringLiteral("t")});
        CanvasInspector inspector;
        inspector.setCanvas(&canvas);
        inspector.show();
        app.processEvents();
        auto *rotation = inspector.findChild<QDoubleSpinBox *>(QStringLiteral("CanvasRotation"));
        auto *family = inspector.findChild<QComboBox *>(QStringLiteral("CanvasTextFont"));
        auto *reset = inspector.findChild<QPushButton *>(QStringLiteral("CanvasTextColorReset"));
        check(rotation && family && reset && inspector.findChild<QPushButton *>(QStringLiteral("CanvasTextColor")),
              "the panel offers font, colour and rotation");
        if (!rotation || !family || !reset) return 1;
        check(family->count() == 1, "installed fonts are not listed until the list opens");
        family->showPopup();
        family->hidePopup();
        const int noto = family->findData(QStringLiteral("Noto Mono"));
        check(noto > 0, "opening the list shows the installed fonts");
        const QImage before = painted(canvas);
        family->setCurrentIndex(noto);
        check(object().fontFamily == QLatin1String("Noto Mono"), "choosing a font sets it");
        check(painted(canvas) != before, "and the text is laid out in it");
        rotation->setValue(90);
        check(object().rotation == 90, "typing an angle turns the text");
        rotation->setValue(0);

        CanvasObject coloured = object();
        coloured.textColor = QStringLiteral("#ff0000");
        canvas.updateSelectedObject(coloured);
        canvas.selectObjects({});
        QImage tinted = painted(canvas);
        int reds = 0;
        for (int y = 0; y < tinted.height(); y += 2) {
            for (int x = 0; x < tinted.width(); x += 2) reds += red(tinted.pixel(x, y));
        }
        check(reds > 200, "text is painted in its own colour");
        canvas.selectObjects({QStringLiteral("t")});
        inspector.findChild<QPushButton *>(QStringLiteral("CanvasTextColorReset"))->click();
        check(object().textColor.isEmpty(), "Standard follows the theme again");

        // Three typed lines are three lines tall, blank ones included.
        CanvasObject lines = object();
        lines.fontSize = 30; lines.h = 30; lines.w = 600; lines.text = QStringLiteral("one");
        lines.textColor = QStringLiteral("#ff0000");
        auto lowest = [&](const QString &value) {
            lines.text = value;
            canvas.selectObjects({QStringLiteral("t")});
            canvas.updateSelectedObject(lines);
            canvas.selectObjects({});
            const QImage shot = painted(canvas);
            for (int y = shot.height() - 1; y >= 0; --y) {
                for (int x = 0; x < shot.width(); ++x) if (red(shot.pixel(x, y))) return y;
            }
            return -1;
        };
        const int one = lowest(QStringLiteral("one"));
        const int three = lowest(QStringLiteral("one\n\none"));
        check(one > 0 && three - one > 60, "Enter starts a new line in canvas text, blank lines included");
    }

    { // ---- opening another work
        CanvasWork tall;
        tall.id = QStringLiteral("tall");
        tall.objects = {shape(QStringLiteral("low"), QRectF(100, 4000, 100, 100))};
        canvas.setCanvas(tall);
        canvas.fitWorldRect(QRectF(0, 3900, 1080, 300));
        CanvasWork small;
        small.id = QStringLiteral("small");
        small.objects = {shape(QStringLiteral("top"), QRectF(100, 100, 100, 100))};
        canvas.setCanvas(small);
        check(canvas.rect().contains(canvas.worldToViewport(QPointF(150, 150)).toPoint()),
              "a work opens at its top, not where the last one was scrolled");
    }

    { // ---- exported reader
        const QString node = QStandardPaths::findExecutable(QStringLiteral("node"));
        if (node.isEmpty()) {
            std::printf("skip reader check: node is not installed\n");
        } else {
            QProcess process;
            process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
            process.start(node, {root + QStringLiteral("/tests/canvas_reader_style_test.js"),
                                 root + QStringLiteral("/resources/canvas_reader.js")});
            check(process.waitForFinished(10000) && process.exitStatus() == QProcess::NormalExit
                      && process.exitCode() == 0,
                  "the exported reader paints, selects and exposes styled and turned objects");
        }
    }
    std::printf("\n%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
