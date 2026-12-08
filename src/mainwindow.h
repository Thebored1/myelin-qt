#pragma once

#include <QMainWindow>
#include <QString>

class MarkdownEditor;
struct Anchor;
class NoteStore;
class SourcePane;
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

private:
    void buildUi();
    void connectSignals();
    void switchToNote(const QString &id);
    void loadNoteIntoEditor(const QString &id);
    void updateEditorState();
    void saveCurrentEditor();

    NoteStore *m_store = nullptr;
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