#include "mainwindow.h"

#include "markdowneditor.h"
#include "markdownrenderer.h"
#include "note.h"
#include "notestore.h"
#include "sourcepane.h"
#include "theme.h"

#include <QAction>
#include <QCloseEvent>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QFont>
#include <QKeyEvent>
#include <QKeySequence>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QSignalBlocker>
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

    qApp->installEventFilter(this);

    buildUi();
    connectSignals();
    refreshList();
    m_currentSource = m_sources->currentIndex();

    statusBar()->hide();
}

namespace {
QWidget *makePane(QWidget *parent)
{
    auto *pane = new QWidget(parent);
    pane->setObjectName(QStringLiteral("Pane"));
    pane->setAttribute(Qt::WA_StyledBackground, true);
    Theme::framePane(pane);
    return pane;
}

QWidget *makeHeader(QWidget *parent, QHBoxLayout **layoutOut)
{
    auto *header = new QWidget(parent);
    header->setObjectName(QStringLiteral("PaneHeader"));
    header->setAttribute(Qt::WA_StyledBackground, true);
    header->setFixedHeight(40);
    auto *layout = new QHBoxLayout(header);
    layout->setContentsMargins(8, 6, 8, 6);
    layout->setSpacing(4);
    *layoutOut = layout;
    return header;
}

QPushButton *ghost(const QString &text, QWidget *parent, const QString &tip = {})
{
    auto *button = new QPushButton(text, parent);
    button->setObjectName(QStringLiteral("Ghost"));
    button->setCursor(Qt::PointingHandCursor);
    button->setToolTip(tip);
    return button;
}
} // namespace

void MainWindow::buildUi()
{
    auto *canvas = new QWidget(this);
    canvas->setObjectName(QStringLiteral("Canvas"));
    canvas->setAttribute(Qt::WA_StyledBackground, true);
    auto *canvasLayout = new QVBoxLayout(canvas);
    canvasLayout->setContentsMargins(0, 0, 0, 0);
    canvasLayout->setSpacing(0);

    // Top bar: brand mark, app name, menu-style labels, actions on the right.
    auto *topBar = new QWidget(canvas);
    topBar->setObjectName(QStringLiteral("TopBar"));
    topBar->setAttribute(Qt::WA_StyledBackground, true);
    topBar->setFixedHeight(44);
    auto *top = new QHBoxLayout(topBar);
    top->setContentsMargins(14, 0, 10, 0);
    top->setSpacing(6);
    auto *mark = new QLabel(QStringLiteral("✻"), topBar);
    mark->setObjectName(QStringLiteral("AppMark"));
    auto *name = new QLabel(tr("Myelin"), topBar);
    name->setObjectName(QStringLiteral("AppName"));
    top->addWidget(mark);
    top->addWidget(name);
    top->addSpacing(18);
    auto *exportButton = ghost(tr("Export"), topBar, tr("Export note with anchors (Ctrl+Shift+E)"));
    auto *helpButton = ghost(tr("Help"), topBar, tr("Keyboard shortcuts (F1)"));
    top->addWidget(exportButton);
    top->addWidget(helpButton);
    top->addStretch(1);
    m_newButton = new QPushButton(tr("+  New note"), topBar);
    m_newButton->setObjectName(QStringLiteral("Primary"));
    m_newButton->setCursor(Qt::PointingHandCursor);
    top->addWidget(m_newButton);
    canvasLayout->addWidget(topBar);

    auto *splitter = new QSplitter(Qt::Horizontal, canvas);
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(1);
    auto *splitHost = new QWidget(canvas);
    auto *splitLayout = new QVBoxLayout(splitHost);
    splitLayout->setContentsMargins(0, 0, 0, 0);
    splitLayout->addWidget(splitter);
    canvasLayout->addWidget(splitHost, 1);

    // Notes pane
    auto *sidebar = makePane(splitter);
    sidebar->setMinimumWidth(220);
    auto *sidebarLayout = new QVBoxLayout(sidebar);
    sidebarLayout->setContentsMargins(0, 0, 0, 10);
    sidebarLayout->setSpacing(8);
    QHBoxLayout *sideHeader = nullptr;
    sidebarLayout->addWidget(makeHeader(sidebar, &sideHeader));
    auto *notesChip = new QLabel(tr("Notes"), sidebar);
    notesChip->setObjectName(QStringLiteral("TabChip"));
    sideHeader->addWidget(notesChip);
    sideHeader->addStretch(1);
    m_deleteButton = ghost(tr("Delete"), sidebar, tr("Delete the selected note"));
    m_deleteButton->setObjectName(QStringLiteral("Ghost"));
    sideHeader->addWidget(m_deleteButton);

    auto *sideBody = new QVBoxLayout;
    sideBody->setContentsMargins(8, 0, 8, 0);
    sideBody->setSpacing(8);
    m_search = new QLineEdit(sidebar);
    m_search->setPlaceholderText(tr("Search notes…"));
    m_search->setClearButtonEnabled(true);
    sideBody->addWidget(m_search);
    auto *section = new QLabel(tr("ALL NOTES"), sidebar);
    section->setObjectName(QStringLiteral("Section"));
    section->setContentsMargins(4, 4, 0, 0);
    sideBody->addWidget(section);
    m_list = new QListWidget(sidebar);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setTextElideMode(Qt::ElideRight);
    sideBody->addWidget(m_list, 1);
    sidebarLayout->addLayout(sideBody, 1);

    // Sources pane (styles itself as a pane)
    m_sources = new SourcePane(splitter);
    m_sources->setImporter([this](const QString &path) {
        return m_currentId.isEmpty() ? QString() : m_store->importSource(m_currentId, path);
    });
    Theme::framePane(m_sources);
    m_sources->hide();

    // Editor pane
    auto *editor = makePane(splitter);
    auto *editorLayout = new QVBoxLayout(editor);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->setSpacing(0);
    QHBoxLayout *editorHeader = nullptr;
    editorLayout->addWidget(makeHeader(editor, &editorHeader));
    auto *editorChip = new QLabel(tr("✻  Note"), editor);
    editorChip->setObjectName(QStringLiteral("TabChip"));
    auto *mdChip = new QLabel(tr("Markdown"), editor);
    mdChip->setObjectName(QStringLiteral("TabChipIdle"));
    editorHeader->addWidget(editorChip);
    editorHeader->addWidget(mdChip);
    editorHeader->addStretch(1);

    auto *editorBody = new QVBoxLayout;
    editorBody->setContentsMargins(28, 16, 12, 0);
    editorBody->setSpacing(4);
    m_title = new QLineEdit(editor);
    m_title->setObjectName(QStringLiteral("Title"));
    m_title->setPlaceholderText(tr("Untitled"));
    QFont titleFont = m_title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() + 6);
    titleFont.setBold(true);
    m_title->setFont(titleFont);
    editorBody->addWidget(m_title);
    editorLayout->addLayout(editorBody);

    m_body = new MarkdownEditor(editor);
    m_body->setPlaceholderText(tr("Start writing Markdown…"));
    m_body->setFrameShape(QFrame::NoFrame);
    editorLayout->addWidget(m_body, 1);

    auto *footer = new QHBoxLayout;
    footer->setContentsMargins(14, 6, 14, 10);
    m_status = new QLabel(editor);
    m_status->setObjectName(QStringLiteral("StatusMono"));
    footer->addWidget(m_status);
    footer->addStretch(1);
    auto *autosave = new QLabel(tr("AUTOSAVE"), editor);
    autosave->setObjectName(QStringLiteral("Pill"));
    footer->addWidget(autosave);
    editorLayout->addLayout(footer);

    splitter->addWidget(sidebar);
    splitter->addWidget(m_sources);
    splitter->addWidget(editor);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 0);
    splitter->setStretchFactor(2, 1);
    splitter->setSizes({260, 440, 640});

    connect(exportButton, &QPushButton::clicked, this, &MainWindow::exportWorkspace);
    connect(helpButton, &QPushButton::clicked, this, [this] {
        for (QAction *action : actions()) {
            if (action->shortcut() == QKeySequence(Qt::Key_F1)) {
                action->trigger();
            }
        }
    });

    setCentralWidget(canvas);
    resize(1360, 860);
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
    connect(m_sources, &SourcePane::documentsChanged, this, &MainWindow::onDocumentsChanged);
    connect(m_sources, &SourcePane::currentChanged, this, &MainWindow::onSourceChanged);
    connect(m_sources, &SourcePane::quotePinned, this, &MainWindow::onQuotePinned);
    connect(m_body, &QTextEdit::cursorPositionChanged, this, &MainWindow::onCursorAnchor);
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
    auto *exportAction = new QAction(this);
    exportAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+E")));
    exportAction->setShortcutContext(Qt::WindowShortcut);
    connect(exportAction, &QAction::triggered, this, &MainWindow::exportWorkspace);
    addAction(exportAction);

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
               "  Ctrl+1..9          Show source N (press again to return)\n"
               "  Hold Ctrl           Expand source names at bottom\n"
               "  Ctrl+Shift+E       Export note with anchors\n"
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
    if (const Note *existing = m_store->note(id)) {
        // Older notes point at the user's original files: take private
        // copies once. Same bytes, so every anchor's hash still matches.
        bool migrated = false;
        Note copy = *existing;
        for (QString &path : copy.documents) {
            if (m_store->ownsSource(id, path)) {
                continue;
            }
            const QString imported = m_store->importSource(id, path);
            if (imported.isEmpty()) {
                continue; // original missing; leave it to show as broken
            }
            for (Anchor &anchor : copy.anchors) {
                if (anchor.sourceUri == path) {
                    anchor.sourceUri = imported;
                }
            }
            path = imported;
            migrated = true;
        }
        if (migrated) {
            m_store->save(copy);
        }
        const Note *note = m_store->note(id);
        m_title->setText(note->title);
        m_sources->setKnownAnchors(note->anchors);
        m_sources->loadNoteDocuments(note->documents, true);
        m_body->setMarkdownSource(note->body);
        m_status->setText(tr("Saved %1").arg(note->modified.time().toString(QStringLiteral("HH:mm:ss"))));
    } else {
        m_title->clear();
        m_sources->loadNoteDocuments({}, false);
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

void MainWindow::onDocumentsChanged(const QVector<QString> &paths)
{
    if (m_currentId.isEmpty()) {
        return;
    }
    const Note *current = m_store->note(m_currentId);
    if (!current) {
        return;
    }
    Note note = *current;
    for (const QString &old : std::as_const(note.documents)) {
        if (paths.contains(old) || !m_store->ownsSource(m_currentId, old)) {
            continue;
        }
        const bool referenced = std::any_of(note.anchors.cbegin(), note.anchors.cend(),
            [&old](const Anchor &a) { return a.sourceUri == old; });
        if (!referenced) {
            QFile::setPermissions(old, QFile::permissions(old) | QFileDevice::WriteOwner);
            QFile::remove(old); // the note's own copy, nothing else uses it
        }
    }
    note.documents = paths;
    m_store->save(note);
}

void MainWindow::onQuotePinned(const Anchor &anchor)
{
    if (m_currentId.isEmpty()) {
        return;
    }
    const Note *current = m_store->note(m_currentId);
    if (!current) {
        return;
    }

    Note note = *current;
    note.anchors.append(anchor);
    const int number = note.anchors.size();
    note.body += QStringLiteral("\n[[anchor:%1]] “%2”\n")
                     .arg(number).arg(anchor.text.simplified().left(80));
    m_loading = true;
    m_store->save(note);
    m_body->setMarkdownSource(note.body);
    m_loading = false;
    m_sources->setKnownAnchors(note.anchors);
}

void MainWindow::onCursorAnchor()
{
    const QString line = m_body->currentLineSource();

    static const QRegularExpression anchorToken(QStringLiteral("\\[\\[anchor:(\\d+)\\]\\]"));
    const QRegularExpressionMatch anchorMatch = anchorToken.match(line);
    if (!anchorMatch.hasMatch()) {
        m_lastCursorAnchor.clear();
    }
    if (anchorMatch.hasMatch() && !m_currentId.isEmpty()) {
        // Resolve once per anchor line, not on every cursor move within it.
        const QString key = m_currentId + QLatin1Char('#') + anchorMatch.captured(1);
        if (key == m_lastCursorAnchor) {
            return;
        }
        m_lastCursorAnchor = key;
        const Note *note = m_store->note(m_currentId);
        const int index = anchorMatch.captured(1).toInt() - 1;
        if (note && index >= 0 && index < note->anchors.size()) {
            const ResolveResult result = m_sources->resolveAnchor(note->anchors.at(index));
            m_sources->showAnchor(result.anchor, result.status, result.matchCount);
        }
        return;
    }
    static const QRegularExpression anchor(
        QStringLiteral("\\[\\[doc:(\\d+)(?:#p(\\d+))?\\]\\]"));
    const QRegularExpressionMatch match = anchor.match(line);
    if (!match.hasMatch()) {
        return;
    }

    const int index = match.captured(1).toInt() - 1;
    if (index < 0 || index >= m_sources->documents().size()) {
        return;
    }
    m_sources->select(index);
    if (match.hasCaptured(2)) {
        m_sources->jumpToPage(match.captured(2).toInt() - 1);
    }
}

void MainWindow::onSourceChanged(int index)
{
    if (index == m_currentSource) {
        return;
    }
    m_previousSource = m_currentSource;
    m_currentSource = index;
}

bool MainWindow::eventFilter(QObject *obj, QEvent *event)
{
    if (event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Control) {
            m_sources->setSourcesExpanded(true);
        }
        if ((key->modifiers() & Qt::ControlModifier)
            && key->key() >= Qt::Key_0 && key->key() <= Qt::Key_9) {
            const int number = key->key() - Qt::Key_0;
            if (number >= 1 && number <= m_sources->documents().size()) {
                const int target = number - 1;
                const int current = m_sources->currentIndex();
                if (current == target && m_previousSource >= 0 && m_previousSource != target) {
                    const int revert = m_previousSource;
                    QSignalBlocker blocker(m_sources);
                    m_sources->select(revert);
                    m_currentSource = revert;
                    m_previousSource = target;
                } else {
                    m_currentSource = current;
                    m_sources->select(target);
                }
                return true;
            }
        }
    } else if (event->type() == QEvent::KeyRelease) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Control) {
            m_sources->setSourcesExpanded(false);
        }
    }
    return QMainWindow::eventFilter(obj, event);
}


void MainWindow::exportWorkspace()
{
    const Note *note = m_currentId.isEmpty() ? nullptr : m_store->note(m_currentId);
    if (!note) {
        return;
    }

    const QString directory = QFileDialog::getExistingDirectory(
        this, tr("Export workspace with anchors"));
    if (directory.isEmpty()) {
        return;
    }

    QDir dir(directory);
    dir.mkpath(QStringLiteral("sources"));

    // Copy the sources and point each anchor's locator at its bundled copy.
    // Identity (hash, offsets, text) is untouched: the reader gets the same
    // struct the author resolved.
    QHash<QString, QString> bundled;
    for (const QString &path : note->documents) {
        const QString relative = QStringLiteral("sources/%1").arg(QFileInfo(path).fileName());
        QFile::remove(dir.filePath(relative));
        QFile::copy(path, dir.filePath(relative));
        bundled.insert(path, relative);
    }

    QJsonArray anchorArray;
    for (Anchor anchor : note->anchors) {
        anchor.sourceUri = bundled.value(anchor.sourceUri, anchor.sourceUri);
        anchorArray.append(anchor.toJson());
    }
    const QByteArray anchorsJson = QJsonDocument(anchorArray).toJson(QJsonDocument::Indented);

    QString body = MarkdownRenderer::toHtml(note->body);
    static const QRegularExpression token(QStringLiteral("\\[\\[anchor:(\\d+)\\]\\]"));
    body.replace(token, QStringLiteral("<span class=\"anchor\" data-index=\"\\1\">[\\1]</span>"));
    // data-index is 1-based in the note; the JSON array is 0-based.
    static const QRegularExpression index(QStringLiteral("data-index=\"(\\d+)\""));
    QString shifted;
    qsizetype last = 0;
    for (auto it = index.globalMatch(body); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        shifted += body.mid(last, m.capturedStart() - last);
        shifted += QStringLiteral("data-index=\"%1\"").arg(m.captured(1).toInt() - 1);
        last = m.capturedEnd();
    }
    shifted += body.mid(last);

    auto resource = [](const QString &name) {
        QFile file(QStringLiteral(":/publish/") + name);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    };

    QString html = QStringLiteral("<!doctype html><html><head><meta charset=\"utf-8\">");
    html += QStringLiteral("<title>%1</title><style>body{max-width:760px;margin:40px auto;"
                           "font-family:Inter,system-ui,sans-serif;line-height:1.6;background:#171719;"
                           "color:#e6e6e8}h1,h2,h3{font-weight:600}a{color:#c792ea}"
                           "code,pre{font-family:'JetBrains Mono',monospace;background:#232326;"
                           "border:1px solid #2e2e33;border-radius:6px;padding:1px 5px}"
                           "pre{padding:12px}small{color:#6b6b73}"
                           ".anchor{cursor:pointer;border-radius:5px;padding:0 6px;"
                           "font:600 12px 'JetBrains Mono',monospace;background:#2b2b2f;color:#a1a1a8}"
                           ".anchor[data-status=verified]{background:#173a22;color:#4ac26b}"
                           ".anchor[data-status=relocated],.anchor[data-status=ambiguous],"
                           ".anchor[data-status=changed]{background:#3d321a;color:#e5b53e}"
                           ".anchor[data-status=broken]{background:#3d1d1d;color:#ef5b5b;"
                           "text-decoration:line-through}</style></head><body>")
        .arg(note->title.toHtmlEscaped());
    html += QStringLiteral("<h1>%1</h1>").arg(note->title.toHtmlEscaped());
    html += shifted;
    html += QStringLiteral("<script type=\"application/json\" id=\"anchors\">");
    html += QString::fromUtf8(anchorsJson).replace(QStringLiteral("</"), QStringLiteral("<\\/"));
    html += QStringLiteral("</script><script>");
    html += QString::fromUtf8(resource(QStringLiteral("reader.js")));
    html += QStringLiteral("</script><p><small>Each [n] is an anchor: exact characters, page-local "
                           "offsets and the SHA-256 of the source. Run <code>python3 verify.py</code> "
                           "for the full resolution ladder.</small></p></body></html>");

    QFile htmlFile(dir.filePath(QStringLiteral("note.html")));
    QFile anchorsFile(dir.filePath(QStringLiteral("anchors.json")));
    QFile verifyFile(dir.filePath(QStringLiteral("verify.py")));
    if (!htmlFile.open(QIODevice::WriteOnly)
        || !anchorsFile.open(QIODevice::WriteOnly)
        || !verifyFile.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, tr("Export workspace"), tr("Could not write the export files."));
        return;
    }
    htmlFile.write(html.toUtf8());
    anchorsFile.write(anchorsJson);
    verifyFile.write(resource(QStringLiteral("verify.py")));

    QMessageBox::information(this, tr("Export workspace"),
                             tr("Exported note, anchors and source copies to %1").arg(directory));
}
void MainWindow::closeEvent(QCloseEvent *event)
{
    flushPendingSave();
    QMainWindow::closeEvent(event);
}