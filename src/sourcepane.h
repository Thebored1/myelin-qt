#pragma once

#include <atomic>
#include <memory>

#include <QColor>
#include <QHash>
#include <QWidget>
#include <QVector>

#include <functional>

#include "anchor.h"
#include "sourceblock.h"

class LiquidView;
class SourceDock;
class QLabel;
class PdfSelectionView;
class QPdfDocument;
class QPushButton;
class QStackedWidget;
class QPlainTextEdit;
class QThread;
class QTextBrowser;
class QTextDocument;

class SourcePane : public QWidget
{
    Q_OBJECT

public:
    explicit SourcePane(QWidget *parent = nullptr);
    ~SourcePane() override;

    void setDocuments(const QVector<QString> &paths);
    // Switch to another note's sources: forget the previous note's view.
    // Attach a file: the note gets its own copy; the original is untouched.
    void addDocumentPath(const QString &path);
    // The "+ Source" menu, so it can also be opened from outside the pane.
    QMenu *addMenu() const { return m_addMenu; }
    void loadNoteDocuments(const QVector<QString> &paths, bool hasNote);
    QVector<QString> documents() const;
    int currentIndex() const;
    void jumpToPage(int page);
    void setSourcesExpanded(bool expanded);
    // Seed the per-document version counters from the note's anchors.
    void setKnownAnchors(const QVector<Anchor> &anchors);
    // Background: delete superseded blocks no anchor in `referenced` uses.
    void pruneBlocks(const QSet<QByteArray> &referenced);
    // Background: find the block of anchors pinned before blocks existed.
    void assignBlocks(const QVector<BlockAssignment> &assignments);
    // Short labels ("arXiv 2301.01234") shown in tab tooltips.
    void setSourceLabels(const QHash<QString, QString> &labels);
    // Paper titles (from OpenAlex / the identifier dialog) shown on the tabs
    // instead of file names when known.
    void setSourceTitles(const QHash<QString, QString> &titles);
    // Anchors whose anchor:ID link is still in the note (by position). Only
    // these are highlighted; deleting the token removes the highlight.
    void setReferencedAnchors(const QVector<bool> &referenced);
    // Turns a picked file into the note's private copy (empty = failed).
    void setImporter(std::function<QString(const QString &)> importer);
    void showAnchor(const Anchor &anchor, AnchorStatus status, int matchCount);
    // Highlight a semantic-search paragraph (page-local offsets) and scroll
    // to it. Used by the "find the paragraph I remember" palette. The
    // highlight is transient: the next click outside it clears it.
    bool showParagraph(const QString &path, int page, int start, int end);
    // Build an anchor for an exact PDF span. Used when Enter inserts the
    // citation link for the previewed paragraph.
    Anchor anchorForSpan(const QString &path, int page, int start, int end);
    // Lazy migration for a tapped anchor: map its exact span text onto the
    // active blocks (N-way splits allowed). Empty result means "leave it".
    SourceBlockRules::AnchorMigration migrateAnchorToActive(const Anchor &anchor) const;
    void clearParagraphHighlight();

    // Ctrl+F in the shown source (PDF, liquid or text view). direction 0 =
    // new query (first match from the current page / view), 1 / -1 = next
    // / previous. PDF pages are scanned in small slices off the input path
    // (page text cached per document), so typing never waits for a scan.
    void find(const QString &query, int direction);
    void clearFind();
    // The widget the find bar floats over (the views, below the header).
    QWidget *findHost() const;
    QString selectedTextForFind() const;
    void clearTransientHighlightUnlessInside(QWidget *clicked);
    ResolveResult resolveAnchor(const Anchor &anchor);
    void setLiquidMode(bool enabled);
    bool liquidMode() const { return m_liquidMode; }

public slots:
    void select(int index);
    void pinQuote();

signals:
    void documentsChanged(const QVector<QString> &paths);
    void blocksAssigned(const QVector<BlockAssignment> &assigned);
    // A document's active blocks are in the store (after extraction).
    void documentBlocksReady(const QByteArray &docSha);
    // Block extraction progress for any source (pages done / total) and its end.
    void blockProgress(const QString &path, int done, int total);
    void blockWorkFinished(const QString &path);
    void currentChanged(int index);
    // A selection may cross blocks/pages: one signal, one note save, one
    // editor reload (a Ctrl+A quote must not do this per paragraph).
    void quotesPinned(const QVector<Anchor> &anchors);
    void sourceInfoRequested(const QString &path);
    // current is 0-based (-1 none); searching = PDF pages still scanning.
    void findCount(int current, int total, bool searching);
    void addArxivRequested();
    void addDoiRequested();
    // The pane hides itself when the note has no sources.
    void hasDocumentsChanged(bool hasDocuments);

private slots:
    void addDocument();
    void removeCurrent();

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    QVector<QString> m_paths;
    int m_index = -1;
    QPdfDocument *m_pdfDocument = nullptr;
    // Parsed PDFs are expensive to load (5-30 ms) and cheap to keep: cycling
    // between a few notes must not re-parse their sources. Bounded to 3.
    struct PdfEntry { QString stamp; QPdfDocument *document = nullptr; quint64 used = 0; };
    QHash<QString, PdfEntry> m_pdfCache;
    quint64 m_pdfUseCounter = 0;
    QPdfDocument *pdfDocumentFor(const QString &path, const QString &stamp);
    PdfSelectionView *m_pdfView = nullptr;
    QString m_pdfQuote;
    int m_pdfQuoteStart = 0;
    int m_pdfQuoteEnd = 0;
    int m_pdfQuotePage = 0;
    QTextBrowser *mTextView = nullptr;
    QPlainTextEdit *m_plainView = nullptr;
    QStackedWidget *m_stack = nullptr;

    struct FindHit
    {
        int page = 0;
        int start = 0;
        int length = 0;
    };
    void onFindHits(quint64 serial, const QVector<int> &triples, bool done);
    void showFindHit();
    class FindWorker;
    QString m_findQuery;
    QVector<FindHit> m_findHits;
    int m_findIndex = -1;
    int m_findStartPage = 0;
    bool m_findSearching = false;
    quint64 m_findSerial = 0;
    std::shared_ptr<std::atomic<quint64>> m_findLatest = std::make_shared<std::atomic<quint64>>(0);
    QThread *m_findThread = nullptr;
    FindWorker *m_findWorker = nullptr;
    // Plain text (.txt/.md) is shown in a QPlainTextEdit: adding highlight
    // selections to a QTextBrowser relayouts the whole document (~220 ms for
    // a 1 MB book), while QPlainTextEdit paints them per block (<1 ms).
    bool m_plainShown = false;
    // Exact text currently displayed (CRLF-normalised for plain text). Kept
    // so anchor resolution never copies the whole source out of the widget.
    QString m_textSource;
    bool m_textSourceValid = false;
    // The document already parsed into the views, with its size+mtime stamp:
    // switching back to it skips re-reading and re-parsing.
    QString m_loadedPath;
    QString m_loadedStamp;
    QTextDocument *textDocument() const;
    QString loadedText();
    SourceDock *m_dock = nullptr;
    QPushButton *m_addButton = nullptr;
    QPushButton *m_removeButton = nullptr;
    QPushButton *m_pinButton = nullptr;
    QLabel *m_statusLabel = nullptr;
    class QMenu *m_addMenu = nullptr;
    class QHBoxLayout *m_tabs = nullptr;
    bool m_hasNote = false;
    bool m_paragraphHighlightActive = false;
    LiquidView *m_liquidView = nullptr;
    SourceBlockIndex *m_blockIndex = nullptr;
    QPushButton *m_liquidButton = nullptr;
    bool m_liquidMode = false;
    QString m_blockPath;
    QString m_blockRequestedPath;
    QByteArray m_blockDocSha;
    QVector<SourceBlock> m_currentBlocks;
    // Block lookups for the active set (built once per load, O(1)/O(log n)
    // per query): id -> index, page -> indices sorted by textStart.
    QHash<QByteArray, int> m_blockIndexById;
    QHash<int, QVector<int>> m_blocksByPage;
    // What the liquid view should highlight once its blocks are loaded.
    struct LiquidTarget
    {
        int page = -1;
        int start = -1;
        int end = -1;
        QByteArray blockId;
        int blockStart = -1;
        int blockEnd = -1;
        // The pinned characters. A block span is used only if its slice is
        // exactly this: a position without its quote is a guess.
        QString quote;
        QColor color;
        bool transient = false;
        bool select = false;
    };
    LiquidTarget m_liquidTarget;
    // Reading position to restore when blocks arrive after a toggle.
    int m_pendingLiquidPage = -1;
    qreal m_pendingLiquidY = 0;
    int m_pendingLiquidOffset = -1;
    void applyLiquidTarget(bool scroll);
    // One anchor per text block the span covers ("one anchor = one span");
    // a single legacy anchor when the blocks are not known.
    QVector<Anchor> anchorsForSpan(const QString &pageText, int page, int start, int end,
                                   const QByteArray &sha, const QString &path) const;
    void requestBlocksForCurrent();
    void prefetchBlocksForCurrent();
    void pinLiquidSelection();
    void refreshLiquidMarks();
    void showOriginalView();
    void onBlocksReady(const QString &path, const QByteArray &docSha,
                       const QVector<SourceBlock> &blocks);
    void onBlocksFailed(const QString &path, const QString &error);
    void onBlocksProgress(const QString &path, int page, int pages);
    const SourceBlock *blockForSpan(int page, int start, int end) const;

    void rebuildTabs();
    void updateDock();
    void placeDock();
    void refreshMarks();
    QVector<Anchor> m_anchors;
    QVector<bool> m_referenced;
    QHash<QString, QString> m_sourceLabels;
    QHash<QString, QString> m_sourceTitles;
    std::function<QString(const QString &)> m_importer;
    void clearView();
    // source_uri -> (sha -> version); a new hash for a known file bumps it.
    QHash<QString, QHash<QByteArray, quint32>> m_versions;
    QHash<QString, QByteArray> m_shaCache; // unused: see shaFor()
    // Page texts of the loaded PDF, extracted once per document load.
    QVector<QString> m_pageTexts;
    const QVector<QString> &pageTexts();
    ResolveResult resolveLoaded(const Anchor &anchor, const QByteArray &sha);

    int documentIndexFor(const Anchor &anchor);
    QByteArray shaFor(const QString &path);
    quint32 versionFor(const QString &uri, const QByteArray &sha);
};