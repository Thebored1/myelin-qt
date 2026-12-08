#include "mainwindow.h"

#include "markdowneditor.h"
#include "markdownrenderer.h"
#include "note.h"
#include "notestore.h"
#include "sourcepane.h"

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

    m_sources = new SourcePane(splitter);
    m_sources->hide();

    m_body = new MarkdownEditor(editor);
    m_body->setPlaceholderText(tr("Start writing Markdown…"));

    m_status = new QLabel(editor);
    m_status->setContentsMargins(2, 0, 2, 0);

    editorLayout->addWidget(m_title);
    editorLayout->addWidget(m_body, 1);
    editorLayout->addWidget(m_status);

    splitter->addWidget(sidebar);
    splitter->addWidget(m_sources);
    splitter->addWidget(editor);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 0);
    splitter->setStretchFactor(2, 1);
    splitter->setSizes({280, 400, 600});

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
    if (const Note *note = m_store->note(id)) {
        m_title->setText(note->title);
        m_sources->setKnownAnchors(note->anchors);
        m_sources->setDocuments(note->documents);
        m_body->setMarkdownSource(note->body);
        m_status->setText(tr("Saved %1").arg(note->modified.time().toString(QStringLiteral("HH:mm:ss"))));
    } else {
        m_title->clear();
        m_sources->setDocuments({});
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
}

void MainWindow::onCursorAnchor()
{
    const QString line = m_body->currentLineSource();

    static const QRegularExpression anchorToken(QStringLiteral("\\[\\[anchor:(\\d+)\\]\\]"));
    const QRegularExpressionMatch anchorMatch = anchorToken.match(line);
    if (anchorMatch.hasMatch() && !m_currentId.isEmpty()) {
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
                           "font-family:sans-serif;line-height:1.5}"
                           ".anchor{cursor:pointer;border-radius:3px;padding:0 3px;background:#eee}"
                           ".anchor[data-status=verified]{background:#cfc}"
                           ".anchor[data-status=relocated]{background:#fe9}"
                           ".anchor[data-status=ambiguous],.anchor[data-status=changed]"
                           "{background:#fd9}"
                           ".anchor[data-status=broken]{background:#fcc;color:#a00;"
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