#pragma once

#include <atomic>
#include <memory>

#include <QColor>
#include <QHash>
#include <QSet>
#include <QWidget>
#include <QVector>

#include <functional>

#include "anchor.h"
#include "formulaindex.h"
#include "sourceblock.h"
#include "sourcemark.h"
#include "ocr.h"

class HistoryStore;
class QTimer;
class FormulaCorrections;
class FormulaCorrectionStore;
class FormulaReviewPanel;
struct FormulaRecord;
class LiquidView;
class SourceDock;
class ImageSourceView;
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
    // Viewing an individual Workspace item: no work exists until the user edits it.
    void setWorkspaceViewing(bool workspaceViewing);
    bool workspaceViewing() const { return m_workspaceViewing; }
    // Rebind the active file to a newly created Note's private copy without
    // resetting the viewer state (page, zoom, selection, undo history, marks).
    void rebindCurrentPath(const QString &newPath, bool hasNote);
    // Full Source surface inside a Canvas excursion: keep every viewing /
    // evidence capability, hide note-attachment controls and the source dock.
    void setExcursionMode(bool excursion);
    QVector<QString> documents() const;
    int currentIndex() const;
    void jumpToPage(int page);
    // Full Source surface excursion helper: jump to a page and frame the
    // authored source region while keeping every Source capability available.
    void focusRegion(int page, const QRectF &sourceRect);
    void setSourcesExpanded(bool expanded);
    // Seed the per-document version counters from the note's anchors.
    void setKnownAnchors(const QVector<Anchor> &anchors);
    // Background: delete superseded blocks no anchor in `referenced` uses.
    void pruneBlocks(const QSet<QByteArray> &referenced);
    // Background GC: drop blocks and marks for documents no longer reachable
    // from the current notes/documents.
    void pruneOrphanedContent(const QVector<QString> &liveSourcePaths,
                              const QVector<QByteArray> &keepDocs);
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
    void setHistoryStore(HistoryStore *store);
    // Background formula recognition for Liquid (scanned formulas -> LaTeX).
    void setFormulaIndex(FormulaIndex *index);
    void openHistory();
    void showAnchor(const Anchor &anchor, AnchorStatus status, int matchCount);
    // Highlight a semantic-search paragraph (page-local offsets) and scroll
    // to it. Used by the "find the paragraph I remember" palette. The
    // highlight is transient: the next click outside it clears it.
    bool showParagraph(const QString &path, int page, int start, int end,
                       bool ocrDerived = false);
    // Global/Home search result: jump to a page and mark the matching term
    // (or use an explicit semantic paragraph span). OCR pages highlight the
    // OCR word boxes; native pages stay on QtPdf selection geometry.
    bool showSearchHit(const QString &path, int page, const QString &query,
                       int start = -1, int end = -1, bool ocrDerived = false);
    // Background OCR finished for a source: if it is the current source,
    // re-extract blocks (the pending placeholder blocks are not current) and
    // re-run an active find query that had no OCR text yet.
    void refreshOcrSource(const QString &path);
    // Build an anchor for an exact PDF span. Used when Enter inserts the
    // citation link for the previewed paragraph.
    Anchor anchorForSpan(const QString &path, int page, int start, int end);
    // Lazy migration for a tapped anchor: map its exact span text onto the
    // active blocks (N-way splits allowed). Empty result means "leave it".
    SourceBlockRules::AnchorMigration migrateAnchorToActive(const Anchor &anchor) const;
    void clearParagraphHighlight();

    // Ctrl+F in the shown source (PDF, liquid or text view). direction 0 =
    // new query (first match from the current page / view), 1 / -1 = next
    // / previous. PDF pages and text sources are scanned on the worker
    // thread, so typing never waits for a scan.
    void find(const QString &query, int direction);
    void clearFind();
    // The widget the find bar floats over (the views, below the header).
    QWidget *findHost() const;
    QString selectedTextForFind() const;
    void clearTransientHighlightUnlessInside(QWidget *clicked);
    ResolveResult resolveAnchor(const Anchor &anchor);
    void saveSourceView();
    void restoreSourceView();
    void exportPdf();
    bool exportPdfTo(const QString &path, QString *error = nullptr);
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
    void findRequested();
    // The pane hides itself when the note has no sources.
    void hasDocumentsChanged(bool hasDocuments);
    void backRequested();
    void marksEdited();
    void workspacePromotionRequested();

private slots:
    void addDocument();
    void removeCurrent();

protected:
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *object, QEvent *event) override;

private:
    void buildUi();
    QVector<QString> m_paths;
    int m_index = -1;
    QPdfDocument *m_pdfDocument = nullptr;
    // Parsed PDFs are expensive to load (5-30 ms) and cheap to keep: cycling
    // between a few notes must not re-parse their sources. Bounded to 3.
    struct PdfEntry
    {
        QString stamp;
        QPdfDocument *document = nullptr;
        quint64 used = 0;
        QHash<int, QString> pageTexts;
        QHash<int, QString> nativePageTexts;
    };
    QHash<QString, PdfEntry> m_pdfCache;
    quint64 m_pdfUseCounter = 0;
    QPdfDocument *pdfDocumentFor(const QString &path, const QString &stamp);
    QString pageTextFor(const QString &path, int page);
    QString nativePageTextFor(const QString &path, int page);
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
        bool ocr = false;
    };
    void onFindHits(quint64 serial, const QVector<int> &triples, bool done);
    void showFindHit();
    class FindWorker;
    QString m_findQuery;
    QVector<FindHit> m_findHits;
    int m_findIndex = -1;
    int m_findStartPage = 0;
    int m_findStartOffset = 0;
    bool m_findTextMode = false;
    QString m_findPath;
    bool m_findSearching = false;
    quint64 m_findSerial = 0;
    std::shared_ptr<std::atomic<quint64>> m_findLatest = std::make_shared<std::atomic<quint64>>(0);
    QThread *m_findThread = nullptr;
    FindWorker *m_findWorker = nullptr;
    // Plain text (.txt/.md) is shown in a QPlainTextEdit: adding highlight
    // selections to a QTextBrowser relayouts the whole document (~220 ms for
    // a 1 MB book), while QPlainTextEdit paints them per block (<1 ms).
    bool m_plainShown = false;
    bool m_imageShown = false;
    ImageSourceView *m_imageView = nullptr;
    QHash<QString, OcrPage> m_ocrPageCache;
    QHash<QString, QImage> m_imageCache;
    QString m_imageLoadedPath;
    QString m_imageLoadedStamp;
    OcrPage ocrPageFor(const QString &path, int page);
    QString imageOcrText(const QString &path);
    bool applyOcrHighlights(int page, int start, int length, const QColor &color, bool transient);
    // Exact text currently displayed (CRLF-normalised for plain text). Kept
    // so anchor resolution never copies the whole source out of the widget.
    QString m_textSource;
    bool m_textSourceValid = false;
    // The document already parsed into the views, with its size+mtime stamp:
    // switching back to it skips re-reading and re-parsing.
    QString m_loadedPath;
    QString m_loadedStamp;
    QString m_plainLoadedPath;
    QString m_plainLoadedStamp;
    QString m_plainTextCache;
    bool m_plainTextCacheValid = false;
    QString m_htmlLoadedPath;
    QString m_htmlLoadedStamp;
    QString m_htmlTextCache;
    bool m_htmlTextCacheValid = false;
    QString m_pageTextsPath;
    QString m_pageTextsStamp;
    QTextDocument *textDocument() const;
    QString loadedText();
    SourceDock *m_dock = nullptr;
    QPushButton *m_backButton = nullptr;
    QPushButton *m_addButton = nullptr;
    QPushButton *m_removeButton = nullptr;
    QPushButton *m_pinButton = nullptr;
    QLabel *m_statusLabel = nullptr;
    class QMenu *m_addMenu = nullptr;
    class QHBoxLayout *m_tabs = nullptr;
    bool m_hasNote = false;
    bool m_workspaceViewing = false;
    bool m_excursionMode = false;
    bool m_paragraphHighlightActive = false;
    LiquidView *m_liquidView = nullptr;
    SourceBlockIndex *m_blockIndex = nullptr;
    SourceMarkStore *m_markStore = nullptr;
    QString m_markStorePath;
    QByteArray m_markSha;
    QWidget *m_pdfTools = nullptr;
    QLabel *m_pageLabel = nullptr;
    QPushButton *m_pagePrev = nullptr;
    QPushButton *m_pageNext = nullptr;
    QPushButton *m_zoomOut = nullptr;
    QPushButton *m_zoomIn = nullptr;
    QPushButton *m_fitWidth = nullptr;
    QPushButton *m_markupButton = nullptr;
    QPushButton *m_undoButton = nullptr;
    QPushButton *m_redoButton = nullptr;
    QPushButton *m_deleteMarkButton = nullptr;
    QPushButton *m_zoomRegionButton = nullptr;
    QPushButton *m_cropButton = nullptr;
    QPushButton *m_saveRegionButton = nullptr;
    QPushButton *m_colorButton = nullptr;
    QWidget *m_navigator = nullptr;
    class QTabWidget *m_navTabs = nullptr;
    class QListWidget *m_thumbnails = nullptr;
    class QTreeView *m_outline = nullptr;
    class QPdfBookmarkModel *m_bookmarkModel = nullptr;
    class QPdfPageRenderer *m_thumbRenderer = nullptr;
    QHash<quint64, int> m_thumbRequests;
    QPushButton *m_navigatorButton = nullptr;
    // Toolbar groups collapse into a "⋯" line when the pane is narrow, the
    // same way the note format bar does.
    QWidget *m_readToolRow = nullptr;
    QWidget *m_readToolOverflow = nullptr;
    QPushButton *m_readToolMore = nullptr;
    QVector<QWidget *> m_readToolItems;
    int m_readToolLayoutWidth = -1;
    QWidget *m_markToolRow = nullptr;
    QWidget *m_markToolOverflow = nullptr;
    QPushButton *m_markToolMore = nullptr;
    QVector<QWidget *> m_markToolItems;
    int m_markToolLayoutWidth = -1;
    int m_regionPage = -1;
    QRectF m_regionRect;
    void updateNavigator();
    void layoutSourceTools();
    class QButtonGroup *m_toolGroup = nullptr;
    class QSpinBox *m_widthSpin = nullptr;
    QTimer *m_viewSaveTimer = nullptr;
    bool m_restoringView = false;
    void loadSourceMarks();
    void saveSourceMarks();
    // Persist the current PDF's page/zoom/markup before the source list or
    // current index changes; cancels the debounce timer so it can never fire
    // against the next source.
    void persistCurrentView();
    void applyLiquidState(bool enabled);
    void updatePageLabel();
    void updateMarkButtons();
    QPushButton *m_liquidButton = nullptr;
    QPushButton *m_historyButton = nullptr;
    HistoryStore *m_history = nullptr;
    bool m_liquidMode = false;
    QString m_blockPath;
    QString m_blockRequestedPath;
    QByteArray m_blockDocSha;
    // Formula layer (sourcepane_formulas.cpp).
    void startFormulas();
    void onFormulaPage(const QByteArray &docSha, int page, const QVector<FormulaRecord> &records,
                       const struct FormulaPlacement &placement);
    void openFormulaReview(int page, const QRectF &box);
    FormulaIndex *m_formulaIndex = nullptr;
    std::unique_ptr<FormulaCorrectionStore> m_formulaFixStore;
    FormulaCorrections *m_formulaFixes = nullptr;
    QByteArray m_formulaSha;
    QHash<int, QVector<QRectF>> m_formulaBlocks;
    QHash<int, FormulaIndex::NativePage> m_formulaNative; // pages with a text layer
    QHash<int, QVector<FormulaRecord>> m_formulaRecords;
    FormulaReviewPanel *m_formulaReview = nullptr; // in m_stack while open
    void closeFormulaReview();
    // Displayed formulas found in what the layout took for prose: the page is
    // laid out again with them as crops, once per page.
    void noteHiddenDisplays(int page, const QVector<FormulaRecord> &records);
    void relayoutFormulas(bool all);
    QSet<int> m_hiddenDisplays;   // pages waiting for a new layout
    QSet<int> m_relaidPages;      // pages laid out with their formulas already
    QTimer *m_relayoutTimer = nullptr;
    bool m_relayoutRequested = false;
    QVector<SourceBlock> m_currentBlocks;
    // Block lookups for the active set (built once per load, O(1)/O(log n)
    // per query): id -> index, page -> indices sorted by textStart.
    QHash<QByteArray, int> m_blockIndexById;
    QHash<int, QVector<int>> m_blocksByPage;      // native text recipe
    QHash<int, QVector<int>> m_ocrBlocksByPage;   // derived OCR recipe
    // What the liquid view should highlight once its blocks are loaded.
    struct LiquidTarget
    {
        bool derived = false; // OCR text offsets vs native page offsets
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