#pragma once

#include <QMainWindow>
#include <QHash>
#include <QSet>
#include <QString>
#include <QUrl>
#include <QVector>

#include <functional>

#include "sourceblock.h"

class MarkdownEditor;
struct Anchor;
struct Note;
class NoteStore;
class SourcePane;
class PaperFetcher;
class SearchIndex;
class SearchPalette;
class ParagraphIndex;
struct ParagraphHit;
struct SourceInfo;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSplitter;
class QTimer;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);

protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    bool eventFilter(QObject *obj, QEvent *event) override;

private slots:
    void refreshList();
    void onSelectionChanged();
    void onEditorChanged();
    void flushPendingSave();
    void createNote();
    void deleteCurrentNote();
    void onNoteSaved(const QString &id);
    void onDocumentsChanged(const QVector<QString> &paths);
    void onCursorAnchor();
    void onSourceChanged(int index);
    void onQuotesPinned(const QVector<Anchor> &anchors);
    void exportWorkspace();
    void editSourceInfo(const QString &path);
    void addSourceByArxiv();
    void addSourceByDoi();
    void openSettings();
    QWidget *buildFormatBar(QWidget *parent);
    void refreshFormatBar();
    void layoutFormatBar();
    void openSearchResult(const QString &noteId, const QString &path, int page);
    void openParagraph(const ParagraphHit &hit);
    void openSearchForCursor();
    void previewParagraph(const ParagraphHit &hit);
    void insertCitation(const ParagraphHit &hit);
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
    void loadNoteIntoEditor(const QString &id);
    void loadPendingSources();
    void rebuildRecent();
public:
    // Home: the notes sidebar and recent notes. Note screen: sources + editor.
    void showHome();
    void showNoteScreen();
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
    void saveUiState();

    NoteStore *m_store = nullptr;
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
    ParagraphIndex *m_paragraphs = nullptr;
    SearchPalette *m_palette = nullptr;
    class QStackedWidget *m_screens = nullptr;
    QWidget *m_homeScreen = nullptr;
    QPushButton *m_homeButton = nullptr;
    QWidget *m_noteScreen = nullptr;
    QWidget *m_homeSidebar = nullptr;
    class WorkspaceCard *m_workspaceCard = nullptr;
    class NavItem *m_navHome = nullptr;
    class SegmentedTabs *m_homeTabs = nullptr;
    class NotesTable *m_notesTable = nullptr;
    QLabel *m_crumb = nullptr;
    class FindBar *m_noteFind = nullptr;
    class FindBar *m_sourceFind = nullptr;
    SourcePane *m_sources = nullptr;
    class QPushButton *m_addSourceButton = nullptr;
    MarkdownEditor *m_body = nullptr;
    QLineEdit *m_search = nullptr;
    QListWidget *m_list = nullptr;
    QPushButton *m_newButton = nullptr;
    QPushButton *m_deleteButton = nullptr;
    QLineEdit *m_title = nullptr;
    QLabel *m_status = nullptr;
    QTimer *m_saveTimer = nullptr;
    QSplitter *m_splitter = nullptr;
    QTimer *m_uiStateTimer = nullptr;
    int m_sourcePaneWidth = 440;
    bool m_useGpuModel = true;
    QString m_currentId;
    int m_currentSource = -1;
    int m_previousSource = -1;
    QString m_lastCursorAnchor; // note id + anchor number last resolved
    bool m_loading = false;
    // Bumped on every note switch; a deferred source load for an older
    // switch sees the mismatch and does nothing.
    quint64 m_sourceLoadSerial = 0;
    bool m_sourcesPending = false; // the shown note's sources are not loaded yet
    QString m_pendingSourceNote;
};