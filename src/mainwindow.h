#pragma once

#include <QMainWindow>
#include <QHash>
#include <QSet>
#include <QString>
#include <QUrl>
#include <QVector>

#include <functional>

#include "sourceblock.h"
#include "homewidgets.h"
#include "sourcelibrary.h"

#include <atomic>
#include <memory>

class MarkdownEditor;
struct Anchor;
struct CanvasLink;
struct CanvasWork;
struct Note;
class NoteStore;
class DocumentStore;
class CanvasStore;
class CanvasWidget;
class CanvasInspector;
class HistoryStore;
class SourcePane;
class PaperFetcher;
class SearchIndex;
class OcrIndex;
class SearchPalette;
class ParagraphIndex;
struct ParagraphHit;
struct SourceInfo;
class QAbstractButton;
class QAction;
class QMenu;
class QPoint;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QSplitter;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QTimer;
class QThreadPool;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *obj, QEvent *event) override;

private slots:
    void refreshList();
    void onSelectionChanged();
    void onEditorChanged();
    void onEditorSourceEdited(int start, int removed, int added);
    void flushPendingSave();
    void openNewWork();
    void createNote();
    void createCanvas();
    void saveCurrentCanvas();
    void deleteCurrentNote();
    void onNoteSaved(const QString &id);
    void onDocumentsChanged(const QVector<QString> &paths);
    void onCursorAnchor();
    void onSourceChanged(int index);
    void onQuotesPinned(const QVector<Anchor> &anchors);
    void exportWorkspace();
    void editSourceInfo(const QString &path);
    void importMedia();
    void addSourceByArxiv();
    void addSourceByDoi();
    void openSettings();
    QWidget *buildFormatBar(QWidget *parent);
    void refreshFormatBar();
    void layoutFormatBar();
    void openSearchResult(const QString &noteId, const QString &path, int page, const QString &query = {});
    void openParagraph(const ParagraphHit &hit);
    void openSearchForCursor();
    void previewParagraph(const ParagraphHit &hit);
    void insertCitation(const ParagraphHit &hit);
    void noteUndo();
    void noteRedo();
    void openNoteHistory();
    void openCanvasHistory();
    void onHistoryLarge(qint64 bytes, qint64 limit);
    void flushNoteHistory();
    // Anchors pinned before blocks existed get their block ID written once,
    // when the block worker finds a block whose text at the span is the quote.
    void requestBlockAssignments(const QByteArray &onlySha = {});
    void onBlocksAssigned(const QVector<BlockAssignment> &assigned);
    bool migrateAnchorInNote(const QString &noteId, int index,
                             const QVector<Anchor> &children);

private:
    class ActivityBar *m_activity = nullptr;
    QSet<QByteArray> m_unassignedShas; // docs with anchors lacking a block ID
    void buildUi();
    void connectSignals();
    void switchToNote(const QString &id);
    void switchToCanvas(const QString &id);
    void openDocument(const QString &id, bool deferSources = true);
    void openWorkspaceItem(const QString &path);
    // False (and no note is left behind) when the source can't be copied. The
    // user is told each time for an explicit action, once per file otherwise.
    bool promoteWorkspaceItemToWork(bool explicitAction = true);
    void pushNavCurrent();
    void navigateBack();
    void openWork(const QString &id);
    void refreshCanvasViews();
    void updateCanvasActions();
    void markCanvasDirty();
    void addCanvasSource();
    void editCanvasObject();
    void linkCanvasObject();
    void unlinkCanvasObject();
    void updateCanvasRouteButton();
    // Canvas menus, shortcuts and mode-aware header (mainwindow_canvasmenus.cpp).
    void setupCanvasMenus(QPushButton *insertButton, QPushButton *composeButton,
                          QPushButton *curateButton);
    void updateCanvasModeChrome();
    void showCanvasContextMenu(const QPoint &pos);
    void showCanvasViewMenu(const QPoint &pos);
    void renameCanvasView(int row);
    void captureCanvasStage();
    void retainCanvasAlternative();
    void compareCanvasAlternatives();
    void manageCanvasStages();
    void openCanvasProcess();
    void showSourceExcursion(const QString &path, int page, const QRectF &sourceRect);
    void openCanvasEvidence(const CanvasLink &link);
    void createDocumentFromFile();
    void selectWorkInList(const QString &id);
    void loadNoteIntoEditor(const QString &id);
    void loadPendingSources();
    void rebuildRecent();
    void runHomeSearch();
    void clearHomeSearch();
    void rebuildHomeSearchList();
    void openHomeSearchItem(QListWidgetItem *item);
    void indexCanvasWork(const CanvasWork &canvas);
    void requestOcrForPath(const QString &path);
    // Re-index the works using this file once OCR is done with it. Without new
    // text only an index that never finished is caught up; the rest is skipped.
    void reindexPathOwners(const QString &path, bool textChanged);
    QString workTitle(const QString &id) const;
    // Home sidebar Sources library (mainwindow_library.cpp): rebuilt off the
    // GUI thread when the set of source uses changes; a source filters Home.
    void refreshSourceLibrary();
    void applySourceLibrary(QVector<SourceLibrary::Entry> entries);
    void setSourceFilter(const QByteArray &sha);
    void showSourceLibraryMenu(const QPoint &pos);
    void updateHomeCrumb();
    void updateHomeStatsBar();
    void showMediaContextMenu(const QString &id, const QPoint &globalPos);
    // Below 900 px Home's sidebar steps aside; a compact Works menu replaces it.
    void updateHomeSidebarLayout(int width);
    void showCompactWorksMenu();
    // Rebuilds the sidebar work list. With selectCurrent true (filter typing)
    // it only keeps the current work selected when it still matches and never
    // opens a different work. Otherwise returns the work to open.
    QString populateWorkList(bool selectCurrent);
    void applyWorkFilter();
    // Full scan used on load and non-typing changes. Typing stays incremental
    // through onEditorSourceEdited().
    void refreshReferencedAnchors(const Note &note, const QString &body);
    void pruneOrphanedContent();
    // One cached body scan feeds both the sidebar list and Home's table.
    void ensureFilterCache();
public:
    // Home: the notes sidebar and recent notes. Note screen: sources + editor.
    // New work: choose between a note and a standalone document.
    void showHome();
    void showNoteScreen();
    void showNewWorkScreen();
private:
    void updateEditorState();
    void saveCurrentEditor();
    void pushSourceLabels(const Note &note);
    // Records the identity of a file already in the note's folder, then attaches it.
    QString sourcePathFor(const QString &noteId, const QString &name) const;
    void tryOpenCopies(const QString &noteId, QVector<SourceInfo> candidates,
                       const SourceInfo &fallback);
    void updateSourceInfo(const QString &noteId, const QString &path,
                          const std::function<void(SourceInfo &)> &change);
    void attachOwnCopy(const QString &noteId, const SourceInfo &info, const QString &why);
    void attachIdentified(const QString &noteId, const QString &path, const SourceInfo &info);
    void applySourcePaneWidth();
    void loadSourcePaneWidth();
    void saveSourcePaneWidth();
    QString currentWorkKey() const;
    void saveUiState();
    void ensureNoteHistoryCurrent(const QString &summary = {});
    void initializeNoteHistory(const Note &note);
    void applyNoteHistoryRevision(qint64 revisionId);

    NoteStore *m_store = nullptr;
    DocumentStore *m_documents = nullptr;
    CanvasStore *m_canvases = nullptr;
    PaperFetcher *m_fetcher = nullptr;
    QWidget *m_formatBar = nullptr;
    // Toolbar items in order; split between the main row and the overflow
    // row (shown with the "⋯" toggle) depending on the available width.
    QVector<QWidget *> m_formatItems;
    QWidget *m_formatRow1 = nullptr;
    QWidget *m_formatRow2 = nullptr;
    class QPushButton *m_formatMore = nullptr;
    int m_formatLaidOutWidth = -1;
    class QComboBox *m_styleBox = nullptr;
    QHash<QString, class QPushButton *> m_formatButtons;
    SearchIndex *m_index = nullptr;
    OcrIndex *m_ocr = nullptr;
    QSet<QString> m_ocrPendingPaths;
    int m_ocrCompleted = 0;
    bool m_ocrActive = false;
    int m_ocrDocs = -1; // cached totals from OcrIndex::statsReady; -1 = not counted yet
    int m_ocrPages = 0;
    QString m_promotionWarnedPath;
    QSet<QString> m_ftsPendingPaths;
    class FormulaIndex *m_formulas = nullptr;
    ParagraphIndex *m_paragraphs = nullptr;
    SearchPalette *m_palette = nullptr;
    class QStackedWidget *m_screens = nullptr;
    struct NavEntry
    {
        enum Kind { Home, Note, Document, Canvas, Workspace } kind = Home;
        QString idOrPath;
        bool operator==(const NavEntry &other) const {
            return kind == other.kind && idOrPath == other.idOrPath;
        }
    };
    QVector<NavEntry> m_navHistory;
    bool m_navigatingBack = false;
    QWidget *m_homeScreen = nullptr;
    QPushButton *m_homeButton = nullptr;
    QWidget *m_noteScreen = nullptr;
    QWidget *m_newWorkScreen = nullptr;
    QAbstractButton *m_newWorkNoteButton = nullptr;
    QWidget *m_canvasScreen = nullptr;
    CanvasWidget *m_canvas = nullptr;
    QLineEdit *m_canvasTitle = nullptr;
    QListWidget *m_canvasViews = nullptr;
    QPushButton *m_canvasModeButton = nullptr;
    QPushButton *m_canvasLinkButton = nullptr;
    QPushButton *m_canvasUnlinkButton = nullptr;
    QPushButton *m_canvasDeleteButton = nullptr;
    QLabel *m_canvasSelectionHint = nullptr;
    CanvasInspector *m_canvasInspector = nullptr;
    QPushButton *m_canvasRouteButton = nullptr;
    QPushButton *m_canvasProcessButton = nullptr;
    QPushButton *m_canvasViewsButton = nullptr;
    QPushButton *m_canvasDrawButton = nullptr;
    QPushButton *m_canvasBrushButton = nullptr;
    QPushButton *m_canvasEraserButton = nullptr;
    QDoubleSpinBox *m_canvasBrushWidth = nullptr;
    class QComboBox *m_canvasBrushStyle = nullptr;
    class QCheckBox *m_canvasPressureBox = nullptr;
    QDoubleSpinBox *m_canvasPressureMin = nullptr;
    QDoubleSpinBox *m_canvasSmoothing = nullptr;
    class QStackedWidget *m_canvasSidebarStack = nullptr;
    QWidget *m_canvasViewsHint = nullptr;
    QVector<QWidget *> m_canvasEditChrome; // shown only while composing
    QVector<QWidget *> m_canvasReadChrome; // shown only while reading
    QHash<QString, QAction *> m_canvasActions; // shared by menus + shortcuts
    QHash<QString, QMenu *> m_canvasMenus;           // submenus shared by header + context menus
    QLabel *m_canvasStatus = nullptr;
    QWidget *m_editorPane = nullptr;
    QWidget *m_homeSidebar = nullptr;
    QPushButton *m_compactWorksButton = nullptr;
    QListWidget *m_sourceLibrary = nullptr;
    QLabel *m_librarySection = nullptr;
    QLabel *m_libraryEmpty = nullptr;
    QPushButton *m_sourceFilterClear = nullptr;
    QVector<SourceLibrary::Entry> m_libraryEntries;
    QByteArray m_librarySignature;
    QByteArray m_sourceFilterSha;
    QSet<QString> m_sourceFilterWorks;
    QThreadPool *m_libraryPool = nullptr;               // one worker; joined on destruction
    std::shared_ptr<std::atomic<bool>> m_libraryCancel; // the latest build's cancel flag
    class NavItem *m_navHome = nullptr;
    class QComboBox *m_workFilter = nullptr;
    class SegmentedTabs *m_homeScope = nullptr;
    class SegmentedTabs *m_homeTabs = nullptr;
    class NotesTable *m_notesTable = nullptr;
    QLabel *m_crumb = nullptr;
    class FindBar *m_noteFind = nullptr;
    class FindBar *m_sourceFind = nullptr;
    SourcePane *m_sources = nullptr;
    class QPushButton *m_addSourceButton = nullptr;
    MarkdownEditor *m_body = nullptr;
    QLineEdit *m_search = nullptr;
    HomeSearchList *m_homeSearchResults = nullptr;
    QWidget *m_homeSearchDivider = nullptr;
    QLabel *m_homeSearchStatus = nullptr;
    QLabel *m_homeStatsLeft = nullptr;
    QLabel *m_homeStatsRight = nullptr;
    QTimer *m_homeSearchTimer = nullptr;
    quint64 m_homeFtsPending = 0;
    quint64 m_homeSemPending = 0;
    QString m_homeSearchQuery;
    QVector<HomeSearch::Item> m_homeFtsItems;
    QVector<HomeSearch::Item> m_homeSemItems;
    QHash<QString, QString> m_homeMatchedPathSnippets;
    QHash<QString, QString> m_homeMatchedWorkSnippets;
    QString m_homeSemanticStatus;
    bool m_homeFtsReady = false;
    bool m_homeSemReady = false;
    QListWidget *m_list = nullptr;
    QPushButton *m_newButton = nullptr;
    QPushButton *m_deleteButton = nullptr;
    QPushButton *m_exportButton = nullptr;
    QLineEdit *m_title = nullptr;
    QLabel *m_status = nullptr;
    QTimer *m_saveTimer = nullptr;
    QTimer *m_canvasSaveTimer = nullptr;
    QTimer *m_filterTimer = nullptr;
    QSplitter *m_splitter = nullptr;
    QTimer *m_uiStateTimer = nullptr;
    QTimer *m_historyTimer = nullptr;
    HistoryStore *m_history = nullptr;
    QString m_pendingHistoryNoteId;
    QString m_pendingHistorySummary;
    bool m_applyingHistory = false;
    bool m_historyNoticeShown = false;
    int m_sourcePaneWidth = 440;
    bool m_useGpuModel = true;
    QString m_currentId;
    QString m_currentDocumentId;
    QString m_currentCanvasId;
    QString m_currentWorkspacePath;
    bool m_canvasDirty = false;
    int m_currentSource = -1;
    int m_previousSource = -1;
    QString m_lastCursorAnchor; // note id + anchor number last resolved
    bool m_loading = false;
    // Bumped on every note switch; a deferred source load for an older
    // switch sees the mismatch and does nothing.
    quint64 m_sourceLoadSerial = 0;
    bool m_sourcesPending = false; // the shown note's sources are not loaded yet
    QString m_pendingSourceNote;
    // Incremental anchor-reference tracking: counts of "](anchor:ID)" tokens
    // in the editor source. Typing only rescans the tiny window around the edit.
    QString m_referenceBody;
    QHash<QString, int> m_anchorRefCounts;
    bool m_anchorCountsValid = false;
    bool m_filterCacheValid = false;
    QString m_filterCacheText;
    QSet<QString> m_filterMatchedNotes;
    QSet<QString> m_filterMatchedDocs;
    QSet<QString> m_filterMatchedCanvases;
};