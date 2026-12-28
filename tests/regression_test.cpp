// Regression guards for the internal module boundaries:
//  - content-addressed block IDs and extraction output are persisted data;
//  - the Markdown editor must round-trip source while rendering constructs;
//  - MainWindow must save notes/canvases on switch and close;
//  - background index workers must shut down promptly.
#include "anchor.h"
#include "activitybar.h"
#include "canvasstore.h"
#include "documentstore.h"
#include "canvascuration.h"
#include "canvasinspector.h"
#include "canvasvalidation.h"
#include "canvaswidget.h"
#include "canvasvisuals.h"
#include "liquidview.h"
#include "markdowneditor.h"
#include "mainwindow.h"
#include "homewidgets.h"
#include "exporter.h"
#include "historystore.h"
#include "imageview.h"
#include "notestore.h"
#include "ocr.h"
#include "ocrindex.h"
#include "paragraphindex.h"
#include "pdfselectionview.h"
#include "searchindex.h"
#include "searchpalette.h"
#include "sourcemark.h"
#include "sourceblock.h"
#include "sourcelibrary.h"
#include "sourceexcursion.h"
#include "sourcepane.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLineF>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QPdfWriter>
#include <QPointingDevice>
#include <QWheelEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStandardPaths>
#include <QString>
#include <QTabletEvent>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QSet>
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


static QVector<QJsonObject> visualItems(const QJsonObject &display, const QString &type)
{
    QVector<QJsonObject> out;
    for (const QJsonValue &v : display.value(QStringLiteral("items")).toArray()) {
        const QJsonObject item = v.toObject();
        if (type.isEmpty() || item.value(QStringLiteral("type")).toString() == type) out.append(item);
    }
    return out;
}

static bool nearValue(qreal a, qreal b, qreal epsilon = 0.05)
{
    return qAbs(a - b) <= epsilon;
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
        check(SourceBlockRules::kVisualRecipeVersion == 10, "visual recipe version stays 10");
        check(visualId.toHex()
                  == QByteArrayLiteral("5b59703f829a25071a69eb1c44168ed39555f147ed2f92f3707f7c787e8c12eb"),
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

        {
            SearchIndex index(sandbox.filePath(QStringLiteral("relaxed-search.sqlite")));
            index.indexNote(QStringLiteral("n1"), QStringLiteral("Exact"), QStringLiteral("wifi and network setup"));
            index.indexNote(QStringLiteral("n2"), QStringLiteral("Partial"), QStringLiteral("network topology"));
            index.indexNote(QStringLiteral("n3"), QStringLiteral("Noise"), QStringLiteral("a master's in philosophy"));
            index.indexNote(QStringLiteral("n4"), QStringLiteral("Noise2"), QStringLiteral("once upon a time"));
            index.indexNote(QStringLiteral("n5"), QStringLiteral("Phrase"), QStringLiteral("once in a lifetime"));
            index.flush();
            const QVector<SearchIndex::Hit> hits =
                index.search(QStringLiteral("wifi network"), 10);
            check(hits.size() == 1 && hits.at(0).noteId == QStringLiteral("n1"),
                  "multi-word search returns only documents containing all query words");
            const QVector<SearchIndex::Hit> phraseHits =
                index.search(QStringLiteral("once in a lifetime"), 10);
            check(phraseHits.size() == 1 && phraseHits.at(0).noteId == QStringLiteral("n5"),
                  "phrase search returns the exact phrase, not unrelated single-word matches");
        }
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
                // Mode-aware header: composing tools are hidden while
                // reading, and reading controls are hidden while composing.
                QWidget *pane = canvas->parentWidget();
                auto button = [pane](const QString &text) -> QPushButton * {
                    for (QPushButton *b : pane->findChildren<QPushButton *>()) {
                        if (b->text() == text) return b;
                    }
                    return nullptr;
                };
                QPushButton *insert = button(QStringLiteral("+ Insert"));
                QPushButton *curate = button(QStringLiteral("Curate"));
                QPushButton *process = button(QStringLiteral("Process"));
                QPushButton *mode = button(QStringLiteral("Read"));
                CanvasInspector *inspector = window.findChild<CanvasInspector *>();
                check(insert && curate && process && mode && inspector,
                      "canvas header controls and permanent inspector exist");
                if (insert && curate && process && mode && inspector) {
                    check(insert->isVisible() && curate->isVisible() && !process->isVisible(),
                          "Edit mode shows composing tools, not reader controls");
                    check(inspector->isVisible()
                              && !inspector->findChildren<QPlainTextEdit *>().isEmpty(),
                          "selected text object is edited inline in the permanent sidebar");
                    canvas->selectObjects({});
                    check(inspector->findChildren<QPlainTextEdit *>().isEmpty(),
                          "selection inspector clears when nothing is selected");
                    mode->click();
                    settle(10);
                    check(!insert->isVisible() && !curate->isVisible() && process->isVisible(),
                          "Read mode hides composing tools and shows Process");
                    mode->click();
                    settle(10);
                    check(insert->isVisible() && !process->isVisible(),
                          "returning to Edit restores the composing header");
                }

                // Views tile: opens the views page in the left sidebar and
                // keeps drag-capture active for multiple regions without
                // re-clicking the button.
                QPushButton *viewsButton = button(QStringLiteral("Views"));
                auto *viewsList = window.findChild<QListWidget *>(QStringLiteral("CanvasViews"));
                check(viewsButton != nullptr && viewsList != nullptr,
                      "Views tile and shared left-sidebar views list exist");
                if (viewsButton && viewsList) {
                    viewsButton->click();
                    settle(10);
                    check(viewsButton->isChecked() && canvas->viewCaptureEnabled()
                              && viewsList->isVisible(),
                          "Views opens the left-sidebar list and enables capture mode");
                    const int beforeCaptures = canvas->views().size();
                    auto dragCapture = [canvas](const QPoint &from, const QPoint &to) {
                        QTest::mousePress(canvas, Qt::LeftButton, {}, from);
                        const QPointF toF(to);
                        QMouseEvent move(QEvent::MouseMove, toF, canvas->mapToGlobal(toF),
                                         Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                        QApplication::sendEvent(canvas, &move);
                        QTest::mouseRelease(canvas, Qt::LeftButton, {}, to);
                        settle(10);
                    };
                    dragCapture(QPoint(120, 110), QPoint(280, 230));
                    dragCapture(QPoint(340, 170), QPoint(500, 320));
                    check(canvas->views().size() == beforeCaptures + 2
                              && canvas->viewCaptureEnabled(),
                          "drag-capturing a second view needs no second tile click");
                }
                // Views list: a right-click must not fly the camera to the
                // clicked view, or "Update to current camera" would record
                // that view's own camera and change nothing.
                if (viewsList) {
                    canvas->fitWorldRect(QRectF(0, 0, 1080, 400));
                    canvas->addView();
                    canvas->fitWorldRect(QRectF(0, 900, 540, 300));
                    canvas->addView();
                    settle(20);
                    canvas->fitWorldRect(QRectF(300, 1500, 300, 200)); // the "current camera"
                    const QPointF framed = canvas->cameraCenter();
                    viewsList->setFocus();
                    viewsList->setCurrentRow(1);
                    settle(400); // keyboard-style change flies to view 2
                    canvas->fitWorldRect(QRectF(300, 1500, 300, 200));
                    const QRect rowRect = viewsList->visualItemRect(viewsList->item(0));
                    QTest::mousePress(viewsList->viewport(), Qt::RightButton, {}, rowRect.center());
                    QTest::mouseRelease(viewsList->viewport(), Qt::RightButton, {}, rowRect.center());
                    settle(400);
                    check(QLineF(canvas->cameraCenter(), framed).length() < 0.5,
                          "right-clicking a view keeps the current camera");
                    check(canvas->reframeView(0), "update to current camera changes the view");
                    check(qAbs(canvas->views().at(0).centerY - framed.y()) < 0.5,
                          "the view now holds the camera that was framed");
                    QTest::mouseClick(viewsList->viewport(), Qt::LeftButton, {},
                                      viewsList->visualItemRect(viewsList->item(1)).center());
                    settle(400);
                    check(qAbs(canvas->cameraCenter().y() - canvas->views().at(1).centerY) < 0.5,
                          "left-clicking a view flies to it");
                }

                // Draw tile: native brush strokes on the canvas, inline
                // drawing inspector, and returning to selection on toggle off.
                QPushButton *drawButton = button(QStringLiteral("Draw"));
                check(drawButton != nullptr, "Draw tile exists in the composing header");
                if (drawButton) {
                    canvas->fitWorldRect(QRectF(0, 0, 1080, 600));
                    drawButton->click();
                    settle(10);
                    check(drawButton->isChecked()
                              && canvas->tool() == CanvasWidget::Tool::Draw,
                          "Draw activates native illustration tool");
                    const QPointF fromF = canvas->worldToViewport(QPointF(160, 150));
                    const QPointF toF = canvas->worldToViewport(QPointF(300, 220));
                    const QPoint from = fromF.toPoint(), to = toF.toPoint();
                    QTest::mousePress(canvas, Qt::LeftButton, {}, from);
                    QMouseEvent drawMove(QEvent::MouseMove, toF, canvas->mapToGlobal(toF),
                                         Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QApplication::sendEvent(canvas, &drawMove);
                    QTest::mouseRelease(canvas, Qt::LeftButton, {}, to);
                    settle(20);
                    bool foundDrawing = false;
                    QString boardId;
                    for (const CanvasObject &object : canvas->canvas().objects) {
                        if (object.kind == QLatin1String("drawing")
                            && !object.strokes.isEmpty()) {
                            foundDrawing = true;
                            if (object.canvasBoard) boardId = object.id;
                        }
                    }
                    check(foundDrawing && !boardId.isEmpty() && !canvas->hasSelection(),
                          "Draw drag paints the whole-canvas ink board without making a box");
                    if (inspector && !boardId.isEmpty()) {
                        canvas->selectObjects({boardId});
                        settle(10);
                        bool clearButton = false;
                        for (QPushButton *b : inspector->findChildren<QPushButton *>()) {
                            if (b->text().contains(QStringLiteral("Clear strokes"))) clearButton = true;
                        }
                        check(clearButton, "drawing selection exposes inline stroke editing");
                    }
                    drawButton->click();
                    settle(10);
                    check(!drawButton->isChecked()
                              && canvas->tool() == CanvasWidget::Tool::Select,
                          "Draw toggles off back to the selection tool");
                }
            }

            // Home: work list lives in the sidebar with its own work-kind
            // dropdown; Home's segmented tabs show the imported media library
            // (standalone docs and copies from notes/canvases), and the sidebar
            // stays independent of Home's tabs/search.
            window.showHome();
            settle(30);
            auto *workFilter = window.findChild<QComboBox *>(QStringLiteral("WorkFilter"));
            auto *workList = window.findChild<QListWidget *>(QStringLiteral("WorkList"));
            auto *sidebarImport = window.findChild<QWidget *>(QStringLiteral("SidebarImportMedia"));
            NotesTable *workTable = nullptr;
            SegmentedTabs *homeTabs = nullptr;
            SegmentedTabs *homeScope = nullptr;
            bool sourcesSidebar = false;
            for (QWidget *widget : window.findChildren<QWidget *>()) {
                if (auto *table = dynamic_cast<NotesTable *>(widget)) workTable = table;
                if (widget->objectName() == QLatin1String("HomeMediaTabs"))
                    homeTabs = dynamic_cast<SegmentedTabs *>(widget);
                if (widget->objectName() == QLatin1String("HomeScope"))
                    homeScope = dynamic_cast<SegmentedTabs *>(widget);
                if (widget->objectName() == QLatin1String("SourceLibrary")) sourcesSidebar = true;
            }
            check(workFilter && workList && workTable && homeTabs && homeScope && sidebarImport
                      && sidebarImport->isVisible(),
                  "Home exposes sidebar work list, import action, media tabs and media table");
            check(homeScope && homeScope->count() == 2
                      && homeScope->label(0) == QStringLiteral("Works")
                      && homeScope->label(1) == QStringLiteral("Workspace"),
                  "Works/Workspace scope selector is present");
            check(!sourcesSidebar, "Sources library is removed from the Home sidebar");
            {
                auto *homeSidebar = window.findChild<QWidget *>(QStringLiteral("HomeSidebar"));
                auto *compactWorks = window.findChild<QPushButton *>(QStringLiteral("CompactWorksButton"));
                const QSize restore = window.size();
                window.resize(820, 700);
                settle(30);
                check(homeSidebar && compactWorks && !homeSidebar->isVisible()
                          && compactWorks->isVisible(),
                      "narrow Home steps the sidebar aside for a compact Works menu");
                // Wide enough to show, it is wide enough to read: a long
                // status line used to squeeze it to a strip.
                for (QLabel *label : window.findChild<QWidget *>(QStringLiteral("HomeStatsBar"))->findChildren<QLabel *>()) {
                    label->setText(QStringLiteral("647 workspace files (627 img, 17 pdf, 3 doc), 20 works"));
                }
                bool readable = true;
                for (const int width : {901, 936, 1000, 1200, 1500, 936}) {
                    window.resize(width, 700);
                    settle(20);
                    readable = readable && homeSidebar->isVisible() && homeSidebar->width() >= 200
                        && window.width() == width && workTable->width() >= 600;
                }
                check(readable, "the sidebar keeps a readable width at every window width");
                window.resize(restore);
                settle(30);
                check(homeSidebar && compactWorks && homeSidebar->isVisible()
                          && !compactWorks->isVisible(),
                      "wide Home restores the sidebar and hides the compact Works menu");
            }
            check(homeTabs && homeTabs->count() == 5
                      && homeTabs->label(0) == QStringLiteral("All")
                      && homeTabs->label(1) == QStringLiteral("Docs")
                      && homeTabs->label(2) == QStringLiteral("Images")
                      && homeTabs->label(3) == QStringLiteral("PDFs")
                      && homeTabs->label(4) == QStringLiteral("Other"),
                  "segmented tabs classify imported media (Docs/Images/PDFs/Other)");
            bool hasImportPrimary = false;
            for (QPushButton *button : window.findChildren<QPushButton *>()) {
                if (button->text() == QStringLiteral("Import media")) hasImportPrimary = true;
            }
            check(hasImportPrimary, "top-right New work action is replaced by Import media");
            if (workFilter && workList && workTable && homeTabs) {
                check(workFilter->count() == 3
                          && workFilter->itemText(0) == QStringLiteral("All work")
                          && workFilter->itemText(1) == QStringLiteral("Notes")
                          && workFilter->itemText(2) == QStringLiteral("Canvases"),
                      "work dropdown offers All/Notes/Canvases");
                check(workList->isVisible() && workList->count() > 0,
                      "sidebar work list is visible and populated");
                auto tags = [workList] {
                    QStringList out;
                    for (int row = 0; row < workList->count(); ++row) {
                        out.append(workList->item(row)->data(WorkList::KindRole).toString());
                    }
                    return out;
                };
                workFilter->setCurrentIndex(0);
                settle(20);
                check(tags().contains(QStringLiteral("NOTE"))
                          && tags().contains(QStringLiteral("CANVAS")),
                      "All work list shows Note and Canvas media tags");
                const int allRows = workTable->rowCount();
                QStringList homeKinds;
                for (const NotesTable::Row &row : workTable->rows()) homeKinds.append(row.kindTag);
                check(allRows > 0 && allRows == workList->count() && !homeTabs->isVisible()
                          && std::all_of(homeKinds.cbegin(), homeKinds.cend(), [](const QString &tag) {
                                 return tag == QStringLiteral("NOTE")
                                     || tag == QStringLiteral("CANVAS");
                             }),
                      "Works tab lists notes and canvases themselves, not media files");
                workFilter->setCurrentIndex(1);
                settle(20);
                QStringList noteTags = tags();
                check(!noteTags.isEmpty() && std::all_of(noteTags.cbegin(), noteTags.cend(),
                                                        [](const QString &t) { return t == QStringLiteral("NOTE"); })
                          && workTable->rowCount() == allRows,
                      "Notes dropdown filters the sidebar only, independent of Home table");
                workFilter->setCurrentIndex(2);
                settle(20);
                QStringList canvasTags = tags();
                check(!canvasTags.isEmpty()
                          && std::all_of(canvasTags.cbegin(), canvasTags.cend(),
                                         [](const QString &t) { return t == QStringLiteral("CANVAS"); })
                          && workTable->rowCount() == allRows,
                      "Canvases dropdown filters the sidebar only, independent of Home table");
                workFilter->setCurrentIndex(0);
                settle(20);

                DocumentStore *documents = window.findChild<DocumentStore *>();
                check(documents != nullptr, "MainWindow exposes document store for media tabs");
                if (documents) {
                    const QString imagePath = sandbox.filePath(QStringLiteral("tab-image.png"));
                    const QString textPath = sandbox.filePath(QStringLiteral("tab-doc.txt"));
                    QImage image(32, 32, QImage::Format_RGB32);
                    image.fill(QColor(90, 140, 190));
                    image.save(imagePath);
                    QFile text(textPath);
                    text.open(QIODevice::WriteOnly);
                    text.write("source tab text\n");
                    text.close();
                    documents->createFromFile(imagePath);
                    documents->createFromFile(imagePath); // second individual copy
                    documents->createFromFile(textPath);
                    if (homeScope) {
                        homeScope->setCurrent(1); // Workspace shows unattached imported media
                        homeScope->changed(homeScope->current());
                    }
                    for (int attempt = 0; attempt < 100 && workTable->rowCount() != 3; ++attempt) {
                        settle(10);
                    }
                    settle(20);
                    check(homeTabs->isVisible(),
                          "Workspace shows the media type tabs");
                }
                const int sidebarAll = workList->count();
                check(!tags().contains(QStringLiteral("IMG"))
                          && !tags().contains(QStringLiteral("TXT")),
                      "unattached imported media does not appear as work in the sidebar");
                if (homeScope) {
                    homeScope->setCurrent(0); // Works
                    homeScope->changed(homeScope->current());
                    settle(20);
                    check(workTable->rowCount() == allRows && !homeTabs->isVisible(),
                          "Works still lists works themselves and excludes unattached imported media");
                    homeScope->setCurrent(1); // Workspace: individual items only
                    homeScope->changed(homeScope->current());
                    settle(20);
                    check(workTable->rowCount() == 3,
                          "Workspace mode lists every individual copied item (duplicate images separately)");
                    homeTabs->setCurrent(2); // Images
                    homeTabs->changed(homeTabs->current());
                    settle(30);
                    check(workTable->rowCount() == 2
                              && workTable->viewMode() == NotesTable::ViewMode::Grid
                              && workList->count() == sidebarAll,
                          "Workspace Images shows individual image cards in grid without touching sidebar");
                    homeTabs->setCurrent(1); // Docs
                    homeTabs->changed(homeTabs->current());
                    settle(20);
                    check(workTable->rowCount() == 1
                              && workTable->viewMode() == NotesTable::ViewMode::Table,
                          "Workspace Docs shows individual document items");
                    homeTabs->setCurrent(3); // PDFs
                    homeTabs->changed(homeTabs->current());
                    settle(20);
                    check(workList->count() == sidebarAll && workTable->rowCount() == 0,
                          "PDFs tab shows no non-PDF media and leaves sidebar unaffected");
                    homeTabs->setCurrent(0); // All imported media
                    homeTabs->changed(homeTabs->current());
                    settle(20);

                    // Workspace items are viewable directly inside the main window,
                    // and editing a workspace PDF automatically creates a new work.
                    if (documents) {
                        const QString pdfPath = sandbox.filePath(QStringLiteral("workspace-edit.pdf"));
                        {
                            QPdfWriter writer(pdfPath);
                            writer.setPageSize(QPageSize(QPageSize::A4));
                            QPainter pdfPainter(&writer);
                            pdfPainter.drawText(100, 100, QStringLiteral("Workspace PDF line"));
                        }
                        const SourceDocument pdfDoc = documents->createFromFile(pdfPath);
                        check(!pdfDoc.id.isEmpty(), "Workspace PDF imported into DocumentStore");
                        QString imgDocPath;
                        for (const SourceDocument &doc : documents->documents()) {
                            if (doc.path.endsWith(QLatin1String(".png"), Qt::CaseInsensitive)) {
                                imgDocPath = doc.path;
                                break;
                            }
                        }
                        for (int attempt = 0; attempt < 100 && workTable->rowCount() != 4; ++attempt) {
                            settle(10);
                        }
                        homeScope->setCurrent(1); // Workspace
                        homeScope->changed(homeScope->current());
                        settle(20);
                        NoteStore *noteStore = window.findChild<NoteStore *>();
                        const int notesBefore = noteStore ? noteStore->notes().size() : 0;
                        const int docsBefore = documents->documents().size();
                        if (!imgDocPath.isEmpty() && workTable->activated) {
                            workTable->activated(QStringLiteral("workspace:") + imgDocPath);
                            settle(30);
                            auto *imageView = window.findChild<ImageSourceView *>();
                            check(imageView && imageView->isVisible() && !imageView->image().isNull(),
                                  "Workspace image opens directly inside the main window");
                            check(noteStore && noteStore->notes().size() == notesBefore
                                      && documents->documents().size() == docsBefore,
                                  "Viewing a Workspace image creates no new work");
                            check(!window.findChild<QPushButton *>(QStringLiteral("BackButton")),
                                  "The top bar has no Back button");
                            auto *backBtn = window.findChild<QPushButton *>(
                                QStringLiteral("SourceBackButton"));
                            check(backBtn && backBtn->isVisible() && backBtn->isEnabled(),
                                  "Back sits beside the name of an open Workspace item");
                            if (backBtn) {
                                backBtn->click();
                                settle(20);
                                check(homeScope->isVisible(),
                                      "Clicking Back returns from Workspace item to Home");
                            } else {
                                window.showHome();
                                settle(20);
                            }
                        }
                        if (!pdfDoc.path.isEmpty() && workTable->activated) {
                            workTable->activated(QStringLiteral("workspace:") + pdfDoc.path);
                            settle(30);
                            PdfSelectionView *pdfView = nullptr;
                            for (QWidget *w : window.findChildren<QWidget *>()) {
                                if (auto *v = dynamic_cast<PdfSelectionView *>(w)) {
                                    pdfView = v;
                                    break;
                                }
                            }
                            check(pdfView && pdfView->isVisible(),
                                  "Workspace PDF opens directly inside the main window");
                            check(noteStore && noteStore->notes().size() == notesBefore,
                                  "Viewing a Workspace PDF creates no work before editing");
                            SourceMark mark;
                            mark.id = QStringLiteral("ws-mark-1");
                            mark.page = 0;
                            mark.kind = SourceMarkKind::Box;
                            mark.rect = QRectF(20, 20, 80, 40);
                            mark.color = QColor(255, 180, 40);
                            mark.width = 2.0;
                            mark.created = mark.modified = QDateTime::currentDateTime();
                            pdfView->addAnnotation(mark);
                            settle(30);
                            check(noteStore && noteStore->notes().size() == notesBefore + 1,
                                  "Editing a Workspace PDF automatically creates a new Note work");
                            check(pdfView->annotations().size() == 1,
                                  "PDF edit mark stays visible after automatic work creation");
                            auto *noteBack = window.findChild<QPushButton *>(
                                QStringLiteral("SourceBackButton"));
                            check(noteBack && !noteBack->isVisible(),
                                  "Back beside the name is only for media, not a note's sources");
                            SourceMark mark2 = mark;
                            mark2.id = QStringLiteral("ws-mark-2");
                            mark2.rect = QRectF(30, 70, 80, 40);
                            pdfView->addAnnotation(mark2);
                            settle(20);
                            check(noteStore && noteStore->notes().size() == notesBefore + 1,
                                  "Subsequent edits on the promoted PDF stay in the same new work");
                            window.showHome();
                            settle(20);
                            homeScope->setCurrent(0); // Works lists the new Note work
                            homeScope->changed(homeScope->current());
                            for (int attempt = 0; attempt < 100 && workTable->rowCount() != allRows + 1; ++attempt) {
                                settle(10);
                            }
                            check(workTable->rowCount() == allRows + 1,
                                  "Promoted Workspace PDF creates a new Note work shown under Works");

                            // A failed copy leaves no empty note, says so, and
                            // the next edit retries.
                            workTable->activated(QStringLiteral("workspace:") + pdfDoc.path);
                            settle(50);
                            const QFileDevice::Permissions readable = QFile::permissions(pdfDoc.path);
                            QFile::setPermissions(pdfDoc.path, QFileDevice::Permissions());
                            const bool unreadable = !QFile(pdfDoc.path).open(QIODevice::ReadOnly);
                            if (unreadable) { // root reads anything
                                SourceMark mark3 = mark;
                                mark3.id = QStringLiteral("ws-mark-3");
                                mark3.rect = QRectF(40, 120, 80, 40);
                                pdfView->addAnnotation(mark3);
                                settle(20);
                                check(noteStore && noteStore->notes().size() == notesBefore + 1,
                                      "A Workspace PDF that can't be copied leaves no empty note");
                                auto *warning = window.findChild<QMessageBox *>(
                                    QStringLiteral("PromotionFailed"));
                                check(warning && warning->isVisible(),
                                      "A failed copy into a new note is reported");
                                if (warning) warning->close();
                                settle(20);
                                QFile::setPermissions(pdfDoc.path, readable);
                                SourceMark mark4 = mark;
                                mark4.id = QStringLiteral("ws-mark-4");
                                mark4.rect = QRectF(50, 170, 80, 40);
                                pdfView->addAnnotation(mark4);
                                settle(30);
                                check(noteStore && noteStore->notes().size() == notesBefore + 2,
                                      "The next edit retries creating the work");
                            }
                            QFile::setPermissions(pdfDoc.path, readable);
                            window.showHome();
                            settle(20);
                        }
                        homeScope->setCurrent(0);
                        homeScope->changed(homeScope->current());
                        settle(20);
                        auto *activityBar = window.findChild<ActivityBar *>();
                        check(activityBar && activityBar->parentWidget()
                                  && activityBar->parentWidget()->objectName() == QLatin1String("TopBar"),
                              "ActivityBar lives in TopBar so background OCR/indexing is visible on Home");
                        if (activityBar) {
                            activityBar->setJob(QStringLiteral("test:ocr"), QStringLiteral("OCR image.png"), 1, 3);
                            settle(360);
                            check(activityBar->isVisible()
                                      && activityBar->currentText().contains(QStringLiteral("1/3")),
                                  "ActivityBar displays progress while on Home");
                            activityBar->finishJob(QStringLiteral("test:ocr"));
                        }
                        auto *statsBar = window.findChild<QWidget *>(QStringLiteral("HomeStatsBar"));
                        check(statsBar && statsBar->isVisible(), "Home stats bar is visible");
                        if (statsBar) {
                            QStringList statTexts;
                            for (QLabel *lbl : statsBar->findChildren<QLabel *>()) {
                                statTexts.append(lbl->text());
                            }
                            const QString combined = statTexts.join(QStringLiteral(" | "));
                            check(combined.contains(QStringLiteral("workspace files"))
                                      && combined.contains(QStringLiteral("works"))
                                      && combined.contains(QStringLiteral("OCR")),
                                  "Home stats bar reports workspace counts, works and OCR status");
                        }
                        auto *searchResults = dynamic_cast<HomeSearchList *>(
                            window.findChild<QListWidget *>(QStringLiteral("HomeSearchResults")));
                        check(searchResults != nullptr, "HomeSearchResults list is exposed");
                        if (searchResults) {
                            HomeSearch::Item hit;
                            hit.workId = pdfDoc.id;
                            hit.path = imgDocPath;
                            hit.page = 0;
                            hit.title = QStringLiteral("match-img");
                            hit.kind = QStringLiteral("p. 1");
                            hit.snippet = QStringLiteral("ocr match snippet");
                            searchResults->setSearchItems({hit});
                            check(searchResults->count() == 1 && searchResults->isVisible(),
                                  "HomeSearchResults displays matched image entries");
                            searchResults->setSearchItems({});
                        }

                        // A search survives opening a result and coming back,
                        // and ends when switching between Works and Workspace.
                        QLineEdit *homeSearch = nullptr;
                        for (QLineEdit *line : window.findChildren<QLineEdit *>()) {
                            if (line->placeholderText() == QStringLiteral("Search all media…")) homeSearch = line;
                        }
                        check(homeSearch != nullptr, "Home search field is exposed");
                        if (homeSearch && searchResults) {
                            homeScope->setCurrent(1); // Workspace
                            settle(20);
                            const QString term = QStringLiteral("workspace pdf");
                            homeSearch->setText(term);
                            for (int attempt = 0; attempt < 1000 && searchResults->count() == 0; ++attempt) {
                                settle(10);
                            }
                            const int hits = searchResults->count();
                            const int shown = workTable->rowCount();
                            check(hits > 0 && shown > 0, "Home search finds the Workspace PDF");
                            if (hits > 0) {
                                emit searchResults->itemActivated(searchResults->item(0));
                                settle(40);
                                check(!homeScope->isVisible(), "Activating a search result opens it");
                                check(homeSearch->text() == term, "Opening a search result keeps the search");
                                window.showHome();
                                settle(40);
                                check(homeSearch->text() == term && searchResults->isVisible()
                                          && searchResults->count() == hits
                                          && workTable->rowCount() == shown,
                                      "Returning Home shows the same search results");
                                SearchIndex::Hit paletteHit;
                                paletteHit.kind = SearchIndex::Hit::Page;
                                paletteHit.noteId = pdfDoc.id;
                                paletteHit.path = pdfDoc.path;
                                auto *palette = window.findChild<SearchPalette *>();
                                check(palette != nullptr, "Ctrl+K palette is exposed");
                                if (palette) emit palette->activated(paletteHit);
                                settle(40);
                                window.showHome();
                                settle(40);
                                check(homeSearch->text() == term && searchResults->count() == hits,
                                      "Opening a Ctrl+K result keeps the Home search");
                            }
                            homeScope->setCurrent(0); // Works
                            settle(20);
                            check(homeSearch->text().isEmpty() && searchResults->isHidden(),
                                  "Switching to Works clears the search and its results");
                            homeSearch->setText(term);
                            homeScope->setCurrent(1); // before the search has run
                            settle(400);
                            check(homeSearch->text().isEmpty() && searchResults->count() == 0
                                      && workTable->rowCount() > shown,
                                  "Switching to Workspace clears the search and lists everything");
                            homeScope->setCurrent(0);
                            settle(20);
                        }
                    }
                }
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
                bool hasText = false;
                for (const QJsonValue &value : entry.value(QStringLiteral("objects")).toArray()) {
                    if (value.toObject().value(QStringLiteral("kind")).toString()
                        == QLatin1String("text")) hasText = true;
                }
                if (hasText) canvasSaved = true;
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

    // Native drawing strokes persist through HistoryStore restarts too.
    {
        const QString historyPath = sandbox.filePath(QStringLiteral("history-drawing.sqlite"));
        CanvasWork live;
        {
            HistoryStore store(historyPath);
            check(store.open(), "drawing history store opens");
            CanvasWidget widget;
            widget.resize(900, 700);
            widget.show();
            widget.setHistoryStore(&store);
            CanvasWork canvas;
            canvas.id = QStringLiteral("drawing-persist");
            widget.setCanvas(canvas);
            widget.fitWorldRect(QRectF(0, 0, 1080, 700));
            widget.setTool(CanvasWidget::Tool::Draw);
            const QPointF a = widget.worldToViewport(QPointF(160, 160));
            const QPointF b = widget.worldToViewport(QPointF(330, 230));
            QTest::mousePress(&widget, Qt::LeftButton, {}, a.toPoint());
            QMouseEvent move(QEvent::MouseMove, b, widget.mapToGlobal(b),
                             Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&widget, &move);
            QTest::mouseRelease(&widget, Qt::LeftButton, {}, b.toPoint());
            widget.flushHistory();
            live = widget.canvas();
            check(!live.objects.isEmpty() && live.objects.first().canvasBoard
                      && !live.objects.first().strokes.isEmpty(),
                  "whole-canvas drawing board recorded through canvas history");
        }
        {
            HistoryStore store(historyPath);
            check(store.open(), "drawing history store reopens");
            CanvasWidget widget;
            widget.resize(900, 700);
            widget.show();
            widget.setHistoryStore(&store);
            widget.setCanvas(live);
            check(!widget.canvas().objects.isEmpty()
                      && !widget.canvas().objects.first().strokes.isEmpty()
                      && widget.canUndo(),
                  "native drawing strokes survive a restart");
            widget.undo();
            check(widget.canvas().objects.isEmpty(),
                  "restored drawing stroke can be undone after restart");
            widget.redo();
            check(!widget.canvas().objects.isEmpty()
                      && widget.canvas().objects.first().strokes.size() == 1,
                  "restored drawing stroke can be redone after restart");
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
        const QString compositionSource = sandbox.filePath(QStringLiteral("composition-source.txt"));
        QFile compositionFile(compositionSource);
        compositionFile.open(QIODevice::WriteOnly);
        compositionFile.write("composition source bytes\n");
        compositionFile.close();
        const QString compositionCopy = store.importSource(work.id, compositionSource);
        CanvasObject source;
        source.id = QStringLiteral("src1");
        source.kind = QStringLiteral("source");
        source.sourcePath = compositionCopy;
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
        work.sources = {compositionCopy};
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

    // Native illustration: the whole canvas is the drawing board (no box),
    // with native drawing panels still available when selected; pressure,
    // smoothing, brush styles, straight-line constraint, undo/eraser/clear.
    {
        CanvasWidget widget;
        widget.resize(1080, 700);
        widget.show();
        settle(30);
        CanvasWork work;
        work.id = QStringLiteral("drawing");
        widget.setCanvas(work);
        widget.fitWorldRect(QRectF(0, 0, 1080, 700));
        auto point = [&widget](const QPointF &world) {
            return widget.worldToViewport(world);
        };
        auto pressAt = [&widget, &point](const QPointF &world,
                                         Qt::KeyboardModifiers mods = Qt::NoModifier) {
            const QPointF local = point(world);
            QMouseEvent event(QEvent::MouseButtonPress, local, widget.mapToGlobal(local),
                              Qt::LeftButton, Qt::LeftButton, mods);
            QApplication::sendEvent(&widget, &event);
        };
        auto moveAt = [&widget, &point](const QPointF &world,
                                        Qt::KeyboardModifiers mods = Qt::NoModifier) {
            const QPointF local = point(world);
            QMouseEvent event(QEvent::MouseMove, local, widget.mapToGlobal(local),
                              Qt::LeftButton, Qt::LeftButton, mods);
            QApplication::sendEvent(&widget, &event);
        };
        auto releaseAt = [&widget, &point](const QPointF &world,
                                           Qt::KeyboardModifiers mods = Qt::NoModifier) {
            const QPointF local = point(world);
            QMouseEvent event(QEvent::MouseButtonRelease, local, widget.mapToGlobal(local),
                              Qt::LeftButton, Qt::NoButton, mods);
            QApplication::sendEvent(&widget, &event);
        };
        auto drag = [&](const QPointF &from, const QPointF &via, const QPointF &to) {
            pressAt(from); moveAt(via); moveAt(to); releaseAt(to); settle(10);
        };
        widget.setTool(CanvasWidget::Tool::Draw);
        widget.setBrush(QColor(QStringLiteral("#ff8800")), 6.0, 0.8);
        drag(QPointF(150, 150), QPointF(250, 200), QPointF(320, 160));
        check(widget.canvas().objects.size() == 1
                  && widget.canvas().objects.first().kind == QLatin1String("drawing")
                  && widget.canvas().objects.first().canvasBoard
                  && widget.canvas().objects.first().strokes.size() == 1,
              "first brush stroke creates the whole-canvas ink board");
        const CanvasObject first = widget.canvas().objects.first();
        check(qAbs(first.x) < 0.001 && qAbs(first.y) < 0.001
                  && qAbs(first.w - 1080.0) < 0.001 && first.h >= 1440.0
                  && !widget.hasSelection(),
              "drawing board spans the full canvas and creates no selection box");
        const CanvasStroke &firstStroke = first.strokes.first();
        const QPointF firstInkWorld = first.bounds().topLeft()
            + QPointF(firstStroke.points.at(1).x() * first.w,
                      firstStroke.points.at(1).y() * first.h);
        const QJsonObject firstDisplayBefore = CanvasStrokes::display(first)
            .value(QStringLiteral("strokes")).toArray().at(0).toObject();
        check(firstStroke.color == QStringLiteral("#ff8800")
                  && qAbs(firstStroke.width - 6.0) < 0.001
                  && qAbs(firstStroke.opacity - 0.8) < 0.001
                  && firstStroke.points.size() >= 3,
              "stroke keeps colour, width, opacity and sampled vector points");
        bool normalized = true;
        for (const QPointF &p : firstStroke.points) {
            if (p.x() < 0 || p.x() > 1 || p.y() < 0 || p.y() > 1) normalized = false;
        }
        check(normalized, "stroke points are normalized to the board bounds");
        widget.undo();
        check(widget.canvas().objects.isEmpty(), "canvas undo removes the board stroke");
        widget.redo();
        check(widget.canvas().objects.size() == 1
                  && widget.canvas().objects.first().canvasBoard
                  && widget.canvas().objects.first().strokes.size() == 1,
              "canvas redo restores the board stroke");
        const QString boardId = widget.canvas().objects.first().id;
        widget.selectObjects({});
        drag(QPointF(560, 420), QPointF(640, 460), QPointF(720, 430));
        check(widget.canvas().objects.size() == 1
                  && widget.canvas().objects.first().strokes.size() == 2
                  && !widget.hasSelection(),
              "drawing anywhere adds to the same whole-canvas board");
        drag(QPointF(200, 1600), QPointF(300, 1640), QPointF(400, 1620));
        const CanvasObject &grownBoard = widget.canvas().objects.first();
        check(grownBoard.strokes.size() == 3 && grownBoard.h > 1600.0,
              "drawing lower on the sheet grows the board without a box");
        const CanvasStroke &grownFirstStroke = grownBoard.strokes.first();
        const QPointF firstInkAfterGrowth = grownBoard.bounds().topLeft()
            + QPointF(grownFirstStroke.points.at(1).x() * grownBoard.w,
                      grownFirstStroke.points.at(1).y() * grownBoard.h);
        const QJsonObject firstDisplayAfter = CanvasStrokes::display(grownBoard)
            .value(QStringLiteral("strokes")).toArray().at(0).toObject();
        check(QLineF(firstInkWorld, firstInkAfterGrowth).length() < 0.05
                  && firstDisplayAfter == firstDisplayBefore,
              "growing the board keeps all existing stroke world coordinates fixed");
        widget.undo();
        check(widget.canvas().objects.first().strokes.size() == 2
                  && widget.canvas().objects.first().h < 1500.0,
              "undo shrinks the board back to its previous extent");
        widget.redo();
        check(widget.canvas().objects.first().strokes.size() == 3,
              "redo restores the lower board stroke");
        widget.setBrush(QColor(QStringLiteral("#b4c2dc")), 4.0, 1.0);
        widget.setTool(CanvasWidget::Tool::Erase);
        const CanvasObject &boardForErase = widget.canvas().objects.first();
        const CanvasStroke &strokeForErase = boardForErase.strokes.first();
        const QPointF eraseWorld = boardForErase.bounds().topLeft()
            + QPointF(strokeForErase.points.at(1).x() * boardForErase.w,
                      strokeForErase.points.at(1).y() * boardForErase.h);
        pressAt(eraseWorld);
        releaseAt(eraseWorld);
        settle(10);
        check(widget.canvas().objects.first().strokes.size() == 2,
              "eraser removes the stroke under the pointer from the board");
        widget.undo();
        check(widget.canvas().objects.first().strokes.size() == 3,
              "erasing board ink is undoable");
        widget.redo();
        check(widget.canvas().objects.first().strokes.size() == 2,
              "erased board ink stays removed on redo");
        widget.clearCanvasBoard();
        check(widget.canvas().objects.first().strokes.isEmpty(),
              "whole-canvas board ink can be cleared");
        widget.undo();
        check(widget.canvas().objects.first().strokes.size() == 2,
              "clearing board ink is undoable");

        // Stroke-based hit testing: the board never blocks clicks on empty
        // canvas or other objects, but clicking ink selects it.
        widget.setTool(CanvasWidget::Tool::Select);
        pressAt(QPointF(900, 900));
        releaseAt(QPointF(900, 900));
        check(!widget.hasSelection(), "empty board area does not block canvas clicks");
        const CanvasObject &boardNow = widget.canvas().objects.first();
        const CanvasStroke &visibleStroke = boardNow.strokes.first();
        const QPointF inkWorld = boardNow.bounds().topLeft()
            + QPointF(visibleStroke.points.at(1).x() * boardNow.w,
                      visibleStroke.points.at(1).y() * boardNow.h);
        pressAt(inkWorld);
        releaseAt(inkWorld);
        check(widget.hasSelection() && widget.selectedObject().canvasBoard,
              "clicking ink selects the whole-canvas board");
        widget.selectObjects({});

        // A normal drawing panel is still available when explicitly created
        // and selected; drawing joins that panel instead of the canvas board.
        widget.setTool(CanvasWidget::Tool::Select);
        widget.addDrawingObject();
        const QString panelId = widget.selectedObject().id;
        const CanvasObject panel = widget.selectedObject();
        check(!panel.canvasBoard && !panelId.isEmpty(),
              "new drawing panel stays an opt-in rectangular drawing object");
        widget.setTool(CanvasWidget::Tool::Draw);
        widget.setBrush(QColor(QStringLiteral("#ff8800")), 4.0, 1.0);
        const QPointF center(panel.x + panel.w * 0.5, panel.y + panel.h * 0.5);
        drag(center + QPointF(-50, 0), center, center + QPointF(50, 12));
        int panelStrokes = 0, boardStrokes = 0;
        for (const CanvasObject &object : widget.canvas().objects) {
            if (object.id == panelId) panelStrokes = int(object.strokes.size());
            if (object.id == boardId) boardStrokes = int(object.strokes.size());
        }
        check(panelStrokes == 1 && boardStrokes == 2,
              "selected drawing panel receives strokes instead of the board");
        widget.setTool(CanvasWidget::Tool::Draw);
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(&widget, &escape);
        check(widget.tool() == CanvasWidget::Tool::Select,
              "Esc finishes the native illustration tool");

        // Pressure-sensitive tablet events: raw pressure is mapped into the
        // configured minimum-width range and stored per point.
        CanvasWidget tablet;
        tablet.resize(1080, 700);
        tablet.show();
        settle(20);
        CanvasWork tabletWork;
        tabletWork.id = QStringLiteral("tablet-drawing");
        tablet.setCanvas(tabletWork);
        tablet.fitWorldRect(QRectF(0, 0, 1080, 700));
        tablet.setTool(CanvasWidget::Tool::Draw);
        tablet.setBrush(QColor(QStringLiteral("#b4c2dc")), 5.0, 0.9);
        tablet.setPressureEnabled(true);
        tablet.setPressureMin(0.40);
        tablet.setSmoothing(0.0);
        auto tabletEvent = [&tablet](QEvent::Type type, const QPointF &world, qreal pressure) {
            const QPointF local = tablet.worldToViewport(world);
            const Qt::MouseButton button = type == QEvent::TabletRelease
                ? Qt::NoButton : Qt::LeftButton;
            const Qt::MouseButtons buttons = type == QEvent::TabletRelease
                ? Qt::NoButton : Qt::LeftButton;
            QTabletEvent event(type, QPointingDevice::primaryPointingDevice(),
                               local, tablet.mapToGlobal(local), pressure,
                               0.0f, 0.0f, 0.0f, 0.0, 0.0f, Qt::NoModifier,
                               button, buttons);
            QApplication::sendEvent(&tablet, &event);
        };
        tabletEvent(QEvent::TabletPress, QPointF(180, 180), 0.25);
        tabletEvent(QEvent::TabletMove, QPointF(260, 230), 0.75);
        tabletEvent(QEvent::TabletMove, QPointF(340, 190), 0.45);
        tabletEvent(QEvent::TabletRelease, QPointF(360, 210), 0.30);
        settle(10);
        const CanvasObject &tabletBoard = tablet.canvas().objects.first();
        const CanvasStroke &pressureStroke = tabletBoard.strokes.first();
        check(tabletBoard.canvasBoard && pressureStroke.pressures.size()
                                           == pressureStroke.points.size(),
              "pressure-sensitive tablet stroke keeps per-point pressure samples");
        check(!pressureStroke.pressures.isEmpty()
                  && nearValue(pressureStroke.pressures.first(), 0.55, 0.01)
                  && pressureStroke.pressures.at(1) > pressureStroke.pressures.first(),
              "pressure minimum maps raw tablet pressure into stroke width range");
        tablet.setBrushStyle(CanvasWidget::BrushStyle::Marker);
        tabletEvent(QEvent::TabletPress, QPointF(420, 260), 0.2);
        tabletEvent(QEvent::TabletMove, QPointF(520, 300), 0.3);
        tabletEvent(QEvent::TabletRelease, QPointF(560, 320), 0.2);
        check(!tablet.canvas().objects.first().strokes.last().pressures.size(),
              "marker brush ignores tablet pressure (constant width)");
        tablet.setBrushStyle(CanvasWidget::BrushStyle::Highlighter);
        tabletEvent(QEvent::TabletPress, QPointF(600, 360), 0.2);
        tabletEvent(QEvent::TabletMove, QPointF(700, 390), 0.3);
        tabletEvent(QEvent::TabletRelease, QPointF(740, 400), 0.2);
        check(!tablet.canvas().objects.first().strokes.last().pressures.size(),
              "highlighter brush ignores pressure and stays translucent");

        // The live draft uses the exact canonical display calculation as the
        // finalized stroke for low pressure and tapering inputs.
        struct DraftCase { const char *name; qreal p0; qreal p1; qreal p2; qreal p3; };
        const QVector<DraftCase> draftCases{
            {"low pressure", 0.10, 0.12, 0.11, 0.10},
            {"tapering", 0.10, 0.55, 0.95, 0.20},
        };
        for (const DraftCase &draftCase : draftCases) {
            CanvasWidget draftWidget;
            draftWidget.resize(1080, 700);
            draftWidget.show();
            settle(10);
            CanvasWork draftWork;
            draftWork.id = QStringLiteral("draft-display");
            draftWidget.setCanvas(draftWork);
            draftWidget.fitWorldRect(QRectF(0, 0, 1080, 700));
            draftWidget.setTool(CanvasWidget::Tool::Draw);
            draftWidget.setBrush(QColor(QStringLiteral("#b4c2dc")), 8.0, 0.9);
            draftWidget.setPressureEnabled(true);
            draftWidget.setPressureMin(0.05);
            draftWidget.setSmoothing(0.0);
            auto sendDraft = [&draftWidget](QEvent::Type type, const QPointF &world,
                                            qreal pressure) {
                const QPointF local = draftWidget.worldToViewport(world);
                const Qt::MouseButton button = type == QEvent::TabletRelease
                    ? Qt::NoButton : Qt::LeftButton;
                const Qt::MouseButtons buttons = type == QEvent::TabletRelease
                    ? Qt::NoButton : Qt::LeftButton;
                QTabletEvent event(type, QPointingDevice::primaryPointingDevice(),
                                   local, draftWidget.mapToGlobal(local), pressure,
                                   0.0f, 0.0f, 0.0f, 0.0, 0.0f, Qt::NoModifier,
                                   button, buttons);
                QApplication::sendEvent(&draftWidget, &event);
            };
            sendDraft(QEvent::TabletPress, QPointF(180, 180), draftCase.p0);
            sendDraft(QEvent::TabletMove, QPointF(260, 230), draftCase.p1);
            sendDraft(QEvent::TabletMove, QPointF(340, 190), draftCase.p2);
            const QJsonObject draftDisplay = draftWidget.activeStrokeDisplay();
            check(!draftDisplay.value(QStringLiteral("strokes")).toArray().isEmpty(),
                  draftCase.name == QLatin1String("low pressure")
                      ? "live pressure draft produces canonical display geometry"
                      : "live taper draft produces canonical display geometry");
            sendDraft(QEvent::TabletRelease, QPointF(340, 190), draftCase.p2);
            settle(10);
            const QJsonObject finalDisplay = CanvasStrokes::display(
                draftWidget.canvas().objects.first());
            check(draftDisplay == finalDisplay,
                  draftCase.name == QLatin1String("low pressure")
                      ? "low-pressure draft display equals finalized stroke display"
                      : "tapering draft display equals finalized stroke display");
        }

        // Shift constrains a mouse stroke to a straight two-point segment.
        CanvasWidget lineWidget;
        lineWidget.resize(1080, 700);
        lineWidget.show();
        settle(20);
        CanvasWork lineWork;
        lineWork.id = QStringLiteral("line-drawing");
        lineWidget.setCanvas(lineWork);
        lineWidget.fitWorldRect(QRectF(0, 0, 1080, 700));
        lineWidget.setTool(CanvasWidget::Tool::Draw);
        lineWidget.setBrush(QColor(QStringLiteral("#b4c2dc")), 4.0, 1.0);
        auto lineLocal = [&lineWidget](const QPointF &world) {
            return lineWidget.worldToViewport(world);
        };
        const QPointF lineFrom = lineLocal(QPointF(200, 200));
        const QPointF lineTo = lineLocal(QPointF(500, 350));
        QMouseEvent linePress(QEvent::MouseButtonPress, lineFrom,
                              lineWidget.mapToGlobal(lineFrom), Qt::LeftButton,
                              Qt::LeftButton, Qt::ShiftModifier);
        QApplication::sendEvent(&lineWidget, &linePress);
        QMouseEvent lineMove(QEvent::MouseMove, lineTo, lineWidget.mapToGlobal(lineTo),
                             Qt::LeftButton, Qt::LeftButton, Qt::ShiftModifier);
        QApplication::sendEvent(&lineWidget, &lineMove);
        QMouseEvent lineRelease(QEvent::MouseButtonRelease, lineTo,
                                lineWidget.mapToGlobal(lineTo), Qt::LeftButton,
                                Qt::NoButton, Qt::ShiftModifier);
        QApplication::sendEvent(&lineWidget, &lineRelease);
        settle(10);
        const CanvasStroke &lineStroke = lineWidget.canvas().objects.first().strokes.first();
        check(lineStroke.points.size() == 2
                  && nearValue(lineStroke.points.last().x() - lineStroke.points.first().x(),
                               300.0 / 1080.0, 0.005),
              "Shift constrains the brush stroke to a straight line");
    }

    // Tall whole-canvas board at close zoom: visible tiles render crisp ink at
    // the required resolution (not a capped/blurred full-board bitmap).
    {
        CanvasWidget tall;
        tall.resize(900, 700);
        tall.show();
        settle(20);
        CanvasWork work;
        work.id = QStringLiteral("tall-board");
        CanvasObject board;
        board.id = QStringLiteral("tall-board-ink");
        board.kind = QStringLiteral("drawing");
        board.canvasBoard = true;
        board.x = 0; board.y = 0; board.w = 1080; board.h = 3600;
        CanvasStroke stroke;
        stroke.id = QStringLiteral("deep-line");
        stroke.color = QStringLiteral("#ff8800");
        stroke.width = 6.0;
        stroke.points = {QPointF(0.45, 0.8), QPointF(0.55, 0.8)};
        board.strokes = {stroke};
        work.objects = {board};
        tall.setCanvas(work);
        tall.fitWorldRect(QRectF(440, 2800, 200, 150));
        QApplication::processEvents();
        const QImage shot = tall.grab().toImage();
        bool sawInk = false;
        for (int y = 0; y < shot.height() && !sawInk; ++y) {
            for (int x = 0; x < shot.width(); ++x) {
                const QColor c = shot.pixelColor(x, y);
                if (c.red() > 200 && c.green() > 80 && c.blue() < 100) {
                    sawInk = true;
                    break;
                }
            }
        }
        check(sawInk, "tall board tiles render deep-viewport ink at close zoom");
    }

    // Canvas UX: named/reframed views, route-follow signal, click-to-select
    // without dirtying the work, right-click targeting.
    {
        CanvasView named;
        named.id = QStringLiteral("v");
        named.name = QStringLiteral("  Detail   3 ");
        const QJsonObject namedJson = named.toJson();
        check(CanvasView::fromJson(namedJson).name == QStringLiteral("Detail 3"),
              "view names round-trip (simplified)");
        named.name.clear();
        check(!named.toJson().contains(QStringLiteral("name")),
              "unnamed views keep the old JSON encoding");

        CanvasWidget widget;
        widget.resize(900, 700);
        widget.show();
        settle(30);
        CanvasWork work;
        work.id = QStringLiteral("ux");
        widget.setCanvas(work);
        widget.addView();
        widget.fitWorldRect(QRectF(0, 600, 540, 400));
        widget.addView();
        check(widget.renameView(1, QStringLiteral("Second beat")), "views can be renamed");
        check(widget.views().at(1).name == QStringLiteral("Second beat"), "view name stored");
        widget.undo();
        check(widget.views().at(1).name.isEmpty(), "view rename is undoable");
        widget.redo();
        widget.fitWorldRect(QRectF(0, 0, 1080, 300));
        const QPointF camera = widget.cameraCenter();
        check(widget.reframeView(0), "a view can be updated to the current camera");
        check(qAbs(widget.views().at(0).centerY - camera.y()) < 0.01,
              "reframed view records the current camera");
        check(!widget.reframeView(0), "reframing to the same camera is a no-op");

        int routeSignals = 0;
        int lastRouteView = -1;
        QObject::connect(&widget, &CanvasWidget::routeViewChanged, &widget, [&](int index) {
            ++routeSignals;
            lastRouteView = index;
        });
        widget.setMode(CanvasWidget::Mode::Read);
        widget.setRoutePosition(0);
        routeSignals = 0;
        for (int i = 0; i <= 10; ++i) widget.setRoutePosition(i * 0.04); // 0 .. 0.4
        check(routeSignals == 0, "route-follow signal is not emitted per scroll step");
        widget.setRoutePosition(0.9);
        check(routeSignals == 1 && lastRouteView == 1,
              "route-follow signal fires once when the nearest view changes");
        widget.setMode(CanvasWidget::Mode::Edit);

        widget.fitWorldRect(QRectF(0, 0, 1080, 700));
        widget.addTextObject();
        const CanvasObject text = widget.selectedObject();
        const QPoint onText = widget.worldToViewport(
            QPointF(text.x + 20, text.y + 20)).toPoint();
        const QPoint empty = widget.worldToViewport(QPointF(1060, 690)).toPoint();
        int edits = 0;
        QObject::connect(&widget, &CanvasWidget::edited, &widget, [&] { ++edits; });
        QMouseEvent pressEmpty(QEvent::MouseButtonPress, empty, widget.mapToGlobal(empty),
                               Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&widget, &pressEmpty);
        QMouseEvent releaseEmpty(QEvent::MouseButtonRelease, empty, widget.mapToGlobal(empty),
                                 Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&widget, &releaseEmpty);
        check(!widget.hasSelection(), "clicking empty canvas clears the selection");
        QMouseEvent press(QEvent::MouseButtonPress, onText, widget.mapToGlobal(onText),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&widget, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, onText, widget.mapToGlobal(onText),
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&widget, &release);
        check(widget.hasSelection() && widget.selectedObject().id == text.id,
              "clicking an object selects it");
        check(edits == 0, "a click without movement does not mark the canvas edited");

        QMouseEvent rightEmpty(QEvent::MouseButtonPress, empty, widget.mapToGlobal(empty),
                               Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        QApplication::sendEvent(&widget, &rightEmpty);
        check(!widget.hasSelection(), "right-click on empty canvas targets the canvas");
        QMouseEvent rightText(QEvent::MouseButtonPress, onText, widget.mapToGlobal(onText),
                              Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        QApplication::sendEvent(&widget, &rightText);
        check(widget.hasSelection() && widget.selectedObject().id == text.id,
              "right-click selects the object under the cursor");
        check(edits == 0, "right-click selection does not edit the canvas");
    }

    // Pinch-to-zoom: native touchpad zoom gestures and fine-grained Ctrl+wheel
    // (how some touchpads report a pinch) zoom every zoomable surface.
    {
        auto pinch = [](QWidget *target, const QPointF &at, qreal value) {
            QNativeGestureEvent event(Qt::ZoomNativeGesture,
                                      QPointingDevice::primaryPointingDevice(), 2, at, at,
                                      target->mapToGlobal(at), value, QPointF());
            QApplication::sendEvent(target, &event);
            return event.isAccepted();
        };
        auto ctrlWheel = [](QWidget *target, const QPointF &at, int angle) {
            QWheelEvent event(at, target->mapToGlobal(at), QPoint(0, angle), QPoint(0, angle),
                              Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(target, &event);
        };

        CanvasWidget canvas;
        canvas.resize(900, 700);
        canvas.show();
        settle(30);
        CanvasWork work;
        work.id = QStringLiteral("pinch");
        canvas.setCanvas(work);
        canvas.fitWorldRect(QRectF(0, 0, 1080, 700));
        const QPointF at(300, 250);
        const QPointF worldBefore = canvas.viewportToWorld(at);
        const qreal zoomBefore = canvas.cameraZoom();
        check(pinch(&canvas, at, 0.25), "canvas accepts a pinch gesture");
        check(qAbs(canvas.cameraZoom() - zoomBefore * 1.25) < 1e-6, "pinch out zooms the canvas in");
        const QPointF worldAfter = canvas.viewportToWorld(at);
        check(QLineF(worldBefore, worldAfter).length() < 0.01,
              "canvas pinch keeps the point under the fingers fixed");
        pinch(&canvas, at, -0.2);
        check(qAbs(canvas.cameraZoom() - zoomBefore) < 1e-6, "pinch in zooms the canvas back out");
        ctrlWheel(&canvas, at, 12); // a tenth of a notch
        check(canvas.cameraZoom() > zoomBefore, "fine Ctrl+wheel (touchpad pinch) zooms the canvas");
        canvas.addView();
        canvas.setMode(CanvasWidget::Mode::Read);
        settle(300);
        check(!canvas.exploring(), "reading starts on the route");
        pinch(&canvas, at, 0.1);
        check(canvas.exploring(), "pinching while reading leaves the route for free inspect");

        PdfSelectionView pdf;
        pdf.resize(600, 500);
        pdf.show();
        settle(30);
        const qreal pdfBefore = pdf.zoomFactor();
        check(pinch(pdf.viewport(), QPointF(100, 100), 0.5), "PDF view accepts a pinch gesture");
        check(pdf.zoomMode() == QPdfView::ZoomMode::Custom
                  && qAbs(pdf.zoomFactor() - pdfBefore * 1.5) < 1e-6,
              "pinch zooms the PDF view");
        const qreal pdfPinched = pdf.zoomFactor();
        ctrlWheel(pdf.viewport(), QPointF(100, 100), -24);
        check(pdf.zoomFactor() < pdfPinched, "fine Ctrl+wheel zooms the PDF view out");

        LiquidView liquid;
        liquid.resize(500, 600);
        liquid.show();
        settle(30);
        const qreal liquidBefore = liquid.zoom();
        liquid.setZoom(1.0);
        check(pinch(liquid.viewport(), QPointF(100, 100), 0.2), "Liquid view accepts a pinch gesture");
        check(qAbs(liquid.zoom() - 1.2) < 1e-6, "pinch zooms the Liquid view");
        liquid.setZoom(liquidBefore);
    }

    // Sources library groups private copies by byte identity, never by path.
    {
        auto write = [&sandbox](const QString &name, const QByteArray &bytes) {
            const QString path = sandbox.filePath(name);
            QFile file(path);
            file.open(QIODevice::WriteOnly);
            file.write(bytes);
            return path;
        };
        const QString copyA = write(QStringLiteral("lib-note-copy.pdf"), "%PDF-same bytes");
        const QString copyB = write(QStringLiteral("lib-canvas-copy.pdf"), "%PDF-same bytes");
        const QString other = write(QStringLiteral("lib-other.png"), "different bytes");
        using SourceLibrary::Use;
        using SourceLibrary::WorkKind;
        const QVector<Use> uses{
            {copyA, QStringLiteral("n1"), QStringLiteral("Note one"), WorkKind::Note,
             QStringLiteral("Attention Is All You Need")},
            {copyB, QStringLiteral("c1"), QStringLiteral("Canvas one"), WorkKind::Canvas, QString()},
            {copyA, QStringLiteral("n1"), QStringLiteral("Note one"), WorkKind::Note, QString()},
            {other, QStringLiteral("n2"), QStringLiteral("Note two"), WorkKind::Note, QString()},
            {sandbox.filePath(QStringLiteral("missing.pdf")), QStringLiteral("n3"),
             QStringLiteral("Note three"), WorkKind::Note, QString()},
        };
        const QVector<SourceLibrary::Entry> entries = SourceLibrary::build(uses);
        check(entries.size() == 2, "library groups copies with the same bytes and skips missing files");
        if (entries.size() == 2) {
            check(entries.at(0).workIds == QVector<QString>({QStringLiteral("n1"), QStringLiteral("c1")})
                      && entries.at(0).paths.size() == 2,
                  "one library entry lists every work and private copy with those bytes");
            check(entries.at(0).name == QStringLiteral("Attention Is All You Need"),
                  "library prefers paper metadata over the file name");
            check(entries.at(1).name == QStringLiteral("lib-other")
                      && entries.at(1).suffix == QStringLiteral("png"),
                  "unnamed sources fall back to the file name");
        }
        check(SourceLibrary::signature(uses) == SourceLibrary::signature(uses),
              "library signature is stable");
        QVector<Use> renamed = uses;
        renamed[1].workTitle = QStringLiteral("Canvas renamed");
        check(SourceLibrary::signature(renamed) != SourceLibrary::signature(uses),
              "library signature changes when a work title changes");
        std::atomic<bool> cancelled{true};
        check(SourceLibrary::build(uses, &cancelled).isEmpty(), "library build stops when cancelled");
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

    // Shared visual calculation layer: one C++ display list is used by the
    // desktop painter and exported reader. Golden geometry/value checks cover
    // calculations that previously diverged between implementations.
    {
        QString sourceRoot = QStringLiteral(MYELIN_SOURCE_DIR);
        QFile fixtureFile(sourceRoot + QStringLiteral("/tests/canvas_visuals_fixture.json"));
        check(fixtureFile.open(QIODevice::ReadOnly), "visual fixture opens");
        const QJsonObject fixture = QJsonDocument::fromJson(fixtureFile.readAll()).object();
        auto objectFor = [&fixture](const char *key) {
            return CanvasObject::fromJson(fixture.value(QLatin1String(key)).toObject());
        };

        const QJsonObject linear = CanvasVisuals::display(objectFor("timeline"));
        const QVector<QJsonObject> circles = visualItems(linear, QStringLiteral("ellipse"));
        check(circles.size() == 3
                  && nearValue(circles.at(0).value(QStringLiteral("cx")).toDouble(), 28.0)
                  && nearValue(circles.at(1).value(QStringLiteral("cx")).toDouble(), 210.0)
                  && nearValue(circles.at(2).value(QStringLiteral("cx")).toDouble(), 392.0)
                  && nearValue(circles.at(0).value(QStringLiteral("cy")).toDouble(), 120.0),
              "visual fixture: numeric timeline is proportional");
        const QJsonObject uneven = CanvasVisuals::display(objectFor("timelineUneven"));
        const QVector<QJsonObject> unevenCircles = visualItems(uneven, QStringLiteral("ellipse"));
        check(unevenCircles.size() == 3
                  && nearValue(unevenCircles.at(0).value(QStringLiteral("cx")).toDouble(), 28.0)
                  && nearValue(unevenCircles.at(1).value(QStringLiteral("cx")).toDouble(), 28.0 + 364.0 / 3.0)
                  && nearValue(unevenCircles.at(2).value(QStringLiteral("cx")).toDouble(), 392.0),
              "visual fixture: uneven timeline values stay proportional");

        const QJsonObject radar = CanvasVisuals::display(objectFor("radar"));
        const QVector<QJsonObject> radarPolys = visualItems(radar, QStringLiteral("polygon"));
        QVector<QPair<qreal, qreal>> seriesPoints;
        for (const QJsonObject &poly : radarPolys) {
            const QJsonArray pts = poly.value(QStringLiteral("points")).toArray();
            const QJsonArray fill = poly.value(QStringLiteral("fill")).toArray();
            if (pts.size() == 4 && fill.size() == 4 && fill.at(3).toInt() == 56) {
                for (const QJsonValue &p : pts) {
                    const QJsonArray pair = p.toArray();
                    seriesPoints.append({pair.at(0).toDouble(), pair.at(1).toDouble()});
                }
                break;
            }
        }
        bool radarPoint = false;
        for (const auto &[x, y] : seriesPoints) {
            if (nearValue(x, 250.0) && nearValue(y, 294.4)) radarPoint = true;
        }
        check(radarPoint, "visual fixture: radar respects recipe max");

        const QJsonObject matrix = CanvasVisuals::display(objectFor("matrix"));
        QVector<int> matrixAlphas;
        for (const QJsonObject &rect : visualItems(matrix, QStringLiteral("rect"))) {
            const QJsonArray fill = rect.value(QStringLiteral("fill")).toArray();
            if (fill.size() == 4) matrixAlphas.append(fill.at(3).toInt());
        }
        check(matrixAlphas.size() >= 4
                  && matrixAlphas.at(0) < matrixAlphas.at(2)
                  && matrixAlphas.at(2) > matrixAlphas.at(1)
                  && qAbs(matrixAlphas.at(0) - 122) <= 3
                  && qAbs(matrixAlphas.at(2) - 214) <= 3,
              "visual fixture: matrix colour alpha normalises by max magnitude");
        check(visualItems(matrix, QStringLiteral("label")).size() == 4,
              "visual fixture: matrix hides values when recipe says show_values=false");

        const QJsonObject map = CanvasVisuals::display(objectFor("map"));
        const QVector<QJsonObject> mapPolys = visualItems(map, QStringLiteral("polygon"));
        bool mapCorners = false;
        if (!mapPolys.isEmpty()) {
            const QJsonArray pts = mapPolys.first().value(QStringLiteral("points")).toArray();
            mapCorners = pts.size() == 3
                && nearValue(pts.at(0).toArray().at(0).toDouble(), 10.0)
                && nearValue(pts.at(0).toArray().at(1).toDouble(), 10.0)
                && nearValue(pts.at(1).toArray().at(0).toDouble(), 190.0)
                && nearValue(pts.at(2).toArray().at(1).toDouble(), 90.0);
        }
        check(mapPolys.size() == 2 && mapCorners
                  && visualItems(map, QStringLiteral("label")).isEmpty(),
              "visual fixture: map bounds and label option are honoured");

        const QJsonObject relations = CanvasVisuals::display(objectFor("relations"));
        const QVector<QJsonObject> arrows = visualItems(relations, QStringLiteral("arrow"));
        const QVector<QJsonObject> nodeRects = visualItems(relations, QStringLiteral("rect"));
        bool relOk = arrows.size() == 1 && nodeRects.size() == 2;
        if (relOk) {
            const QJsonObject arrow = arrows.first();
            const QJsonArray color = arrow.value(QStringLiteral("color")).toArray();
            relOk = nearValue(arrow.value(QStringLiteral("x1")).toDouble(), 74.4)
                && nearValue(arrow.value(QStringLiteral("y1")).toDouble(), 69.6)
                && nearValue(arrow.value(QStringLiteral("x2")).toDouble(), 225.6)
                && nearValue(arrow.value(QStringLiteral("y2")).toDouble(), 130.4)
                && color.size() == 4 && color.at(0).toInt() == 255 && color.at(1).toInt() == 0;
        }
        check(relOk, "visual fixture: relation geometry and colours match");
    }

    // Fixes from the MyelinWeb review: discrete history coalescing, deleted
    // live groups keeping alternatives readable, fail-loud source identity,
    // route intent/aspect/staleness, 1080 sheet boundary.
    {
        CanvasStore store;
        CanvasWork work = store.createCanvas();
        HistoryStore history(sandbox.filePath(QStringLiteral("history-discrete.sqlite")));
        check(history.open(), "discrete history opens");
        CanvasWidget widget;
        widget.resize(1080, 700);
        widget.show();
        settle(20);
        widget.setCanvasStore(&store);
        widget.setHistoryStore(&history);
        widget.setCanvas(work);
        widget.addShapeObject(QStringLiteral("rect"));
        widget.addShapeObject(QStringLiteral("rect"));
        widget.flushHistory();
        check(widget.canvas().objects.size() == 2, "two discrete adds produce two objects");
        widget.undo();
        check(widget.canvas().objects.size() == 1,
              "undo after two identical discrete adds removes only the second");
        widget.undo();
        check(widget.canvas().objects.isEmpty(),
              "second undo removes the first discrete add");
        widget.redo();
        widget.redo();
        check(widget.canvas().objects.size() == 2, "redo restores both discrete adds");
    }

    {
        CanvasStore store;
        CanvasWork work = store.createCanvas();
        CanvasObject text;
        text.id = QStringLiteral("panel-a"); text.kind = QStringLiteral("text");
        text.x = 80; text.y = 80; text.w = 260; text.h = 70;
        text.text = QStringLiteral("Retained panel state");
        CanvasObject shape;
        shape.id = QStringLiteral("panel-b"); shape.kind = QStringLiteral("shape");
        shape.shape = QStringLiteral("rect"); shape.x = 80; shape.y = 170;
        shape.w = 260; shape.h = 120;
        work.objects = {text, shape};
        CanvasGroup group;
        group.id = QStringLiteral("deleted-group"); group.name = QStringLiteral("Panel");
        group.objectIds = {text.id, shape.id};
        work.groups = {group};
        check(store.save(work), "deleted-group canvas saves");
        CanvasWidget widget;
        widget.resize(900, 600); widget.show(); settle(20);
        widget.setCanvasStore(&store); widget.setCanvas(work);
        widget.selectObjects({text.id, shape.id});
        QString error;
        check(widget.retainSelectionAlternative(QStringLiteral("Wide framing"),
                                                QStringLiteral("rejected"),
                                                QStringLiteral("Kept after group deletion"),
                                                true, &error),
              "alternative retained before group deletion");
        const CanvasAlternative alt = widget.canvas().alternatives.first();
        widget.selectObjects(widget.canvas().groups.first().objectIds);
        widget.removeSelectedObject();
        check(widget.canvas().groups.isEmpty(), "live group is deleted");
        const QByteArray raw = store.readCuratedSnapshot(work.id, alt.snapshot, &error);
        QRectF selectedFit, altFit;
        const CanvasWork selectedWork = CanvasCuration::groupPreviewWork(
            widget.canvas(), alt, raw, true, &selectedFit, &error);
        const CanvasWork altWork = CanvasCuration::groupPreviewWork(
            widget.canvas(), alt, raw, false, &altFit, &error);
        check(selectedWork.objects.isEmpty() && altWork.objects.size() == 2
                  && altWork.objects.first().text == QStringLiteral("Retained panel state"),
              "deleted live group leaves retained alternative independently readable");
        AlternativeCompareDialog compare(widget.canvas(), work.id, &store, alt.id, true, nullptr);
        compare.show(); settle(20); compare.close();
        check(store.save(widget.canvas()), "deleted-group canvas saves after delete");
        const QString out = sandbox.filePath(QStringLiteral("deleted-group-export"));
        QDir().mkpath(out);
        check(exportCanvas(widget.canvas(), store.canvasDirectory(work.id),
                           store.curatedDirectory(work.id), out, &error),
              "retained alternative exports even after its live group is deleted");
        QFile exportedFile(out + QStringLiteral("/work.json"));
        exportedFile.open(QIODevice::ReadOnly);
        const QJsonObject exported = QJsonDocument::fromJson(exportedFile.readAll()).object();
        const QJsonArray alts = exported.value(QStringLiteral("alternatives")).toArray();
        check(alts.size() == 1
                  && alts.first().toObject().value(QStringLiteral("payload")).toObject()
                         .value(QStringLiteral("objects")).toArray().size() == 2,
              "exported alternative payload stays self-contained after group deletion");
    }

    {
        const QString imagePath = sandbox.filePath(QStringLiteral("identity-source.png"));
        QImage img(64, 48, QImage::Format_RGB32);
        img.fill(QColor(20, 120, 80));
        check(img.save(imagePath), "identity source image writes");
        CanvasStore store;
        CanvasWork work = store.createCanvas();
        const QString copy = store.importSource(work.id, imagePath);
        check(!copy.isEmpty(), "identity source copy imports");
        check(store.save(work), "identity canvas saves");
        CanvasWidget widget;
        widget.resize(900, 600); widget.show(); settle(20);
        widget.setCanvasStore(&store); widget.setCanvas(work);
        check(widget.addSourceObject(copy), "source object added with identity");
        const CanvasObject sourceObject = widget.selectedObject();
        check(sourceObject.sourceSha256.size() == 32
                  && widget.canvas().sourceHashes.value(copy) == sourceObject.sourceSha256
                  && sourceObject.sourceId == store.sourceLibraryId(sourceObject.sourceSha256)
                  && !sourceObject.sourceRevision.isEmpty()
                  && sourceObject.sourceRevision
                         == QString::fromLatin1(sourceObject.sourceSha256.toHex()),
              "source object carries private-copy hash, library identity and revision");
        check(store.save(widget.canvas()), "identity canvas persists");
        const QString persistedPath = QDir(store.canvasesDirectory())
            .filePath(work.id + QStringLiteral(".json"));
        QFile persisted(persistedPath);
        persisted.open(QIODevice::ReadOnly);
        const QJsonObject persistedJson = QJsonDocument::fromJson(persisted.readAll()).object();
        check(persistedJson.value(QStringLiteral("source_hashes")).toObject()
                  .value(copy).toString().size() == 64,
              "source identity is persisted in the canvas source manifest");
        QStringList problems;
        check(store.verifySourceManifest(widget.canvas(), &problems) && problems.isEmpty(),
              "unchanged source verifies against its manifest");
        const QString out = sandbox.filePath(QStringLiteral("identity-export"));
        QDir().mkpath(out);
        QString exportError;
        check(exportCanvas(widget.canvas(), store.canvasDirectory(work.id),
                           store.curatedDirectory(work.id), out, &exportError),
              "verified source canvas exports");

        const QByteArray originalBytes = AnchorResolver::fileSha256(copy);
        const QDateTime originalMtime = QFileInfo(copy).lastModified();
        QFile::setPermissions(copy, QFile::permissions(copy) | QFileDevice::WriteOwner);
        QFile changed(copy);
        changed.open(QIODevice::ReadOnly);
        const QByteArray sameSizePayload = changed.readAll();
        changed.close();
        QByteArray replacement = sameSizePayload;
        replacement[0] = replacement[0] == '\x01' ? '\x02' : '\x01';
        changed.open(QIODevice::WriteOnly | QIODevice::Truncate);
        changed.write(replacement);
        changed.close();
        QFile timeSetter(copy);
        timeSetter.open(QIODevice::ReadWrite);
        timeSetter.setFileTime(originalMtime, QFileDevice::FileModificationTime);
        timeSetter.close();
        QFileInfo afterSpoof(copy);
        check(afterSpoof.size() == sameSizePayload.size()
                  && afterSpoof.lastModified().toMSecsSinceEpoch()
                         == originalMtime.toMSecsSinceEpoch(),
              "spoofed source keeps size and mtime metadata");
        problems.clear();
        check(!store.verifySourceManifest(widget.canvas(), &problems)
                  && problems.join(QStringLiteral(" ")).contains(QStringLiteral("changed")),
              "replaced source bytes fail verification even with unchanged size+mtime cache key");
        widget.refreshSourceVerification();
        check(!widget.sourceProblems().isEmpty()
                  && widget.sourceProblems().join(QStringLiteral(" ")).contains(QStringLiteral("changed")),
              "failed source verification surfaces inside the Canvas widget");
        exportError.clear();
        check(!exportCanvas(widget.canvas(), store.canvasDirectory(work.id),
                            store.curatedDirectory(work.id), out, &exportError)
                  && exportError.contains(QStringLiteral("changed")),
              "export fails loudly naming changed source bytes");
        // Restore the genuine bytes for later tests.
        changed.open(QIODevice::WriteOnly | QIODevice::Truncate);
        changed.write(sameSizePayload);
        changed.close();
        timeSetter.open(QIODevice::ReadWrite);
        timeSetter.setFileTime(originalMtime, QFileDevice::FileModificationTime);
        timeSetter.close();
        widget.refreshSourceVerification();
        problems.clear();
        check(store.verifySourceManifest(widget.canvas(), &problems) && problems.isEmpty()
                  && widget.sourceProblems().isEmpty(),
              "restoring genuine bytes clears source verification failure");
        QFile::remove(copy);
        problems.clear();
        check(!store.verifySourceManifest(widget.canvas(), &problems)
                  && problems.join(QStringLiteral(" ")).contains(QStringLiteral("missing")),
              "missing source file fails identity verification");
        exportError.clear();
        check(!exportCanvas(widget.canvas(), store.canvasDirectory(work.id),
                            store.curatedDirectory(work.id), out, &exportError)
                  && exportError.contains(QStringLiteral("missing")),
              "export fails loudly on a missing source");

        const QString badPdf = sandbox.filePath(QStringLiteral("broken.pdf"));
        QFile bad(badPdf);
        bad.open(QIODevice::WriteOnly);
        bad.write("not actually a PDF");
        bad.close();
        const QString badCopy = store.importSource(work.id, badPdf);
        CanvasObject badObject;
        badObject.id = QStringLiteral("bad-pdf");
        badObject.kind = QStringLiteral("source");
        badObject.sourcePath = badCopy;
        badObject.sourceSha256 = AnchorResolver::fileSha256(badCopy);
        CanvasWork badWork = widget.canvas();
        badWork.objects = {badObject};
        badWork.groups.clear();
        badWork.links.clear();
        badWork.sources = {badCopy};
        badWork.sourceHashes = {{badCopy, badObject.sourceSha256}};
        store.ensureSourceHashes(badWork);
        exportError.clear();
        check(!exportCanvas(badWork, store.canvasDirectory(work.id),
                            store.curatedDirectory(work.id), out, &exportError)
                  && exportError.contains(QStringLiteral("PDF")),
              "export fails loudly on an unreadable PDF source");
    }

    {
        CanvasStore store;
        CanvasWork work = store.createCanvas();
        CanvasObject shape;
        shape.id = QStringLiteral("route-object");
        shape.kind = QStringLiteral("shape");
        shape.shape = QStringLiteral("rect");
        shape.x = 100; shape.y = 100; shape.w = 200; shape.h = 140;
        work.objects = {shape};
        check(store.save(work), "route canvas saves");
        CanvasWidget widget;
        widget.resize(900, 600); widget.show(); settle(20);
        widget.setCanvasStore(&store);
        widget.setCanvas(work);
        widget.selectObjects({shape.id});
        widget.addView();
        check(widget.views().size() == 1, "route view captured");
        const CanvasView intent = widget.views().first();
        check(intent.fit == QStringLiteral("frame") && !intent.frame.isEmpty()
                  && intent.targetIds.contains(shape.id) && !intent.sceneSignature.isEmpty()
                  && !intent.stale,
              "new view stores intended framing, targets and signature");
        CanvasObject edited = widget.canvas().objects.first();
        edited.x = -50; edited.w = 200;
        widget.updateSelectedObject(edited);
        check(qFuzzyCompare(widget.canvas().objects.first().x, 0.0),
              "object placement is clamped to the 1080 sheet left edge");
        edited = widget.canvas().objects.first();
        edited.x = 1000; edited.w = 200;
        widget.updateSelectedObject(edited);
        check(qFuzzyCompare(widget.canvas().objects.first().x, 880.0),
              "object placement is clamped to the 1080 sheet right edge");
        edited = widget.canvas().objects.first();
        edited.x = 40; edited.w = 200; edited.h = 140;
        widget.updateSelectedObject(edited);
        check(widget.views().first().stale,
              "moving a targeted object marks the route view stale");
        const QString staleOut = sandbox.filePath(QStringLiteral("stale-export"));
        QDir().mkpath(staleOut);
        QString error;
        check(!exportCanvas(widget.canvas(), store.canvasDirectory(work.id),
                            store.curatedDirectory(work.id), staleOut, &error)
                  && error.contains(QStringLiteral("stale")),
              "stale route view blocks export instead of silently rerouting");
        check(widget.reframeView(0) && !widget.views().first().stale,
              "reframing clears stale state with a new intent signature");
        CanvasObject recolored = widget.canvas().objects.first();
        recolored.fill = QStringLiteral("#ff5500");
        widget.updateSelectedObject(recolored);
        check(widget.views().first().stale
                  && widget.views().first().sceneChanged
                  && !widget.views().first().frameBroken,
              "content change marks scene changed while retaining the camera frame");
        error.clear();
        check(!exportCanvas(widget.canvas(), store.canvasDirectory(work.id),
                            store.curatedDirectory(work.id), staleOut, &error)
                  && error.contains(QStringLiteral("acknowledgement")),
              "scene content change requires author acknowledgement before export");
        check(widget.acknowledgeViewScene(0)
                  && !widget.views().first().stale
                  && !widget.views().first().sceneChanged,
              "acknowledging content changes keeps the camera and clears the scene warning");
        recolored = widget.canvas().objects.first();
        recolored.x = 55;
        widget.updateSelectedObject(recolored);
        check(widget.views().first().frameBroken,
              "moving a targeted object marks a broken frame");
        widget.reframeView(0);

        CanvasWidget portrait;
        portrait.resize(600, 900); portrait.show(); settle(20);
        portrait.setCanvas(widget.canvas());
        portrait.setMode(CanvasWidget::Mode::Read);
        portrait.goToView(0, false);
        const QRectF frame = portrait.views().first().frame;
        const QPointF topLeft = portrait.worldToViewport(frame.topLeft());
        const QPointF bottomRight = portrait.worldToViewport(frame.bottomRight());
        check(topLeft.x() >= -1.0 && topLeft.y() >= -1.0
                  && bottomRight.x() <= portrait.width() + 1.0
                  && bottomRight.y() <= portrait.height() + 1.0,
              "route frame remains contained across viewport aspect ratios");

        CanvasWork visualWork = store.createCanvas();
        CanvasObject visual;
        visual.id = QStringLiteral("export-visual");
        visual.kind = QStringLiteral("visual");
        visual.visualKind = QStringLiteral("timeline");
        visual.x = 20; visual.y = 20; visual.w = 400; visual.h = 200;
        visual.data = QJsonObject{{QStringLiteral("events"), QJsonArray{
            QJsonObject{{QStringLiteral("at"), 10}, {QStringLiteral("label"), QStringLiteral("A")}},
            QJsonObject{{QStringLiteral("at"), 30}, {QStringLiteral("label"), QStringLiteral("B")}}}}};
        visualWork.objects = {visual};
        check(store.save(visualWork), "visual export work saves");
        const QString visualOut = sandbox.filePath(QStringLiteral("visual-export"));
        QDir().mkpath(visualOut);
        check(exportCanvas(visualWork, store.canvasDirectory(visualWork.id),
                           store.curatedDirectory(visualWork.id), visualOut, &error),
              "visual work exports");
        QFile vf(visualOut + QStringLiteral("/work.json"));
        vf.open(QIODevice::ReadOnly);
        const QJsonObject vdoc = QJsonDocument::fromJson(vf.readAll()).object();
        const QJsonObject vobj = vdoc.value(QStringLiteral("work")).toObject()
            .value(QStringLiteral("objects")).toArray().first().toObject();
        check(vobj.contains(QStringLiteral("visual_display"))
                  && !vobj.value(QStringLiteral("visual_display")).toObject()
                         .value(QStringLiteral("items")).toArray().isEmpty(),
              "Canvas export attaches the shared visual display list");
        QFile jsFile(QStringLiteral(MYELIN_SOURCE_DIR) + QStringLiteral("/resources/canvas_reader.js"));
        jsFile.open(QIODevice::ReadOnly);
        const QString js = QString::fromUtf8(jsFile.readAll());
        check(js.contains(QStringLiteral("openSourceExcursion"))
                  && js.contains(QStringLiteral("activateLinkForObject"))
                  && js.contains(QStringLiteral("prevRouteView"))
                  && js.contains(QStringLiteral("visual_display")),
              "web reader wires Source excursion, link reveal, touch route and display list");
    }

    // Evidence identity: associations stay loose; region and note-anchor
    // locators are bound to the Source-library identity + immutable revision,
    // verified independently from the camera reveal, and block export when
    // unresolvable.
    {
        CanvasStore store;
        CanvasWork work = store.createCanvas();
        const QString textSourcePath = sandbox.filePath(QStringLiteral("evidence-source.txt"));
        QFile evidenceSourceFile(textSourcePath);
        evidenceSourceFile.open(QIODevice::WriteOnly);
        evidenceSourceFile.write("Alpha establish Beta.\n");
        evidenceSourceFile.close();
        const QString copy = store.importSource(work.id, textSourcePath);
        CanvasObject claim;
        claim.id = QStringLiteral("claim"); claim.kind = QStringLiteral("text");
        claim.x = 80; claim.y = 80; claim.w = 260; claim.h = 80;
        claim.text = QStringLiteral("The figure establishes the effect.");
        CanvasObject source;
        source.id = QStringLiteral("observation"); source.kind = QStringLiteral("source");
        source.sourcePath = copy; source.x = 500; source.y = 80; source.w = 200; source.h = 150;
        work.objects = {claim, source};
        check(store.save(work), "evidence canvas saves");
        CanvasWidget widget;
        widget.resize(1000, 700); widget.show(); settle(20);
        widget.setCanvasStore(&store); widget.setCanvas(work);
        const CanvasObject sourceNow = widget.canvas().objects.at(1);
        check(sourceNow.sourceId == store.sourceLibraryId(sourceNow.sourceSha256)
                  && sourceNow.sourceRevision
                         == QString::fromLatin1(sourceNow.sourceSha256.toHex()),
              "evidence canvas source carries library identity and revision");

        CanvasLink association;
        association.fromId = claim.id; association.toId = source.id;
        association.label = QStringLiteral("relates");
        association.evidenceKind = QStringLiteral("association");
        check(widget.addCanvasLink(association), "association link added");
        CanvasLink regionLink;
        regionLink.fromId = claim.id; regionLink.toId = source.id;
        regionLink.label = QStringLiteral("visible region");
        regionLink.evidenceKind = QStringLiteral("region");
        regionLink.evidenceSourceId = sourceNow.sourceId;
        regionLink.evidenceRevision = sourceNow.sourceRevision;
        regionLink.evidencePage = 0;
        regionLink.evidenceRegion = QRectF(5, 6, 40, 30);
        check(widget.addCanvasLink(regionLink), "visual-region evidence link added");
        CanvasLink anchorLink;
        anchorLink.fromId = claim.id; anchorLink.toId = source.id;
        anchorLink.label = QStringLiteral("quote");
        anchorLink.evidenceKind = QStringLiteral("anchor");
        anchorLink.evidenceNoteId = QStringLiteral("note-evidence");
        anchorLink.evidenceAnchorId = QStringLiteral("anchor-evidence");
        anchorLink.evidenceSourceId = sourceNow.sourceId;
        anchorLink.evidenceRevision = sourceNow.sourceRevision;
        anchorLink.evidencePage = 0;
        check(widget.addCanvasLink(anchorLink), "note-anchor evidence link added");
        const CanvasWork linked = widget.canvas();
        check(linked.links.size() == 3, "three links recorded");

        const CanvasCuration::EvidenceVerification loose =
            CanvasValidation::verifyEvidence(linked, linked.links.at(0));
        const CanvasCuration::EvidenceVerification region =
            CanvasValidation::verifyEvidence(linked, linked.links.at(1));
        const CanvasCuration::EvidenceVerification anchorUnexplained =
            CanvasValidation::verifyEvidence(linked, linked.links.at(2));
        check(loose.ok && !loose.verified
                  && region.ok && region.verified && region.page == 0
                  && !anchorUnexplained.ok,
              "association is loose; region verifies; anchor needs a resolver");

        Anchor resolvedAnchor;
        resolvedAnchor.id = QStringLiteral("anchor-evidence");
        resolvedAnchor.text = QStringLiteral("establish");
        resolvedAnchor.sourceSha256 = sourceNow.sourceSha256;
        resolvedAnchor.page = 0;
        resolvedAnchor.start = 6; resolvedAnchor.end = 15;
        const CanvasCuration::AnchorLookup lookup =
            [&resolvedAnchor](const QString &noteId, const QString &anchorId, Anchor *out) {
                if (noteId != QLatin1String("note-evidence")
                    || anchorId != QLatin1String("anchor-evidence")) return false;
                if (out) *out = resolvedAnchor;
                return true;
            };
        const CanvasCuration::EvidenceVerification anchorVerified =
            CanvasValidation::verifyEvidence(linked, linked.links.at(2), lookup);
        check(anchorVerified.ok && anchorVerified.verified
                  && anchorVerified.quote == QStringLiteral("establish")
                  && anchorVerified.start == 6 && anchorVerified.end == 15
                  && anchorVerified.sourceId == sourceNow.sourceId
                  && anchorVerified.revision == sourceNow.sourceRevision,
              "note anchor resolves and verifies exact characters against the placed revision");
        Anchor corruptAnchor = resolvedAnchor;
        corruptAnchor.start = 5; corruptAnchor.end = 14; // slice is " establish", not the quote
        const CanvasCuration::AnchorLookup corruptLookup =
            [&corruptAnchor](const QString &, const QString &, Anchor *out) {
                if (out) *out = corruptAnchor;
                return true;
            };
        check(!CanvasValidation::verifyEvidence(linked, linked.links.at(2), corruptLookup).ok,
              "corrupt anchor offsets are rejected even with matching hash and lookup");

        // Round-trip preserves evidence locators; incomplete anchor degrades
        // to association rather than masquerading as verified support.
        const CanvasLink regionBack = CanvasLink::fromJson(linked.links.at(1).toJson());
        check(regionBack.evidenceKind == QStringLiteral("region")
                  && regionBack.evidencePage == 0
                  && regionBack.evidenceRegion == QRectF(5, 6, 40, 30)
                  && regionBack.evidenceSourceId == sourceNow.sourceId
                  && regionBack.evidenceRevision == sourceNow.sourceRevision,
              "evidence locator round-trips");
        QJsonObject brokenAnchor = linked.links.at(2).toJson();
        brokenAnchor.remove(QStringLiteral("evidence_note_id"));
        check(CanvasLink::fromJson(brokenAnchor).evidenceKind == QStringLiteral("association"),
              "incomplete anchor identity never remains verified evidence");

        // Source-library continuity: a known SourceInfo.id becomes the
        // library source identity; identical revisions dedupe to one private
        // copy and same identity across another canvas.
        {
            const QString sameCopy = store.importSource(work.id, textSourcePath);
            check(sameCopy == copy, "importing the same revision into one canvas dedupes the copy");
            CanvasWork knownWork = store.createCanvas();
            const QString knownCopy = store.importSource(knownWork.id, textSourcePath);
            SourceInfo info;
            info.kind = QStringLiteral("doi");
            info.id = QStringLiteral("10.1234/evidence");
            CanvasWidget knownWidget;
            knownWidget.resize(800, 600); knownWidget.show(); settle(10);
            knownWidget.setCanvasStore(&store); knownWidget.setCanvas(knownWork);
            check(knownWidget.addSourceObject(knownCopy, info), "known SourceInfo source added");
            const CanvasObject knownSource = knownWidget.selectedObject();
            check(knownSource.sourceId == info.id && knownSource.sourceKind == info.kind
                      && knownSource.sourceRevision
                             == QString::fromLatin1(knownSource.sourceSha256.toHex()),
                  "known SourceInfo identity is preserved on the Canvas source");
            CanvasWidget otherWidget;
            otherWidget.resize(800, 600); otherWidget.show(); settle(10);
            otherWidget.setCanvasStore(&store);
            otherWidget.setCanvas(store.createCanvas());
            const QString otherCopy = store.importSource(otherWidget.canvas().id, textSourcePath);
            check(otherWidget.addSourceObject(otherCopy), "second copy added without explicit info");
            check(otherWidget.selectedObject().sourceId == info.id,
                  "revision-hash registry binds subsequent copies to the known SourceInfo identity");
        }
        check(store.save(widget.canvas()), "evidence canvas persists");
        const QString out = sandbox.filePath(QStringLiteral("evidence-export"));
        QDir().mkpath(out);
        QString error;
        check(!exportCanvas(widget.canvas(), store.canvasDirectory(work.id),
                            store.curatedDirectory(work.id), out, &error)
                  && error.contains(QStringLiteral("anchor-evidence")),
              "export blocks unresolved note-anchor evidence");
        check(exportCanvas(widget.canvas(), store.canvasDirectory(work.id),
                           store.curatedDirectory(work.id), out, &error, lookup),
              "export accepts verified anchor/region evidence");
        QFile workFile(out + QStringLiteral("/work.json"));
        workFile.open(QIODevice::ReadOnly);
        const QJsonObject exported = QJsonDocument::fromJson(workFile.readAll()).object();
        const QJsonArray exportedLinks = exported.value(QStringLiteral("work")).toObject()
            .value(QStringLiteral("links")).toArray();
        bool foundAnchorVerified = false, foundAssociationLoose = false;
        for (const QJsonValue &v : exportedLinks) {
            const QJsonObject l = v.toObject();
            if (l.value(QStringLiteral("evidence")).toString() == QLatin1String("anchor")
                && l.value(QStringLiteral("evidence_verified")).toBool()
                && l.value(QStringLiteral("evidence_quote")).toString() == QStringLiteral("establish")) {
                foundAnchorVerified = true;
            }
            if (l.value(QStringLiteral("evidence")).isUndefined()
                && !l.value(QStringLiteral("evidence_verified")).toBool()
                && l.value(QStringLiteral("evidence_status")).toString()
                       == QLatin1String("association")) {
                foundAssociationLoose = true;
            }
        }
        check(foundAnchorVerified && foundAssociationLoose,
              "export marks verified anchor evidence and loose associations distinctly");
        bool resolvedLocatorExported = false;
        for (const QJsonValue &v : exportedLinks) {
            const QJsonObject l = v.toObject();
            const QJsonObject resolved = l.value(QStringLiteral("evidence_resolved")).toObject();
            if (l.value(QStringLiteral("evidence")).toString() == QLatin1String("anchor")
                && resolved.value(QStringLiteral("start")).toInt() == 6
                && resolved.value(QStringLiteral("end")).toInt() == 15
                && resolved.value(QStringLiteral("text")).toString() == QStringLiteral("establish")
                && resolved.value(QStringLiteral("page")).toInt() == 0
                && resolved.value(QStringLiteral("note_id")).toString() == QStringLiteral("note-evidence")
                && resolved.value(QStringLiteral("anchor_id")).toString() == QStringLiteral("anchor-evidence")) {
                resolvedLocatorExported = true;
            }
        }
        check(resolvedLocatorExported, "export carries the resolved exact anchor locator");
    }

    // Source continuity: a placed non-image Source opens the real Source
    // surface (selection, search, marks, Liquid, history) at the same path,
    // rather than a dead image viewer.
    {
        const QString txt = sandbox.filePath(QStringLiteral("excursion-source.txt"));
        QFile file(txt);
        file.open(QIODevice::WriteOnly);
        file.write("Alpha evidence sentence.\n\nBeta continuation.\n");
        file.close();
        SourceExcursionDialog dialog(txt, QImage(), QSizeF(), QRectF(), 0, nullptr);
        dialog.show();
        settle(20);
        check(dialog.findChild<SourcePane *>() != nullptr,
              "Source excursion reuses the real SourcePane for native readings");
        dialog.close();
    }

    // Starting the app again indexes nothing: every source is already done.
    {
        int indexed = 0;
        int ocrFinished = 0;
        int sources = 0;
        for (int launch = 0; launch < 2; ++launch) {
            MainWindow window;
            auto *index = window.findChild<SearchIndex *>();
            auto *ocr = window.findChild<OcrIndex *>();
            auto *documents = window.findChild<DocumentStore *>();
            check(index && ocr && documents, "MainWindow exposes its indexers");
            if (!index || !ocr || !documents) break;
            indexed = ocrFinished = 0;
            sources = 0;
            QSet<QString> paths;
            for (const SourceDocument &document : documents->documents()) {
                if (Ocr::usesOcr(document.path) && QFile::exists(document.path)) paths.insert(document.path);
            }
            sources = int(paths.size());
            QObject::connect(index, &SearchIndex::sourceFinished, [&](const QString &) { ++indexed; });
            QObject::connect(ocr, &OcrIndex::finished, [&](const QString &path, const QByteArray &, bool) {
                if (paths.remove(path)) ++ocrFinished;
            });
            QElapsedTimer timer;
            timer.start();
            while (!paths.isEmpty() && timer.elapsed() < 60000) settle(20);
            index->flush();
            settle(100);
        }
        check(sources > 0 && ocrFinished == sources, "the second launch still checks every source");
        check(indexed == 0, "the second launch re-indexes no source");
    }

    std::printf("%s (%d failures)\n",
                failures ? "regression tests FAILED" : "regression tests ok", failures);
    return failures ? 1 : 0;
}
