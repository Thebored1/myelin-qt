#pragma once

#include <QMainWindow>
#include <QString>
#include <QUrl>
#include <QVector>

#include <functional>

class MarkdownEditor;
struct Anchor;
struct Note;
class NoteStore;
class SourcePane;
class PaperFetcher;
class SearchIndex;
class SearchPalette;
struct SourceInfo;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTimer;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);

protected:
    void closeEvent(QCloseEvent *event) override;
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
    void onQuotePinned(const Anchor &anchor);
    void exportWorkspace();
    void editSourceInfo(const QString &path);
    void addSourceByArxiv();
    void addSourceByDoi();
    void openSettings();
    void openSearchResult(const QString &noteId, const QString &path, int page);

private:
    void buildUi();
    void connectSignals();
    void switchToNote(const QString &id);
    void loadNoteIntoEditor(const QString &id);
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

    NoteStore *m_store = nullptr;
    PaperFetcher *m_fetcher = nullptr;
    SearchIndex *m_index = nullptr;
    SearchPalette *m_palette = nullptr;
    SourcePane *m_sources = nullptr;
    MarkdownEditor *m_body = nullptr;
    QLineEdit *m_search = nullptr;
    QListWidget *m_list = nullptr;
    QPushButton *m_newButton = nullptr;
    QPushButton *m_deleteButton = nullptr;
    QLineEdit *m_title = nullptr;
    QLabel *m_status = nullptr;
    QTimer *m_saveTimer = nullptr;
    QString m_currentId;
    int m_currentSource = -1;
    int m_previousSource = -1;
    QString m_lastCursorAnchor; // note id + anchor number last resolved
    bool m_loading = false;
};