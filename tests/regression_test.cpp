// Regression guards for the internal module boundaries:
//  - content-addressed block IDs and extraction output are persisted data;
//  - the Markdown editor must round-trip source while rendering constructs;
//  - MainWindow must save notes/canvases on switch and close;
//  - background index workers must shut down promptly.
#include "anchor.h"
#include "canvasstore.h"
#include "canvascuration.h"
#include "canvaswidget.h"
#include "markdowneditor.h"
#include "mainwindow.h"
#include "exporter.h"
#include "historystore.h"
#include "paragraphindex.h"
#include "pdfselectionview.h"
#include "searchindex.h"
#include "sourcemark.h"
#include "sourceblock.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <QStandardPaths>
#include <QString>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextCursor>
#include <QThread>
#include <QTimer>

#include <cstdio>

static int failures = 0;

static void check(bool condition, const char *what)
{
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

static void settle(int ms = 30)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
}

static QVector<QJsonObject> readJsonObjects(const QString &directory, const QString &suffix)
{
    QVector<QJsonObject> objects;
    const QDir dir(directory);
    for (const QFileInfo &info : dir.entryInfoList({QStringLiteral("*.") + suffix}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
        if (doc.isObject()) objects.append(doc.object());
    }
    return objects;
}

static void appendU16(QByteArray &out, quint16 value)
{
    out.append(char(value & 0xff));
    out.append(char((value >> 8) & 0xff));
}

static void appendU32(QByteArray &out, quint32 value)
{
    out.append(char(value & 0xff));
    out.append(char((value >> 8) & 0xff));
    out.append(char((value >> 16) & 0xff));
    out.append(char((value >> 24) & 0xff));
}

// A minimal stored (uncompressed) EPUB with one XHTML chapter.
static QByteArray makeEpub(const QByteArray &chapter)
{
    const QByteArray name = "chapter.xhtml";
    const quint16 nameLength = quint16(name.size());
    const quint32 size = quint32(chapter.size());

    QByteArray out;
    // Local file header.
    appendU32(out, 0x04034b50u);
    appendU16(out, 20);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU32(out, 0);
    appendU32(out, size);
    appendU32(out, size);
    appendU16(out, nameLength);
    appendU16(out, 0);
    out.append(name);
    out.append(chapter);

    const quint32 centralOffset = quint32(out.size());
    // Central directory entry.
    appendU32(out, 0x02014b50u);
    appendU16(out, 20);
    appendU16(out, 20);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU32(out, 0);
    appendU32(out, size);
    appendU32(out, size);
    appendU16(out, nameLength);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU32(out, 0);
    appendU32(out, 0);
    out.append(name);

    const quint32 centralSize = quint32(out.size()) - centralOffset;
    // End of central directory.
    appendU32(out, 0x06054b50u);
    appendU16(out, 0);
    appendU16(out, 0);
    appendU16(out, 1);
    appendU16(out, 1);
    appendU32(out, centralSize);
    appendU32(out, centralOffset);
    appendU16(out, 0);
    return out;
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir sandbox;
    qputenv("XDG_DATA_HOME", sandbox.filePath(QStringLiteral("data")).toUtf8());
    qputenv("XDG_CONFIG_HOME", sandbox.filePath(QStringLiteral("config")).toUtf8());
    qputenv("XDG_CACHE_HOME", sandbox.filePath(QStringLiteral("cache")).toUtf8());
    qputenv("HOME", sandbox.filePath(QStringLiteral("home")).toUtf8());
    qputenv("MYELIN_DISABLE_PARAGRAPH_INDEX", "1");
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Myelin Notes"));
    QApplication::setOrganizationName(QStringLiteral("Myelin"));

    // Persisted block IDs are content-addressed data. Any change to the
    // canonical encoding invalidates every stored block and anchor.
    {
        const QString normalized =
            SourceBlockRules::normalizeForId(QStringLiteral("  Hello\uFFFE  world\r\n second  "));
        check(normalized == QStringLiteral("Hello world second"),
              "block id normalization removes hyphen markers and CRLF");
        const QByteArray docSha(32, '\0');
        QByteArray sha = docSha;
        for (int i = 0; i < sha.size(); ++i) sha[i] = char(i);
        const QByteArray textId = SourceBlockRules::makeTextId(
            sha, 3, QRectF(10.25, 20.5, 300.25, 42.75),
            QStringLiteral("Hello\uFFFE world\r\n second"),
            SourceBlockRules::kTextRecipeVersion);
        check(SourceBlockRules::kTextRecipeVersion == 12, "text recipe version stays 12");
        check(textId.toHex()
                  == QByteArrayLiteral("3f17bb3597286c300ca89d90b9785b19bd61199a11ae772ab3aaa3619a84ddf2"),
              "text block ID matches the persisted golden value");
        const QByteArray visualFp(32, 'Z');
        const QByteArray visualId = SourceBlockRules::makeVisualId(
            sha, 2, QRectF(5.0, 6.5, 200.0, 100.0), visualFp,
            SourceBlockRules::kVisualRecipeVersion);
        check(SourceBlockRules::kVisualRecipeVersion == 7, "visual recipe version stays 7");
        check(visualId.toHex()
                  == QByteArrayLiteral("0109876d925f7fa66b55c7fb1722adb2060b7ca48ba98be60778cd3cc83c31dd"),
              "visual block ID matches the persisted golden value");
    }

    // Source text loaders: plain text, HTML and EPUB share one definition of
    // "the text the reader shows".
    {
        const QString txtPath = sandbox.filePath(QStringLiteral("sample.txt"));
        QFile txt(txtPath);
        check(txt.open(QIODevice::WriteOnly), "plain text fixture is writable");
        txt.write("Line one.\r\n\r\nLine two.\r\n");
        txt.close();
        bool plain = false;
        const QString txtText = SourceBlockExtractor::sourceContent(txtPath, &plain);
        check(plain && txtText == QStringLiteral("Line one.\n\nLine two.\n"),
              "plain text source content normalizes CRLF");
        QString error;
        const QVector<SourceBlock> txtBlocks = SourceBlockExtractor::extract(
            txtPath, AnchorResolver::fileSha256(txtPath), {}, &error);
        check(txtBlocks.size() >= 1
                  && txtText.mid(txtBlocks.first().textStart,
                                 txtBlocks.first().textEnd - txtBlocks.first().textStart)
                         == txtBlocks.first().text,
              "plain text block offsets slice the loader output");

        const QString htmlPath = sandbox.filePath(QStringLiteral("sample.html"));
        const QString rawHtml = QStringLiteral(
            "<html><body><h1>Heading</h1><p>Visible <b>paragraph</b> text.</p></body></html>");
        QFile html(htmlPath);
        check(html.open(QIODevice::WriteOnly), "HTML fixture is writable");
        html.write(rawHtml.toUtf8());
        html.close();
        const QString htmlContent = SourceBlockExtractor::sourceContent(htmlPath, &plain);
        check(!plain && htmlContent == rawHtml, "HTML source content stays raw for views");
        const QVector<SourceBlock> htmlBlocks = SourceBlockExtractor::extract(
            htmlPath, AnchorResolver::fileSha256(htmlPath), {}, &error);
        bool htmlHasHeading = false;
        bool htmlHasParagraph = false;
        for (const SourceBlock &block : htmlBlocks) {
            if (block.text.contains(QStringLiteral("Heading"))) htmlHasHeading = true;
            if (block.text.contains(QStringLiteral("Visible paragraph text."))) htmlHasParagraph = true;
        }
        check(htmlHasHeading && htmlHasParagraph, "HTML blocks extract visible text");

        const QString epubPath = sandbox.filePath(QStringLiteral("sample.epub"));
        const QByteArray chapter = "<html><body><p>First chapter sentence.</p></body></html>";
        QFile epub(epubPath);
        check(epub.open(QIODevice::WriteOnly), "EPUB fixture is writable");
        epub.write(makeEpub(chapter));
        epub.close();
        const QString epubHtml = SourceBlockExtractor::sourceContent(epubPath, &plain);
        check(!plain && epubHtml == QString::fromLatin1(chapter),
              "EPUB source content reads the chapter from the archive");
        const QVector<SourceBlock> epubBlocks = SourceBlockExtractor::extract(
            epubPath, AnchorResolver::fileSha256(epubPath), {}, &error);
        check(epubBlocks.size() == 1
                  && epubBlocks.first().text == QStringLiteral("First chapter sentence."),
              "EPUB blocks use the same visible-text loader");
        Q_UNUSED(txtText);
    }

    // Markdown editor: source survives rendering and cursor transitions
    // through every construct.
    {
        MarkdownEditor editor;
        editor.resize(760, 600);
        editor.show();
        const QString source = QStringLiteral(
            "# Heading one\n\n"
            "Plain **bold** and *italic* text with `code`.\n\n"
            "- item one\n"
            "- item two\n\n"
            "- [ ] task\n\n"
            "> quoted line\n\n"
            "| A | B |\n"
            "|---|---|\n"
            "| 1 | 2 |\n\n"
            "```cpp\n"
            "int x = 1;\n"
            "```\n\n"
            "Last paragraph.");
        editor.setMarkdownSource(source);
        settle();
        check(editor.markdownSource() == source, "Markdown editor round-trips complex source");
        const QStringList probes{
            QStringLiteral("Heading one"), QStringLiteral("bold"),
            QStringLiteral("item one"), QStringLiteral("task"),
            QStringLiteral("quoted line"), QStringLiteral("A"),
            QStringLiteral("int x = 1"), QStringLiteral("Last paragraph")};
        bool stable = true;
        for (const QString &probe : probes) {
            QTextCursor cursor = editor.document()->find(probe);
            if (cursor.isNull()) {
                stable = false;
                continue;
            }
            editor.setTextCursor(cursor);
            settle(5);
            if (editor.markdownSource() != source) stable = false;
        }
        check(stable, "Markdown source is unchanged as the cursor enters each construct");
        bool hasTable = false;
        bool hasCode = false;
        for (QTextBlock block = editor.document()->begin(); block.isValid(); block = block.next()) {
            if (block.text().contains(QStringLiteral("A")) && QTextCursor(block).currentTable())
                hasTable = true;
            if (block.text().contains(QStringLiteral("int x = 1"))) hasCode = true;
        }
        check(hasTable && hasCode, "Markdown constructs still render as table and code");
        check(MarkdownEditor::htmlToMarkdown(QStringLiteral("<p>One <b>two</b></p>"))
                  .contains(QStringLiteral("**two**")),
              "HTML paste conversion still produces Markdown");
    }

    // Background workers: destroying an index with queued work must return
    // promptly and cooperatively.
    {
        const QString bigPath = sandbox.filePath(QStringLiteral("big.txt"));
        QFile big(bigPath);
        big.open(QIODevice::WriteOnly);
        big.write(QByteArray(4 * 1024 * 1024, 'a'));
        big.close();
        QElapsedTimer timer;
        timer.start();
        {
            SearchIndex index(sandbox.filePath(QStringLiteral("shutdown-search.sqlite")));
            index.indexSource(QStringLiteral("note"), bigPath);
        }
        check(timer.elapsed() < 5000, "search index destruction with queued source is prompt");
        timer.restart();
        {
            ParagraphIndex index(sandbox.filePath(QStringLiteral("shutdown-semantic.sqlite")), false);
            index.indexSource(QStringLiteral("note"), sandbox.filePath(QStringLiteral("missing.txt")));
        }
        check(timer.elapsed() < 5000, "paragraph index destruction with queued source is prompt");
    }

    // MainWindow persistence: note edits flush on switch (create another
    // work) and on close; canvas edits flush on close.
    {
        MainWindow window;
        window.resize(1000, 700);
        window.show();
        settle(50);
        check(QMetaObject::invokeMethod(&window, "createNote", Qt::DirectConnection),
              "createNote slot is invokable");
        settle(50);

        MarkdownEditor *editor = window.findChild<MarkdownEditor *>();
        QLineEdit *title = nullptr;
        for (QLineEdit *line : window.findChildren<QLineEdit *>()) {
            if (line->objectName() == QLatin1String("Title")) title = line;
        }
        check(editor != nullptr && title != nullptr, "MainWindow exposes editor and title");
        if (editor && title) {
            title->setText(QStringLiteral("Regression Saved"));
            editor->setMarkdownSource(QStringLiteral("# Alpha\n\nbody one"));
            settle(10);
            check(QMetaObject::invokeMethod(&window, "flushPendingSave", Qt::DirectConnection),
                  "flushPendingSave slot is invokable");
            const QString notesDir = QDir(QStandardPaths::writableLocation(
                                              QStandardPaths::AppDataLocation))
                                         .filePath(QStringLiteral("notes"));
            QVector<QJsonObject> notes = readJsonObjects(notesDir, QStringLiteral("json"));
            bool saved = false;
            for (const QJsonObject &note : notes) {
                saved = saved || (note.value(QStringLiteral("title")).toString()
                                      == QStringLiteral("Regression Saved")
                                  && note.value(QStringLiteral("body")).toString()
                                      == QStringLiteral("# Alpha\n\nbody one"));
            }
            check(saved, "note flush writes title and body to disk");

            // Persistent-history shortcuts on the note surface: undo back to
            // the initial empty note, then redo the saved edit.
            {
                QKeyEvent undoKey(QEvent::KeyPress, Qt::Key_Z, Qt::ControlModifier);
                QApplication::sendEvent(editor, &undoKey);
                settle(20);
                check(editor->markdownSource().isEmpty() && title->text() == QStringLiteral("Untitled"),
                      "note Ctrl+Z restores the previous revision");
                QKeyEvent redoKey(QEvent::KeyPress, Qt::Key_Y, Qt::ControlModifier);
                QApplication::sendEvent(editor, &redoKey);
                settle(20);
                check(editor->markdownSource() == QStringLiteral("# Alpha\n\nbody one")
                          && title->text() == QStringLiteral("Regression Saved"),
                      "note Ctrl+Y reapplies the revision");
            }

            title->setText(QStringLiteral("Regression Dirty"));
            editor->setMarkdownSource(QStringLiteral("# Alpha\n\nbody two"));
            settle(10);
            check(QMetaObject::invokeMethod(&window, "createNote", Qt::DirectConnection),
                  "second note can be created while the first is dirty");
            settle(50);
            notes = readJsonObjects(notesDir, QStringLiteral("json"));
            check(notes.size() == 2, "two notes persist");
            bool firstDirtySaved = false;
            bool secondEmpty = false;
            for (const QJsonObject &note : notes) {
                const QString noteTitle = note.value(QStringLiteral("title")).toString();
                if (noteTitle == QStringLiteral("Regression Dirty")
                    && note.value(QStringLiteral("body")).toString()
                           == QStringLiteral("# Alpha\n\nbody two")) {
                    firstDirtySaved = true;
                }
                if (noteTitle == QStringLiteral("Untitled")
                    && note.value(QStringLiteral("body")).toString().isEmpty()) {
                    secondEmpty = true;
                }
            }
            check(firstDirtySaved, "switching notes flushes the dirty note first");
            check(secondEmpty, "the new note opens empty");

            editor = window.findChild<MarkdownEditor *>();
            for (QLineEdit *line : window.findChildren<QLineEdit *>()) {
                if (line->objectName() == QLatin1String("Title")) title = line;
            }
            if (editor && title) {
                title->setText(QStringLiteral("Second Note"));
                editor->setMarkdownSource(QStringLiteral("second note text"));
                settle(10);
            }
            check(QMetaObject::invokeMethod(&window, "createCanvas", Qt::DirectConnection),
                  "canvas can be created from a dirty note");
            settle(50);
            notes = readJsonObjects(notesDir, QStringLiteral("json"));
            bool secondSaved = false;
            for (const QJsonObject &note : notes) {
                if (note.value(QStringLiteral("title")).toString() == QStringLiteral("Second Note")
                    && note.value(QStringLiteral("body")).toString() == QStringLiteral("second note text")) {
                    secondSaved = true;
                }
            }
            check(secondSaved, "creating a canvas flushes the dirty note");

            CanvasWidget *canvas = window.findChild<CanvasWidget *>();
            check(canvas != nullptr, "MainWindow exposes the canvas widget");
            if (canvas) {
                canvas->addTextObject();
                settle(10);
            }
            window.close();
            settle(50);
            const QString canvasesDir =
                QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                    .filePath(QStringLiteral("canvases"));
            const QVector<QJsonObject> canvases =
                readJsonObjects(canvasesDir, QStringLiteral("json"));
            bool canvasSaved = false;
            for (const QJsonObject &entry : canvases) {
                if (entry.value(QStringLiteral("objects")).toArray().size() == 1)
                    canvasSaved = true;
            }
            check(canvasSaved, "closing the window flushes a dirty canvas");

            // The note history database persisted the note revisions and
            // cursor alongside the live note.
            const QString historyPath =
                QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                    .filePath(QStringLiteral("history.sqlite"));
            HistoryStore reopenedHistory(historyPath);
            check(reopenedHistory.open(), "MainWindow history database reopens");
            bool noteHistoryPersisted = false;
            for (const QJsonObject &note : notes) {
                const QString id = note.value(QStringLiteral("id")).toString();
                if (!id.isEmpty() && reopenedHistory.hasAny(QStringLiteral("note"), id)) {
                    noteHistoryPersisted = true;
                }
            }
            check(noteHistoryPersisted, "note history persists after closing the window");
        } else {
            window.close();
        }
    }

    // Undo/redo across the three surfaces: notes, PDF marks and canvas.
    {
        MarkdownEditor editor;
        editor.resize(760, 500);
        editor.show();
        editor.setMarkdownSource(QStringLiteral("Title"));
        QTextCursor cursor(editor.document());
        cursor.setPosition(0);
        cursor.setPosition(5, QTextCursor::KeepAnchor);
        editor.setTextCursor(cursor);
        editor.toggleInline(MarkdownEditor::Inline::Bold);
        settle(10);
        check(editor.markdownSource() == QStringLiteral("**Title**") && editor.canUndo(),
              "note formatting creates undo history");
        editor.undo();
        check(editor.markdownSource() == QStringLiteral("Title") && editor.canRedo(),
              "note undo restores the previous source");
        editor.redo();
        check(editor.markdownSource() == QStringLiteral("**Title**"),
              "note redo reapplies the formatting");
        editor.undo();
        QKeyEvent redoKey(QEvent::KeyPress, Qt::Key_Y, Qt::ControlModifier);
        QApplication::sendEvent(&editor, &redoKey);
        check(editor.markdownSource() == QStringLiteral("**Title**"),
              "note Ctrl+Y redo works");
        editor.setMarkdownSource(QStringLiteral("Different note"));
        check(!editor.canUndo() && !editor.canRedo(),
              "loading a different note clears both note history stacks");
    }
    {
        PdfSelectionView view;
        const QByteArray sha(32, 'a');
        view.setDocumentSha(sha);
        SourceMark mark;
        mark.id = QStringLiteral("undo-mark");
        mark.docSha256 = sha;
        mark.page = 0;
        mark.kind = SourceMarkKind::Box;
        mark.rect = QRectF(10, 10, 60, 40);
        mark.color = QColor(255, 180, 40);
        mark.width = 2.0;
        mark.created = mark.modified = QDateTime::currentDateTime();
        view.addAnnotation(mark);
        check(view.annotations().size() == 1 && view.canUndo() && !view.canRedo(),
              "PDF mark edit creates undo history");
        view.undo();
        check(view.annotations().isEmpty() && !view.canUndo() && view.canRedo(),
              "PDF mark undo removes the edit");
        view.redo();
        check(view.annotations().size() == 1 && view.canUndo() && !view.canRedo(),
              "PDF mark redo reapplies the edit");
        view.setDocumentSha(QByteArray(32, 'b'));
        check(!view.canUndo() && !view.canRedo() && view.annotations().isEmpty(),
              "switching PDF sources clears mark history");
    }

    // Persistent local history: content-addressed snapshots, cursor and
    // undo/redo state survive reopening the store.
    {
        const QString historyPath = sandbox.filePath(QStringLiteral("history-unit.sqlite"));
        qint64 firstId = -1;
        qint64 thirdId = -1;
        {
            HistoryStore store(historyPath);
            QString openError;
            check(store.open(&openError), "history store opens");
            int largeSignals = 0;
            QObject::connect(&store, &HistoryStore::historyLarge, [&](qint64, qint64) {
                ++largeSignals;
            });
            store.setLimitBytes(1);
            const QByteArray a = QByteArrayLiteral("{\"text\":\"first\"}");
            const QByteArray b = QByteArrayLiteral("{\"text\":\"second\"}");
            const QByteArray c = QByteArrayLiteral("{\"text\":\"third\"}");
            firstId = store.record(QStringLiteral("note"), QStringLiteral("scope1"), a,
                                   QStringLiteral("First"));
            check(firstId > 0 && store.currentId(QStringLiteral("note"), QStringLiteral("scope1")) == firstId,
                  "history records a baseline revision");
            check(store.record(QStringLiteral("note"), QStringLiteral("scope1"), a,
                               QStringLiteral("Duplicate")) == firstId,
                  "history deduplicates identical snapshots");
            const qint64 secondId = store.record(QStringLiteral("note"), QStringLiteral("scope1"), b,
                                                 QStringLiteral("Second"));
            check(secondId > firstId && store.canUndo(QStringLiteral("note"), QStringLiteral("scope1")),
                  "new history revision creates undo state");
            check(largeSignals > 0, "history emits a notification above its limit");
            store.undo(QStringLiteral("note"), QStringLiteral("scope1"));
            check(store.currentSnapshot(QStringLiteral("note"), QStringLiteral("scope1")) == a
                      && store.canRedo(QStringLiteral("note"), QStringLiteral("scope1")),
                  "history undo moves the persistent cursor");
        }
        {
            HistoryStore reopened(historyPath);
            check(reopened.open(), "history store reopens");
            const QString kind = QStringLiteral("note");
            const QString scope = QStringLiteral("scope1");
            check(reopened.currentSnapshot(kind, scope)
                      == QByteArrayLiteral("{\"text\":\"first\"}")
                      && reopened.canRedo(kind, scope),
                  "history cursor and redo stack persist across restart");
            reopened.redo(kind, scope);
            check(reopened.currentSnapshot(kind, scope)
                      == QByteArrayLiteral("{\"text\":\"second\"}"),
                  "redo after restart restores the next revision");
            reopened.undo(kind, scope);
            thirdId = reopened.record(kind, scope,
                                      QByteArrayLiteral("{\"text\":\"third\"}"),
                                      QStringLiteral("Third"));
            check(thirdId > 0 && !reopened.canRedo(kind, scope)
                      && reopened.currentSnapshot(kind, scope)
                             == QByteArrayLiteral("{\"text\":\"third\"}"),
                  "new edit after undo starts a new branch and clears redo");
            const qint64 restored = reopened.restore(kind, scope, firstId,
                                                     QStringLiteral("Restored first"));
            check(restored > 0 && restored != firstId
                      && reopened.currentSnapshot(kind, scope)
                             == QByteArrayLiteral("{\"text\":\"first\"}"),
                  "restoring a revision creates a new non-destructive revision");
            reopened.undo(kind, scope);
            check(reopened.currentSnapshot(kind, scope)
                      == QByteArrayLiteral("{\"text\":\"third\"}"),
                  "undo after restore returns to the prior live revision");
            reopened.redo(kind, scope);
            // Separate scope must survive a scoped delete.
            reopened.record(QStringLiteral("canvas"), QStringLiteral("can1"),
                            QByteArrayLiteral("{\"canvas\":1}"), QStringLiteral("Canvas"));
            const int removed = reopened.deleteBefore(QDateTime::currentDateTime().addMSecs(1),
                                                      kind, scope);
            check(removed > 0
                      && reopened.revisions(kind, scope).size() == 1
                      && reopened.currentSnapshot(kind, scope)
                             == QByteArrayLiteral("{\"text\":\"first\"}"),
                  "delete older history keeps the current revision");
            check(reopened.revisions(QStringLiteral("canvas"), QStringLiteral("can1")).size() == 1,
                  "scoped history deletion leaves other surfaces untouched");
            check(reopened.deleteAll(), "delete all history empties the store");
            check(reopened.totalRevisions() == 0 && reopened.totalBytes() == 0,
                  "deleted history releases its blobs");
        }
    }

    // Persistent canvas history survives widget/restart boundaries.
    {
        const QString historyPath = sandbox.filePath(QStringLiteral("history-canvas.sqlite"));
        CanvasWork live;
        qint64 firstRevision = -1;
        {
            HistoryStore store(historyPath);
            check(store.open(), "canvas history store opens");
            CanvasWidget widget;
            widget.resize(900, 700);
            widget.show();
            widget.setHistoryStore(&store);
            CanvasWork canvas;
            canvas.id = QStringLiteral("canvas-persist");
            widget.setCanvas(canvas);
            widget.addShapeObject(QStringLiteral("rect"));
            widget.flushHistory();
            live = widget.canvas();
            const auto revisions = store.revisions(QStringLiteral("canvas"), canvas.id);
            check(revisions.size() >= 2, "canvas records revision history");
            if (!revisions.isEmpty()) firstRevision = revisions.first().id;
        }
        {
            HistoryStore store(historyPath);
            check(store.open(), "canvas history store reopens");
            CanvasWidget widget;
            widget.resize(900, 700);
            widget.show();
            widget.setHistoryStore(&store);
            widget.setCanvas(live);
            const int before = store.revisions(QStringLiteral("canvas"),
                                               QStringLiteral("canvas-persist")).size();
            check(before >= 2, "canvas history persists across restart");
            check(widget.canUndo(), "canvas undo survives restart");
            widget.undo();
            check(widget.canvas().objects.isEmpty(), "canvas undo after restart restores old state");
            check(widget.canRedo(), "canvas redo survives restart");
            widget.redo();
            check(widget.canvas().objects.size() == 1, "canvas redo after restart restores live state");
            check(firstRevision > 0 && widget.restoreHistoryRevision(firstRevision),
                  "canvas history revision restores");
            check(widget.canvas().objects.isEmpty(), "canvas restore applies selected revision");
        }
    }

    // Persistent PDF mark history is scoped by document SHA.
    {
        const QString historyPath = sandbox.filePath(QStringLiteral("history-marks.sqlite"));
        HistoryStore store(historyPath);
        check(store.open(), "marks history store opens");
        const QByteArray sha(32, 'c');
        const QString scope = QString::fromLatin1(sha.toHex());
        SourceMark mark;
        mark.id = QStringLiteral("persist-mark");
        mark.docSha256 = sha;
        mark.page = 0;
        mark.kind = SourceMarkKind::Box;
        mark.rect = QRectF(20, 20, 60, 40);
        mark.color = QColor(255, 180, 40);
        mark.width = 2.0;
        mark.created = mark.modified = QDateTime::currentDateTime();
        {
            PdfSelectionView view;
            view.setHistoryStore(&store);
            view.setDocumentSha(sha);
            view.setAnnotations({});
            view.addAnnotation(mark);
            view.flushHistory();
            check(store.revisions(QStringLiteral("marks"), scope).size() >= 2,
                  "PDF marks record persistent revisions");
        }
        {
            PdfSelectionView view;
            view.setHistoryStore(&store);
            view.setDocumentSha(sha);
            view.setAnnotations({mark});
            check(view.canUndo(), "PDF mark undo survives widget restart");
            view.undo();
            check(view.annotations().isEmpty(), "PDF mark undo after restart removes the mark");
            view.redo();
            check(view.annotations().size() == 1, "PDF mark redo after restart restores the mark");
            const auto revisions = store.revisions(QStringLiteral("marks"), scope);
            check(!revisions.isEmpty() && view.restoreHistoryRevision(revisions.first().id)
                      && view.annotations().isEmpty(),
                  "PDF mark history restore applies a selected revision");
        }
    }

    // Composition model: masks, vector shapes, callouts, groups, connectors
    // and data+recipe visuals persist without flattening.
    {
        CanvasStore store;
        CanvasWork work = store.createCanvas();
        work.title = QStringLiteral("Composition regression");
        CanvasObject source;
        source.id = QStringLiteral("src1");
        source.kind = QStringLiteral("source");
        source.sourcePath = QStringLiteral("/tmp/source.pdf");
        source.page = 2;
        source.sourceRect = QRectF(10, 20, 300, 200);
        source.opacity = 0.65;
        source.grayscale = true;
        source.mask = QStringLiteral("ellipse");
        source.maskRect = QRectF(0.05, 0.06, 0.85, 0.8);
        CanvasObject shape;
        shape.id = QStringLiteral("shape1");
        shape.kind = QStringLiteral("shape");
        shape.shape = QStringLiteral("polygon");
        shape.fill = QStringLiteral("#51648a");
        shape.stroke = QStringLiteral("#b4c2dc");
        shape.strokeWidth = 3.5;
        shape.points = {QPointF(0.5, 0), QPointF(1, 1), QPointF(0, 1)};
        CanvasObject label;
        label.id = QStringLiteral("label1");
        label.kind = QStringLiteral("label");
        label.text = QStringLiteral("Detail one");
        label.callout = 1;
        label.opacity = 0.9;
        CanvasObject connector;
        connector.id = QStringLiteral("conn1");
        connector.kind = QStringLiteral("connector");
        connector.shape = QStringLiteral("connector");
        connector.fromId = source.id;
        connector.toId = shape.id;
        connector.fromPort = QPointF(1, 0.5);
        connector.toPort = QPointF(0, 0.5);
        CanvasObject visual;
        visual.id = QStringLiteral("vis1");
        visual.kind = QStringLiteral("visual");
        visual.visualKind = QStringLiteral("timeline");
        visual.data = QJsonObject{{QStringLiteral("events"), QJsonArray{
            QJsonObject{{QStringLiteral("at"), 2024},
                        {QStringLiteral("label"), QStringLiteral("Milestone")}}}}};
        visual.recipe = QJsonObject{{QStringLiteral("axis"), QStringLiteral("Year")}};
        work.objects = {source, shape, label, connector, visual};
        CanvasGroup group;
        group.id = QStringLiteral("group1");
        group.name = QStringLiteral("Plate detail");
        group.objectIds = {source.id, label.id};
        work.groups = {group};
        CanvasLink link;
        link.id = QStringLiteral("link1");
        link.fromId = shape.id;
        link.toId = source.id;
        link.label = QStringLiteral("supports");
        work.links = {link};
        group.linkIds = {link.id};
        work.groups[0] = group;
        check(store.save(work), "composition canvas saves");
        CanvasStore reopened;
        const CanvasWork *loaded = reopened.canvas(work.id);
        check(loaded != nullptr && loaded->objects.size() == 5 && loaded->groups.size() == 1,
              "composition canvas reloads objects and groups");
        if (loaded) {
            const CanvasObject &s = loaded->objects.at(0);
            check(s.mask == QStringLiteral("ellipse")
                      && qAbs(s.opacity - 0.65) < 0.001 && s.grayscale
                      && qAbs(s.maskRect.width() - 0.85) < 0.001,
                  "source mask, opacity and grayscale round-trip");
            const CanvasObject &sh = loaded->objects.at(1);
            check(sh.points.size() == 3 && qAbs(sh.strokeWidth - 3.5) < 0.001
                      && sh.fill == QStringLiteral("#51648a"),
                  "vector shape geometry and colours round-trip");
            const CanvasObject &lb = loaded->objects.at(2);
            check(lb.callout == 1 && lb.text == QStringLiteral("Detail one"),
                  "numbered label stays real text");
            const CanvasObject &co = loaded->objects.at(3);
            check(co.fromId == source.id && co.toId == shape.id,
                  "connector keeps object relationships");
            const CanvasObject &vi = loaded->objects.at(4);
            check(vi.visualKind == QStringLiteral("timeline")
                      && vi.data.value(QStringLiteral("events")).toArray().size() == 1
                      && vi.recipe.value(QStringLiteral("axis")).toString() == QStringLiteral("Year"),
                  "visual object keeps data and recipe");
            check(loaded->groups.first().objectIds.contains(source.id)
                      && loaded->groups.first().linkIds.contains(link.id),
                  "group keeps members and relationships");
        }
    }

    // Composition operations: selection, grouping, alignment, distribution,
    // ordering, masks, callout numbering and connector editing.
    {
        CanvasWidget widget;
        widget.resize(1080, 700);
        widget.show();
        settle(30);
        CanvasWork canvas;
        canvas.id = QStringLiteral("ops");
        widget.setCanvas(canvas);
        widget.addShapeObject(QStringLiteral("rect"));
        const QString id1 = widget.selectedObject().id;
        check(widget.canUndo() && widget.canvas().objects.size() == 1,
              "canvas add creates undo history");
        widget.undo();
        check(widget.canvas().objects.isEmpty() && widget.canRedo(),
              "canvas undo removes the added object");
        widget.redo();
        check(widget.canvas().objects.size() == 1 && widget.canvas().objects.first().id == id1,
              "canvas redo restores the added object");
        QKeyEvent canvasUndo(QEvent::KeyPress, Qt::Key_Z, Qt::ControlModifier);
        QApplication::sendEvent(&widget, &canvasUndo);
        check(widget.canvas().objects.isEmpty(), "canvas Ctrl+Z shortcut works");
        QKeyEvent canvasRedo(QEvent::KeyPress, Qt::Key_Z,
                             Qt::ControlModifier | Qt::ShiftModifier);
        QApplication::sendEvent(&widget, &canvasRedo);
        check(widget.canvas().objects.size() == 1, "canvas Ctrl+Shift+Z shortcut works");
        widget.addShapeObject(QStringLiteral("rect"));
        const QString id2 = widget.selectedObject().id;
        widget.addShapeObject(QStringLiteral("rect"));
        const QString id3 = widget.selectedObject().id;
        widget.selectObjects({id1});
        CanvasObject edited = widget.selectedObject();
        const qreal oldOpacity = edited.opacity;
        edited.opacity = 0.5;
        widget.updateSelectedObject(edited);
        widget.undo();
        check(qAbs(widget.canvas().objects.first().opacity - oldOpacity) < 0.001,
              "canvas undo restores object property edits");
        widget.redo();
        check(qAbs(widget.canvas().objects.first().opacity - 0.5) < 0.001,
              "canvas redo reapplies object property edits");
        widget.undo();
        widget.selectObjects({id1, id2});
        check(widget.groupSelection() && widget.canvas().groups.size() == 1
                  && widget.canvas().groups.first().objectIds.size() == 2,
              "grouping creates an explicit editable group");
        widget.undo();
        check(widget.canvas().groups.isEmpty(), "canvas undo removes a group");
        widget.redo();
        check(widget.canvas().groups.size() == 1, "canvas redo restores a group");
        check(widget.ungroupSelection() == 1 && widget.canvas().groups.isEmpty(),
              "ungrouping removes the group container only");
        widget.selectObjects({id1, id2, id3});
        widget.alignSelection(3); // top
        const QVector<CanvasObject> &objects = widget.canvas().objects;
        check(qAbs(objects.at(0).y - objects.at(1).y) < 0.01
                  && qAbs(objects.at(1).y - objects.at(2).y) < 0.01,
              "alignment moves selected objects to a common edge");
        widget.distributeSelection(0);
        const CanvasObject &d0 = widget.canvas().objects.at(0);
        const CanvasObject &d1 = widget.canvas().objects.at(1);
        const CanvasObject &d2 = widget.canvas().objects.at(2);
        check(qAbs((d1.x - d0.x) - (d2.x - d1.x)) < 1.0,
              "distribution spaces selected objects evenly");
        widget.selectObjects({id1});
        widget.bringToFront();
        check(widget.canvas().objects.last().id == id1,
              "bring to front changes vector z-order");
        widget.sendToBack();
        check(widget.canvas().objects.first().id == id1,
              "send to back changes vector z-order");
        widget.selectObjects({id1, id2, id3});
        widget.applyMaskToSelection(QStringLiteral("polygon"));
        check(widget.canvas().objects.first().mask == QStringLiteral("polygon")
                  && widget.canvas().objects.first().maskPolygon.size() >= 3,
              "polygon mask geometry is created as vector data");
        widget.addLabelObject();
        widget.addShapeObject(QStringLiteral("connector"));
        CanvasObject conn = widget.selectedObject();
        conn.fromId = id1;
        conn.toId = id2;
        widget.updateSelectedObject(conn);
        check(widget.selectedObject().fromId == id1 && widget.selectedObject().toId == id2,
              "connector stores anchored endpoints");
        widget.addLabelObject();
        const CanvasObject secondLabel = widget.selectedObject();
        check(secondLabel.callout == 2, "numbered callouts increment deterministically");
        widget.addView();
        check(widget.views().size() == 1, "canvas view edit");
        widget.undo();
        check(widget.views().isEmpty(), "canvas undo reverts a view edit");
        widget.redo();
        check(widget.views().size() == 1, "canvas redo reapplies a view edit");
        const QImage shot = widget.grab().toImage();
        check(!shot.isNull(), "composition canvas paints");
    }

    // Mask and grayscale treatment draw from live source bytes; no flattened
    // replacement object is created.
    {
        const QString imagePath = sandbox.filePath(QStringLiteral("detail-red.png"));
        QImage red(80, 80, QImage::Format_RGB32);
        red.fill(QColor(220, 40, 40));
        check(red.save(imagePath), "mask test image is written");
        CanvasWidget widget;
        widget.resize(1080, 700);
        widget.show();
        settle(30);
        CanvasWork canvas;
        canvas.id = QStringLiteral("mask");
        widget.setCanvas(canvas);
        check(widget.addSourceObject(imagePath), "source window added for mask test");
        CanvasObject object = widget.selectedObject();
        object.x = 200;
        object.y = 200;
        object.w = 200;
        object.h = 200;
        object.sourceRect = QRectF();
        object.mask = QStringLiteral("ellipse");
        object.maskRect = QRectF(0, 0, 1, 1);
        object.opacity = 1.0;
        object.grayscale = false;
        widget.updateSelectedObject(object);
        settle(20);
        QImage shot = widget.grab().toImage();
        const QColor corner = shot.pixelColor(203, 203);
        const QColor center = shot.pixelColor(300, 300);
        check(center.red() > 180 && center.green() < 90,
              "source detail renders live inside its mask");
        check(!(corner.red() > 180 && corner.green() < 90),
              "pixels outside an elliptical mask stay clipped");
        object.grayscale = true;
        widget.updateSelectedObject(object);
        settle(20);
        shot = widget.grab().toImage();
        const QColor gray = shot.pixelColor(300, 300);
        check(qAbs(gray.red() - gray.green()) < 4 && qAbs(gray.green() - gray.blue()) < 4,
              "grayscale treatment applies without replacing the live source");
        check(widget.canvas().objects.size() == 1
                  && widget.canvas().objects.first().kind == QStringLiteral("source"),
              "masked/grey detail remains the original editable source object");
    }

    // Structured visual objects render from data + recipe across all kinds.
    {
        CanvasWidget widget;
        widget.resize(1080, 700);
        widget.show();
        settle(30);
        for (const QString &kind : {QStringLiteral("timeline"), QStringLiteral("matrix"),
                                    QStringLiteral("radar"), QStringLiteral("map"),
                                    QStringLiteral("relations")}) {
            CanvasWork canvas;
            canvas.id = QStringLiteral("vis-") + kind;
            widget.setCanvas(canvas);
            widget.addVisualObject(kind);
            settle(20);
            const QImage shot = widget.grab().toImage();
            const QRgb background = shot.pixel(2, 2);
            int differing = 0;
            for (int y = 120; y < shot.height() - 100; y += 2) {
                for (int x = 180; x < shot.width() - 180; x += 2) {
                    if (shot.pixel(x, y) != background) ++differing;
                }
            }
            check(!shot.isNull() && differing > 80,
                  qPrintable(QStringLiteral("visual object renders: %1").arg(kind)));
            const CanvasObject visual = widget.canvas().objects.first();
            check(visual.kind == QStringLiteral("visual") && !visual.data.isEmpty()
                      && visual.sourcePath.isEmpty(),
                  qPrintable(QStringLiteral("visual stays data-driven: %1").arg(kind)));
            if (kind == QStringLiteral("timeline")) {
                CanvasObject changed = visual;
                changed.data = QJsonObject{};
                widget.updateSelectedObject(changed);
                settle(20);
                const QImage updated = widget.grab().toImage();
                int changedPixels = 0;
                for (int y = 0; y < shot.height(); y += 3) {
                    for (int x = 0; x < shot.width(); x += 3) {
                        if (updated.pixel(x, y) != shot.pixel(x, y)) ++changedPixels;
                    }
                }
                check(changedPixels > 20,
                      "visual cache invalidates on data edit");
            }
        }
    }

    // Curated stages and retained alternatives are native Work data, survive
    // history deletion, compare selected vs rejected framing, and export only
    // explicitly curated material (never raw undo history).
    {
        CanvasStore store;
        CanvasWork work = store.createCanvas();
        work.title = QStringLiteral("Curation test");
        const QString imgPath = sandbox.filePath(QStringLiteral("curation-source.png"));
        QImage sourceImage(64, 48, QImage::Format_RGB32);
        sourceImage.fill(QColor(40, 120, 200));
        check(sourceImage.save(imgPath), "curation source image is written");
        const QString copyPath = store.importSource(work.id, imgPath);
        check(!copyPath.isEmpty(), "curation canvas source is imported");

        CanvasObject text;
        text.id = QStringLiteral("panel-text");
        text.kind = QStringLiteral("text");
        text.x = 120;
        text.y = 100;
        text.w = 300;
        text.h = 80;
        text.fontSize = 24;
        text.text = QStringLiteral("Selected framing");
        CanvasObject shape;
        shape.id = QStringLiteral("panel-shape");
        shape.kind = QStringLiteral("shape");
        shape.shape = QStringLiteral("rect");
        shape.x = 120;
        shape.y = 200;
        shape.w = 300;
        shape.h = 120;
        shape.stroke = QStringLiteral("#93a9d2");
        CanvasObject source;
        source.id = QStringLiteral("panel-source");
        source.kind = QStringLiteral("source");
        source.sourcePath = copyPath;
        source.x = 460;
        source.y = 100;
        source.w = 200;
        source.h = 150;
        work.objects = {text, shape, source};
        work.sources = {copyPath};
        CanvasGroup group;
        group.id = QStringLiteral("shot-4-panel");
        group.name = QStringLiteral("Shot 4 panel");
        group.objectIds = {text.id, shape.id, source.id};
        work.groups = {group};
        CanvasView view;
        view.id = QStringLiteral("view-1");
        view.centerX = 540;
        view.centerY = 320;
        view.zoom = 1.0;
        work.views = {view};
        check(store.save(work), "curation canvas saves");

        HistoryStore history(sandbox.filePath(QStringLiteral("history-curation.sqlite")));
        check(history.open(), "curation history opens");
        CanvasWidget widget;
        widget.resize(1080, 700);
        widget.show();
        settle(30);
        widget.setCanvasStore(&store);
        widget.setHistoryStore(&history);
        widget.setCanvas(work);
        widget.selectObjects({text.id, shape.id, source.id});
        QString error;
        check(widget.retainSelectionAlternative(
                  QStringLiteral("Shot 4 — rejected wide framing"),
                  QStringLiteral("rejected"),
                  QStringLiteral("Too much empty space around the panel."),
                  true, &error),
              "retaining a rejected alternative succeeds");
        check(widget.canvas().alternatives.size() == 1,
              "alternative is first-class canvas metadata");
        const CanvasAlternative alt = widget.canvas().alternatives.first();
        check(alt.groupId == group.id && alt.status == QStringLiteral("rejected")
                  && alt.snapshot.size() == 64 && alt.frame.width() > 300,
              "alternative stores group, status, framing and snapshot hash");
        const QByteArray altBytes = store.readCuratedSnapshot(work.id, alt.snapshot, &error);
        CanvasCuration::AlternativePayload payload;
        check(!altBytes.isEmpty()
                  && CanvasCuration::parseAlternativeSnapshot(altBytes, &payload)
                  && payload.objects.size() == 3
                  && payload.objects.first().kind == QStringLiteral("text")
                  && payload.objects.first().text == QStringLiteral("Selected framing"),
              "alternative payload stays native structured objects");

        // Edit the live selected construction: compare views must differ.
        widget.selectObjects({text.id});
        CanvasObject edited = widget.selectedObject();
        edited.text = QStringLiteral("Selected tight framing");
        widget.updateSelectedObject(edited);
        QRectF selectedFit;
        QRectF rejectedFit;
        const CanvasWork selectedPreview = CanvasCuration::groupPreviewWork(
            widget.canvas(), alt, altBytes, true, &selectedFit, &error);
        const CanvasWork rejectedPreview = CanvasCuration::groupPreviewWork(
            widget.canvas(), alt, altBytes, false, &rejectedFit, &error);
        check(selectedPreview.objects.size() == 3 && rejectedPreview.objects.size() == 3
                  && selectedPreview.objects.first().text == QStringLiteral("Selected tight framing")
                  && rejectedPreview.objects.first().text == QStringLiteral("Selected framing")
                  && qFuzzyCompare(selectedFit.width(), rejectedFit.width()),
              "selected vs rejected framing previews render native states at one framing");

        // Promoting restores the retained state as live construction.
        check(widget.promoteAlternative(alt.id, &error),
              "promoting a retained alternative succeeds");
        const CanvasObject promoted = widget.canvas().objects.value(0);
        bool promotedOk = false;
        for (const CanvasObject &object : widget.canvas().objects) {
            if (object.id == text.id && object.text == QStringLiteral("Selected framing")) {
                promotedOk = true;
            }
        }
        Q_UNUSED(promoted);
        check(promotedOk && widget.canvas().alternatives.isEmpty()
                  && widget.canvas().groups.size() == 1
                  && widget.canvas().groups.first().objectIds.contains(text.id),
              "promotion replaces the live group state and keeps group identity");

        // Stage + hidden alternative + history deletion survival.
        check(widget.captureStage(QStringLiteral("Draft 1 — panel rhythm"),
                                  QStringLiteral("process"),
                                  QStringLiteral("First complete board layout."),
                                  true, QByteArray(), &error),
              "capturing a curated stage succeeds");
        widget.selectObjects({shape.id, source.id});
        widget.retainSelectionAlternative(QStringLiteral("Hidden alt"),
                                          QStringLiteral("exploration"),
                                          QStringLiteral("Hidden decision sentence"),
                                          true, &error);
        CanvasAlternative hidden = widget.canvas().alternatives.first();
        hidden.showInProcess = false;
        widget.updateAlternative(hidden);
        check(widget.captureStage(QStringLiteral("Hidden stage"),
                                  QStringLiteral("draft"),
                                  QStringLiteral("Hidden stage decision"),
                                  false, QByteArray(), &error),
              "capturing a hidden stage succeeds");
        const CanvasStage stage = widget.canvas().stages.first();
        const QByteArray stageBytesBefore = store.readCuratedSnapshot(work.id, stage.snapshot);
        history.deleteAll();
        check(store.readCuratedSnapshot(work.id, stage.snapshot) == stageBytesBefore
                  && !stageBytesBefore.isEmpty(),
              "curated stage survives deleting all undo history");
        const CanvasWork stageWork = CanvasWork::fromJson(
            QJsonDocument::fromJson(stageBytesBefore).object());
        check(stageWork.objects.size() >= 3 && stageWork.stages.isEmpty()
                  && stageWork.alternatives.isEmpty() && stageWork.objects.first().kind ==
                         QStringLiteral("text"),
              "stage payload stores native construction without recursive curation");

        // Export: native work + only curated stages/alternatives + assets.
        check(store.save(widget.canvas()), "curated canvas saves");
        const QString outDir = sandbox.filePath(QStringLiteral("curation-export"));
        QDir().mkpath(outDir);
        check(exportCanvas(widget.canvas(), store.canvasDirectory(work.id),
                           store.curatedDirectory(work.id), outDir, &error),
              "Canvas export succeeds");
        check(QFileInfo::exists(outDir + QStringLiteral("/work.html"))
                  && QFileInfo::exists(outDir + QStringLiteral("/work.json")),
              "Canvas export writes work.html and work.json");
        QFile workFile(outDir + QStringLiteral("/work.json"));
        workFile.open(QIODevice::ReadOnly);
        const QByteArray exportedBytes = workFile.readAll();
        const QJsonObject exported = QJsonDocument::fromJson(exportedBytes).object();
        const QJsonArray exportedStages = exported.value(QStringLiteral("stages")).toArray();
        const QJsonArray exportedAlts = exported.value(QStringLiteral("alternatives")).toArray();
        const QJsonObject exportedWork = exported.value(QStringLiteral("work")).toObject();
        const QJsonArray exportedObjects = exportedWork.value(QStringLiteral("objects")).toArray();
        check(exportedStages.size() == 1
                  && exportedStages.first().toObject().value(QStringLiteral("name")).toString()
                         == QStringLiteral("Draft 1 — panel rhythm")
                  && exportedAlts.isEmpty(),
              "Canvas export includes only show-in-process curated stages/alternatives");
        check(exportedWork.value(QStringLiteral("stages")).toArray().isEmpty()
                  && exportedWork.value(QStringLiteral("alternatives")).toArray().isEmpty()
                  && exportedObjects.size() == 3
                  && !exportedBytes.contains("history_entries")
                  && !exportedBytes.contains("Hidden alt")
                  && !exportedBytes.contains("Hidden stage"),
              "export keeps native work and never exports history or hidden curation");
        bool sourceRelative = false;
        for (const QJsonValue &value : exportedObjects) {
            const QJsonObject object = value.toObject();
            if (object.value(QStringLiteral("kind")).toString() != QLatin1String("source")) continue;
            const QString path = object.value(QStringLiteral("source_path")).toString();
            sourceRelative = path.startsWith(QStringLiteral("sources/"))
                && QFileInfo::exists(outDir + QLatin1Char('/') + path);
        }
        check(sourceRelative, "exported source window references a bundled relative asset");
        const QJsonObject sourcesMap = exported.value(QStringLiteral("sources")).toObject();
        check(!sourcesMap.isEmpty(), "export carries source asset metadata for the reader");
        QFile htmlFile(outDir + QStringLiteral("/work.html"));
        htmlFile.open(QIODevice::ReadOnly);
        const QString html = QString::fromUtf8(htmlFile.readAll());
        check(html.contains(QStringLiteral("Content-Security-Policy"))
                  && html.contains(QStringLiteral("Process"))
                  && html.contains(QStringLiteral("Construction"))
                  && html.contains(QStringLiteral("Selected framing"))
                  && html.contains(QStringLiteral("work-data")),
              "Canvas reader HTML carries native data, process and construction controls");

        // Curated dialogs open offscreen without touching live construction.
        {
            AlternativeCompareDialog compare(widget.canvas(), work.id, &store,
                widget.canvas().alternatives.isEmpty() ? QString()
                    : widget.canvas().alternatives.first().id,
                true, nullptr);
            compare.show();
            settle(20);
            compare.close();
            CanvasProcessDialog process(widget.canvas(), work.id, &store, {});
            process.show();
            settle(20);
            process.close();
            StageManagerDialog stages(&widget, {});
            stages.show();
            settle(20);
            stages.close();
            check(true, "curation dialogs open and close");
        }
    }

    std::printf("%s (%d failures)\n",
                failures ? "regression tests FAILED" : "regression tests ok", failures);
    return failures ? 1 : 0;
}
