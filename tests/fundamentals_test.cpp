// Static and behavioral guards for the Myelin fundamentals documented in
// docs/fundamentals.md. When a new fundamental is added, add an executable
// check here so it cannot quietly regress.
#include "anchor.h"
#include "canvasstore.h"
#include "documentstore.h"
#include "historystore.h"
#include "notestore.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>

#include <cstdio>

static int failures = 0;

static void check(bool condition, const char *what)
{
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

static QByteArray readFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

static QString sourceDir()
{
#ifdef MYELIN_SOURCE_DIR
    return QStringLiteral(MYELIN_SOURCE_DIR);
#else
    return QDir::currentPath();
#endif
}

int main(int argc, char **argv)
{
    QTemporaryDir sandbox;
    qputenv("XDG_DATA_HOME", sandbox.filePath(QStringLiteral("data")).toUtf8());
    qputenv("XDG_CONFIG_HOME", sandbox.filePath(QStringLiteral("config")).toUtf8());
    qputenv("HOME", sandbox.filePath(QStringLiteral("home")).toUtf8());
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("Myelin Notes"));
    QCoreApplication::setOrganizationName(QStringLiteral("Myelin"));

    const QString root = sourceDir();
    // ---- Documentation guardrails ----
    const QString fundamentals = QString::fromUtf8(
        readFile(root + QStringLiteral("/docs/fundamentals.md")));
    check(!fundamentals.isEmpty(), "docs/fundamentals.md exists");
    for (const char *heading : {
             "Local Version History is mandatory",
             "Speed is a feature",
             "Never flatten editable content",
             "Source bytes are immutable",
             "Verification is never a fuzzy guess",
             "Offline and private by default",
             "Background work never blocks the GUI",
             "Crash-safe local persistence",
             "Deterministic, content-addressed data",
             "Licensing and Qt baseline",
             "Theme and visual discipline",
             "Tests, benchmarks and docs gate every change",
             "Curated presentation is explicit",
             "Checklist for every new surface",
             "How to add a new fundamental"}) {
        check(fundamentals.contains(QString::fromLatin1(heading)),
              qPrintable(QStringLiteral("fundamentals doc has section: %1").arg(heading)));
    }
    const QString claude = QString::fromUtf8(readFile(root + QStringLiteral("/CLAUDE.md")));
    check(claude.contains(QStringLiteral("docs/fundamentals.md")),
          "project rules point to docs/fundamentals.md");
    check(claude.contains(QStringLiteral("Local Version History")),
          "project rules require Local Version History on new surfaces");

    // ---- Static source audits ----
    bool hasStylesheet = false;
    bool hasQss = false;
    bool hasThreadTerminate = false;
    bool badNetworkOwner = false;
    bool historySurfaceWiring = true;
    QStringList sourceCpp;
    QDirIterator it(root + QStringLiteral("/src"), QDir::Files);
    while (it.hasNext()) {
        const QString path = it.next();
        const QFileInfo info(path);
        if (info.suffix() == QLatin1String("qss")) hasQss = true;
        if (info.suffix() != QLatin1String("cpp") && info.suffix() != QLatin1String("h")) continue;
        const QString text = QString::fromUtf8(readFile(path));
        if (info.suffix() == QLatin1String("cpp")) sourceCpp.append(info.fileName());
        if (text.contains(QStringLiteral("setStyleSheet"))) hasStylesheet = true;
        if (text.contains(QStringLiteral("m_thread->terminate"))
            || text.contains(QStringLiteral("thread->terminate"))) {
            hasThreadTerminate = true;
        }
        if (text.contains(QStringLiteral("new QNetworkAccessManager"))
            && info.fileName() != QLatin1String("paperfetch.cpp")
            && info.fileName() != QLatin1String("paragraphindex.cpp")) {
            badNetworkOwner = true;
        }
    }
    check(!hasStylesheet, "no Qt stylesheets in src/ (use palette/QProxyStyle)");
    check(!hasQss, "no .qss stylesheet files in src/");
    check(!hasThreadTerminate, "no QThread::terminate-style forced shutdowns in src/");
    check(!badNetworkOwner, "network managers are created only by paper dict fetcher / local model");
    const QString paperFetch = QString::fromUtf8(
        readFile(root + QStringLiteral("/src/paperfetch.cpp")));
    check(paperFetch.contains(QStringLiteral("MyelinNotes/0.1")),
          "network lookups use the anonymous MyelinNotes/0.1 user agent");

    // History wiring must exist for all three editable surfaces and for any
    // new surface added to the fundamentals surface list.
    const QString canvasHistory = QString::fromUtf8(
        readFile(root + QStringLiteral("/src/canvaswidget_history.cpp")));
    const QString pdfHistory = QString::fromUtf8(
        readFile(root + QStringLiteral("/src/pdfselectionview_history.cpp")));
    const QString noteHistory = QString::fromUtf8(
        readFile(root + QStringLiteral("/src/mainwindow_history.cpp")));
    const QString mainUi = QString::fromUtf8(
        readFile(root + QStringLiteral("/src/mainwindow_ui.cpp")));
    const QString sourceUi = QString::fromUtf8(
        readFile(root + QStringLiteral("/src/sourcepane_ui.cpp")));
    const QString sourceMarks = QString::fromUtf8(
        readFile(root + QStringLiteral("/src/sourcepane_marks.cpp")));
    historySurfaceWiring = canvasHistory.contains(QStringLiteral("HistoryStore"))
        && canvasHistory.contains(QStringLiteral("restoreHistoryRevision"))
        && pdfHistory.contains(QStringLiteral("HistoryStore"))
        && pdfHistory.contains(QStringLiteral("restoreHistoryRevision"))
        && noteHistory.contains(QStringLiteral("HistoryStore"))
        && noteHistory.contains(QStringLiteral("openNoteHistory"))
        && noteHistory.contains(QStringLiteral("openCanvasHistory"))
        && mainUi.contains(QStringLiteral("openNoteHistory"))
        && mainUi.contains(QStringLiteral("openCanvasHistory"))
        && sourceUi.contains(QStringLiteral("openHistory"))
        && sourceMarks.contains(QStringLiteral("HistoryDialog"));
    check(historySurfaceWiring, "note, canvas and PDF mark surfaces wire persistent history + History UI");

    // Curated stages/alternatives live outside history and export only
    // native curated material (never raw undo history).
    const QString canvasCuration = QString::fromUtf8(
        readFile(root + QStringLiteral("/src/canvaswidget_curation.cpp")));
    const QString curationUi = QString::fromUtf8(
        readFile(root + QStringLiteral("/src/canvascuration.cpp")));
    const QString exporter = QString::fromUtf8(
        readFile(root + QStringLiteral("/src/exporter.cpp")));
    const bool curatedWiring = canvasCuration.contains(QStringLiteral("writeCuratedSnapshot"))
        && canvasCuration.contains(QStringLiteral("captureStage"))
        && canvasCuration.contains(QStringLiteral("retainSelectionAlternative"))
        && canvasCuration.contains(QStringLiteral("promoteAlternative"))
        && curationUi.contains(QStringLiteral("AlternativeCompareDialog"))
        && curationUi.contains(QStringLiteral("CanvasProcessDialog"))
        && exporter.contains(QStringLiteral("bool exportCanvas"))
        && exporter.contains(QStringLiteral("showInProcess"))
        && exporter.contains(QStringLiteral("work.json"))
        && !canvasCuration.contains(QStringLiteral("HistoryStore::record"))
        && !curationUi.contains(QStringLiteral("setStyleSheet"));
    check(curatedWiring, "curated stages/alternatives are native, wired, and separate from history");

    // Web/desktop parity, source identity, route intent and interaction guards
    // from the MyelinWeb review.
    {
        const QString storeSrc = QString::fromUtf8(
            readFile(root + QStringLiteral("/src/canvasstore.cpp")));
        const QString visualSrc = QString::fromUtf8(
            readFile(root + QStringLiteral("/src/canvasvisuals.cpp")));
        const QString cameraSrc = QString::fromUtf8(
            readFile(root + QStringLiteral("/src/canvaswidget_camera.cpp")));
        const QString historySrc = QString::fromUtf8(
            readFile(root + QStringLiteral("/src/canvaswidget_history.cpp")));
        const QString inputSrc = QString::fromUtf8(
            readFile(root + QStringLiteral("/src/canvaswidget_input.cpp")));
        const QString readerJs = QString::fromUtf8(
            readFile(root + QStringLiteral("/resources/canvas_reader.js")));
        const QString readerHtml = QString::fromUtf8(
            readFile(root + QStringLiteral("/resources/canvas_reader.html")));
        const QString canvasUiSrc = QString::fromUtf8(
            readFile(root + QStringLiteral("/src/mainwindow_canvas.cpp")));
        const QString excursionSrc = QString::fromUtf8(
            readFile(root + QStringLiteral("/src/sourceexcursion.cpp")));
        const QString paintSrc = QString::fromUtf8(
            readFile(root + QStringLiteral("/src/canvaswidget_paint.cpp")));
        const bool reviewGuards = storeSrc.contains(QStringLiteral("verifySourceManifest"))
            && storeSrc.contains(QStringLiteral("source_sha256"))
            && storeSrc.contains(QStringLiteral("source_hashes"))
            && storeSrc.contains(QStringLiteral("source_id"))
            && storeSrc.contains(QStringLiteral("sourceRevision"))
            && storeSrc.contains(QStringLiteral("AnchorResolver::fileSha256"))
            && storeSrc.contains(QStringLiteral("sourceLibraryId"))
            && !storeSrc.contains(QStringLiteral("cachedFileSha256"))
            && paintSrc.contains(QStringLiteral("sourceProblems"))
            && exporter.contains(QStringLiteral("verifyWorkSources"))
            && exporter.contains(QStringLiteral("verifyAllCanvasEvidence"))
            && exporter.contains(QStringLiteral("evidence_verified"))
            && exporter.contains(QStringLiteral("evidence_resolved"))
            && exporter.contains(QStringLiteral("export blocked"))
            && curationUi.contains(QStringLiteral("AnchorResolver::resolve"))
            && curationUi.contains(QStringLiteral("placedSourcePageText"))
            && storeSrc.contains(QStringLiteral("preferredId"))
            && storeSrc.contains(QStringLiteral("fileSha256"))
            && exporter.contains(QStringLiteral("CanvasVisuals::display"))
            && visualSrc.contains(QStringLiteral("paintDisplay"))
            && cameraSrc.contains(QStringLiteral("effectiveViewZoom"))
            && cameraSrc.contains(QStringLiteral("refreshViewStaleness"))
            && cameraSrc.contains(QStringLiteral("frameBroken"))
            && cameraSrc.contains(QStringLiteral("sceneChanged"))
            && cameraSrc.contains(QStringLiteral("acknowledgeViewScene"))
            && cameraSrc.contains(QStringLiteral("frameSignature"))
            && cameraSrc.contains(QStringLiteral("sceneSignature"))
            && historySrc.contains(QStringLiteral("coalesce"))
            && inputSrc.contains(QStringLiteral("CanvasWork::kWidth"))
            && canvasUiSrc.contains(QStringLiteral("AnchorResolver::fileSha256"))
            && !canvasUiSrc.contains(QStringLiteral("cachedFileSha256"))
            && excursionSrc.contains(QStringLiteral("SourcePane"))
            && readerJs.contains(QStringLiteral("visual_display"))
            && readerJs.contains(QStringLiteral("openSourceExcursion"))
            && readerJs.contains(QStringLiteral("activateLinkForObject"))
            && readerJs.contains(QStringLiteral("prevRouteView"))
            && readerJs.contains(QStringLiteral("reportProblem"))
            && readerJs.contains(QStringLiteral("evidence_verified"))
            && readerHtml.contains(QStringLiteral("sourceExcursion"))
            && readerHtml.contains(QStringLiteral("readerProblem"))
            && readerHtml.contains(QStringLiteral("prevBtn"));
        check(reviewGuards,
              "visual display list, source identity, route intent, history gesture split and web interaction are guarded");
    }

    // Persistence stores must use atomic writes; SQLite history/search stores WAL.
    for (const char *store : {"notestore.cpp", "canvasstore.cpp", "documentstore.cpp"}) {
        const QString text = QString::fromUtf8(
            readFile(root + QStringLiteral("/src/") + QLatin1String(store)));
        check(text.contains(QStringLiteral("QSaveFile")),
              qPrintable(QStringLiteral("%1 uses atomic QSaveFile writes").arg(store)));
    }
    for (const char *db : {"historystore.cpp", "searchindex.cpp", "paragraphindex.cpp"}) {
        const QString text = QString::fromUtf8(
            readFile(root + QStringLiteral("/src/") + QLatin1String(db)));
        check(text.contains(QStringLiteral("journal_mode = WAL")),
              qPrintable(QStringLiteral("%1 uses SQLite WAL").arg(db)));
    }

    // ---- Licensing / Qt baseline ----
    const QString cmake = QString::fromUtf8(readFile(root + QStringLiteral("/CMakeLists.txt")));
    check(cmake.contains(QStringLiteral("Qt6 6.8")), "CMake requires the Qt 6.8 LTS baseline");
    const QString qtLts = QString::fromUtf8(
        readFile(root + QStringLiteral("/docs/qt-lts.md")));
    check(qtLts.contains(QStringLiteral("6.8")), "Qt baseline document exists");
    const QRegularExpression qtComponents(
        QStringLiteral("find_package\\(Qt6[^)]*COMPONENTS([^)]*)\\)"));
    QRegularExpressionMatchIterator matches = qtComponents.globalMatch(cmake);
    const QStringList allowedQt{QStringLiteral("Core"), QStringLiteral("Gui"),
                                QStringLiteral("Widgets"), QStringLiteral("Pdf"),
                                QStringLiteral("PdfWidgets"), QStringLiteral("Network"),
                                QStringLiteral("Test")};
    bool qtComponentsOk = true;
    while (matches.hasNext()) {
        const QStringList components = matches.next().captured(1).split(
            QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
        for (const QString &component : components) {
            if (!allowedQt.contains(component)) qtComponentsOk = false;
        }
    }
    check(qtComponentsOk, "only LGPL Qt modules are used (no GPL-only modules)");
    check(QFileInfo::exists(root + QStringLiteral("/LICENSE-THIRD-PARTY")),
          "third-party licence notices are present");
    check(QFileInfo::exists(root + QStringLiteral("/docs/fundamentals.md")),
          "fundamentals document is present");

    // ---- Performance gate must exist and fail on over-budget paths ----
    const QString perfBench = QString::fromUtf8(
        readFile(root + QStringLiteral("/tests/perf_bench.cpp")));
    check(cmake.contains(QStringLiteral("add_test(NAME performance COMMAND perf-bench)")),
          "performance benchmark is wired into ctest");
    check(perfBench.contains(QStringLiteral("OVER BUDGET"))
              && perfBench.contains(QStringLiteral("budget")),
          "performance benchmark fails on budget regression");
    check(cmake.contains(QStringLiteral("option(MYELIN_BUILD_BENCH")),
          "performance benchmark is built by default");

    // ---- Local Version History behavior, including arbitrary future surfaces ----
    {
        const QString historyPath = sandbox.filePath(QStringLiteral("history-fundamentals.sqlite"));
        qint64 firstId = -1;
        qint64 secondId = -1;
        int largeEvents = 0;
        {
            HistoryStore store(historyPath);
            check(store.open(), "history store opens for fundamentals test");
            QObject::connect(&store, &HistoryStore::historyLarge,
                             [&](qint64, qint64) { ++largeEvents; });
            store.setLimitBytes(1);
            firstId = store.record(QStringLiteral("note"), QStringLiteral("n1"),
                                   QByteArrayLiteral("{\"v\":1}"), QStringLiteral("First"));
            secondId = store.record(QStringLiteral("note"), QStringLiteral("n1"),
                                    QByteArrayLiteral("{\"v\":2}"), QStringLiteral("Second"));
            // Any future surface can use the shared store without per-kind schema.
            check(store.record(QStringLiteral("future-surface"), QStringLiteral("s1"),
                               QByteArrayLiteral("{\"future\":true}"),
                               QStringLiteral("Initial")) > 0,
                  "history accepts new surface kinds");
            check(firstId > 0 && secondId > firstId && largeEvents > 0,
                  "history records revisions and emits large-history notification");
            store.undo(QStringLiteral("note"), QStringLiteral("n1"));
        }
        {
            HistoryStore reopened(historyPath);
            check(reopened.open(), "history store reopens like after restart");
            check(reopened.currentId(QStringLiteral("note"), QStringLiteral("n1")) == firstId
                      && reopened.canRedo(QStringLiteral("note"), QStringLiteral("n1")),
                  "history cursor + redo persist across restart");
            check(reopened.currentSnapshot(QStringLiteral("note"), QStringLiteral("n1"))
                      == QByteArrayLiteral("{\"v\":1}"),
                  "history current snapshot is readable after restart");
            reopened.redo(QStringLiteral("note"), QStringLiteral("n1"));
            check(reopened.currentSnapshot(QStringLiteral("note"), QStringLiteral("n1"))
                      == QByteArrayLiteral("{\"v\":2}"),
                  "history redo works after restart");
            const qint64 restored = reopened.restore(QStringLiteral("note"),
                                                     QStringLiteral("n1"), firstId);
            check(restored > secondId
                      && reopened.currentSnapshot(QStringLiteral("note"), QStringLiteral("n1"))
                             == QByteArrayLiteral("{\"v\":1}"),
                  "history restore is non-destructive");
            const int removed = reopened.deleteBefore(
                QDateTime::currentDateTime().addMSecs(1), QStringLiteral("note"),
                QStringLiteral("n1"));
            check(removed > 0
                      && reopened.revisions(QStringLiteral("note"), QStringLiteral("n1")).size() == 1
                      && reopened.revisions(QStringLiteral("future-surface"), QStringLiteral("s1")).size() == 1,
                  "user deletion is scoped and keeps current revision");
            check(reopened.deleteAll() > 0 && reopened.totalRevisions() == 0
                      && reopened.totalBytes() == 0,
                  "delete-all history releases blobs");
        }
    }

    // ---- Source copies stay immutable/private ----
    {
        const QString original = sandbox.filePath(QStringLiteral("original.txt"));
        {
            QFile file(original);
            file.open(QIODevice::WriteOnly);
            file.write("original bytes");
        }
        NoteStore notes;
        const Note note = notes.createNote();
        const QString noteCopy = notes.importSource(note.id, original);
        check(!noteCopy.isEmpty() && notes.ownsSource(note.id, noteCopy),
              "note source is copied into a private folder");
        if (!noteCopy.isEmpty()) {
            check(readFile(noteCopy) == QByteArrayLiteral("original bytes"),
                  "note source copy has the source bytes");
            const QFile::Permissions perms = QFileInfo(noteCopy).permissions();
            check(!(perms & (QFileDevice::WriteOwner | QFileDevice::WriteUser)),
                  "note source copy is read-only");
            QFile edited(original);
            edited.open(QIODevice::WriteOnly | QIODevice::Truncate);
            edited.write("changed later");
            edited.close();
            check(readFile(noteCopy) == QByteArrayLiteral("original bytes"),
                  "editing the original does not change the private copy");
        }
        CanvasStore canvases;
        const CanvasWork work = canvases.createCanvas();
        const QString canvasCopy = canvases.importSource(work.id, original);
        check(!canvasCopy.isEmpty() && canvases.ownsSource(work.id, canvasCopy),
              "canvas source is copied privately");
        if (!canvasCopy.isEmpty()) {
            const QFile::Permissions perms = QFileInfo(canvasCopy).permissions();
            check(!(perms & (QFileDevice::WriteOwner | QFileDevice::WriteUser)),
                  "canvas source copy is read-only");
        }
        DocumentStore documents;
        QString error;
        const SourceDocument doc = documents.createFromFile(original, &error);
        check(!doc.id.isEmpty() && QFileInfo::exists(doc.path),
              "document keeps its own private copy");
        if (!doc.path.isEmpty()) {
            const QFile::Permissions perms = QFileInfo(doc.path).permissions();
            check(!(perms & (QFileDevice::WriteOwner | QFileDevice::WriteUser)),
                  "document copy is read-only");
        }
    }

    // ---- Anchors: stored quote + offsets + hash, quote-checked resolution ----
    {
        const QByteArray sha(32, 'a');
        const QString page = QStringLiteral("Alpha beta gamma");
        const Anchor anchor = AnchorResolver::make(page, 0, 6, 10, sha, QStringLiteral("x.pdf"));
        const QJsonObject json = anchor.toJson();
        check(json.value(QStringLiteral("text")).toString() == QStringLiteral("beta")
                  && json.contains(QStringLiteral("start"))
                  && json.contains(QStringLiteral("end"))
                  && json.value(QStringLiteral("source_sha256")).toString()
                         == QString::fromLatin1(sha.toHex()),
              "anchor stores exact quote, offsets and source hash");
        check(!json.contains(QStringLiteral("timestamp"))
                  && !json.contains(QStringLiteral("rect"))
                  && !json.contains(QStringLiteral("bounding_rect")),
              "anchor stores no timestamp or baked rectangle");
        const ResolveResult exact = AnchorResolver::resolve(anchor, page, sha);
        check(exact.status == AnchorStatus::Exact, "anchor exact offset match verifies");
        const ResolveResult relocated = AnchorResolver::resolve(anchor, page, QByteArray(32, 'b'));
        check(relocated.status == AnchorStatus::Relocated,
              "anchor with different hash relocates only by exact quote search");
        const ResolveResult broken = AnchorResolver::resolve(anchor, QStringLiteral("no match here"),
                                                             QByteArray(32, 'b'));
        check(broken.status == AnchorStatus::Broken,
              "anchor text absent is broken, never guessed");
    }

    // ---- Native canvas objects stay structured, never flattened ----
    {
        CanvasWork work;
        work.id = QStringLiteral("native-check");
        CanvasObject source;
        source.id = QStringLiteral("src");
        source.kind = QStringLiteral("source");
        source.sourcePath = QStringLiteral("/tmp/source.pdf");
        source.sourceRect = QRectF(1, 2, 30, 40);
        source.mask = QStringLiteral("ellipse");
        CanvasObject label;
        label.id = QStringLiteral("label");
        label.kind = QStringLiteral("label");
        label.text = QStringLiteral("Real text");
        label.callout = 2;
        CanvasObject shape;
        shape.id = QStringLiteral("shape");
        shape.kind = QStringLiteral("shape");
        shape.shape = QStringLiteral("polygon");
        shape.points = {QPointF(0, 0), QPointF(1, 0), QPointF(0.5, 1)};
        CanvasObject visual;
        visual.id = QStringLiteral("vis");
        visual.kind = QStringLiteral("visual");
        visual.visualKind = QStringLiteral("timeline");
        visual.data = QJsonObject{{QStringLiteral("events"), QJsonArray{}}};
        visual.recipe = QJsonObject{{QStringLiteral("axis"), QStringLiteral("Year")}};
        work.objects = {source, label, shape, visual};
        const CanvasWork back = CanvasWork::fromJson(work.toJson());
        check(back.objects.size() == 4
                  && back.objects.at(0).kind == QLatin1String("source")
                  && back.objects.at(0).sourcePath == source.sourcePath
                  && back.objects.at(0).mask == QLatin1String("ellipse")
                  && back.objects.at(1).isTextLike() && back.objects.at(1).text == label.text
                  && back.objects.at(2).kind == QLatin1String("shape")
                  && back.objects.at(2).points.size() == 3
                  && back.objects.at(3).kind == QLatin1String("visual")
                  && back.objects.at(3).data == visual.data
                  && back.objects.at(3).recipe == visual.recipe,
              "canvas objects retain source identity, text, vector and data+recipe");
    }

    std::printf("%s (%d failures)\n",
                failures ? "fundamentals tests FAILED" : "fundamentals tests ok", failures);
    return failures ? 1 : 0;
}
