#include "mainwindow.h"

#include "markdowneditor.h"
#include "note.h"
#include "notestore.h"

#include <QAction>
#include <QCloseEvent>
#include <QFont>
#include <QKeySequence>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QStatusBar>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>
#include <QVector>

#include <algorithm>

namespace {
constexpr int kAutoSaveDelayMs = 500;
constexpr int kPreviewLength = 200;
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_store(new NoteStore(this))
    , m_saveTimer(new QTimer(this))
{
    setWindowTitle(tr("Myelin Notes"));
    resize(1080, 680);

    m_saveTimer->setSingleShot(true);
    m_saveTimer->setInterval(kAutoSaveDelayMs);

    buildUi();
    connectSignals();
    refreshList();

    statusBar()->showMessage(tr("Notes are stored in %1").arg(m_store->notesDirectory()));
}

void MainWindow::buildUi()
{
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    auto *sidebar = new QWidget(splitter);
    sidebar->setMinimumWidth(220);
    auto *sidebarLayout = new QVBoxLayout(sidebar);
    sidebarLayout->setContentsMargins(8, 8, 8, 8);
    sidebarLayout->setSpacing(8);

    m_search = new QLineEdit(sidebar);
    m_search->setPlaceholderText(tr("Search notes…"));
    m_search->setClearButtonEnabled(true);
    sidebarLayout->addWidget(m_search);

    m_list = new QListWidget(sidebar);
    m_list->setAlternatingRowColors(true);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    sidebarLayout->addWidget(m_list, 1);

    auto *buttonRow = new QHBoxLayout;
    m_newButton = new QPushButton(tr("New note"), sidebar);
    m_deleteButton = new QPushButton(tr("Delete"), sidebar);
    buttonRow->addWidget(m_newButton);
    buttonRow->addWidget(m_deleteButton);
    sidebarLayout->addLayout(buttonRow);

    auto *editor = new QWidget(splitter);
    auto *editorLayout = new QVBoxLayout(editor);
    editorLayout->setContentsMargins(12, 10, 12, 10);
    editorLayout->setSpacing(8);

    m_title = new QLineEdit(editor);
    m_title->setPlaceholderText(tr("Title"));
    QFont titleFont = m_title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() + 6);
    titleFont.setBold(true);
    m_title->setFont(titleFont);

    m_body = new MarkdownEditor(editor);
    m_body->setPlaceholderText(tr("Start writing Markdown…"));

    m_status = new QLabel(editor);
    m_status->setContentsMargins(2, 0, 2, 0);

    editorLayout->addWidget(m_title);
    editorLayout->addWidget(m_body, 1);
    editorLayout->addWidget(m_status);

    splitter->addWidget(sidebar);
    splitter->addWidget(editor);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({320, 760});

    setCentralWidget(splitter);
}

void MainWindow::connectSignals()
{
    connect(m_search, &QLineEdit::textChanged, this, &MainWindow::refreshList);
    connect(m_list, &QListWidget::currentRowChanged, this, [this] { onSelectionChanged(); });
    connect(m_newButton, &QPushButton::clicked, this, &MainWindow::createNote);
    connect(m_deleteButton, &QPushButton::clicked, this, &MainWindow::deleteCurrentNote);
    connect(m_title, &QLineEdit::textEdited, this, &MainWindow::onEditorChanged);
    connect(m_body, &MarkdownEditor::sourceChanged, this, &MainWindow::onEditorChanged);
    connect(m_saveTimer, &QTimer::timeout, this, &MainWindow::flushPendingSave);
    connect(m_store, &NoteStore::notesChanged, this, &MainWindow::refreshList);
    connect(m_store, &NoteStore::noteSaved, this, &MainWindow::onNoteSaved);

    auto *newAction = new QAction(this);
    newAction->setShortcut(QKeySequence::New);
    newAction->setShortcutContext(Qt::WindowShortcut);
    connect(newAction, &QAction::triggered, this, &MainWindow::createNote);
    addAction(newAction);

    auto *saveAction = new QAction(this);
    saveAction->setShortcut(QKeySequence::Save);
    saveAction->setShortcutContext(Qt::WindowShortcut);
    connect(saveAction, &QAction::triggered, this, &MainWindow::saveCurrentEditor);
    addAction(saveAction);

    auto *findAction = new QAction(this);
    findAction->setShortcut(QKeySequence::Find);
    findAction->setShortcutContext(Qt::WindowShortcut);
    connect(findAction, &QAction::triggered, this, [this] {
        m_search->setFocus();
        m_search->selectAll();
    });
    addAction(findAction);

    auto *helpAction = new QAction(this);
    helpAction->setShortcut(QKeySequence(Qt::Key_F1));
    helpAction->setShortcutContext(Qt::WindowShortcut);
    connect(helpAction, &QAction::triggered, this, [this] {
        QMessageBox::information(this, tr("Keyboard shortcuts"),
            tr("Editing\n"
               "  Backspace / Delete  Delete selection or previous/next character\n"
               "  Enter               New line\n"
               "  Tab                 Insert a tab\n"
               "  Ctrl+A              Select all\n"
               "  Ctrl+C / X / V      Copy / cut / paste\n"
               "  Ctrl+Z              Undo\n"
               "  Ctrl+Y, Ctrl+Shift+Z Redo\n"
               "  Arrows, Home/End    Move cursor (hold Shift to select)\n"
               "\nNotes\n"
               "  Ctrl+N              New note\n"
               "  Ctrl+S              Save now (also autosaves after 500 ms)\n"
               "  Ctrl+F              Focus search\n"
               "  F1                  This help"));
    });
    addAction(helpAction);
}

void MainWindow::refreshList()
{
    flushPendingSave();

    const QString preferredId = m_currentId;
    const QString filter = m_search->text().trimmed();

    QVector<Note> notes = m_store->notes();
    std::sort(notes.begin(), notes.end(), [](const Note &a, const Note &b) {
        return a.modified > b.modified;
    });

    m_list->blockSignals(true);
    m_list->clear();
    for (const Note &note : notes) {
        if (!filter.isEmpty()
            && !note.title.contains(filter, Qt::CaseInsensitive)
            && !note.body.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        auto *item = new QListWidgetItem(note.displayTitle(), m_list);
        item->setData(Qt::UserRole, note.id);
        item->setToolTip(note.body.left(kPreviewLength));
    }
    m_list->blockSignals(false);

    QString nextId;
    for (int row = 0; row < m_list->count(); ++row) {
        if (m_list->item(row)->data(Qt::UserRole).toString() == preferredId) {
            nextId = preferredId;
            break;
        }
    }
    if (nextId.isEmpty() && m_list->count() > 0) {
        nextId = m_list->item(0)->data(Qt::UserRole).toString();
    }

    switchToNote(nextId);
    updateEditorState();
}

void MainWindow::onSelectionChanged()
{
    const QListWidgetItem *item = m_list->currentItem();
    switchToNote(item ? item->data(Qt::UserRole).toString() : QString());
}

void MainWindow::switchToNote(const QString &id)
{
    if (id != m_currentId) {
        flushPendingSave();
        m_currentId = id;
        loadNoteIntoEditor(id);
    }

    m_list->blockSignals(true);
    int row = -1;
    for (int i = 0; i < m_list->count(); ++i) {
        if (m_list->item(i)->data(Qt::UserRole).toString() == id) {
            row = i;
            break;
        }
    }
    m_list->setCurrentRow(row);
    m_list->blockSignals(false);
}

void MainWindow::loadNoteIntoEditor(const QString &id)
{
    m_loading = true;
    if (const Note *note = m_store->note(id)) {
        m_title->setText(note->title);
        m_body->setMarkdownSource(note->body);
        m_status->setText(tr("Saved %1").arg(note->modified.time().toString(QStringLiteral("HH:mm:ss"))));
    } else {
        m_title->clear();
        m_body->setMarkdownSource(QString());
        m_status->clear();
    }
    m_loading = false;
    updateEditorState();
}

void MainWindow::updateEditorState()
{
    const bool hasNote = !m_currentId.isEmpty() && m_store->note(m_currentId) != nullptr;
    m_title->setEnabled(hasNote);
    m_body->setEnabled(hasNote);
    m_deleteButton->setEnabled(hasNote);

    if (hasNote) {
        m_title->setPlaceholderText(tr("Title"));
        m_body->setPlaceholderText(tr("Start writing Markdown…"));
    } else {
        m_title->setPlaceholderText(tr("No note selected"));
        m_body->setPlaceholderText(tr("Create a note to start writing"));
    }
}

void MainWindow::onEditorChanged()
{
    if (m_loading || m_currentId.isEmpty()) {
        return;
    }
    m_status->setText(tr("Unsaved changes…"));
    m_saveTimer->start();
}

void MainWindow::saveCurrentEditor()
{
    m_saveTimer->stop();

    if (m_currentId.isEmpty()) {
        return;
    }
    const Note *existing = m_store->note(m_currentId);
    if (!existing) {
        return;
    }

    const QString title = m_title->text();
    const QString body = m_body->markdownSource();
    if (existing->title == title && existing->body == body) {
        m_status->setText(tr("Saved %1").arg(existing->modified.time().toString(QStringLiteral("HH:mm:ss"))));
        return;
    }

    Note note = *existing;
    note.title = title;
    note.body = body;
    if (m_store->save(note)) {
        m_status->setText(tr("Saved %1").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))));
    } else {
        m_status->setText(tr("Could not save the note"));
    }
}

void MainWindow::flushPendingSave()
{
    // A single-shot timer is already inactive when timeout() is emitted, so
    // do not gate this on isActive(). saveCurrentEditor() is a no-op when
    // nothing changed.
    saveCurrentEditor();
}

void MainWindow::onNoteSaved(const QString &id)
{
    for (int row = 0; row < m_list->count(); ++row) {
        QListWidgetItem *item = m_list->item(row);
        if (item->data(Qt::UserRole).toString() != id) {
            continue;
        }
        if (const Note *note = m_store->note(id)) {
            item->setText(note->displayTitle());
            item->setToolTip(note->body.left(kPreviewLength));
        }
        break;
    }
}

void MainWindow::createNote()
{
    flushPendingSave();
    if (!m_search->text().isEmpty()) {
        m_search->clear();
    }

    const Note note = m_store->createNote();
    switchToNote(note.id);
    m_title->setFocus();
    m_title->selectAll();
}

void MainWindow::deleteCurrentNote()
{
    if (m_currentId.isEmpty()) {
        return;
    }
    const Note *note = m_store->note(m_currentId);
    if (!note) {
        return;
    }

    const auto answer = QMessageBox::question(
        this,
        tr("Delete note"),
        tr("Delete “%1”? This cannot be undone.").arg(note->displayTitle()),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }

    const QString id = m_currentId;
    m_saveTimer->stop();
    m_currentId.clear();
    if (!m_store->remove(id)) {
        m_currentId = id;
        loadNoteIntoEditor(id);
        QMessageBox::warning(this, tr("Delete note"), tr("The note could not be deleted."));
    }
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    flushPendingSave();
    QMainWindow::closeEvent(event);
}