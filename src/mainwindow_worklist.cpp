#include "mainwindow.h"

#include "markdowneditor.h"
#include "activitybar.h"
#include "documentstore.h"
#include "canvasstore.h"
#include "canvaswidget.h"
#include "sourceexcursion.h"
#include "exporter.h"
#include "findbar.h"
#include "homewidgets.h"
#include "ocr.h"
#include "ocrindex.h"
#include "paragraphsplit.h"
#include "paperfetch.h"
#include "paragraphindex.h"
#include "searchindex.h"
#include "searchpalette.h"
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
#include <QInputDialog>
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

namespace {

bool isImageDocument(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("png") || suffix == QLatin1String("jpg")
        || suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp")
        || suffix == QLatin1String("bmp") || suffix == QLatin1String("gif")
        || suffix == QLatin1String("tif") || suffix == QLatin1String("tiff");
}

QString workKindTag(const QString &kind, const QString &path = {})
{
    if (kind == QLatin1String("note")) return QStringLiteral("NOTE");
    if (kind == QLatin1String("canvas")) return QStringLiteral("CANVAS");
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (isImageDocument(path)) return QStringLiteral("IMG");
    if (suffix == QLatin1String("pdf")) return QStringLiteral("PDF");
    if (suffix == QLatin1String("epub")) return QStringLiteral("EPUB");
    if (suffix == QLatin1String("html") || suffix == QLatin1String("htm")) return QStringLiteral("HTML");
    if (suffix == QLatin1String("md") || suffix == QLatin1String("markdown")) return QStringLiteral("MD");
    if (suffix == QLatin1String("txt")) return QStringLiteral("TXT");
    return suffix.isEmpty() ? QStringLiteral("FILE") : suffix.left(4).toUpper();
}

// 0 all, 1 notes, 2 documents (non-image), 3 images, 4 canvases.
bool workMatchesFilter(int filter, const QString &kind, const QString &path = {})
{
    if (filter == 0) return true;
    if (kind == QLatin1String("note")) return filter == 1;
    if (kind == QLatin1String("canvas")) return filter == 4;
    if (kind == QLatin1String("document")) {
        return isImageDocument(path) ? filter == 3 : filter == 2;
    }
    return false;
}

// Segmented main tabs classify *imported source media*:
// 0 all, 1 docs, 2 images, 3 PDFs, 4 other.
int mediaCategoryForSuffix(QString suffix)
{
    suffix = suffix.toLower();
    if (suffix == QLatin1String("png") || suffix == QLatin1String("jpg")
        || suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp")
        || suffix == QLatin1String("bmp") || suffix == QLatin1String("gif")
        || suffix == QLatin1String("tif") || suffix == QLatin1String("tiff")) {
        return 2;
    }
    if (suffix == QLatin1String("pdf")) return 3;
    if (suffix == QLatin1String("epub") || suffix == QLatin1String("html")
        || suffix == QLatin1String("htm") || suffix == QLatin1String("txt")
        || suffix == QLatin1String("md") || suffix == QLatin1String("markdown")
        || suffix == QLatin1String("rtf") || suffix == QLatin1String("doc")
        || suffix == QLatin1String("docx") || suffix == QLatin1String("odt")) {
        return 1;
    }
    return 4;
}

int mediaCategoryForPath(const QString &path)
{
    return mediaCategoryForSuffix(QFileInfo(path).suffix());
}

bool noteHasMedia(const Note &note, int mediaTab)
{
    if (mediaTab == 0) return true;
    for (const QString &path : note.documents) {
        if (mediaCategoryForPath(path) == mediaTab) return true;
    }
    return false;
}

bool canvasHasMedia(const CanvasWork &canvas, int mediaTab)
{
    if (mediaTab == 0) return true;
    for (const QString &path : canvas.sources) {
        if (mediaCategoryForPath(path) == mediaTab) return true;
    }
    for (const CanvasObject &object : canvas.objects) {
        if (object.kind == QLatin1String("source") && !object.sourcePath.isEmpty()
            && mediaCategoryForPath(object.sourcePath) == mediaTab) {
            return true;
        }
    }
    return false;
}

} // namespace

void MainWindow::ensureFilterCache()
{
    const QString filter = m_search->text().trimmed();
    if (m_filterCacheValid && m_filterCacheText == filter) return;
    m_filterCacheValid = true;
    m_filterCacheText = filter;
    m_filterMatchedNotes.clear();
    m_filterMatchedDocs.clear();
    m_filterMatchedCanvases.clear();
    if (filter.isEmpty()) return;
    for (const Note &note : m_store->notes()) {
        if (note.title.contains(filter, Qt::CaseInsensitive)
            || note.body.contains(filter, Qt::CaseInsensitive)) {
            m_filterMatchedNotes.insert(note.id);
        }
    }
    for (const SourceDocument &document : m_documents->documents()) {
        if (document.title.contains(filter, Qt::CaseInsensitive)
            || QFileInfo(document.path).fileName().contains(filter, Qt::CaseInsensitive)) {
            m_filterMatchedDocs.insert(document.id);
        }
    }
    for (const CanvasWork &canvas : m_canvases->canvases()) {
        bool match = canvas.title.contains(filter, Qt::CaseInsensitive);
        if (!match) {
            for (const CanvasObject &object : canvas.objects) {
                if (object.kind == QLatin1String("text")
                    && object.text.contains(filter, Qt::CaseInsensitive)) {
                    match = true;
                    break;
                }
            }
        }
        if (match) m_filterMatchedCanvases.insert(canvas.id);
    }
}

void MainWindow::updateHomeSidebarLayout(int width)
{
    if (!m_homeSidebar) return;
    const bool wide = width >= 900;
    if (wide != m_homeSidebar->isVisible()) {
        m_homeSidebar->setVisible(wide);
        // Without the sidebar the panel keeps an 8 px frame gap on the left.
        m_homeScreen->layout()->setContentsMargins(wide ? 0 : 8, 0, 8, 8);
    }
    // A width of its own, a little less in a narrower window: left to the
    // layout, the panel's status line squeezed it to a strip.
    const int sidebar = qBound(200, width - 700, 248);
    if (wide && m_homeSidebar->width() != sidebar) m_homeSidebar->setFixedWidth(sidebar);
    if (m_compactWorksButton) m_compactWorksButton->setVisible(!wide);
    // The counts come first; the OCR/index text shows where both fit.
    if (m_homeStatsRight && m_homeStatsLeft) {
        const int room = width - (wide ? sidebar : 8) - 8 - 44;
        m_homeStatsRight->setVisible(m_homeStatsLeft->sizeHint().width()
                                         + m_homeStatsRight->sizeHint().width() <= room);
    }
}

void MainWindow::showCompactWorksMenu()
{
    if (!m_compactWorksButton) return;
    QMenu menu(this);
    QAction *newWork = menu.addAction(tr("New work…"));
    newWork->setShortcut(QKeySequence(QStringLiteral("Ctrl+N")));
    connect(newWork, &QAction::triggered, this, &MainWindow::openNewWork);
    menu.addAction(tr("Import media…"), this, &MainWindow::importMedia);
    menu.addSeparator();
    if (m_workFilter) {
        QMenu *show = menu.addMenu(tr("Show"));
        for (int i = 0; i < m_workFilter->count(); ++i) {
            QAction *choice = show->addAction(m_workFilter->itemText(i));
            choice->setCheckable(true);
            choice->setChecked(i == m_workFilter->currentIndex());
            connect(choice, &QAction::triggered, this, [this, i] { m_workFilter->setCurrentIndex(i); });
        }
        menu.addSeparator();
    }
    if (m_list) {
        for (int row = 0; row < m_list->count(); ++row) {
            const QListWidgetItem *item = m_list->item(row);
            if (!item) continue;
            const QString id = item->data(Qt::UserRole).toString();
            const QString kind = item->data(WorkList::KindRole).toString();
            const QString label = kind.isEmpty() ? item->text()
                : QStringLiteral("%1  ·  %2").arg(kind, item->text());
            QAction *open = menu.addAction(label);
            open->setToolTip(item->toolTip());
            connect(open, &QAction::triggered, this, [this, id] {
                openWork(id);
                showNoteScreen();
            });
        }
        if (m_list->count() == 0) {
            QAction *empty = menu.addAction(tr("No works yet"));
            empty->setEnabled(false);
        }
    }
    menu.exec(m_compactWorksButton->mapToGlobal(QPoint(0, m_compactWorksButton->height())));
}

void MainWindow::showMediaContextMenu(const QString &id, const QPoint &globalPos)
{
    QMenu menu(this);
    if (id.startsWith(QStringLiteral("workspace:"))) {
        const QString path = id.mid(10);
        const QFileInfo info(path);
        for (const SourceDocument &document : m_documents->documents()) {
            if (document.path != path) continue;
            QAction *remove = menu.addAction(tr("Delete imported copy…"));
            QAction *picked = menu.exec(globalPos);
            if (picked != remove) return;
            const auto answer = QMessageBox::question(
                this, tr("Delete imported copy"),
                tr("Delete the imported copy “%1”?\nThe original file and any Work using it are untouched.")
                    .arg(info.fileName()),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (answer != QMessageBox::Yes) return;
            const QString documentId = document.id;
            if (m_currentDocumentId == documentId) m_currentDocumentId.clear();
            if (m_documents->remove(documentId)) {
                m_index->removeNote(documentId);
                if (m_paragraphs) m_paragraphs->removeNote(documentId);
                pruneOrphanedContent();
                rebuildRecent();
            } else {
                QMessageBox::warning(this, tr("Delete imported copy"),
                                     tr("The imported copy could not be deleted."));
            }
            return;
        }
        // A copy owned by a Note or Canvas is removed from that Work, never
        // deleted behind its back from the Workspace list.
        for (const Note &note : m_store->notes()) {
            if (note.documents.contains(path)) {
                menu.addAction(tr("Open note “%1”").arg(note.displayTitle()), this,
                               [this, workId = note.id] { openWork(workId); showNoteScreen(); });
            }
        }
        for (const CanvasWork &canvas : m_canvases->canvases()) {
            bool uses = false;
            for (const CanvasObject &object : canvas.objects) {
                if (object.kind == QLatin1String("source") && object.sourcePath == path) {
                    uses = true;
                    break;
                }
            }
            if (uses) {
                menu.addAction(tr("Open canvas “%1”").arg(canvas.displayTitle()), this,
                               [this, workId = canvas.id] {
                                   openWork(workId);
                                   showNoteScreen();
                               });
            }
        }
        if (!menu.isEmpty()) {
            QAction *hint = menu.addAction(tr("This copy belongs to a Work; remove it there"));
            hint->setEnabled(false);
        }
    } else if (id.startsWith(QStringLiteral("media:"))) {
        const QByteArray sha = QByteArray::fromHex(id.mid(6).toLatin1());
        for (const SourceLibrary::Entry &entry : std::as_const(m_libraryEntries)) {
            if (entry.sha != sha) continue;
            for (int i = 0; i < entry.workIds.size(); ++i) {
                const QString title = entry.workTitles.value(i, tr("Work"));
                menu.addAction(tr("Open %1").arg(title), this,
                               [this, workId = entry.workIds.at(i)] {
                                   openWork(workId);
                                   showNoteScreen();
                               });
            }
            break;
        }
        menu.addSeparator();
        menu.addAction(tr("Show individual copies in Workspace"), this, [this] {
            if (m_homeScope) m_homeScope->setCurrent(1);
        });
    }
    if (!menu.isEmpty()) menu.exec(globalPos);
}

QString MainWindow::populateWorkList(bool selectCurrent)
{
    const QString preferredId = !m_currentCanvasId.isEmpty() ? m_currentCanvasId
        : !m_currentDocumentId.isEmpty() ? m_currentDocumentId : m_currentId;

    struct Entry
    {
        QString id;
        QString title;
        QString tooltip;
        QString kind;
        QDateTime modified;
        QString path;
    };
    QVector<Entry> entries;
    entries.reserve(m_store->notes().size() + m_canvases->canvases().size());
    // The sidebar list is independent of Home's search and media tabs; only
    // its own work-kind dropdown filters it. Simple imported media files are not
    // works until associated with a Note or Canvas.
    const int workFilter = m_workFilter ? m_workFilter->currentData().toInt() : 0;
    for (const Note &note : m_store->notes()) {
        if (!workMatchesFilter(workFilter, QStringLiteral("note"))) continue;
        entries.append({note.id, note.displayTitle(), note.body.left(kPreviewLength),
                        QStringLiteral("note"), note.modified, {}});
    }
    for (const CanvasWork &canvas : m_canvases->canvases()) {
        if (!workMatchesFilter(workFilter, QStringLiteral("canvas"))) continue;
        entries.append({canvas.id, canvas.displayTitle(),
                        tr("Canvas · %1 objects · %2 views").arg(canvas.objects.size())
                            .arg(canvas.views.size()),
                        QStringLiteral("canvas"), canvas.modified, {}});
    }
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        return a.modified > b.modified;
    });

    m_list->blockSignals(true);
    m_list->clear();
    for (const Entry &entry : std::as_const(entries)) {
        auto *item = new QListWidgetItem(entry.title, m_list);
        item->setData(Qt::UserRole, entry.id);
        item->setData(Qt::UserRole + 1, entry.kind);
        item->setData(WorkList::KindRole, workKindTag(entry.kind, entry.path));
        item->setToolTip(entry.tooltip);
    }
    int preferredRow = -1;
    for (int row = 0; row < m_list->count(); ++row) {
        if (m_list->item(row)->data(Qt::UserRole).toString() == preferredId) {
            preferredRow = row;
            break;
        }
    }
    if (selectCurrent) {
        m_list->setCurrentRow(preferredRow);
        m_list->blockSignals(false);
        return {};
    }
    m_list->blockSignals(false);

    if (preferredRow >= 0) return preferredId;
    if (m_list->count() > 0) {
        return m_list->item(0)->data(Qt::UserRole).toString();
    }
    return {};
}

void MainWindow::refreshList()
{
    flushPendingSave();
    m_filterCacheValid = false;
    populateWorkList(true);
    updateEditorState();
}

void MainWindow::applyWorkFilter()
{
    // Home search filters only Home's table/media results, never the sidebar.
    if (m_screens->currentWidget() == m_homeScreen) rebuildRecent();
}


void MainWindow::pruneOrphanedContent()
{
    QVector<QString> liveSources;
    QVector<QByteArray> keepDocs;
    for (const Note &note : m_store->notes()) {
        for (const QString &path : note.documents) liveSources.append(path);
        for (const Anchor &anchor : note.anchors) {
            if (anchor.sourceSha256.size() == 32) keepDocs.append(anchor.sourceSha256);
        }
    }
    for (const SourceDocument &document : m_documents->documents()) {
        liveSources.append(document.path);
    }
    for (const CanvasWork &canvas : m_canvases->canvases()) {
        for (const CanvasObject &object : canvas.objects) {
            if (object.kind == QLatin1String("source") && !object.sourcePath.isEmpty()) {
                liveSources.append(object.sourcePath);
            }
        }
    }
    m_sources->pruneOrphanedContent(liveSources, keepDocs);
}

void MainWindow::onSelectionChanged()
{
    const QListWidgetItem *item = m_list->currentItem();
    if (!item) {
        openWork(QString());
        return;
    }
    const QString kind = item->data(Qt::UserRole + 1).toString();
    const QString id = item->data(Qt::UserRole).toString();
    if (kind == QLatin1String("canvas")) {
        switchToCanvas(id);
    } else if (kind == QLatin1String("document")) {
        openDocument(id);
    } else {
        switchToNote(id);
    }
}

void MainWindow::switchToNote(const QString &id)
{
    if (id != m_currentId || !m_currentDocumentId.isEmpty() || !m_currentCanvasId.isEmpty()
        || !m_currentWorkspacePath.isEmpty()) {
        pushNavCurrent();
        flushPendingSave();
        saveSourcePaneWidth(); // the work being left keeps its own width
        m_currentDocumentId.clear();
        m_currentCanvasId.clear();
        m_currentWorkspacePath.clear();
        m_sources->setWorkspaceViewing(false);
        m_canvasDirty = false;
        m_currentId = id;
        loadSourcePaneWidth();
        if (m_editorPane) m_editorPane->show();
        loadNoteIntoEditor(id);
    }

    selectWorkInList(id);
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
            if (copy.sourceInfo.contains(path)) {
                copy.sourceInfo.insert(imported, copy.sourceInfo.take(path));
            }
            path = imported;
            m_index->indexSource(id, imported);
            if (m_paragraphs) m_paragraphs->indexSource(id, imported);
            requestOcrForPath(imported);
            migrated = true;
        }
        if (Note::migrateToAnchorIds(copy)) {
            migrated = true;
        }
        if (migrated) {
            m_store->save(copy);
        }
        const Note *note = m_store->note(id);
        m_title->setText(note->title);
        m_title->setCursorPosition(0); // show the start of long titles
        m_body->setMarkdownSource(note->body);
        m_referenceBody = note->body;
        m_anchorRefCounts.clear();
        m_anchorCountsValid = false;
        if (m_noteFind && m_noteFind->isVisible()) {
            m_noteFind->setCount(-1, -1); // the query stays; Enter finds in this note
        }
        m_status->setText(tr("Saved %1").arg(note->modified.time().toString(QStringLiteral("HH:mm:ss"))));
        // The note's text paints first; its sources (PDF parse, page layout,
        // first page render: 10-100 ms) load right after that frame. The
        // queued call lands behind the pending repaint, so a tap shows the
        // note at once, and a newer switch cancels a stale load.
        const quint64 serial = ++m_sourceLoadSerial;
        m_sourcesPending = true;
        m_pendingSourceNote = id;
        QMetaObject::invokeMethod(this, [this, serial] {
            if (serial == m_sourceLoadSerial) loadPendingSources();
        }, Qt::QueuedConnection);
    } else {
        ++m_sourceLoadSerial;
        m_sourcesPending = false;
        m_title->clear();
        m_sources->loadNoteDocuments({}, false);
        m_body->setMarkdownSource(QString());
        m_referenceBody.clear();
        m_anchorRefCounts.clear();
        m_anchorCountsValid = false;
        m_status->clear();
    }
    m_loading = false;
    updateEditorState();
    if (!m_applyingHistory && !m_currentId.isEmpty()) {
        if (const Note *note = m_store->note(m_currentId)) initializeNoteHistory(*note);
    }
}


void MainWindow::rebuildRecent()
{
    // Home's main table follows the scope selector: Works lists the works
    // themselves (notes and canvases); Workspace lists every copied media item
    // (standalone documents, note attachments and canvas source copies),
    // filtered by the segmented media tabs. The sidebar Work list stays
    // independent.
    const QString filter = m_search->text().trimmed();
    const QStringList filterTerms = filter.split(QRegularExpression(QStringLiteral("\\s+")),
                                                 Qt::SkipEmptyParts);
    auto containsAllTerms = [&filterTerms](const QString &haystack) {
        if (filterTerms.isEmpty()) return true;
        for (const QString &term : filterTerms) {
            if (!haystack.contains(term, Qt::CaseInsensitive)) return false;
        }
        return true;
    };
    const int mediaTab = m_homeTabs ? m_homeTabs->current() : 0;
    const bool workspaceMode = m_homeScope && m_homeScope->current() == 1;
    QVector<NotesTable::Row> rows;
    if (!workspaceMode) {
        // Works scope: the actual works (notes and canvases), never media files.
        rows.reserve(m_store->notes().size() + m_canvases->canvases().size());
        for (const Note &note : m_store->notes()) {
            const QString preview = note.body.simplified();
            if (!filter.isEmpty()
                && !containsAllTerms(note.displayTitle() + QLatin1Char('\n') + note.body)
                && !m_homeMatchedWorkSnippets.contains(note.id)) {
                continue;
            }
            QString shown = preview.isEmpty() ? tr("Empty note") : preview;
            if (shown.size() > 240) shown.truncate(240);
            rows.append({note.id, note.displayTitle(), shown, int(note.documents.size()),
                         note.modified, false, false, workKindTag(QStringLiteral("note")), QString()});
        }
        for (const CanvasWork &canvas : m_canvases->canvases()) {
            const QString objects = canvas.objects.size() == 1
                ? tr("1 object") : tr("%1 objects").arg(canvas.objects.size());
            const QString views = canvas.views.size() == 1
                ? tr("1 view") : tr("%1 views").arg(canvas.views.size());
            const QString summary = objects + QStringLiteral(" · ") + views;
            if (!filter.isEmpty()
                && !containsAllTerms(canvas.displayTitle() + QLatin1Char('\n') + summary)
                && !m_homeMatchedWorkSnippets.contains(canvas.id)) {
                continue;
            }
            int sources = 0;
            for (const CanvasObject &object : canvas.objects) {
                if (object.kind == QLatin1String("source")) ++sources;
            }
            rows.append({canvas.id, canvas.displayTitle(), summary, sources, canvas.modified,
                         false, true, workKindTag(QStringLiteral("canvas")), QString()});
        }
    } else {
        // Workspace view: every private copy is an individual item; no work
        // grouping, no work association preview, no synthetic relationships.
        for (const SourceLibrary::Entry &entry : m_libraryEntries) {
            for (const QString &path : entry.paths) {
                const QFileInfo info(path);
                const QString suffix = info.suffix().toLower();
                const int category = mediaCategoryForSuffix(suffix);
                if (mediaTab != 0 && category != mediaTab) continue;
                const QString matchedSnippet = m_homeMatchedPathSnippets.value(path);
                if (!filter.isEmpty()
                    && !containsAllTerms(info.fileName() + QLatin1Char('\n') + path)
                    && matchedSnippet.isEmpty()) {
                    continue;
                }
                rows.append({QStringLiteral("workspace:") + path,
                             info.fileName(),
                             matchedSnippet,
                             0,
                             info.lastModified().isValid() ? info.lastModified()
                                                           : entry.modified,
                             false, false,
                             workKindTag(QStringLiteral("document"), path),
                             category == 2 ? path : QString()});
            }
        }
    }
    std::sort(rows.begin(), rows.end(), [](const NotesTable::Row &a, const NotesTable::Row &b) {
        if (a.modified != b.modified) return a.modified > b.modified;
        return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
    });

    QString emptyText;
    if (!workspaceMode) {
        emptyText = filter.isEmpty()
            ? tr("No works yet.\nCreate a note or canvas with New work.")
            : tr("No works match this search.");
    } else if (!filter.isEmpty() && rows.isEmpty()) {
        emptyText = tr("No Workspace items match this search.");
    }
    if (m_homeTabs) m_homeTabs->setVisible(workspaceMode);
    m_notesTable->setEmptyText(emptyText);
    m_notesTable->setCountColumn(workspaceMode ? QString() : tr("Sources"), !workspaceMode);
    m_notesTable->setViewMode(workspaceMode && mediaTab == 2 ? NotesTable::ViewMode::Grid
                                                             : NotesTable::ViewMode::Table);
    m_notesTable->setRows(rows);
    m_notesTable->setCurrentId(QString());
    refreshSourceLibrary();
    updateHomeStatsBar();
}

void MainWindow::updateHomeStatsBar()
{
    if (!m_homeStatsLeft || !m_homeStatsRight) return;
    int totalCopies = 0;
    int images = 0;
    int pdfs = 0;
    int docs = 0;
    for (const SourceLibrary::Entry &entry : std::as_const(m_libraryEntries)) {
        totalCopies += int(entry.paths.size());
        const int category = mediaCategoryForSuffix(entry.suffix);
        if (category == 2) images += int(entry.paths.size());
        else if (category == 3) pdfs += int(entry.paths.size());
        else if (category == 1) docs += int(entry.paths.size());
    }
    const int worksCount = int(m_store->notes().size() + m_canvases->canvases().size());
    const int shownCount = m_notesTable ? m_notesTable->rowCount() : 0;
    m_homeStatsLeft->setText(
        tr("%1 shown  ·  %2 workspace files (%3 img · %4 pdf · %5 doc)  ·  %6 works")
            .arg(shownCount)
            .arg(totalCopies)
            .arg(images)
            .arg(pdfs)
            .arg(docs)
            .arg(worksCount));

    QString ocrText;
    if (!m_ocr) {
        ocrText = tr("OCR off");
    } else if (m_ocrActive && !m_ocrPendingPaths.isEmpty()) {
        const int total = m_ocrCompleted + int(m_ocrPendingPaths.size());
        ocrText = tr("OCR running %1/%2 (%3 left)")
                      .arg(m_ocrCompleted)
                      .arg(total)
                      .arg(m_ocrPendingPaths.size());
    } else if (m_ocrDocs < 0) {
        ocrText = tr("OCR ready");
    } else {
        ocrText = tr("OCR done · %1 files (%2 pages)").arg(m_ocrDocs).arg(m_ocrPages);
    }
    const QString indexText = !m_ftsPendingPaths.isEmpty()
        ? tr("Indexing %1").arg(m_ftsPendingPaths.size())
        : tr("Index ready");
    m_homeStatsRight->setText(QStringLiteral("%1  ·  %2").arg(ocrText, indexText));
    updateHomeSidebarLayout(width());
}

void MainWindow::loadPendingSources()
{
    // Runs after the switched-to note has painted, or at once when a search
    // result must show a source of a note that was just opened.
    if (!m_sourcesPending) return;
    m_sourcesPending = false;
    const Note *note = m_store->note(m_pendingSourceNote);
    if (!note) return;
    m_sources->setKnownAnchors(note->anchors);
    refreshReferencedAnchors(*note,
        m_currentId == note->id ? m_body->markdownSource() : note->body);
    pushSourceLabels(*note);
    m_sources->loadNoteDocuments(note->documents, true);
    // An anchor under the opening cursor could not be shown before its
    // source was loaded.
    m_lastCursorAnchor.clear();
    onCursorAnchor();
}


void MainWindow::createDocumentFromFile()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open document"), QString(),
        tr("Documents (*.pdf *.epub *.html *.htm *.txt *.md *.png *.jpg *.jpeg *.webp *.bmp *.gif *.tif *.tiff);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    QString error;
    const SourceDocument document = m_documents->createFromFile(path, &error);
    if (document.id.isEmpty()) {
        QMessageBox::warning(this, tr("Open document"),
                             error.isEmpty() ? tr("The document could not be opened.") : error);
        return;
    }
    m_index->indexSource(document.id, document.path);
    if (m_paragraphs) {
        m_paragraphs->indexSource(document.id, document.path);
    }
    requestOcrForPath(document.path);
    openDocument(document.id);
    showNoteScreen();
    m_sources->setFocus();
}

void MainWindow::importMedia()
{
    const QStringList paths = QFileDialog::getOpenFileNames(
        this, tr("Import media"), QString(),
        tr("Media (*.pdf *.epub *.html *.htm *.txt *.md *.markdown *.png *.jpg *.jpeg *.webp *.bmp *.gif *.tif *.tiff);;All files (*)"));
    if (paths.isEmpty()) return;
    QString firstPath;
    QStringList failures;
    for (const QString &path : paths) {
        QString error;
        const SourceDocument document = m_documents->createFromFile(path, &error);
        if (document.id.isEmpty()) {
            failures.append(tr("%1: %2").arg(QFileInfo(path).fileName(),
                                              error.isEmpty() ? tr("could not import") : error));
            continue;
        }
        if (firstPath.isEmpty()) firstPath = document.path;
        // Newly imported media joins the same search/OCR indexes and opens as
        // workspace media without creating a work until edited.
        m_index->indexSource(document.id, document.path);
        if (m_paragraphs) m_paragraphs->indexSource(document.id, document.path);
        requestOcrForPath(document.path);
    }
    if (!failures.isEmpty()) {
        QMessageBox::warning(this, tr("Import media"), failures.join(QLatin1Char('\n')));
    }
    if (firstPath.isEmpty()) return;
    m_filterCacheValid = false;
    populateWorkList(true);
    refreshSourceLibrary();
    rebuildRecent();
    openWorkspaceItem(firstPath);
    showNoteScreen();
    m_sources->setFocus();
}

void MainWindow::createNote()
{
    flushPendingSave();
    if (!m_search->text().isEmpty()) {
        m_search->clear();
    }

    const Note note = m_store->createNote();
    switchToNote(note.id);
    showNoteScreen();
    m_title->setFocus();
    m_title->selectAll();
}


void MainWindow::openWork(const QString &id)
{
    if (id.isEmpty()) {
        switchToNote(QString());
        return;
    }
    if (m_canvases->canvas(id)) {
        switchToCanvas(id);
    } else if (m_documents->document(id)) {
        openDocument(id);
    } else {
        switchToNote(id);
    }
}

void MainWindow::selectWorkInList(const QString &id)
{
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

void MainWindow::openDocument(const QString &id, bool deferSources)
{
    const SourceDocument *document = m_documents->document(id);
    if (!document) {
        return;
    }
    if (id == m_currentDocumentId) {
        const QString path = document->path;
        if (!deferSources && !m_sources->documents().contains(path)) {
            ++m_sourceLoadSerial; // cancel a queued deferred load
            m_sources->loadNoteDocuments({path}, false);
            m_currentSource = m_sources->currentIndex();
        }
        selectWorkInList(id);
        return;
    }

    pushNavCurrent();
    flushPendingSave();
    saveSourcePaneWidth(); // the work being left keeps its own width
    ++m_sourceLoadSerial;
    m_sourcesPending = false;
    m_pendingSourceNote.clear();

    m_loading = true;
    m_currentId.clear();
    m_currentDocumentId = id;
    m_currentCanvasId.clear();
    m_currentWorkspacePath.clear();
    m_sources->setWorkspaceViewing(false);
    m_canvasDirty = false;
    m_canvasSaveTimer->stop();
    loadSourcePaneWidth();
    if (m_editorPane) m_editorPane->hide();
    m_title->clear();
    m_body->setMarkdownSource(QString());
    m_lastCursorAnchor.clear();

    m_sources->setKnownAnchors({});
    m_sources->setReferencedAnchors({});
    QHash<QString, QString> titles;
    titles.insert(document->path, document->displayTitle());
    m_sources->setSourceTitles(titles);
    QHash<QString, QString> labels;
    labels.insert(document->path, tr("Document"));
    m_sources->setSourceLabels(labels);
    m_referenceBody.clear();
    m_anchorRefCounts.clear();
    m_anchorCountsValid = false;
    const QString documentPath = document->path;
    m_currentSource = -1;
    m_loading = false;
    if (deferSources) {
        // Like a note switch: show the document pane first, then load/parse
        // the source on the next event-loop pass.
        const quint64 serial = ++m_sourceLoadSerial;
        QMetaObject::invokeMethod(this, [this, serial, documentPath] {
            if (serial != m_sourceLoadSerial) return;
            m_sources->loadNoteDocuments({documentPath}, false);
            m_currentSource = m_sources->currentIndex();
        }, Qt::QueuedConnection);
    } else {
        m_sources->loadNoteDocuments({documentPath}, false);
        m_currentSource = m_sources->currentIndex();
    }

    m_previousSource = -1;
    updateEditorState();
    selectWorkInList(id);
}

void MainWindow::openWorkspaceItem(const QString &path)
{
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        return;
    }
    if (path == m_currentWorkspacePath && m_currentId.isEmpty()
        && m_currentDocumentId.isEmpty() && m_currentCanvasId.isEmpty()) {
        if (!m_sources->documents().contains(path)) {
            m_sources->setWorkspaceViewing(true);
            m_sources->loadNoteDocuments({path}, false);
            m_currentSource = m_sources->currentIndex();
        }
        selectWorkInList(QString());
        return;
    }

    pushNavCurrent();
    flushPendingSave();
    saveSourcePaneWidth();
    ++m_sourceLoadSerial;
    m_sourcesPending = false;
    m_pendingSourceNote.clear();

    m_loading = true;
    m_currentId.clear();
    m_currentDocumentId.clear();
    m_currentCanvasId.clear();
    m_currentWorkspacePath = path;
    m_canvasDirty = false;
    if (m_canvasSaveTimer) m_canvasSaveTimer->stop();
    loadSourcePaneWidth();
    if (m_editorPane) m_editorPane->hide();
    m_title->clear();
    m_body->setMarkdownSource(QString());
    m_lastCursorAnchor.clear();

    m_sources->setKnownAnchors({});
    m_sources->setReferencedAnchors({});
    const QFileInfo info(path);
    QHash<QString, QString> titles;
    titles.insert(path, info.completeBaseName().isEmpty() ? info.fileName() : info.completeBaseName());
    m_sources->setSourceTitles(titles);
    QHash<QString, QString> labels;
    labels.insert(path, tr("Workspace"));
    m_sources->setSourceLabels(labels);
    m_referenceBody.clear();
    m_anchorRefCounts.clear();
    m_anchorCountsValid = false;
    m_currentSource = -1;
    m_loading = false;
    m_sources->setWorkspaceViewing(true);
    m_sources->loadNoteDocuments({path}, false);
    m_currentSource = m_sources->currentIndex();
    m_previousSource = -1;
    updateEditorState();
    selectWorkInList(QString());
}

bool MainWindow::promoteWorkspaceItemToWork(bool explicitAction)
{
    if (m_currentWorkspacePath.isEmpty()) return false;
    const QString sourcePath = m_currentWorkspacePath;
    const QFileInfo info(sourcePath);

    Note note;
    QString imported;
    if (info.isFile()) {
        note = m_store->createNote();
        imported = m_store->importSource(note.id, sourcePath);
        if (imported.isEmpty()) m_store->remove(note.id);
    }
    if (imported.isEmpty()) {
        // The item stays open as workspace media, so the next edit retries.
        if (explicitAction || m_promotionWarnedPath != sourcePath) {
            m_promotionWarnedPath = sourcePath;
            // Not exec(): this can run inside the source view's mouse handling.
            auto *box = new QMessageBox(
                QMessageBox::Warning, tr("Create work"),
                tr("Could not copy “%1” into a new note, so no note was created.").arg(info.fileName()),
                QMessageBox::Ok, this);
            box->setObjectName(QStringLiteral("PromotionFailed"));
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->open();
        }
        return false;
    }
    m_promotionWarnedPath.clear();
    m_currentWorkspacePath.clear();
    m_currentId = note.id;

    note.title = info.completeBaseName().isEmpty() ? info.fileName() : info.completeBaseName();
    note.documents.append(imported);
    QString firstPage;
    if (imported.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
        QPdfDocument doc;
        if (doc.load(imported) == QPdfDocument::Error::None && doc.pageCount() > 0) {
            firstPage = doc.getAllText(0).text();
        }
    }
    note.sourceInfo.insert(imported, SourceInfo::detect(info.fileName(), firstPage));
    m_store->save(note);

    m_index->indexNote(note.id, note.title, note.body);
    m_sources->rebindCurrentPath(imported, true);
    pushSourceLabels(note);
    m_index->indexSource(note.id, imported);
    if (m_paragraphs) m_paragraphs->indexSource(note.id, imported);
    requestOcrForPath(imported);

    m_loading = true;
    m_title->setText(note.title);
    m_title->setCursorPosition(0);
    m_body->setMarkdownSource(note.body);
    m_referenceBody = note.body;
    m_anchorRefCounts.clear();
    m_anchorCountsValid = false;
    m_status->setText(tr("Created work from workspace media"));
    m_loading = false;

    if (m_editorPane) m_editorPane->show();
    loadSourcePaneWidth();
    updateEditorState();
    selectWorkInList(note.id);
    initializeNoteHistory(note);
    refreshSourceLibrary();
    return true;
}

void MainWindow::deleteCurrentNote()
{
    if (!m_currentCanvasId.isEmpty()) {
        const CanvasWork *canvas = m_canvases->canvas(m_currentCanvasId);
        if (!canvas) return;
        const auto answer = QMessageBox::question(
            this,
            tr("Delete canvas"),
            tr("Delete the canvas “%1”? This cannot be undone.").arg(canvas->displayTitle()),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (answer != QMessageBox::Yes) return;
        const QString id = m_currentCanvasId;
        m_canvasSaveTimer->stop();
        m_canvasDirty = false;
        m_currentCanvasId.clear();
        if (m_canvases->remove(id)) {
            m_index->removeNote(id);
            if (m_paragraphs) m_paragraphs->removeNote(id);
            pruneOrphanedContent();
            showHome();
        } else {
            m_currentCanvasId = id;
            QMessageBox::warning(this, tr("Delete canvas"),
                                 tr("The canvas could not be deleted."));
        }
        return;
    }
    if (!m_currentDocumentId.isEmpty()) {
        const SourceDocument *document = m_documents->document(m_currentDocumentId);
        if (!document) {
            return;
        }
        const auto answer = QMessageBox::question(
            this,
            tr("Delete document"),
            tr("Delete the document “%1”? This cannot be undone.").arg(document->displayTitle()),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (answer != QMessageBox::Yes) {
            return;
        }
        const QString id = m_currentDocumentId;
        m_currentDocumentId.clear();
        if (m_documents->remove(id)) {
            m_index->removeNote(id);
            if (m_paragraphs) {
                m_paragraphs->removeNote(id);
            }
            pruneOrphanedContent();
            showHome();
        } else {
            m_currentDocumentId = id;
            QMessageBox::warning(this, tr("Delete document"),
                                 tr("The document could not be deleted."));
        }
        return;
    }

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
    if (m_store->remove(id)) {
        m_index->removeNote(id);
        if (m_paragraphs) {
            m_paragraphs->removeNote(id);
        }
        pruneOrphanedContent();
    } else {
        m_currentId = id;
        loadNoteIntoEditor(id);
        QMessageBox::warning(this, tr("Delete note"), tr("The note could not be deleted."));
    }
}



QString MainWindow::workTitle(const QString &id) const
{
    if (const Note *note = m_store->note(id)) return note->displayTitle();
    if (const SourceDocument *document = m_documents->document(id)) return document->displayTitle();
    if (const CanvasWork *canvas = m_canvases->canvas(id)) return canvas->displayTitle();
    return QString();
}

void MainWindow::indexCanvasWork(const CanvasWork &canvas)
{
    QStringList parts;
    parts.append(canvas.title);
    QStringList sourcePaths;
    for (const CanvasObject &object : canvas.objects) {
        if (!object.text.trimmed().isEmpty()) parts.append(object.text);
        if (object.kind == QLatin1String("source") && !object.sourcePath.isEmpty()
            && !sourcePaths.contains(object.sourcePath)) {
            sourcePaths.append(object.sourcePath);
        }
        if (!object.visualKind.isEmpty()) parts.append(object.visualKind);
        if (!object.data.isEmpty()) {
            parts.append(QString::fromUtf8(QJsonDocument(object.data).toJson(QJsonDocument::Compact)));
        }
    }
    m_index->indexNote(canvas.id, canvas.displayTitle(), parts.join(QLatin1Char('\n')));
    for (const QString &path : std::as_const(sourcePaths)) {
        m_index->indexSource(canvas.id, path);
        if (m_paragraphs) m_paragraphs->indexSource(canvas.id, path);
        requestOcrForPath(path);
    }
}

void MainWindow::requestOcrForPath(const QString &path)
{
    if (!m_ocr || path.isEmpty()) return;
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != QLatin1String("pdf") && !Ocr::isImagePath(path)) return;
    m_ocrPendingPaths.insert(path);
    m_ocr->request(path);
}

void MainWindow::reindexPathOwners(const QString &path, bool textChanged)
{
    if (path.isEmpty()) return;
    bool indexed = false;
    for (const Note &note : m_store->notes()) {
        if (!note.documents.contains(path)) continue;
        indexed = true;
        m_index->indexSource(note.id, path, textChanged);
        if (m_paragraphs) m_paragraphs->indexSource(note.id, path, textChanged);
    }
    for (const SourceDocument &document : m_documents->documents()) {
        if (document.path != path) continue;
        indexed = true;
        m_index->indexSource(document.id, path, textChanged);
        if (m_paragraphs) m_paragraphs->indexSource(document.id, path, textChanged);
    }
    for (const CanvasWork &canvas : m_canvases->canvases()) {
        bool uses = false;
        for (const CanvasObject &object : canvas.objects) {
            if (object.kind == QLatin1String("source") && object.sourcePath == path) {
                uses = true;
                break;
            }
        }
        if (!uses) continue;
        indexed = true;
        m_index->indexSource(canvas.id, path, textChanged);
        if (m_paragraphs) m_paragraphs->indexSource(canvas.id, path, textChanged);
    }
    if (!textChanged) return;
    if (m_sources) m_sources->refreshOcrSource(path);
    if (indexed && m_screens && m_screens->currentWidget() == m_homeScreen) {
        rebuildRecent();
    }
}

void MainWindow::clearHomeSearch()
{
    if (m_homeSearchTimer) m_homeSearchTimer->stop();
    m_homeFtsPending = 0;
    m_homeSemPending = 0;
    m_homeFtsReady = false;
    m_homeSemReady = false;
    m_homeSearchQuery.clear();
    m_homeFtsItems.clear();
    m_homeSemItems.clear();
    m_homeMatchedPathSnippets.clear();
    m_homeMatchedWorkSnippets.clear();
    m_homeSemanticStatus.clear();
    if (m_homeSearchResults) m_homeSearchResults->setSearchItems({});
    if (m_homeSearchDivider) m_homeSearchDivider->hide();
    if (m_homeSearchStatus) {
        m_homeSearchStatus->clear();
        m_homeSearchStatus->hide();
    }
    if (m_screens && m_screens->currentWidget() == m_homeScreen) {
        rebuildRecent();
    }
}

void MainWindow::runHomeSearch()
{
    if (!m_search || !m_index) return;
    const QString query = m_search->text().trimmed();
    if (query.isEmpty()) {
        clearHomeSearch();
        return;
    }
    if (query == m_homeSearchQuery && (m_homeFtsPending || m_homeSemPending)) {
        return;
    }
    m_homeSearchQuery = query;
    m_homeFtsItems.clear();
    m_homeSemItems.clear();
    m_homeFtsReady = false;
    m_homeSemReady = false;
    m_homeSemanticStatus.clear();
    if (m_homeSearchResults) {
        m_homeSearchResults->clear();
        m_homeSearchResults->hide();
    }
    if (m_homeSearchDivider) m_homeSearchDivider->show();
    if (m_homeSearchStatus) {
        m_homeSearchStatus->setText(tr("Searching all media…"));
        m_homeSearchStatus->show();
    }
    m_homeFtsPending = m_index->searchAsync(
        query, 48, this,
        [this, query](quint64 generation, const QVector<SearchIndex::Hit> &hits) {
            if (generation != m_homeFtsPending || !m_search
                || m_search->text().trimmed() != query) return;
            m_homeFtsPending = 0;
            m_homeFtsReady = true;
            for (const SearchIndex::Hit &hit : hits) {
                HomeSearch::Item item;
                item.workId = hit.noteId;
                item.query = query;
                item.snippet = hit.snippet;
                item.semantic = false;
                if (hit.kind == SearchIndex::Hit::Note) {
                    const QString title = hit.title.isEmpty() ? workTitle(hit.noteId) : hit.title;
                    item.title = title;
                    item.kind = m_canvases->canvas(hit.noteId) ? tr("canvas")
                              : m_documents->document(hit.noteId) ? tr("document")
                                                                  : tr("note");
                } else {
                    const QString work = workTitle(hit.noteId);
                    item.path = hit.path;
                    item.page = hit.page;
                    const QString file = QFileInfo(hit.path).fileName();
                    item.title = work.isEmpty() ? file : QStringLiteral("%1 · %2").arg(work, file);
                    const bool pdf = hit.path.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive);
                    const bool image = Ocr::isImagePath(hit.path);
                    item.kind = (pdf || image)
                        ? tr("p. %1").arg(hit.page + 1)
                        : tr("section %1").arg(hit.page + 1);
                }
                m_homeFtsItems.append(item);
            }
            rebuildHomeSearchList();
        });
    if (m_paragraphs) {
        m_homeSemPending = m_paragraphs->searchAsync(
            query, 10, this,
            [this, query](quint64 generation, const QVector<ParagraphHit> &hits,
                          const QString &error) {
                if (generation != m_homeSemPending || !m_search
                    || m_search->text().trimmed() != query) return;
                m_homeSemPending = 0;
                m_homeSemReady = true;
                m_homeSemanticStatus = error.isEmpty() ? QString() : tr("semantic results unavailable");
                for (const ParagraphHit &hit : hits) {
                    HomeSearch::Item item;
                    item.workId = hit.noteId;
                    item.path = hit.path;
                    item.page = hit.page;
                    item.start = hit.start;
                    item.end = hit.end;
                    item.query = query;
                    item.semantic = true;
                    item.ocrDerived = hit.ocrDerived;
                    const QString work = workTitle(hit.noteId);
                    const QString file = QFileInfo(hit.path).fileName();
                    item.title = work.isEmpty() ? file
                        : QStringLiteral("%1 · %2").arg(work, file);
                    item.kind = tr("meaning · p. %1").arg(hit.page + 1);
                    item.snippet = ParagraphSplit::normalizeForEmbedding(hit.text);
                    m_homeSemItems.append(item);
                }
                rebuildHomeSearchList();
            }, QString());
    } else {
        m_homeSemReady = true;
    }
    rebuildHomeSearchList();
}

void MainWindow::rebuildHomeSearchList()
{
    if (!m_homeSearchResults) return;
    const bool workspaceMode = m_homeScope && m_homeScope->current() == 1;
    const int mediaTab = m_homeTabs ? m_homeTabs->current() : 0;
    // Search is global in Works scope and Workspace > All. In a Workspace
    // media-type tab, keep only hits of that type (never text hits under
    // Images); notes and canvases are not media copies, so hide those hits.
    auto visible = [&](const HomeSearch::Item &item) {
        if (!workspaceMode || mediaTab == 0) return true;
        if (item.path.isEmpty()) return false;
        return mediaCategoryForSuffix(QFileInfo(item.path).suffix()) == mediaTab;
    };
    QVector<HomeSearch::Item> items;
    items.reserve(m_homeFtsItems.size() + m_homeSemItems.size());
    for (const HomeSearch::Item &item : std::as_const(m_homeFtsItems)) {
        if (visible(item)) items.append(item);
    }
    for (const HomeSearch::Item &item : std::as_const(m_homeSemItems)) {
        if (!visible(item)) continue;
        // Do not repeat the exact same page already shown from FTS when the
        // semantic pass surfaces the same passage.
        bool duplicate = false;
        for (const HomeSearch::Item &existing : std::as_const(items)) {
            if (existing.workId == item.workId && existing.path == item.path
                && existing.page == item.page) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate && items.size() < 20) items.append(item);
    }
    m_homeSearchResults->setSearchItems(items);
    m_homeMatchedPathSnippets.clear();
    m_homeMatchedWorkSnippets.clear();
    for (const HomeSearch::Item &item : std::as_const(items)) {
        QString clean = item.snippet.simplified();
        clean.remove(QChar(2));
        clean.remove(QChar(3));
        if (!item.path.isEmpty() && !m_homeMatchedPathSnippets.contains(item.path)) {
            m_homeMatchedPathSnippets.insert(item.path, clean);
        }
        if (!item.workId.isEmpty() && !m_homeMatchedWorkSnippets.contains(item.workId)) {
            m_homeMatchedWorkSnippets.insert(item.workId, clean);
        }
    }
    if (m_screens && m_screens->currentWidget() == m_homeScreen) {
        rebuildRecent();
    }
    if (!m_homeSearchStatus) return;
    const bool pending = m_homeFtsPending != 0 || m_homeSemPending != 0;
    if (items.isEmpty()) {
        if (pending) {
            m_homeSearchStatus->setText(tr("Searching all media…"));
            m_homeSearchStatus->show();
        } else if (m_homeFtsReady || m_homeSemReady) {
            m_homeSearchStatus->setText(tr("No matches in media."));
            m_homeSearchStatus->show();
        }
    } else {
        QString text = tr("Matches · %1").arg(items.size());
        if (pending) text += tr(" · searching meaning…");
        else if (!m_homeSemanticStatus.isEmpty()) text += QStringLiteral(" · ") + m_homeSemanticStatus;
        m_homeSearchStatus->setText(text);
        m_homeSearchStatus->show();
    }
    // Not isVisible(): results can also arrive while an opened item is shown.
    if (!m_homeSearchResults->isHidden()) {
        const int height = qBound(72, int(items.size()) * 68 + 8, 220);
        m_homeSearchResults->setMinimumHeight(height);
        m_homeSearchResults->setMaximumHeight(height);
    }
}

void MainWindow::openHomeSearchItem(QListWidgetItem *entry)
{
    if (!entry) return;
    const QString workId = entry->data(HomeSearch::WorkIdRole).toString();
    const QString path = entry->data(HomeSearch::PathRole).toString();
    const int page = entry->data(HomeSearch::PageRole).toInt();
    const int start = entry->data(HomeSearch::StartRole).toInt();
    const int end = entry->data(HomeSearch::EndRole).toInt();
    const bool semantic = entry->data(HomeSearch::SemanticRole).toBool();
    const bool ocrDerived = entry->data(HomeSearch::DerivedRole).toBool();
    const QString query = entry->data(HomeSearch::QueryRole).toString();
    if (workId.isEmpty()) return;
    // The search stays, so going back to Home shows the same results.
    if (m_canvases->canvas(workId)) {
        switchToCanvas(workId);
        showNoteScreen();
        if (!path.isEmpty()) {
            SourceExcursionDialog dialog(path, QImage(), QSizeF(), QRectF(),
                                         qMax(0, page), m_history, this);
            dialog.showSearchHit(path, qMax(0, page), query,
                                 semantic ? start : -1, semantic ? end : -1,
                                 semantic && ocrDerived);
            dialog.exec();
        }
        return;
    }
    const bool isDocument = m_documents->document(workId) != nullptr;
    if (isDocument) {
        QString docPath = path;
        if (docPath.isEmpty()) {
            if (const SourceDocument *doc = m_documents->document(workId)) docPath = doc->path;
        }
        openWorkspaceItem(docPath);
    } else if (m_store->note(workId)) {
        switchToNote(workId);
        loadPendingSources();
    } else {
        return;
    }
    showNoteScreen();
    if (!path.isEmpty()) {
        m_sources->showSearchHit(path, qMax(0, page), query,
                                 semantic ? start : -1, semantic ? end : -1,
                                 semantic && ocrDerived);
    } else if (!isDocument && m_body) {
        m_body->setFocus();
    }
}
