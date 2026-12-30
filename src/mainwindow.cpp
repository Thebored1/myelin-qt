#include "mainwindow.h"

#include "markdowneditor.h"
#include "activitybar.h"
#include "documentstore.h"
#include "canvasstore.h"
#include "canvaswidget.h"
#include "canvascuration.h"
#include "inwindow.h"
#include "sourceexcursion.h"
#include "exporter.h"
#include "historystore.h"
#include "findbar.h"
#include "homewidgets.h"
#include "paperfetch.h"
#include "paragraphindex.h"
#include "searchindex.h"
#include "searchpalette.h"
#include "formulaindex.h"
#include "formulastore.h"
#include "ocrindex.h"
#include "ocr.h"
#include "markdownrenderer.h"
#include "note.h"
#include "notestore.h"
#include "sourcepane.h"
#include "theme.h"
#include "windowchrome.h"

#include <QAction>
#include <QResizeEvent>
#include <functional>
#include <QMouseEvent>
#include <QPainter>
#include <QLocale>
#include <QGridLayout>
#include <QScrollArea>
#include <QStackedWidget>
#include <QFrame>
#include <QFontDatabase>
#include <QApplication>
#include <QMenu>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QUrlQuery>
#include <QJsonObject>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QImageReader>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QPdfDocument>
#include <QPixmap>
#include <QScreen>
#include <QCloseEvent>
#include <QDir>
#include <QSettings>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QFont>
#include <QKeyEvent>
#include <QKeySequence>
#include <QShowEvent>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QTextBrowser>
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

#include "mainwindow_p.h"

using namespace MainWindowDetail;

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_store(new NoteStore(this))
    , m_documents(new DocumentStore(this))
    , m_canvases(new CanvasStore(this))
    , m_saveTimer(new QTimer(this))
{
    setWindowTitle(tr("Myelin"));
    resize(1080, 680);

    m_saveTimer->setSingleShot(true);
    m_saveTimer->setInterval(kAutoSaveDelayMs);
    m_history = new HistoryStore(QFileInfo(m_store->notesDirectory()).dir()
                                     .filePath(QStringLiteral("history.sqlite")), this);
    QString historyError;
    if (!m_history->open(&historyError)) {
        qWarning().noquote() << "history store unavailable:" << historyError;
    } else {
        const int limitMb = qBound(1, QSettings().value(QStringLiteral("history/limitMb"), 50).toInt(), 100000);
        m_history->setLimitBytes(qint64(limitMb) * 1024 * 1024);
    }
    m_historyTimer = new QTimer(this);
    m_historyTimer->setSingleShot(true);
    m_historyTimer->setInterval(2000);
    connect(m_historyTimer, &QTimer::timeout, this, &MainWindow::flushNoteHistory);
    connect(m_history, &HistoryStore::historyLarge, this, &MainWindow::onHistoryLarge);
    if (m_history->isOpen() && m_history->isLarge()) {
        const qint64 bytes = m_history->totalBytes();
        const qint64 limit = m_history->limitBytes();
        QTimer::singleShot(0, this, [this, bytes, limit] {
            onHistoryLarge(bytes, limit);
        });
    }
    m_canvasSaveTimer = new QTimer(this);
    m_canvasSaveTimer->setSingleShot(true);
    m_canvasSaveTimer->setInterval(kAutoSaveDelayMs);
    connect(m_canvasSaveTimer, &QTimer::timeout, this, &MainWindow::saveCurrentCanvas);
    m_filterTimer = new QTimer(this);
    m_filterTimer->setSingleShot(true);
    m_filterTimer->setInterval(kFilterDelayMs);
    m_homeSearchTimer = new QTimer(this);
    m_homeSearchTimer->setSingleShot(true);
    m_homeSearchTimer->setInterval(160);
    m_sourcePaneWidth = qBound(160, QSettings().value(QStringLiteral("ui/sourcePaneWidth"), 440).toInt(), 1200);
    m_useGpuModel = QSettings().value(QStringLiteral("model/device"), QStringLiteral("gpu")).toString()
        != QLatin1String("cpu");
    m_uiStateTimer = new QTimer(this);
    m_uiStateTimer->setSingleShot(true);
    m_uiStateTimer->setInterval(400);
    connect(m_uiStateTimer, &QTimer::timeout, this, &MainWindow::saveUiState);

    qApp->installEventFilter(this);

    // Search index lives next to the notes folder; built in the background.
    m_index = new SearchIndex(QFileInfo(m_store->notesDirectory()).dir()
                                  .filePath(QStringLiteral("search.sqlite")), this);
    // Paragraph vectors live next to the FTS index. The worker starts the
    // local model only when there is a source to index or a query to embed.
    // Benchmarks and headless tests can opt out: starting a 379 MB model on
    // every MainWindow would otherwise contaminate unrelated measurements.
    if (!qEnvironmentVariableIsSet("MYELIN_DISABLE_PARAGRAPH_INDEX")) {
        m_paragraphs = new ParagraphIndex(QFileInfo(m_store->notesDirectory()).dir()
                                              .filePath(QStringLiteral("semantic.sqlite")),
                                          m_useGpuModel, this);
    }
    if (!qEnvironmentVariableIsSet("MYELIN_DISABLE_OCR")) {
        m_ocr = new OcrIndex(this);
    }
    // Scanned formulas -> LaTeX, lazily for the source open in Liquid. The
    // models are optional (pinned in resources/formula-models.json).
    if (!qEnvironmentVariableIsSet("MYELIN_DISABLE_FORMULAS")) {
        m_formulas = new FormulaIndex(FormulaStore::defaultPath(), this);
    }

    // One-time upgrade of older notes: numbered anchor links (anchor:N)
    // become stable IDs (anchor:ID). Bookkeeping, so `modified` is kept.
    {
        const QVector<Note> notes = m_store->notes();
        for (Note note : notes) {
            if (Note::migrateToAnchorIds(note)) m_store->save(note, false);
        }
    }

    buildUi();
    m_sources->setHistoryStore(m_history);
    if (m_formulas) m_sources->setFormulaIndex(m_formulas);
    m_canvas->setHistoryStore(m_history);
    m_canvas->setCanvasStore(m_canvases);
    connectSignals();
    // The app opens on Home: populate the lists but do not load any work's
    // sources until the user opens it (or a note is created/restored).
    populateWorkList(true);
    updateEditorState();
    rebuildRecent();

    // Catch up the index: notes are cheap; sources skip unless size/mtime changed.
    for (const Note &note : m_store->notes()) {
        m_index->indexNote(note.id, note.title, note.body);
        for (const QString &path : note.documents) {
            m_index->indexSource(note.id, path);
            if (m_paragraphs) {
                m_paragraphs->indexSource(note.id, path);
            }
            requestOcrForPath(path);
        }
    }
    for (const SourceDocument &document : m_documents->documents()) {
        m_index->indexSource(document.id, document.path);
        if (m_paragraphs) {
            m_paragraphs->indexSource(document.id, document.path);
        }
        requestOcrForPath(document.path);
    }
    for (const CanvasWork &canvas : m_canvases->canvases()) {
        indexCanvasWork(canvas);
    }
    m_currentSource = m_sources->currentIndex();

    // Superseded blocks no anchor points at are dead weight; the worker
    // queues this behind the open note's request, so it never delays it.
    QSet<QByteArray> referencedBlocks;
    for (const Note &note : m_store->notes()) {
        for (const Anchor &anchor : note.anchors) {
            if (!anchor.blockId.isEmpty()) referencedBlocks.insert(anchor.blockId);
        }
    }
    m_sources->pruneBlocks(referencedBlocks);
    requestBlockAssignments();
    pruneOrphanedContent(); // background: drop blocks/marks of removed work

    statusBar()->hide();
}

void MainWindow::connectSignals()
{
    // The one list whose entries carry a colour of their own.
    connect(Theme::Notifier::instance(), &Theme::Notifier::changed, this, &MainWindow::refreshCanvasViews);
    connect(m_search, &QLineEdit::textChanged, this, [this](const QString &text) {
        m_filterTimer->start();
        if (text.trimmed().isEmpty()) {
            clearHomeSearch();
        } else if (m_homeSearchTimer) {
            m_homeSearchTimer->start();
        }
    });
    connect(m_filterTimer, &QTimer::timeout, this, &MainWindow::applyWorkFilter);
    if (m_homeSearchTimer) {
        connect(m_homeSearchTimer, &QTimer::timeout, this, &MainWindow::runHomeSearch);
    }
    connect(m_list, &QListWidget::currentRowChanged, this, [this] { onSelectionChanged(); });
    // Picking a note on Home opens it on the note screen.
    connect(m_list, &QListWidget::itemClicked, this, [this] {
        onSelectionChanged();
        showNoteScreen();
    });
    connect(m_list, &QListWidget::itemActivated, this, [this] {
        onSelectionChanged();
        showNoteScreen();
    });
    connect(m_newButton, &QPushButton::clicked, this, &MainWindow::importMedia);
    connect(m_documents, &DocumentStore::documentsChanged, this, [this] {
        refreshList();
        if (m_screens->currentWidget() == m_homeScreen) rebuildRecent();
    });
    connect(m_canvases, &CanvasStore::canvasesChanged, this, [this] {
        refreshList();
        if (m_screens->currentWidget() == m_homeScreen) rebuildRecent();
    });
    connect(m_canvases, &CanvasStore::canvasSaved, this, [this](const QString &id) {
        m_filterCacheValid = false;
        const CanvasWork *saved = m_canvases->canvas(id);
        if (!saved) return;
        for (int row = 0; row < m_list->count(); ++row) {
            QListWidgetItem *item = m_list->item(row);
            if (item->data(Qt::UserRole).toString() != id) continue;
            item->setText(saved->displayTitle());
            item->setToolTip(tr("Canvas · %1 objects · %2 views")
                                 .arg(saved->objects.size()).arg(saved->views.size()));
            break;
        }
    });
    connect(m_deleteButton, &QPushButton::clicked, this, &MainWindow::deleteCurrentNote);
    connect(m_title, &QLineEdit::textEdited, this, &MainWindow::onEditorChanged);
    connect(m_body, &MarkdownEditor::sourceChanged, this, &MainWindow::onEditorChanged);
    connect(m_body, &MarkdownEditor::sourceEdited, this, &MainWindow::onEditorSourceEdited);
    connect(m_saveTimer, &QTimer::timeout, this, [this] {
        saveCurrentEditor();
        saveCurrentCanvas();
    });
    connect(m_store, &NoteStore::notesChanged, this, &MainWindow::refreshList);
    connect(m_store, &NoteStore::notesChanged, this, [this] {
        if (m_screens->currentWidget() == m_homeScreen) rebuildRecent();
    });
    connect(m_sources, &SourcePane::documentsChanged, this, &MainWindow::onDocumentsChanged);
    connect(m_sources, &SourcePane::currentChanged, this, &MainWindow::onSourceChanged);
    connect(m_sources, &SourcePane::quotesPinned, this, &MainWindow::onQuotesPinned);
    connect(m_sources, &SourcePane::backRequested, this, &MainWindow::navigateBack);
    connect(m_sources, &SourcePane::marksEdited, this, [this] {
        if (!m_currentWorkspacePath.isEmpty()) promoteWorkspaceItemToWork(false);
    });
    connect(m_sources, &SourcePane::workspacePromotionRequested, this, [this] {
        if (!m_currentWorkspacePath.isEmpty()) promoteWorkspaceItemToWork();
    });
    connect(m_sources, &SourcePane::blocksAssigned, this, &MainWindow::onBlocksAssigned);
    // Background work shows in the footer so slow (CPU-only) runs never
    // look stuck. Keys are per source so parallel files show separately.
    connect(m_sources, &SourcePane::blockProgress, this,
            [this](const QString &path, int done, int total) {
                m_activity->setJob(QStringLiteral("blocks:") + path,
                                   tr("Parsing %1").arg(QFileInfo(path).fileName()), done, total);
            });
    connect(m_sources, &SourcePane::blockWorkFinished, this, [this](const QString &path) {
        m_activity->finishJob(QStringLiteral("blocks:") + path);
    });
    connect(m_index, &SearchIndex::sourceProgress, this,
            [this](const QString &path, int done, int total) {
                m_ftsPendingPaths.insert(path);
                m_activity->setJob(QStringLiteral("fts:") + path,
                                   tr("Indexing %1").arg(QFileInfo(path).fileName()), done, total);
                updateHomeStatsBar();
            });
    connect(m_index, &SearchIndex::sourceFinished, this, [this](const QString &path) {
        m_ftsPendingPaths.remove(path);
        m_activity->finishJob(QStringLiteral("fts:") + path);
        updateHomeStatsBar();
    });
    if (m_ocr) {
        connect(m_ocr, &OcrIndex::progress, this, [this](const QString &path, int page, int pages) {
            m_ocrActive = true;
            m_ocrPendingPaths.insert(path);
            if (pages <= 1) {
                const int total = m_ocrCompleted + int(m_ocrPendingPaths.size());
                if (total > 1) {
                    m_activity->setJob(QStringLiteral("ocr:batch"),
                                       tr("OCR %1").arg(QFileInfo(path).fileName()),
                                       m_ocrCompleted, total);
                } else {
                    m_activity->setJob(QStringLiteral("ocr:") + path,
                                       tr("OCR %1").arg(QFileInfo(path).fileName()), 0, 0);
                }
            } else {
                m_activity->setJob(QStringLiteral("ocr:") + path,
                                   tr("OCR %1").arg(QFileInfo(path).fileName()), page, pages);
            }
            updateHomeStatsBar();
        });
        connect(m_ocr, &OcrIndex::pageReady, this,
                [this](const QString &path, const QByteArray &sha, int page) {
            OcrPage ocr;
            if (!OcrCache::instance().page(sha, page, &ocr) || ocr.text.trimmed().isEmpty()) {
                return;
            }
            for (const Note &note : m_store->notes()) {
                if (note.documents.contains(path)) m_index->indexPage(note.id, path, page, ocr.text);
            }
            for (const SourceDocument &document : m_documents->documents()) {
                if (document.path == path) m_index->indexPage(document.id, path, page, ocr.text);
            }
            for (const CanvasWork &canvas : m_canvases->canvases()) {
                for (const CanvasObject &object : canvas.objects) {
                    if (object.kind == QLatin1String("source") && object.sourcePath == path) {
                        m_index->indexPage(canvas.id, path, page, ocr.text);
                        break;
                    }
                }
            }
        });
        connect(m_ocr, &OcrIndex::statsReady, this, [this](int documents, int pages) {
            m_ocrDocs = documents;
            m_ocrPages = pages;
            updateHomeStatsBar();
        });
        connect(m_ocr, &OcrIndex::finished, this,
                [this](const QString &path, const QByteArray &, bool changed) {
            m_activity->finishJob(QStringLiteral("ocr:") + path);
            if (m_ocrPendingPaths.remove(path)) {
                ++m_ocrCompleted;
            }
            if (m_ocrPendingPaths.isEmpty()) {
                m_ocrCompleted = 0;
                m_ocrActive = false;
                m_activity->finishJob(QStringLiteral("ocr:batch"));
                m_ocr->requestStats();
            } else if (m_activity->hasJob(QStringLiteral("ocr:batch"))) {
                const int total = m_ocrCompleted + int(m_ocrPendingPaths.size());
                m_activity->setJob(QStringLiteral("ocr:batch"),
                                   tr("OCR %1").arg(QFileInfo(path).fileName()),
                                   m_ocrCompleted, total);
            }
            reindexPathOwners(path, changed);
            updateHomeStatsBar();
        });
    }
    if (m_formulas) {
        connect(m_formulas, &FormulaIndex::progress, this, [this](const QString &path, int done, int total) {
            if (done < total) {
                m_activity->setJob(QStringLiteral("formula:") + path,
                                   tr("Formulas %1").arg(QFileInfo(path).fileName()), done, total);
            } else {
                m_activity->finishJob(QStringLiteral("formula:") + path);
            }
        });
        connect(m_formulas, &FormulaIndex::unavailable, this, [](const QString &reason) {
            qWarning("formula recognition unavailable: %s", qPrintable(reason));
        });
    }
    if (m_paragraphs) {
        connect(m_paragraphs, &ParagraphIndex::statusChanged, this,
                [this](ParagraphStatus status, const QString &message, int done, int total) {
                    const QString key = QStringLiteral("semantic");
                    if (status == ParagraphStatus::Starting || status == ParagraphStatus::Indexing) {
                        QString label = message;
                        if (label.endsWith(QStringLiteral("…"))) label.chop(1);
                        m_activity->setJob(key, label, done, total);
                    } else {
                        m_activity->finishJob(key);
                    }
                });
    }
    connect(m_sources, &SourcePane::documentBlocksReady, this, [this](const QByteArray &sha) {
        if (m_unassignedShas.contains(sha)) requestBlockAssignments(sha);
    });
    connect(m_sources, &SourcePane::sourceInfoRequested, this, &MainWindow::editSourceInfo);
    connect(m_sources, &SourcePane::addArxivRequested, this, &MainWindow::addSourceByArxiv);
    connect(m_sources, &SourcePane::addDoiRequested, this, &MainWindow::addSourceByDoi);
    connect(m_sources, &SourcePane::hasDocumentsChanged, this, [this](bool has) {
        m_addSourceButton->setVisible(!has && !m_currentId.isEmpty());
        if (has) {
            applySourcePaneWidth();
        }
    });
    connect(m_body, &QTextEdit::cursorPositionChanged, this, &MainWindow::onCursorAnchor);
    connect(m_store, &NoteStore::noteSaved, this, &MainWindow::onNoteSaved);

    auto *newAction = new QAction(this);
    newAction->setShortcut(QKeySequence::New);
    newAction->setShortcutContext(Qt::WindowShortcut);
    connect(newAction, &QAction::triggered, this, &MainWindow::openNewWork);
    addAction(newAction);

    auto *homeAction = new QAction(this);
    homeAction->setShortcut(QKeySequence(QStringLiteral("Alt+Home")));
    homeAction->setShortcutContext(Qt::WindowShortcut);
    connect(homeAction, &QAction::triggered, this, &MainWindow::showHome);
    addAction(homeAction);

    auto *backAction = new QAction(this);
    backAction->setShortcut(QKeySequence::Back);
    backAction->setShortcutContext(Qt::WindowShortcut);
    connect(backAction, &QAction::triggered, this, &MainWindow::navigateBack);
    addAction(backAction);

    auto *saveAction = new QAction(this);
    saveAction->setShortcut(QKeySequence::Save);
    saveAction->setShortcutContext(Qt::WindowShortcut);
    connect(saveAction, &QAction::triggered, this, &MainWindow::flushPendingSave);
    addAction(saveAction);

    // The note list filter (Ctrl+F is find in the note or source).
    auto *filterAction = new QAction(this);
    filterAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+F")));
    filterAction->setShortcutContext(Qt::WindowShortcut);
    connect(filterAction, &QAction::triggered, this, [this] {
        m_search->setFocus();
        m_search->selectAll();
    });
    addAction(filterAction);

    if (m_homeSearchResults) {
        connect(m_homeSearchResults, &QListWidget::itemClicked, this,
                [this](QListWidgetItem *item) { openHomeSearchItem(item); });
        connect(m_homeSearchResults, &QListWidget::itemActivated, this,
                [this](QListWidgetItem *item) { openHomeSearchItem(item); });
    }
    m_palette = new SearchPalette(m_index, m_paragraphs, this);
    m_palette->setPlacementWidget(m_body);
    m_palette->setTitleResolver([this](const QString &id) {
        const QString title = workTitle(id);
        return title;
    });
    connect(m_palette, &SearchPalette::activated, this, [this](const SearchIndex::Hit &hit) {
        openSearchResult(hit.noteId, hit.path, hit.page, m_palette->currentQuery());
    });
    connect(m_palette, &SearchPalette::paragraphActivated, this,
            [this](const ParagraphHit &hit) {
                if (m_palette->citationMode()) {
                    insertCitation(hit);
                } else {
                    openParagraph(hit);
                }
            });
    connect(m_palette, &SearchPalette::paragraphHighlighted, this,
            [this](const ParagraphHit &hit) { previewParagraph(hit); });
    connect(m_palette, &SearchPalette::dismissed, this, [this] {
        m_sources->clearParagraphHighlight();
    });
    auto *searchAction = new QAction(this);
    searchAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+K")));
    searchAction->setShortcutContext(Qt::WindowShortcut);
    connect(searchAction, &QAction::triggered, this, &MainWindow::openSearchForCursor);
    addAction(searchAction);

    // Ctrl+F: find in whichever side has focus, the note or the source.
    m_noteFind = new FindBar(m_body);
    m_sourceFind = new FindBar(m_sources->findHost());
    connect(m_noteFind, &FindBar::queryChanged, this, [this](const QString &query) {
        const QPair<int, int> r = m_body->findStep(query, 0);
        m_noteFind->setCount(r.first, query.isEmpty() ? -1 : r.second);
    });
    auto noteStep = [this](int direction) {
        const QPair<int, int> r = m_body->findStep(m_noteFind->query(), direction);
        m_noteFind->setCount(r.first, m_noteFind->query().isEmpty() ? -1 : r.second);
    };
    connect(m_noteFind, &FindBar::next, this, [noteStep] { noteStep(1); });
    connect(m_noteFind, &FindBar::previous, this, [noteStep] { noteStep(-1); });
    connect(m_noteFind, &FindBar::closed, this, [this] {
        m_body->clearFind();
        m_body->setFocus();
    });
    connect(m_sourceFind, &FindBar::queryChanged, this,
            [this](const QString &query) { m_sources->find(query, 0); });
    connect(m_sourceFind, &FindBar::next, this, [this] { m_sources->find(m_sourceFind->query(), 1); });
    connect(m_sourceFind, &FindBar::previous, this, [this] { m_sources->find(m_sourceFind->query(), -1); });
    connect(m_sourceFind, &FindBar::closed, this, [this] {
        m_sources->clearFind();
        m_sources->setFocus();
    });
    connect(m_sources, &SourcePane::findCount, m_sourceFind, &FindBar::setCount);
    connect(m_sources, &SourcePane::findRequested, this,
            [this] { m_sourceFind->open(m_sources->selectedTextForFind()); });
    connect(m_sources, &SourcePane::currentChanged, this, [this] {
        // Another source: the same query, searched there.
        if (m_sourceFind->isVisible()) m_sources->find(m_sourceFind->query(), 0);
    });
    auto *findAction = new QAction(this);
    findAction->setShortcut(QKeySequence::Find);
    findAction->setShortcutContext(Qt::WindowShortcut);
    connect(findAction, &QAction::triggered, this, [this] {
        QWidget *focus = QApplication::focusWidget();
        const bool inSource = focus && (focus == m_sources || m_sources->isAncestorOf(focus));
        if (inSource) {
            m_sourceFind->open(m_sources->selectedTextForFind());
        } else {
            m_noteFind->open(m_body->textCursor().selectedText());
        }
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
        QDialog dialog(this);
        dialog.setWindowTitle(tr("Keyboard shortcuts"));
        auto *layout = new QVBoxLayout(&dialog);
        auto *browser = new QTextBrowser(&dialog);
        browser->setObjectName(QStringLiteral("KeyboardShortcutsText"));
        browser->setFrameShape(QFrame::NoFrame);
        browser->setOpenExternalLinks(false);
        browser->setPlainText(tr("Editing\n"
            "  Backspace / Delete  Delete selection or previous/next character\n"
            "  Enter               New line\n"
            "  Tab                 Insert a tab\n"
            "  Ctrl+A              Select all\n"
            "  Ctrl+C / X / V      Copy / cut / paste\n"
            "  Ctrl+Z              Undo\n"
            "  Ctrl+Y, Ctrl+Shift+Z Redo\n"
            "  Arrows, Home/End    Move cursor (hold Shift to select)\n"
            "\nNotes\n"
            "  Ctrl+N              New work\n"
            "  Alt+Home            Home: all work and recents\n"
            "  Ctrl+S              Save now (also autosaves after 500 ms)\n"
            "  Ctrl+F              Find in the note or source (whichever has focus)\n"
            "                      (Enter / Shift+Enter: next / previous)\n"
            "  Ctrl+Shift+F        Filter the work list\n"
            "  Ctrl+1..9           Show source N (press again to return)\n"
            "  Hold Ctrl           Expand source names at bottom\n"
            "  Ctrl+K              Find/cite the paragraph at the cursor\n"
            "                      (↑↓ previews in the PDF, Enter cites)\n"
            "  Ctrl+Shift+E        Export note or canvas\n"
            "\nFormatting (toolbar, or type the Markdown)\n"
            "  Ctrl+B / Ctrl+I     Bold / italic\n"
            "  Alt+Shift+5         Strikethrough\n"
            "  Ctrl+E              Inline code\n"
            "  Ctrl+Shift+K        Link\n"
            "  Ctrl+Alt+0…4        Normal text / Heading 1–4\n"
            "  Ctrl+Shift+8/7/9    Bullets / numbers / checklist\n"
            "  Ctrl+Shift+.        Quote\n"
            "  Ctrl+Alt+C          Code block\n"
            "\nCanvas (with the canvas focused)\n"
            "  Del                 Delete selected object\n"
            "  F2                  Edit selected object\n"
            "  Ctrl+A              Select all objects\n"
            "  Ctrl+G / Ctrl+Shift+G  Group / ungroup selection\n"
            "  Ctrl+] / Ctrl+[     Bring forward / send backward\n"
            "  Ctrl+Shift+] / [    Bring to front / send to back\n"
            "  Arrows              Nudge (hold Shift for ×10)\n"
            "  Esc                 Leave Draw, capture or free inspect\n"
            "\nOffline paragraph model\n"
            "  Harrier-OSS-v1-0.6B Q4_K_M (MIT), served locally by llama-server.\n"
            "  SHA-256 is pinned in resources/harrier-model.json; the licence\n"
            "  notices are in LICENSE-THIRD-PARTY. Nothing leaves this computer."));
        layout->addWidget(browser, 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
        dialog.resize(560, 560);
        InWindow::exec(dialog);
    });
    addAction(helpAction);
}

void MainWindow::showHome()
{
    if (m_screens->currentWidget() != m_homeScreen) {
        pushNavCurrent();
    }
    flushPendingSave();
    saveSourcePaneWidth();
    rebuildRecent();
    m_screens->setCurrentWidget(m_homeScreen);
    if (m_homeSidebar) updateHomeSidebarLayout(width());
    m_homeButton->setEnabled(false);
    m_notesTable->setFocus();
}

void MainWindow::pushNavCurrent()
{
    if (m_navigatingBack || !m_screens) return;
    NavEntry current;
    if (m_screens->currentWidget() == m_homeScreen) {
        current = {NavEntry::Home, {}};
    } else if (m_screens->currentWidget() == m_canvasScreen && !m_currentCanvasId.isEmpty()) {
        current = {NavEntry::Canvas, m_currentCanvasId};
    } else if (m_screens->currentWidget() == m_noteScreen) {
        if (!m_currentId.isEmpty()) current = {NavEntry::Note, m_currentId};
        else if (!m_currentDocumentId.isEmpty()) current = {NavEntry::Document, m_currentDocumentId};
        else if (!m_currentWorkspacePath.isEmpty()) current = {NavEntry::Workspace, m_currentWorkspacePath};
        else return;
    } else {
        return;
    }
    if (!m_navHistory.isEmpty() && m_navHistory.last() == current) return;
    m_navHistory.append(current);
    if (m_navHistory.size() > 50) m_navHistory.removeFirst();
}

void MainWindow::navigateBack()
{
    m_navigatingBack = true;
    bool handled = false;
    while (!m_navHistory.isEmpty()) {
        const NavEntry target = m_navHistory.takeLast();
        if (target.kind == NavEntry::Home) {
            if (m_screens->currentWidget() != m_homeScreen) {
                showHome();
                handled = true;
                break;
            }
            continue;
        }
        if (target.kind == NavEntry::Note && m_store->note(target.idOrPath)) {
            if (m_screens->currentWidget() != m_noteScreen || m_currentId != target.idOrPath) {
                switchToNote(target.idOrPath);
                showNoteScreen();
                handled = true;
                break;
            }
            continue;
        }
        if (target.kind == NavEntry::Document && m_documents->document(target.idOrPath)) {
            if (m_screens->currentWidget() != m_noteScreen
                || m_currentDocumentId != target.idOrPath) {
                openDocument(target.idOrPath, false);
                showNoteScreen();
                handled = true;
                break;
            }
            continue;
        }
        if (target.kind == NavEntry::Canvas && m_canvases->canvas(target.idOrPath)) {
            if (m_screens->currentWidget() != m_canvasScreen
                || m_currentCanvasId != target.idOrPath) {
                switchToCanvas(target.idOrPath);
                showNoteScreen();
                handled = true;
                break;
            }
            continue;
        }
        if (target.kind == NavEntry::Workspace && QFileInfo::exists(target.idOrPath)) {
            if (m_screens->currentWidget() != m_noteScreen
                || m_currentWorkspacePath != target.idOrPath) {
                openWorkspaceItem(target.idOrPath);
                showNoteScreen();
                handled = true;
                break;
            }
            continue;
        }
    }
    if (!handled && m_screens && m_screens->currentWidget() != m_homeScreen) {
        showHome();
    }
    m_navigatingBack = false;
}

void MainWindow::showNoteScreen()
{
    if (!m_currentCanvasId.isEmpty() && m_canvasScreen) {
        m_screens->setCurrentWidget(m_canvasScreen);
        m_homeButton->setEnabled(true);
        m_canvas->setFocus();
        return;
    }
    if (m_screens->currentWidget() == m_noteScreen) {
        return;
    }
    m_screens->setCurrentWidget(m_noteScreen);
    m_homeButton->setEnabled(true);
    applySourcePaneWidth();
    if (!m_currentDocumentId.isEmpty() || !m_currentWorkspacePath.isEmpty()) {
        m_sources->setFocus();
        return;
    }
    if (!m_title->hasFocus()) m_body->setFocus();
}

void MainWindow::updateEditorState()
{
    const bool hasNote = !m_currentId.isEmpty() && m_store->note(m_currentId) != nullptr;
    const bool hasDocument = !m_currentDocumentId.isEmpty()
        && m_documents->document(m_currentDocumentId) != nullptr;
    const bool hasCanvas = !m_currentCanvasId.isEmpty()
        && m_canvases->canvas(m_currentCanvasId) != nullptr;
    m_title->setEnabled(hasNote);
    m_body->setEnabled(hasNote);
    if (m_canvasTitle) m_canvasTitle->setEnabled(hasCanvas);
    if (m_formatBar) m_formatBar->setEnabled(hasNote);
    m_deleteButton->setEnabled(hasNote || hasDocument || hasCanvas);
    if (m_exportButton) m_exportButton->setEnabled(hasNote || hasCanvas);
    updateCanvasActions();

    if (hasNote) {
        m_title->setPlaceholderText(tr("Title"));
        m_body->setPlaceholderText(tr("Start writing Markdown…"));
    } else {
        m_title->setPlaceholderText(tr("No note selected"));
        m_body->setPlaceholderText(tr("Create a note to start writing"));
    }
}

void MainWindow::flushPendingSave()
{
    // A single-shot timer is already inactive when timeout() is emitted, so
    // do not gate this on isActive(). Both save methods are no-ops when
    // nothing changed or the other work kind is active.
    saveCurrentEditor();
    saveCurrentCanvas();
    flushNoteHistory();
    if (m_canvas) m_canvas->flushHistory();
}

void MainWindow::openNewWork()
{
    showNewWorkScreen();
}

void MainWindow::showNewWorkScreen()
{
    flushPendingSave();
    saveSourcePaneWidth();
    m_screens->setCurrentWidget(m_newWorkScreen);
    m_homeButton->setEnabled(true);
    // Enter after Ctrl+N makes a note, the primary action.
    m_newWorkNoteButton->setFocus();
}

void MainWindow::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Settings"));
    auto *form = new QFormLayout(&dialog);
    auto *theme = new QComboBox(&dialog);
    theme->setObjectName(QStringLiteral("ThemeChoice"));
    theme->addItem(tr("Dark"), QStringLiteral("dark"));
    theme->addItem(tr("Light"), QStringLiteral("light"));
    theme->addItem(tr("Match system"), QStringLiteral("system"));
    theme->setCurrentIndex(qMax(0, theme->findData(Theme::preference())));
    form->addRow(tr("Appearance"), theme);
    // Shown at once; Cancel puts the old one back.
    const QString themeBefore = Theme::preference();
    connect(theme, &QComboBox::activated, &dialog, [theme] {
        Theme::setPreference(theme->currentData().toString());
    });
    connect(&dialog, &QDialog::rejected, &dialog, [themeBefore] { Theme::setPreference(themeBefore); });
    auto *device = new QComboBox(&dialog);
    device->addItem(tr("GPU (fastest)"), QStringLiteral("gpu"));
    device->addItem(tr("CPU (works without a GPU)"), QStringLiteral("cpu"));
    device->setCurrentIndex(m_useGpuModel ? 0 : 1);
    auto *deviceHint = new QLabel(tr("The local paragraph model uses this device. Measured here: "
                                     "GPU indexes a 198-paragraph paper in ~4.8 s, CPU in ~25 s; "
                                     "searches are ~11 ms vs ~130 ms. A running model server "
                                     "restarts on the next search."), &dialog);
    deviceHint->setWordWrap(true);

    auto *key = new QLineEdit(PaperFetcher::apiKey(), &dialog);
    key->setPlaceholderText(tr("optional"));
    key->setEchoMode(QLineEdit::PasswordEchoOnEdit);
    auto *hint = new QLabel(tr("Paper lookups use OpenAlex without an account. If you hit rate "
                               "limits (common on shared university networks), paste a free "
                               "OpenAlex API key here. It is stored only on this computer."), &dialog);
    hint->setWordWrap(true);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(tr("Paragraph model device"), device);
    form->addRow(deviceHint);
    form->addRow(tr("OpenAlex API key"), key);
    form->addRow(hint);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (InWindow::exec(dialog) == QDialog::Accepted) {
        PaperFetcher::setApiKey(key->text());
        const bool useGpu = device->currentData().toString() != QLatin1String("cpu");
        QSettings().setValue(QStringLiteral("model/device"),
                             useGpu ? QStringLiteral("gpu") : QStringLiteral("cpu"));
        if (useGpu != m_useGpuModel) {
            m_useGpuModel = useGpu;
            if (m_paragraphs) {
                m_paragraphs->setUseGpu(useGpu);
            }
        }
    }
}


void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    // Keep the Home sidebar state in step even while another screen is open,
    // otherwise its layout minimum can clamp a later attempt to go narrow.
    if (m_homeSidebar) updateHomeSidebarLayout(event->size().width());
}

bool MainWindow::eventFilter(QObject *obj, QEvent *event)
{
    if (obj == m_homeScreen && event->type() == QEvent::Resize && m_homeSidebar) {
        // Hide the sidebar under 900 px so Home (and the window) can be
        // narrow; the compact Works menu keeps works and New work reachable.
        updateHomeSidebarLayout(width());
    }
    if (obj == m_formatBar && event->type() == QEvent::Resize) {
        layoutFormatBar();
        return false;
    }
    const bool isKey = event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease;
    if (isKey && InWindow::isOpen()) return false; // the keys are the dialog's
    if (event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (!QApplication::activeModalWidget() && m_screens
            && m_screens->currentWidget() == m_noteScreen && !m_currentId.isEmpty()) {
            QWidget *focus = QApplication::focusWidget();
            const bool inSource = focus && (focus == m_sources || m_sources->isAncestorOf(focus));
            const bool textEntry = (qobject_cast<QLineEdit *>(focus) && focus != m_title)
                || qobject_cast<QPlainTextEdit *>(focus)
                || (qobject_cast<QTextEdit *>(focus) && focus != m_body);
            const bool ctrl = key->modifiers() == Qt::ControlModifier;
            const bool ctrlShift = key->modifiers()
                == (Qt::ControlModifier | Qt::ShiftModifier);
            if (!inSource && !textEntry) {
                if ((ctrl && key->key() == Qt::Key_Z) || key->matches(QKeySequence::Undo)) {
                    noteUndo();
                    return true;
                }
                if ((ctrl && key->key() == Qt::Key_Y)
                    || (ctrlShift && key->key() == Qt::Key_Z)
                    || key->matches(QKeySequence::Redo)) {
                    noteRedo();
                    return true;
                }
            }
        }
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
    } else if (event->type() == QEvent::MouseButtonPress) {
        QWidget *clicked = qobject_cast<QWidget *>(obj);
        if (!clicked && obj) {
            clicked = qobject_cast<QWidget *>(obj->parent());
        }
        if (m_palette && m_palette->isVisible() && clicked
            && clicked != m_palette && !m_palette->isAncestorOf(clicked)) {
            m_palette->hide();
        }
        m_sources->clearTransientHighlightUnlessInside(clicked);
    }
    return QMainWindow::eventFilter(obj, event);
}

void MainWindow::exportWorkspace()
{
    if (!m_currentCanvasId.isEmpty() && m_canvas && m_canvases->canvas(m_currentCanvasId)) {
        flushPendingSave();
        const CanvasWork *canvas = m_canvases->canvas(m_currentCanvasId);
        if (!canvas || !m_canvas) return;
        const QString directory = QFileDialog::getExistingDirectory(
            this, tr("Export Canvas work"));
        if (directory.isEmpty()) return;
        QString error;
        auto anchorLookup = [this](const QString &noteId, const QString &anchorId,
                                   Anchor *out) -> bool {
            const Note *note = m_store->note(noteId);
            if (!note) return false;
            const QVector<int> pieces = Note::anchorIndices(note->anchors, anchorId);
            if (pieces.isEmpty()) return false;
            if (out) *out = note->anchors.at(pieces.first());
            return true;
        };
        if (!exportCanvas(*canvas, m_canvases->canvasDirectory(canvas->id),
                          m_canvases->curatedDirectory(canvas->id), directory, &error,
                          anchorLookup)) {
            InWindow::warning(this, tr("Export"), error);
            return;
        }
        InWindow::information(this, tr("Export"),
                                 tr("Exported Canvas work to %1 with curated stages and "
                                    "alternatives (history is never exported).").arg(directory));
        return;
    }
    const Note *note = m_currentId.isEmpty() ? nullptr : m_store->note(m_currentId);
    if (!note) {
        return;
    }

    const QString directory = QFileDialog::getExistingDirectory(
        this, tr("Export workspace with anchors"));
    if (directory.isEmpty()) {
        return;
    }

    QString error;
    const QString blockStore = QFileInfo(m_store->notesDirectory()).dir()
                                   .filePath(QStringLiteral("sourceblocks.sqlite"));
    if (!exportNote(*note, directory, blockStore, &error)) {
        InWindow::warning(this, tr("Export"), error);
        return;
    }
    InWindow::information(this, tr("Export"),
                             tr("Exported to %1. Papers are linked by DOI/arXiv; only files "
                                "whose licence allows it were bundled.").arg(directory));
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    flushPendingSave();
    saveUiState();
    QMainWindow::closeEvent(event);
}

void MainWindow::showEvent(QShowEvent *event)
{
    QMainWindow::showEvent(event);
    applySourcePaneWidth();
}

void MainWindow::applySourcePaneWidth()
{
    if (!m_splitter || !m_sources->isVisible()) {
        return;
    }
    const int total = m_splitter->width();
    if (total <= 0) {
        // Called before the first layout (a note can load in the constructor);
        // retry once the window has a real width.
        QTimer::singleShot(0, this, &MainWindow::applySourcePaneWidth);
        return;
    }
    const int width = qBound(160, m_sourcePaneWidth, qMax(160, total - 280));
    const int editor = qMax(280, total - width);
    m_splitter->setSizes({width, editor});
}


QString MainWindow::currentWorkKey() const
{
    if (!m_currentCanvasId.isEmpty()) {
        return QStringLiteral("canvas/") + m_currentCanvasId;
    }
    if (!m_currentDocumentId.isEmpty()) {
        return QStringLiteral("document/") + m_currentDocumentId;
    }
    if (!m_currentId.isEmpty()) {
        return QStringLiteral("note/") + m_currentId;
    }
    return {};
}

void MainWindow::loadSourcePaneWidth()
{
    const QString key = currentWorkKey();
    int width = 0;
    if (!key.isEmpty()) {
        width = QSettings().value(QStringLiteral("workview/") + key
                                      + QStringLiteral("/sourcePaneWidth"), 0).toInt();
    }
    if (width <= 0) {
        // A work opened for the first time starts from the last width the
        // user chose, then keeps its own from then on.
        width = QSettings().value(QStringLiteral("ui/sourcePaneWidth"), 440).toInt();
    }
    m_sourcePaneWidth = qBound(160, width, 1200);
    applySourcePaneWidth();
}

void MainWindow::saveSourcePaneWidth()
{
    const QString key = currentWorkKey();
    if (key.isEmpty() || !m_splitter) return;
    if (m_sources->isVisible() && m_editorPane && m_editorPane->isVisible()) {
        const int width = m_splitter->sizes().value(0);
        if (width > 0) m_sourcePaneWidth = width;
    }
    QSettings settings;
    settings.setValue(QStringLiteral("workview/") + key + QStringLiteral("/sourcePaneWidth"),
                      m_sourcePaneWidth);
    settings.setValue(QStringLiteral("ui/sourcePaneWidth"), m_sourcePaneWidth);
}

void MainWindow::saveUiState()
{
    saveSourcePaneWidth();
}