// Regression guards for the internal module boundaries:
//  - content-addressed block IDs and extraction output are persisted data;
//  - the Markdown editor must round-trip source while rendering constructs;
//  - MainWindow must save notes/canvases on switch and close;
//  - background index workers must shut down promptly.
#include "anchor.h"
#include "canvasstore.h"
#include "canvaswidget.h"
#include "markdowneditor.h"
#include "mainwindow.h"
#include "paragraphindex.h"
#include "searchindex.h"
#include "sourceblock.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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
        } else {
            window.close();
        }
    }

    std::printf("%s (%d failures)\n",
                failures ? "regression tests FAILED" : "regression tests ok", failures);
    return failures ? 1 : 0;
}
