#include "anchor.h"
#include "canvasstore.h"
#include "documentstore.h"
#include "exporter.h"
#include "note.h"
#include "markdowneditor.h"
#include "modelmanifest.h"
#include "paragraphrank.h"
#include "paragraphsplit.h"
#include "pdfiumlib.h"
#include "searchindex.h"
#include "sourceblock.h"
#include "sourcemark.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPageSize>
#include <QPainter>
#include <QHashSeed>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QPdfWriter>

#include <QApplication>
#include <QString>
#include <QTemporaryDir>

#include <sqlite3.h>
#include <QTextBlock>
#include <cstdio>

static int failures = 0;

static void check(bool condition, const char *what)
{
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir appData; // documents live under AppDataLocation
    qputenv("XDG_DATA_HOME", appData.path().toUtf8());
    QApplication app(argc, argv);

    // The package pin: a model with different bytes must never load.
    const ModelManifest &manifest = ModelManifest::load();
    check(manifest.valid(), "model manifest loads");
    check(manifest.filename == QStringLiteral("harrier-oss-v1-0.6B-Q4_K_M.gguf"),
          "model filename pinned");
    check(manifest.sizeBytes == 396705600, "model byte size pinned");
    check(manifest.sha256
              == QStringLiteral("90d684bf550ca2c50de9191f6d18c5d8b20d89dba78257478eb746e88c66ecb3"),
          "model SHA-256 pinned");
    check(manifest.embeddingDim == 1024, "embedding dimension pinned");
    check(manifest.queryPrefix.startsWith(QStringLiteral("Instruct: Given a web search query")),
          "model query prefix pinned");

    // Machine-specific development paths are opt-in; a shipped build only
    // searches the documented locations and PATH.
    {
        const QByteArray savedDevPaths = qgetenv("MYELIN_DEV_PATHS");
        qunsetenv("MYELIN_DEV_PATHS");
        bool devModel = false;
        for (const QString &path : ModelFiles::modelCandidates()) {
            if (path.contains(QStringLiteral("scifact-bench"))) devModel = true;
        }
        bool devServer = false;
        for (const QString &path : ModelFiles::serverCandidates()) {
            if (path.contains(QStringLiteral("work/llama.cpp"))
                || path.contains(QStringLiteral(".lmstudio"))) devServer = true;
        }
        check(!devModel && !devServer, "development model paths are off by default");
        qputenv("MYELIN_DEV_PATHS", "1");
        bool devModelOn = false;
        for (const QString &path : ModelFiles::modelCandidates()) {
            if (path.contains(QStringLiteral("scifact-bench"))) devModelOn = true;
        }
        bool devServerOn = false;
        for (const QString &path : ModelFiles::serverCandidates()) {
            if (path.contains(QStringLiteral("work/llama.cpp"))) devServerOn = true;
        }
        check(devModelOn && devServerOn, "development paths require MYELIN_DEV_PATHS");
        if (savedDevPaths.isNull()) qunsetenv("MYELIN_DEV_PATHS");
        else qputenv("MYELIN_DEV_PATHS", savedDevPaths);
    }

    // Paragraph ranges are exact slices of the page text, in order, with no
    // overlaps. This is what makes a hit highlightable and pinnable.
    const QString page = QStringLiteral(
        "Running header\n\n"
        "First paragraph. It has two sentences.\n\n\n"
        "Second paragraph starts here and continues with more words so that it "
        "is not treated as a heading fragment by the splitter. Another sentence "
        "closes it.\n\n"
        "Tiny\n\n"
        "Third paragraph, which should absorb the tiny heading above when the "
        "splitter merges fragments.\n");
    const auto paragraphs = ParagraphSplit::splitPage(page, 7);
    check(!paragraphs.isEmpty(), "split returns paragraphs");
    int previousEnd = 0;
    for (const PdfParagraph &p : paragraphs) {
        check(p.page == 7, "page number");
        check(p.start >= previousEnd, "paragraphs do not overlap");
        check(p.end > p.start, "non-empty range");
        check(page.mid(p.start, p.end - p.start) == p.text, "text is the exact slice");
        previousEnd = p.end;
    }

    // A very long run is split near a sentence boundary.
    QString longPage;
    for (int i = 0; i < 80; ++i) {
        longPage += QStringLiteral("Sentence number %1 has a few words in it. ").arg(i);
    }
    const auto longParagraphs = ParagraphSplit::splitPage(longPage, 2);
    check(longParagraphs.size() >= 2, "long page is split");
    for (const PdfParagraph &p : longParagraphs) {
        check(p.end - p.start <= 1600, "chunks stay bounded");
        check(longPage.mid(p.start, p.end - p.start) == p.text, "long slice exact");
    }

    const QString normalized = ParagraphSplit::normalizeForEmbedding(
        QStringLiteral("  re\u00ADsearch\nwith  U+FFFE inside  "));
    check(!normalized.contains(QChar(0x00AD)) && !normalized.contains(QChar(0xFFFE)),
          "hyphenation marks removed");
    check(normalized == QStringLiteral("research with  inside") || normalized.contains("research"),
          "normalisation removes line noise");

    // Ranking: cosine over normalised vectors, highest first.
    const float matrix[] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.8f, 0.6f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        -1.0f, 0.0f, 0.0f, 0.0f,
    };
    const float query[] = {1.0f, 0.0f, 0.0f, 0.0f};
    const auto ranked = rankVectors(matrix, 4, 4, query, 2);
    check(ranked.size() == 2, "top-k size");
    check(ranked.at(0).index == 0 && ranked.at(0).score > 0.999f, "best vector first");
    check(ranked.at(1).index == 1 && ranked.at(1).score > 0.79f, "second vector second");

    const QSet<int> allowed{1, 2};
    const auto filtered = rankVectors(matrix, 4, 4, query, 2, &allowed);
    check(filtered.size() == 2 && filtered.at(0).index == 1, "ranking honours the note filter");

    // Ctrl+K seeding and insertion use the same cursor.
    MarkdownEditor editor;
    editor.setMarkdownSource(QStringLiteral(
        "# Title\n\nThe quick brown fox jumps. Second sentence stays.\n"));
    QTextBlock block = editor.document()->firstBlock();
    while (block.isValid() && !block.text().contains(QStringLiteral("brown"))) {
        block = block.next();
    }
    QTextCursor cursor(block);
    cursor.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor, 10);
    editor.setTextCursor(cursor);
    const QString sentence = editor.sentenceAtCursor();
    check(sentence.startsWith(QStringLiteral("The quick brown fox")), "sentence seeded at cursor");
    editor.insertMarkdownAtCursor(QStringLiteral(" [X](anchor:1)"));
    const QString inserted = editor.markdownSource();
    check(inserted.contains(QStringLiteral(" [X](anchor:1)")), "citation link inserted");
    check(inserted.contains(QStringLiteral("Second sentence stays.")), "rest of note preserved");

    // Table rows are not sentences; fall back to the prose above.
    editor.setMarkdownSource(QStringLiteral(
        "# T\n\nA real prose sentence is here.\n\n| a | b |\n|---|---|\n| 1 | 2 |\n"));
    QTextBlock tableBlock = editor.document()->firstBlock();
    while (tableBlock.isValid() && !tableBlock.text().contains(QStringLiteral("1"))) {
        tableBlock = tableBlock.next();
    }
    editor.setTextCursor(QTextCursor(tableBlock));
    const QString fallback = editor.sentenceAtCursor();
    check(fallback.startsWith(QStringLiteral("A real prose sentence")),
          "table row falls back to prose");

    // Stable anchor IDs: numbered links are upgraded once, links scan by ID,
    // and pieces of one quote share an ID.
    {
        Note note;
        Anchor a1; a1.text = QStringLiteral("first quote");
        Anchor a2; a2.text = QStringLiteral("second quote");
        Anchor a3; a3.text = QStringLiteral("third quote");
        note.anchors = {a1, a2, a3};
        note.body = QStringLiteral("See [“first quote”](anchor:1) and [[anchor:3]] “third quote”.");
        check(Note::migrateToAnchorIds(note), "numbered links are upgraded");
        bool idsSet = true;
        for (const Anchor &a : note.anchors) idsSet = idsSet && a.id.size() == 6 && a.id.at(0).isLetter();
        check(idsSet && note.anchors[0].id != note.anchors[1].id && note.anchors[1].id != note.anchors[2].id,
              "every anchor gets its own ID");
        check(note.body.contains(QStringLiteral("](anchor:") + note.anchors[0].id + QLatin1Char(')'))
                  && note.body.contains(QStringLiteral("](anchor:") + note.anchors[2].id + QLatin1Char(')'))
                  && !note.body.contains(QStringLiteral("anchor:1)")) && !note.body.contains(QStringLiteral("[[anchor")),
              "links point at IDs");
        check(!Note::migrateToAnchorIds(note), "upgrade runs once");
        const QVector<bool> refs = Note::referencedAnchors(note.body, note.anchors);
        check(refs == QVector<bool>({true, false, true}), "referenced anchors found by ID");
        // A split keeps the ID: both pieces are referenced by the one link,
        // and the body is untouched.
        const QString body = note.body;
        Anchor pieceB = note.anchors[2];
        note.anchors.insert(3, pieceB);
        check(Note::referencedAnchors(note.body, note.anchors) == QVector<bool>({true, false, true, true})
                  && note.body == body
                  && Note::anchorIndices(note.anchors, pieceB.id) == QVector<int>({2, 3}),
              "pieces of one quote share the link");
        // Removing a quote shifts no other link.
        note.anchors.removeAt(1);
        check(Note::referencedAnchors(note.body, note.anchors) == QVector<bool>({true, true, true}),
              "removing an anchor shifts no link");
    }

    // Content-addressed block IDs and N-way anchor migration.
    const QByteArray docSha(32, '\x42');
    const QRectF box(10, 20, 300, 80);
    const QByteArray id1 = SourceBlockRules::makeTextId(docSha, 0, box,
                                                        QStringLiteral("A block of text."), 1);
    const QByteArray id1Again = SourceBlockRules::makeTextId(docSha, 0, box,
                                                             QStringLiteral("A block of text."), 1);
    const QByteArray id2 = SourceBlockRules::makeTextId(docSha, 0, box,
                                                        QStringLiteral("A block of text."), 2);
    check(id1 == id1Again, "block ID is deterministic");
    check(id1 != id2, "recipe version participates in block ID");

    Anchor old;
    old.text = QStringLiteral("ABCDEFGHIJ");
    old.page = 0;
    old.start = 100;
    old.end = 110;
    old.sourceSha256 = docSha;
    SourceBlock left;
    left.id = QByteArray(32, '\x01');
    left.recipe = QStringLiteral("text");
    left.page = 0;
    left.order = 0;
    left.text = QStringLiteral("prefix ABCDE");
    left.textStart = 93;
    left.textEnd = 105;
    left.box = box;
    SourceBlock right;
    right.id = QByteArray(32, '\x02');
    right.recipe = QStringLiteral("text");
    right.page = 0;
    right.order = 1;
    right.text = QStringLiteral("FGHIJ suffix");
    right.textStart = 105;
    right.textEnd = 117;
    right.box = box;
    const SourceBlockRules::AnchorMigration migration = SourceBlockRules::migrateAnchorToBlocks(
        old, {left, right});
    check(migration.ok, "anchor migrates across blocks");
    check(migration.children.size() == 2, "migration can produce N children");
    if (migration.children.size() == 2) {
        check(migration.children.at(0).text == QStringLiteral("ABCDE"), "first fragment exact");
        check(migration.children.at(1).text == QStringLiteral("FGHIJ"), "second fragment exact");
        check(migration.children.at(0).blockId == left.id, "first child points at left block");
        check(migration.children.at(1).blockId == right.id, "second child points at right block");
        check(migration.children.at(0).start == 100 && migration.children.at(1).end == 110,
              "children keep the anchor's page coordinates");
    }
    {
        // The quote occurs twice in one block: the copy at the anchor's
        // offsets is the one migrated, never the first match.
        SourceBlock twice = left;
        twice.text = QStringLiteral("the model and the model");
        twice.textStart = 200;
        twice.textEnd = 223;
        Anchor second = old;
        second.text = QStringLiteral("the model");
        second.start = 214;
        second.end = 223;
        const auto m = SourceBlockRules::migrateAnchorToBlocks(second, {twice});
        check(m.ok && m.children.size() == 1 && m.children.first().blockStart == 14,
              "repeated quote migrates to its own copy");
        Anchor moved = second;
        moved.start = 207; // offsets now point at "and the m": not the quote
        moved.end = 216;
        check(!SourceBlockRules::migrateAnchorToBlocks(moved, {twice}).ok,
              "offsets that do not hold the quote do not migrate");
    }

    // Block store: same version is INSERT OR IGNORE; a version bump keeps
    // the old rows and switches the active set atomically.
    {
        QTemporaryDir dir;
        SourceBlockStore store(dir.filePath(QStringLiteral("blocks.sqlite")));
        QString storeError;
        check(store.open(&storeError), "block store opens");
        SourceBlock v3;
        v3.id = SourceBlockRules::makeTextId(docSha, 0, box, QStringLiteral("v3 block"), 3);
        v3.docSha256 = docSha;
        v3.recipe = QStringLiteral("text");
        v3.recipeVersion = 3;
        v3.page = 0;
        v3.box = box;
        v3.text = QStringLiteral("v3 block");
        v3.kind = QStringLiteral("paragraph");
        check(store.ingest(docSha, QStringLiteral("text"), 3, {v3}, &storeError),
              "ingest version 3");
        check(store.ingest(docSha, QStringLiteral("text"), 3, {v3}, &storeError),
              "re-ingest version 3");
        check(store.activeBlocks(docSha, QStringLiteral("text")).size() == 1,
              "same version does not duplicate");
        SourceBlock v4;
        v4.id = SourceBlockRules::makeTextId(docSha, 0, box, QStringLiteral("v4 block"), 4);
        v4.docSha256 = docSha;
        v4.recipe = QStringLiteral("text");
        v4.recipeVersion = 4;
        v4.page = 0;
        v4.box = box;
        v4.text = QStringLiteral("v4 block");
        v4.kind = QStringLiteral("paragraph");
        check(store.ingest(docSha, QStringLiteral("text"), 4, {v4}, &storeError),
              "ingest version 4");
        const auto active = store.activeBlocks(docSha, QStringLiteral("text"));
        check(active.size() == 1 && active.first().id == v4.id, "version bump switches active set");
        SourceBlock old;
        check(store.blockById(v3.id, &old), "old block remains readable");

        // Prune: superseded and unreferenced goes; referenced or active stays.
        SourceBlock v5 = v4;
        v5.id = SourceBlockRules::makeTextId(docSha, 0, box, QStringLiteral("v5 block"), 5);
        v5.recipeVersion = 5;
        v5.text = QStringLiteral("v5 block");
        check(store.ingest(docSha, QStringLiteral("text"), 5, {v5}, &storeError),
              "ingest version 5");
        check(store.pruneSuperseded({v4.id}, &storeError) == 1, "prune deletes one block");
        check(!store.blockById(v3.id, &old), "unreferenced superseded block is pruned");
        check(store.blockById(v4.id, &old), "anchored superseded block is kept");
        check(store.blockById(v5.id, &old), "active block is kept");
        check(store.activeIds(docSha) == QVector<QByteArray>{v5.id}, "activeIds lists the active set");
        check(store.pruneSuperseded({}, &storeError) == 1, "dropping the anchor frees its block");

        const QByteArray otherDocSha(32, 'Y');
        SourceBlock otherDoc = v5;
        otherDoc.docSha256 = otherDocSha;
        otherDoc.id = SourceBlockRules::makeTextId(otherDocSha, 0, box,
                                                   QStringLiteral("other doc block"), 5);
        otherDoc.text = QStringLiteral("other doc block");
        check(store.ingest(otherDocSha, QStringLiteral("text"), 5, {otherDoc}, &storeError),
              "second document ingests");
        int removedBlocks = 0;
        check(store.pruneDocumentsExcept({docSha}, &removedBlocks, &storeError)
                  && removedBlocks == 1
                  && store.activeBlocks(otherDocSha, QStringLiteral("text")).isEmpty()
                  && store.activeBlocks(docSha, QStringLiteral("text")).size() == 1,
              "orphan document blocks and rows are pruned");
        check(store.ingest(otherDocSha, QStringLiteral("text"), 5, {otherDoc}, &storeError)
                  && store.activeBlocks(otherDocSha, QStringLiteral("text")).size() == 1,
              "a pruned document can be ingested again");
    }

    // Tables that fill a page: three booktabs rules spanning most of the
    // page with rows of numbers between them come out as one visual block
    // (a crop), not dozens of number "paragraphs". Prose boxed by header and
    // footer rules stays text.
    {
        QTemporaryDir dir;
        auto ruledPage = [&](const QString &name, bool numbers) {
            const QString path = dir.filePath(name);
            QPdfWriter writer(path);
            writer.setPageSize(QPageSize(QPageSize::A4));
            writer.setResolution(72);
            QPainter p(&writer);
            p.setFont(QFont(QStringLiteral("DejaVu Sans"), 8));
            p.fillRect(QRectF(60, 60, 470, 0.8), Qt::black);  // top rule
            p.fillRect(QRectF(60, 90, 470, 0.5), Qt::black);  // mid rule
            p.fillRect(QRectF(60, 700, 470, 0.8), Qt::black); // bottom rule
            p.drawText(QPointF(64, 80), numbers ? QStringLiteral("Model Fluency Correct. Rec. Prec.")
                                                : QStringLiteral("Chapter Three"));
            for (int row = 0; row < 40; ++row) {
                const qreal y = 106 + row * 14;
                if (numbers) {
                    // One tight line per row, as LaTeX sets them: cells are
                    // not separate fragments.
                    QString line = QStringLiteral("Model-%1").arg(row);
                    for (int c = 0; c < 5; ++c) {
                        line += QStringLiteral("  %1.%2 (%3.%4)").arg(40 + row).arg(c).arg(row % 7).arg(c + 1);
                    }
                    p.drawText(QPointF(64, y), line);
                } else {
                    p.drawText(QPointF(64, y), QStringLiteral("The quick brown fox jumps over the lazy dog while the "
                                                              "river runs on past line %1 of this page.").arg(row));
                }
            }
            return path;
        };
        QString tableError;
        const QString tablePdf = ruledPage(QStringLiteral("table.pdf"), true);
        const QVector<SourceBlock> table = SourceBlockExtractor::extract(
            tablePdf, AnchorResolver::fileSha256(tablePdf), {}, &tableError);
        int visuals = 0, numberRows = 0;
        for (const SourceBlock &block : table) {
            if (block.recipe == QLatin1String("visual")) ++visuals;
            else if (block.text.contains(QStringLiteral(" ("))) ++numberRows;
        }
        check(visuals == 1 && numberRows == 0, "a full-page ruled table is one visual block");
        const QString prosePdf = ruledPage(QStringLiteral("prose.pdf"), false);
        const QVector<SourceBlock> prose = SourceBlockExtractor::extract(
            prosePdf, AnchorResolver::fileSha256(prosePdf), {}, &tableError);
        int proseVisuals = 0;
        for (const SourceBlock &block : prose) {
            if (block.recipe == QLatin1String("visual")) ++proseVisuals;
        }
        check(proseVisuals == 0, "prose boxed by rules stays text");
    }

    // Source marks are page-space annotations in their own store, keyed by
    // doc_sha; they never modify the PDF.
    {
        QTemporaryDir dir;
        SourceMarkStore marks(dir.filePath(QStringLiteral("marks.sqlite")));
        QString markError;
        check(marks.open(&markError), "source mark store opens");
        SourceMark mark;
        mark.id = QStringLiteral("mark-1");
        mark.docSha256 = docSha;
        mark.page = 2;
        mark.kind = SourceMarkKind::Box;
        mark.rect = QRectF(10, 20, 100, 60);
        mark.color = QColor(255, 120, 40);
        mark.width = 3.5;
        mark.created = mark.modified = QDateTime::currentDateTime();
        check(mark.isValid(), "source mark is valid");
        check(marks.replaceAll(docSha, {mark}, &markError), "source marks save");
        const QVector<SourceMark> loaded = marks.load(docSha);
        check(loaded.size() == 1 && loaded.first().kind == SourceMarkKind::Box
                  && qAbs(loaded.first().rect.width() - 100) < 0.01
                  && loaded.first().page == 2,
              "source marks round-trip");
        const QByteArray otherSha(32, 'Z');
        SourceMark other = mark;
        other.id = QStringLiteral("mark-2");
        other.docSha256 = otherSha;
        other.page = 0;
        check(marks.replaceAll(otherSha, {other}, &markError), "second document marks save");
        int removedMarks = 0;
        check(marks.pruneDocumentsExcept({docSha}, &removedMarks, &markError)
                  && removedMarks == 1 && marks.load(otherSha).isEmpty()
                  && marks.load(docSha).size() == 1,
              "orphan marks are pruned, live marks stay");
        check(marks.replaceAll(docSha, {}, &markError) && marks.load(docSha).isEmpty(),
              "source marks can be cleared");
    }

    // Block store schema 0 -> 1: the active set is exactly the latest
    // extraction ("live"). Golden v0 fixture holds a ghost: a whole-page scan
    // crop that the version-match rule kept active beside the OCR text.
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("v0.sqlite"));
        QFile fixture(QStringLiteral(MYELIN_SOURCE_DIR) + QStringLiteral("/tests/fixtures/sourceblocks_v0.sql"));
        check(fixture.open(QIODevice::ReadOnly), "v0 block store fixture is readable");
        {
            sqlite3 *db = nullptr;
            sqlite3_open(path.toUtf8().constData(), &db);
            check(sqlite3_exec(db, fixture.readAll().constData(), nullptr, nullptr, nullptr) == SQLITE_OK,
                  "v0 block store fixture loads");
            sqlite3_close(db);
        }
        const QByteArray sha(32, 'X');
        const QByteArray liveText(32, '\x01'), oldText(32, '\x02'), ghost(32, '\x03'), ocr(32, '\x04');
        SourceBlockStore store(path);
        QString storeError;
        check(store.open(&storeError), "v0 block store opens and migrates");
        check(store.schemaVersion() == SourceBlockStore::kSchemaVersion, "v0 store is at the current schema");
        QSet<QByteArray> live;
        for (const SourceBlock &block : store.activeAll(sha)) live.insert(block.id);
        check(live == QSet<QByteArray>({liveText, ghost, ocr}),
              "migration keeps exactly the rows the old rule showed");

        // Re-extraction (OCR arrived): the page is OCR text only now.
        SourceBlock text;
        check(store.blockById(liveText, &text), "live text row reads back");
        SourceBlock ocrBlock;
        check(store.blockById(ocr, &ocrBlock), "ocr row reads back");
        ocrBlock.order = 5;
        ocrBlock.kind = QStringLiteral("heading");
        const QVector<QPair<QString, quint32>> versions{
            {QStringLiteral("text"), 12}, {QStringLiteral("visual"), 7}, {QStringLiteral("ocr"), 1}};
        check(store.ingestAll(sha, {text, ocrBlock}, versions, &storeError), "re-extraction ingests");
        const QVector<SourceBlock> after = store.activeAll(sha);
        live.clear();
        for (const SourceBlock &block : after) live.insert(block.id);
        check(live == QSet<QByteArray>({liveText, ocr}),
              "a block the new extraction drops (same recipe version) stops being shown");
        bool reordered = false;
        for (const SourceBlock &block : after) {
            if (block.id == ocr) reordered = block.order == 5 && block.kind == QLatin1String("heading");
        }
        check(reordered, "a block extracted again takes its new order and kind");
        SourceBlock read;
        check(store.blockById(ghost, &read), "a dropped block stays readable for anchors");
        check(store.pruneSuperseded({ghost}, &storeError) == 1 && store.blockById(ghost, &read)
                  && !store.blockById(oldText, &read),
              "prune keeps referenced dropped blocks and deletes the rest");
        check(store.pruneSuperseded({}, &storeError) == 1 && !store.blockById(ghost, &read),
              "an unreferenced dropped block is pruned");

        // A file from a newer app is refused, never downgraded.
        {
            sqlite3 *db = nullptr;
            const QString newer = dir.filePath(QStringLiteral("newer.sqlite"));
            sqlite3_open(newer.toUtf8().constData(), &db);
            sqlite3_exec(db, "PRAGMA user_version = 99", nullptr, nullptr, nullptr);
            sqlite3_close(db);
            SourceBlockStore future(newer);
            check(!future.open(&storeError), "a newer block store schema is refused");
        }
        // Restart: reopening a migrated store is a no-op.
        SourceBlockStore again(path);
        check(again.open(&storeError) && again.activeAll(sha).size() == 2,
              "migrated store reopens with the same live set");
    }

    // PDF extraction, pdfplumber-style through pdfium: a two-column page with
    // a heading, three paragraphs per column, an image and its caption.
    {
        QTemporaryDir dir;
        const QString pdfPath = dir.filePath(QStringLiteral("columns.pdf"));
        {
            QPdfWriter writer(pdfPath);
            writer.setPageSize(QPageSize(QPageSize::A4));
            writer.setResolution(72);
            QPainter p(&writer);
            p.setFont(QFont(QStringLiteral("DejaVu Sans"), 16, QFont::Bold));
            p.drawText(QPointF(50, 60), QStringLiteral("1 Introduction"));
            p.setFont(QFont(QStringLiteral("DejaVu Sans"), 9));
            const QStringList words = QStringLiteral(
                "alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu").split(QLatin1Char(' '));
            for (int column = 0; column < 2; ++column) {
                qreal y = 100;
                for (int para = 0; para < 3; ++para) {
                    for (int line = 0; line < 4; ++line) {
                        QString text = QStringLiteral("C%1P%2L%3").arg(column).arg(para).arg(line);
                        for (int w = 0; w < 5; ++w) text += QLatin1Char(' ') + words.at((line + w + para) % words.size());
                        if (line == 3) text += QLatin1Char('.');
                        p.drawText(QPointF(50 + column * 260, y), text);
                        y += 12;
                    }
                    y += 14; // paragraph spacing
                }
            }
            QImage image(200, 120, QImage::Format_RGB32);
            image.fill(Qt::darkCyan);
            p.drawImage(QRectF(50, 420, 200, 120), image);
            p.drawText(QPointF(50, 560), QStringLiteral("Figure 1: A test figure."));
        }
        check(Pdfium::api() != nullptr, "pdfium loads (third_party/pdfium)");
        const QByteArray sha = AnchorResolver::fileSha256(pdfPath);
        QString extractError;
        // Different hash seeds, as in two app runs: hash iteration order must
        // never leak into what is extracted.
        QHashSeed::setDeterministicGlobalSeed();
        const QVector<SourceBlock> first = SourceBlockExtractor::extract(pdfPath, sha, {}, &extractError);
        QHashSeed::resetRandomGlobalSeed();
        const QVector<SourceBlock> second = SourceBlockExtractor::extract(pdfPath, sha, {}, &extractError);
        check(!first.isEmpty(), "PDF extraction returns blocks");
        bool sameIds = first.size() == second.size();
        for (int i = 0; sameIds && i < first.size(); ++i) sameIds = first.at(i).id == second.at(i).id;
        check(sameIds, "re-extraction mints the same block IDs");

        QPdfDocument qt;
        qt.load(pdfPath);
        const QString pageText = qt.getAllText(0).text();
        int paragraphs = 0;
        bool slicesExact = true;
        bool columnsSeparate = true;
        bool heading = false;
        int figureAt = -1;
        int captionAt = -1;
        for (int i = 0; i < first.size(); ++i) {
            const SourceBlock &block = first.at(i);
            if (block.recipe == QLatin1String("visual")) {
                figureAt = i;
                continue;
            }
            slicesExact = slicesExact && pageText.mid(block.textStart, block.textEnd - block.textStart) == block.text;
            if (block.kind == QLatin1String("heading") && block.text.contains(QStringLiteral("Introduction"))) heading = true;
            if (block.kind == QLatin1String("caption")) captionAt = i;
            if (block.text.startsWith(QLatin1Char('C')) && block.text.contains(QStringLiteral("L3"))) {
                ++paragraphs;
                columnsSeparate = columnsSeparate && block.box.width() < 250
                    && block.text.count(QStringLiteral("C0")) + block.text.count(QStringLiteral("C1")) == 4
                    && !(block.text.contains(QStringLiteral("C0")) && block.text.contains(QStringLiteral("C1")));
            }
        }
        check(slicesExact, "block text is the exact QtPdf page-text slice");
        check(paragraphs == 6, "three paragraphs per column, each its own block");
        check(columnsSeparate, "no paragraph spans both columns");
        check(heading, "larger bold line is a heading");
        check(figureAt >= 0, "image becomes a visual block");
        check(captionAt > figureAt && figureAt >= 0, "figure is placed before its caption");

        SourceBlockStore store(dir.filePath(QStringLiteral("blocks.sqlite")));
        check(store.open(), "store opens for ingest");
        const QVector<QPair<QString, quint32>> versions{
            {QStringLiteral("text"), SourceBlockRules::kTextRecipeVersion},
            {QStringLiteral("visual"), SourceBlockRules::kVisualRecipeVersion}};
        check(store.ingestAll(sha, first, versions), "ingest both recipes");
        check(store.ingestAll(sha, second, versions), "re-ingest is idempotent");
        check(store.isCurrent(sha), "document is current after ingest");
        check(store.activeAll(sha).size() == first.size(), "no duplicate rows after re-ingest");

        // Migration of pre-block anchors: assigned only when one active block
        // holds the span and its text there is exactly the quote.
        {
            const SourceBlock *para = nullptr;
            const SourceBlock *next = nullptr;
            for (const SourceBlock &block : first) {
                if (block.kind != QLatin1String("paragraph")) continue;
                if (!para) para = &block;
                else if (block.page == para->page) { next = &block; break; }
            }
            check(para && next, "migration test has two paragraphs on one page");
            if (para && next) {
                BlockAssignment a;
                a.docSha = sha;
                a.page = para->page;
                a.start = para->textStart + 4;
                a.end = para->textStart + 15;
                a.text = pageText.mid(a.start, a.end - a.start);
                check(store.assign(a) && a.blockId == para->id && a.blockStart == 4 && a.blockEnd == 15,
                      "pre-block anchor gets its block");
                BlockAssignment wrong = a;
                wrong.blockId.clear();
                wrong.text = QStringLiteral("not the quote");
                check(!store.assign(wrong) && wrong.blockId.isEmpty(), "different text gets no block");
                BlockAssignment across = a;
                across.blockId.clear();
                across.start = para->textEnd - 3;
                across.end = next->textStart + 3;
                across.text = pageText.mid(across.start, across.end - across.start);
                check(!store.assign(across), "span across two blocks gets no single block");
            }
        }

        // Export: a verified quote carries its block row, rectangles and a
        // highlighted crop; a quote that is not at its offsets carries none.
        {
            const SourceBlock *para = nullptr;
            for (const SourceBlock &block : first) {
                if (block.kind == QLatin1String("paragraph")) { para = &block; break; }
            }
            check(para != nullptr, "export test has a paragraph block");
            if (para) {
                const int start = para->textStart + 2;
                const int end = para->textStart + 22;
                Anchor good = AnchorResolver::make(pageText, 0, start, end, sha, pdfPath);
                good.blockId = para->id;
                good.blockStart = quint32(start - para->textStart);
                good.blockEnd = quint32(end - para->textStart);
                Anchor forged = good;
                forged.text = QStringLiteral("not the words there");
                Note note;
                note.title = QStringLiteral("Export test");
                note.documents = {pdfPath};
                good.id = QStringLiteral("agood1");
                forged.id = QStringLiteral("aforg2");
                note.anchors = {good, forged};
                note.body = Note::anchorLink(good.id, good.text) + QStringLiteral("\n\n")
                    + Note::anchorLink(forged.id, forged.text)
                    + QStringLiteral("\n\nA literal <script>alert(1)</script> block.\n");
                const QString out = dir.filePath(QStringLiteral("export"));
                QDir().mkpath(out);
                QString exportError;
                check(exportNote(note, out, dir.filePath(QStringLiteral("blocks.sqlite")), &exportError),
                      "export succeeds");
                QFile file(QDir(out).filePath(QStringLiteral("anchors.json")));
                file.open(QIODevice::ReadOnly);
                const QJsonArray rows = QJsonDocument::fromJson(file.readAll()).array();
                const QJsonObject g = rows.at(0).toObject();
                const QJsonObject f = rows.at(1).toObject();
                const QJsonObject block = g.value(QStringLiteral("block")).toObject();
                check(g.value(QStringLiteral("verified_at_export")).toBool(), "quote verified at export");
                check(block.value(QStringLiteral("text_start")).toInt() == para->textStart
                          && block.value(QStringLiteral("box")).toArray().size() == 4,
                      "export carries the block row with its box");
                check(!block.contains(QStringLiteral("text")), "block text is not exported");
                check(!g.value(QStringLiteral("quote_rects")).toArray().isEmpty(), "export carries quote rects");
                check(!g.contains(QStringLiteral("source_version")), "source_version is retired");
                const QImage crop(QDir(out).filePath(g.value(QStringLiteral("crop")).toString()));
                check(!crop.isNull() && crop.width() > 50, "bundled copy gets a highlighted crop");
                check(!f.value(QStringLiteral("verified_at_export")).toBool()
                          && !f.contains(QStringLiteral("block")) && !f.contains(QStringLiteral("quote_rects"))
                          && !f.contains(QStringLiteral("crop")),
                      "a quote not at its offsets exports no position");
                QFile pageFile(QDir(out).filePath(QStringLiteral("note.html")));
                pageFile.open(QIODevice::ReadOnly);
                const QString pageHtml = QString::fromUtf8(pageFile.readAll());
                check(!pageHtml.contains(QStringLiteral("<script>alert(1)")),
                      "raw HTML in a note is not executed on export");
                check(pageHtml.contains(QStringLiteral("&lt;script&gt;alert(1)")),
                      "raw HTML is escaped as text on export");
                check(pageHtml.contains(QStringLiteral("Content-Security-Policy")),
                      "exported reader carries a content security policy");
                if (qEnvironmentVariableIsSet("MYELIN_KEEP_EXPORT")) {
                    const QString keep = qEnvironmentVariable("MYELIN_KEEP_EXPORT");
                    QDir().mkpath(keep);
                    for (const QString &name : QDir(out).entryList(QDir::Files))
                        QFile::copy(QDir(out).filePath(name), QDir(keep).filePath(name));
                    for (const QString &sub : {QStringLiteral("sources"), QStringLiteral("quotes")}) {
                        QDir().mkpath(QDir(keep).filePath(sub));
                        for (const QString &name : QDir(QDir(out).filePath(sub)).entryList(QDir::Files))
                            QFile::copy(QDir(out).filePath(sub + QLatin1Char('/') + name),
                                        QDir(keep).filePath(sub + QLatin1Char('/') + name));
                    }
                }
            }
        }
    }

    // Documents are independent work, stored and reopened like notes.
    {
        const QString sourcePath = appData.filePath(QStringLiteral("paper.txt"));
        {
            QFile source(sourcePath);
            check(source.open(QIODevice::WriteOnly), "document test source is writable");
            source.write("A source document kept on its own.\n");
        }
        DocumentStore store;
        QString error;
        const SourceDocument document = store.createFromFile(sourcePath, &error);
        check(!document.id.isEmpty(), "a document is created independently of any note");
        check(document.title == QStringLiteral("paper"), "its title comes from the file");
        check(QFileInfo(document.path).absolutePath().startsWith(store.documentsDirectory()),
              "it keeps a private copy under documents/");
        QFile copy(document.path);
        check(copy.open(QIODevice::ReadOnly)
                  && copy.readAll() == QByteArray("A source document kept on its own.\n"),
              "the private copy holds the source bytes");

        DocumentStore reopened;
        const SourceDocument *loaded = reopened.document(document.id);
        check(loaded != nullptr && loaded->path == document.path
                  && loaded->title == document.title,
              "documents persist and reload without a note");

        // Corrupt and mismatched records are skipped (with a warning) without
        // hiding valid work.
        {
            const QDir documents(store.documentsDirectory());
            QFile corrupt(documents.filePath(QStringLiteral("corrupt.json")));
            check(corrupt.open(QIODevice::WriteOnly), "corrupt record is writable");
            corrupt.write("{not json");
            corrupt.close();
            QFile mismatched(documents.filePath(QStringLiteral("other-name.json")));
            check(mismatched.open(QIODevice::WriteOnly), "mismatched record is writable");
            mismatched.write("{\"id\":\"different-id\",\"title\":\"X\"}");
            mismatched.close();
            DocumentStore filtered;
            check(filtered.documents().size() == 1
                      && filtered.document(document.id) != nullptr,
                  "corrupt records do not hide valid documents");
        }

        check(store.remove(document.id), "a document can be removed");
        check(store.document(document.id) == nullptr
                  && !QFileInfo::exists(document.path),
              "removing a document removes its copy");

        error.clear();
        const SourceDocument missing = store.createFromFile(
            appData.filePath(QStringLiteral("missing.txt")), &error);
        check(missing.id.isEmpty() && !error.isEmpty(), "a missing file is refused");
    }

    // Text search uses the same visible-text loader as the reader/blocks:
    // HTML markup is not indexed and its content is searchable.
    {
        const QString htmlPath = appData.filePath(QStringLiteral("index-source.html"));
        QFile source(htmlPath);
        check(source.open(QIODevice::WriteOnly), "search test HTML is writable");
        source.write("<html><body><p>Visible alphauniqueword here.</p>"
                     "<p><strong>betauniqueword</strong> follows.</p></body></html>");
        source.close();
        SearchIndex index(appData.filePath(QStringLiteral("search-test.sqlite")));
        index.indexNote(QStringLiteral("note-1"), QStringLiteral("Search test"),
                        QStringLiteral("Body text."));
        index.indexSource(QStringLiteral("doc-1"), htmlPath);
        index.flush();
        const QVector<SearchIndex::Hit> hits =
            index.search(QStringLiteral("alphauniqueword"), 10);
        bool foundPage = false;
        for (const SearchIndex::Hit &hit : hits) {
            if (hit.kind == SearchIndex::Hit::Page && hit.path == htmlPath && hit.page == 0) {
                foundPage = true;
            }
        }
        check(foundPage, "HTML source is indexed by its visible text");
        check(index.search(QStringLiteral("strong"), 10).isEmpty(),
              "HTML markup is not indexed as text");
    }

    // Canvas works: a 1080-wide sheet with placed text/source objects and an
    // ordered list of camera views, persisted and removed with its sources.
    {
        const QString imagePath = appData.filePath(QStringLiteral("plate.png"));
        QImage plate(64, 48, QImage::Format_RGB32);
        plate.fill(Qt::darkCyan);
        check(plate.save(imagePath), "canvas test image is written");

        CanvasStore store;
        CanvasWork canvas = store.createCanvas();
        canvas.title = QStringLiteral("Illustration study");

        CanvasObject text;
        text.id = QStringLiteral("text-1");
        text.kind = QStringLiteral("text");
        text.x = 80;
        text.y = 120;
        text.w = 420;
        text.h = 90;
        text.text = QStringLiteral("The centred figure felt ceremonial rather than vulnerable.");
        text.fontSize = 32;
        text.bold = true;
        text.align = 1;
        canvas.objects.append(text);

        CanvasObject source;
        source.id = QStringLiteral("source-1");
        source.kind = QStringLiteral("source");
        source.x = 560;
        source.y = 60;
        source.w = 400;
        source.h = 300;
        source.sourcePath = store.importSource(canvas.id, imagePath);
        source.sourceRect = QRectF(4, 6, 32, 24);
        canvas.objects.append(source);

        CanvasView first;
        first.id = QStringLiteral("view-1");
        first.centerX = 540;
        first.centerY = 300;
        first.zoom = 1.0;
        CanvasView second;
        second.id = QStringLiteral("view-2");
        second.centerX = 540;
        second.centerY = 700;
        second.zoom = 1.6;
        canvas.views = {first, second};
        CanvasLink support;
        support.id = QStringLiteral("link-1");
        support.fromId = text.id;
        support.toId = source.id;
        support.label = QStringLiteral("supports");
        canvas.links = {support};

        check(!source.sourcePath.isEmpty()
                  && QFileInfo(source.sourcePath).absolutePath().startsWith(store.canvasesDirectory()),
              "a canvas owns a private source copy");
        check(store.save(canvas), "canvas saves");
        const CanvasWork *loaded = store.canvas(canvas.id);
        check(loaded && loaded->title == canvas.title && loaded->objects.size() == 2
                  && loaded->views.size() == 2 && loaded->views.at(1).zoom == 1.6
                  && loaded->objects.at(0).align == 1 && loaded->objects.at(0).bold
                  && loaded->objects.at(1).sourceRect == QRectF(4, 6, 32, 24)
                  && loaded->links.size() == 1
                  && loaded->links.first().fromId == text.id
                  && loaded->links.first().toId == source.id
                  && loaded->links.first().label == QStringLiteral("supports"),
              "canvas objects, views and support links round-trip");

        CanvasStore reopened;
        const CanvasWork *persisted = reopened.canvas(canvas.id);
        const QString canvasFolder = QDir(store.canvasesDirectory()).filePath(canvas.id);
        check(persisted && persisted->objects.size() == 2 && persisted->views.size() == 2,
              "canvas persists and reloads like a note/document");
        check(store.remove(canvas.id) && store.canvas(canvas.id) == nullptr
                  && !QFileInfo::exists(canvasFolder),
              "removing a canvas removes its JSON and private sources");
    }

    std::printf("%s (%d failures)\n", failures ? "semantic tests FAILED" : "semantic tests ok",
                failures);
    return failures ? 1 : 0;
}