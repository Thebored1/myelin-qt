#pragma once

#include <QByteArray>
#include <QObject>
#include <QPair>
#include <QRectF>
#include <QString>
#include <QSet>
#include <QVector>

#include <functional>

#include "anchor.h"

class QThread;
class QPdfDocument;

// A content-addressed unit of a source document. Text blocks carry an exact
// page-local character range; visual blocks carry a crop fingerprint instead.
struct SourceBlock
{
    QByteArray id;          // 32-byte SHA-256
    QByteArray docSha256;
    QString recipe;         // "text" | "ocr" | "visual"
    quint32 recipeVersion = 1;
    int page = 0;
    QRectF box;             // PDF points; drawing/layout only
    int textStart = 0;      // page-local; -1 for visual blocks
    int textEnd = 0;
    QString text;           // exact extracted text (text blocks)
    int order = 0;
    QString kind;           // heading | paragraph | list | listing | caption | visual
    QByteArray visualFingerprint;
    // Block-relative offsets where a space is shown before the character
    // although the page text has none (QtPdf drops the spaces between
    // monospace glyphs that pdfium sees). Display only: offsets, anchors and
    // the block ID use the exact text.
    QVector<int> displaySpaces;

    QString idHex() const { return QString::fromLatin1(id.toHex()); }
};

// pdfium character index -> QtPdf character index for one page (identity
// when both read the page alike). Empty when they disagree on visible
// characters, in which case pdfium geometry must not be used for the page.
QVector<int> alignPdfText(const QString &pdfiumText, const QString &qtPdfText);
// A printed line that goes on at the same height, from a step back under the
// fraction it stopped at: "(p+1 over 2), consists of" is one sentence.
bool lineGoesOnAfterFraction(const QRectF &before, const QRectF &after, qreal bodySize);

namespace SourceBlockRules {

constexpr quint32 kTextRecipeVersion = 12;
constexpr quint32 kVisualRecipeVersion = 10; // 10: displayed formulas of native pages
constexpr quint32 kOcrRecipeVersion = 4; // 4: tighter formula/table crop padding

inline bool isTextRecipe(const QString &recipe)
{
    return recipe == QLatin1String("text") || recipe == QLatin1String("ocr");
}

QString normalizeForId(const QString &text);
QByteArray makeTextId(const QByteArray &docSha, int page, const QRectF &box,
                      const QString &text, quint32 version);
QByteArray makeOcrId(const QByteArray &docSha, int page, const QRectF &box,
                     const QString &text, quint32 version);
QByteArray makeVisualId(const QByteArray &docSha, int page, const QRectF &box,
                        const QByteArray &fingerprint, quint32 version);

// Lazy anchor migration (same document bytes): cut the anchor's page span at
// active text-block boundaries, one child per block (N-way splits). Every
// child's block text must equal the quote's characters at that position;
// otherwise nothing migrates. Positional only: a quote that occurs twice is
// never matched to the wrong copy.
struct AnchorMigration
{
    bool ok = false;
    bool ambiguous = false;
    QVector<Anchor> children;
};

AnchorMigration migrateAnchorToBlocks(const Anchor &anchor,
                                      const QVector<SourceBlock> &activeBlocks);

} // namespace SourceBlockRules

// An anchor pinned before blocks existed, and (once found) the active text
// block whose characters at the anchor's page span are exactly its quote.
struct BlockAssignment
{
    QString noteId;
    int index = -1;           // position in the note's anchors
    QByteArray docSha;
    int page = 0;
    int start = 0;            // page-local
    int end = 0;
    QString text;             // the quote: the only proof of a position
    QByteArray blockId;       // filled when assigned
    int blockStart = -1;
    int blockEnd = -1;
};

class SourceBlockStore
{
public:
    explicit SourceBlockStore(const QString &databasePath);
    ~SourceBlockStore();

    // PRAGMA user_version of sourceblocks.sqlite; open() migrates older
    // files one pure step at a time and refuses newer ones.
    static constexpr int kSchemaVersion = 1;
    bool open(QString *error = nullptr);
    int schemaVersion() const;
    bool ensureDocument(const QByteArray &docSha, int pageCount);
    bool ingest(const QByteArray &docSha, const QString &recipe, quint32 version,
                const QVector<SourceBlock> &blocks, QString *error = nullptr);
    // Both recipes in one transaction (the normal ingest path).
    bool ingestAll(const QByteArray &docSha, const QVector<SourceBlock> &blocks,
                   const QVector<QPair<QString, quint32>> &versions, QString *error = nullptr,
                   bool ocrPending = false);
    bool hasActive(const QByteArray &docSha, const QString &recipe) const;
    // Active versions equal the current recipes and blocks exist.
    bool isCurrent(const QByteArray &docSha) const;
    // The live blocks (exactly the latest extraction's), in reading order.
    QVector<SourceBlock> activeAll(const QByteArray &docSha) const;
    QVector<SourceBlock> activeBlocks(const QByteArray &docSha, const QString &recipe) const;
    QVector<SourceBlock> blocksForPage(const QByteArray &docSha, const QString &recipe,
                                       int page) const;
    bool blockById(const QByteArray &blockId, SourceBlock *block) const;
    // IDs of the active text and visual blocks (no text read).
    QVector<QByteArray> activeIds(const QByteArray &docSha) const;
    // Fill blockId/blockStart/blockEnd when one active text block holds the
    // page span and its characters there equal the quote. False otherwise
    // (no blocks yet, span crosses blocks, or the text differs).
    bool assign(BlockAssignment &assignment) const;
    // Delete superseded blocks (not in their document's latest extraction)
    // that no anchor references. Old blocks an anchor still points at stay,
    // so lazy migration keeps working. Returns rows deleted, -1 on error.
    int pruneSuperseded(const QSet<QByteArray> &referenced, QString *error = nullptr);
    // Delete all blocks and the document row for documents not in `keep`.
    // Background garbage collection for removed notes/documents. Returns
    // deleted block rows or false with an error.
    bool pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed = nullptr,
                              QString *error = nullptr);
    // VACUUM when over a quarter of the file is free pages, then truncate
    // the WAL. Takes an exclusive lock: call only from a background thread.
    static void compact(struct sqlite3 *db);
    struct sqlite3 *handle() const { return m_db; }

private:
    bool migrate(QString *error);

    QString m_path;
    struct sqlite3 *m_db = nullptr;
};

class SourceBlockExtractor
{
public:
    // Parse a source once. Runs on a worker thread; QPdfDocument is created
    // there and never touches the GUI.
    static QVector<SourceBlock> extract(const QString &path, const QByteArray &docSha,
                                        const std::function<void(int, int)> &progress,
                                        QString *error, bool *ocrPending = nullptr);
    // The text of a non-PDF source exactly as the source view shows it:
    // HTML for .html/.epub (plain=false), CRLF-normalised text otherwise.
    // Null when unreadable. Views, blocks and anchors all use this.
    static QString sourceContent(const QString &path, bool *plain);
};

// Background parser/store: one worker thread, one SQLite connection. Requests
// are serial; the GUI only receives finished blocks.
class SourceBlockIndex : public QObject
{
    Q_OBJECT
public:
    explicit SourceBlockIndex(const QString &databasePath, QObject *parent = nullptr);
    ~SourceBlockIndex() override;

    void request(const QString &path, const QByteArray &docSha, bool force = false);
    // Queue SourceBlockStore::pruneSuperseded + compact on the worker.
    void prune(const QSet<QByteArray> &referencedBlockIds);
    // Background GC: delete blocks and marks for documents no longer reachable
    // from the current work. `keepDocs` carries anchor document hashes whose
    // source paths may have been retired; live paths are hashed on the worker.
    void pruneOrphanedContent(const QVector<QString> &liveSourcePaths,
                              const QVector<QByteArray> &keepDocs,
                              const QString &markDatabasePath);
    // Queue SourceBlockStore::assign for each; blocksAssigned reports the
    // ones that found their block.
    void assignBlocks(const QVector<BlockAssignment> &assignments);
    void flush();

signals:
    void blocksReady(const QString &path, const QByteArray &docSha,
                     const QVector<SourceBlock> &blocks);
    void failed(const QString &path, const QString &error);
    void progress(const QString &path, int page, int pages);
    void blocksAssigned(const QVector<BlockAssignment> &assigned);

private:
    class Worker;
    QThread *m_thread = nullptr;
    Worker *m_worker = nullptr;
};