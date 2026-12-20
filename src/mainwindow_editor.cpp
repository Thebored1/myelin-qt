#include "mainwindow.h"

#include "markdowneditor.h"
#include "activitybar.h"
#include "documentstore.h"
#include "canvasstore.h"
#include "canvaswidget.h"
#include "sourceexcursion.h"
#include "exporter.h"
#include "historystore.h"
#include "findbar.h"
#include "homewidgets.h"
#include "paperfetch.h"
#include "paragraphindex.h"
#include "searchindex.h"
#include "searchpalette.h"
#include "markdownrenderer.h"
#include "note.h"
#include "notestore.h"
#include "sourcepane.h"
#include "ocr.h"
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
// Counts anchor link tokens whose "](anchor:" starts in [from, to).
void countAnchorTokens(const QString &body, int from, int to, QHash<QString, int> &counts,
                       int delta)
{
    static const QString link = QStringLiteral("](anchor:");
    from = qBound(0, from, int(body.size()));
    to = qBound(from, to, int(body.size()));
    for (qsizetype at = body.indexOf(link, from); at >= 0 && at < to;
         at = body.indexOf(link, at + 1)) {
        qsizetype i = at + link.size();
        const qsizetype idFrom = i;
        while (i < body.size() && Note::isAnchorIdChar(body.at(i)) && i - idFrom < 32) ++i;
        if (i > idFrom && i < body.size() && body.at(i) == QLatin1Char(')')) {
            const QString id = body.mid(idFrom, i - idFrom);
            const int value = counts.value(id, 0) + delta;
            if (value <= 0) counts.remove(id);
            else counts.insert(id, value);
        }
    }
}
} // namespace

void MainWindow::refreshReferencedAnchors(const Note &note, const QString &body)
{
    m_referenceBody = body;
    m_anchorRefCounts.clear();
    countAnchorTokens(body, 0, int(body.size()) + 1, m_anchorRefCounts, 1);
    m_anchorCountsValid = true;
    QVector<bool> referenced(note.anchors.size(), false);
    for (int k = 0; k < note.anchors.size(); ++k) {
        const QString &id = note.anchors.at(k).id;
        referenced[k] = !id.isEmpty() && m_anchorRefCounts.value(id, 0) > 0;
    }
    m_sources->setReferencedAnchors(referenced);
}

void MainWindow::onEditorSourceEdited(int start, int removed, int added)
{
    if (m_loading || m_currentId.isEmpty()) return;
    const Note *note = m_store->note(m_currentId);
    if (!note) return;
    const QString body = m_body->markdownSource();
    if (!m_anchorCountsValid || start < 0 || removed < 0 || added < 0
        || start > m_referenceBody.size() || start + removed > m_referenceBody.size()
        || body.size() != m_referenceBody.size() - removed + added) {
        refreshReferencedAnchors(*note, body);
        return;
    }
    // Only link tokens starting near the edit can have appeared, changed or
    // vanished. (A token is at most "](anchor:" + 32-char id + ")" = 42 chars.)
    const int from = qMax(0, start - kAnchorWindowMargin);
    countAnchorTokens(m_referenceBody, from, start + removed, m_anchorRefCounts, -1);
    countAnchorTokens(body, from, start + added, m_anchorRefCounts, 1);
    m_referenceBody = body;
    QVector<bool> referenced(note->anchors.size(), false);
    for (int k = 0; k < note->anchors.size(); ++k) {
        const QString &id = note->anchors.at(k).id;
        referenced[k] = !id.isEmpty() && m_anchorRefCounts.value(id, 0) > 0;
    }
    m_sources->setReferencedAnchors(referenced);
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


void MainWindow::onNoteSaved(const QString &id)
{
    m_filterCacheValid = false;
    if (m_history && m_history->isOpen()) {
        if (m_applyingHistory) {
            // Saving a restored revision must not create another revision.
        } else if (id == m_currentId) {
            m_pendingHistoryNoteId = id;
            if (m_pendingHistorySummary.isEmpty()) {
                m_pendingHistorySummary = QStringLiteral("Edited note");
            }
            if (m_historyTimer) m_historyTimer->start();
        } else if (const Note *note = m_store->note(id)) {
            QJsonObject object = note->toJson();
            object.remove(QStringLiteral("modified"));
            m_history->record(QStringLiteral("note"), id,
                              QJsonDocument(object).toJson(QJsonDocument::Compact),
                              QStringLiteral("Edited note"));
        }
    }
    if (const Note *note = m_store->note(id)) {
        m_index->indexNote(id, note->title, note->body); // queued to the worker
    }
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


void MainWindow::openSearchResult(const QString &noteId, const QString &path, int page,
                                  const QString &query)
{
    const bool isCanvas = m_canvases->canvas(noteId) != nullptr;
    const bool isDocument = m_documents->document(noteId) != nullptr;
    if (!isCanvas && !isDocument && !m_store->note(noteId)) {
        return;
    }
    if (!m_search->text().isEmpty()) {
        const QSignalBlocker blocker(m_search);
        m_search->clear(); // the work list filter might hide the result
        clearHomeSearch();
    }
    if (isCanvas) {
        switchToCanvas(noteId);
        showNoteScreen();
        if (!path.isEmpty()) {
            SourceExcursionDialog dialog(path, QImage(), QSizeF(), QRectF(),
                                         qMax(0, page), m_history, this);
            dialog.showSearchHit(path, qMax(0, page), query);
            dialog.exec();
        }
        return;
    }
    if (isDocument) {
        openDocument(noteId, false);
    } else {
        switchToNote(noteId);
        loadPendingSources(); // the hit's source must be loaded before it is shown
    }
    showNoteScreen();
    if (!path.isEmpty()) {
        if (const int index = static_cast<int>(m_sources->documents().indexOf(path)); index >= 0) {
            m_sources->select(index);
            m_sources->showSearchHit(path, qMax(0, page), query);
        }
    } else if (!isDocument) {
        m_body->setFocus();
    }
}

void MainWindow::openParagraph(const ParagraphHit &hit)
{
    const bool isCanvas = m_canvases->canvas(hit.noteId) != nullptr;
    const bool isDocument = m_documents->document(hit.noteId) != nullptr;
    if (!isCanvas && !isDocument && !m_store->note(hit.noteId)) {
        return;
    }
    if (!m_search->text().isEmpty()) {
        const QSignalBlocker blocker(m_search);
        m_search->clear();
        clearHomeSearch();
    }
    if (isCanvas) {
        switchToCanvas(hit.noteId);
        showNoteScreen();
        SourceExcursionDialog dialog(hit.path, QImage(), QSizeF(), QRectF(),
                                     qMax(0, hit.page), m_history, this);
        dialog.showSearchHit(hit.path, qMax(0, hit.page), QString(), hit.start, hit.end,
                             hit.ocrDerived);
        dialog.exec();
        return;
    }
    if (isDocument) {
        openDocument(hit.noteId, false);
    } else {
        switchToNote(hit.noteId);
        loadPendingSources(); // the hit's source must be loaded before it is shown
    }
    showNoteScreen();
    m_sources->showParagraph(hit.path, hit.page, hit.start, hit.end, hit.ocrDerived);
    m_sources->setFocus();
}

void MainWindow::openSearchForCursor()
{
    QWidget *focus = QApplication::focusWidget();
    const bool inEditor = m_body->hasFocus() || (focus && m_body->isAncestorOf(focus));

    if (inEditor && !m_currentId.isEmpty()) {
        const QString seed = m_body->sentenceAtCursor();
        if (!seed.isEmpty()) {
            // Citation picker: search only this note's sources, preview the
            // hit live, and insert the link at the unchanged editor cursor.
            m_palette->setNoteFilter(m_currentId);
            m_palette->openCitation(seed);
            return;
        }
    }
    m_palette->open();
}

void MainWindow::previewParagraph(const ParagraphHit &hit)
{
    const bool currentNote = hit.noteId == m_currentId && m_store->note(hit.noteId);
    const bool currentDocument = hit.noteId == m_currentDocumentId
        && m_documents->document(hit.noteId);
    if (!currentNote && !currentDocument) {
        return;
    }
    // No switchToNote, no focus change: the editor caret stays exactly where
    // it was while the PDF follows the highlighted result.
    m_sources->showParagraph(hit.path, hit.page, hit.start, hit.end, hit.ocrDerived);
}

void MainWindow::insertCitation(const ParagraphHit &hit)
{
    if (hit.noteId != m_currentId || !m_store->note(m_currentId)) {
        return;
    }
    const Anchor anchor = m_sources->anchorForSpan(hit.path, hit.page, hit.start, hit.end);
    if (anchor.text.trimmed().isEmpty()) {
        m_status->setText(tr("Could not read that paragraph from the source."));
        return;
    }

    Note note = *m_store->note(m_currentId);
    note.title = m_title->text();
    Anchor cited = anchor;
    cited.id = Note::newAnchorId(note.anchors);
    note.anchors.append(cited);
    // The palette never moved the editor cursor, so this lands at the spot
    // Ctrl+K was pressed on.
    m_body->insertMarkdownAtCursor(Note::anchorLink(cited.id, cited.text));
    note.body = m_body->markdownSource();
    note.modified = QDateTime::currentDateTime();
    m_store->save(note);
    m_body->setFocus();
    m_sources->setKnownAnchors(note.anchors);
    refreshReferencedAnchors(note, note.body);
    m_status->setText(tr("Quote inserted at the cursor"));
}


void MainWindow::requestBlockAssignments(const QByteArray &onlySha)
{
    QVector<BlockAssignment> requests;
    if (onlySha.isEmpty()) m_unassignedShas.clear();
    for (const Note &note : m_store->notes()) {
        for (int i = 0; i < note.anchors.size(); ++i) {
            const Anchor &anchor = note.anchors.at(i);
            if (!anchor.blockId.isEmpty() || anchor.sourceSha256.size() != 32) continue;
            if (!onlySha.isEmpty() && anchor.sourceSha256 != onlySha) continue;
            m_unassignedShas.insert(anchor.sourceSha256);
            BlockAssignment request;
            request.noteId = note.id;
            request.index = i;
            request.docSha = anchor.sourceSha256;
            request.page = anchor.page;
            request.start = int(anchor.start);
            request.end = int(anchor.end);
            request.text = anchor.text;
            requests.append(request);
        }
    }
    if (!requests.isEmpty()) m_sources->assignBlocks(requests);
}

void MainWindow::onBlocksAssigned(const QVector<BlockAssignment> &assigned)
{
    QHash<QString, QVector<BlockAssignment>> byNote;
    for (const BlockAssignment &a : assigned) byNote[a.noteId].append(a);
    int linked = 0;
    for (auto it = byNote.cbegin(); it != byNote.cend(); ++it) {
        if (it.key() == m_currentId) flushPendingSave(); // keep typed edits
        const Note *stored = m_store->note(it.key());
        if (!stored) continue;
        Note note = *stored;
        int changed = 0;
        for (const BlockAssignment &a : it.value()) {
            if (a.index < 0 || a.index >= note.anchors.size()) continue;
            Anchor &anchor = note.anchors[a.index];
            // Only the anchor the request was made for, still unassigned.
            if (!anchor.blockId.isEmpty() || anchor.sourceSha256 != a.docSha
                || int(anchor.page) != a.page || int(anchor.start) != a.start
                || int(anchor.end) != a.end || anchor.text != a.text) {
                continue;
            }
            anchor.blockId = a.blockId;
            anchor.blockStart = quint32(a.blockStart);
            anchor.blockEnd = quint32(a.blockEnd);
            ++changed;
        }
        if (changed == 0 || !m_store->save(note, false)) continue;
        linked += changed;
        if (note.id == m_currentId) m_sources->setKnownAnchors(note.anchors);
    }
    if (linked > 0) {
        m_status->setText(tr("Linked %n older quote(s) to their source blocks", nullptr, linked));
    }
}

bool MainWindow::migrateAnchorInNote(const QString &noteId, int index,
                                         const QVector<Anchor> &children)
{
    if (noteId == m_currentId) flushPendingSave(); // keep typed edits
    const Note *current = m_store->note(noteId);
    if (!current || children.isEmpty() || index < 0 || index >= current->anchors.size()) {
        return false;
    }
    // The pieces keep the anchor's ID, so the link in the body (anchor:ID)
    // still names the whole quote: the note's text never changes here.
    Note note = *current;
    const QString id = note.anchors.at(index).id;
    note.anchors.removeAt(index);
    for (int i = 0; i < children.size(); ++i) {
        Anchor child = children.at(i);
        child.id = id;
        note.anchors.insert(index + i, child);
    }
    if (!m_store->save(note, false)) {
        return false;
    }
    if (noteId == m_currentId) {
        m_sources->setKnownAnchors(note.anchors);
        refreshReferencedAnchors(note, note.body);
    }
    return true;
}


void MainWindow::onQuotesPinned(const QVector<Anchor> &anchors)
{
    if (m_currentId.isEmpty() || anchors.isEmpty()) {
        return;
    }
    // Save any pending title/body edits before appending the quote; otherwise
    // setMarkdownSource() below would roll them back.
    flushPendingSave();
    const Note *current = m_store->note(m_currentId);
    if (!current) {
        return;
    }

    // One pin is one quote: its pieces (one per source block) share one ID
    // and one link.
    Note note = *current;
    const QString id = Note::newAnchorId(note.anchors);
    QStringList quote;
    for (Anchor anchor : anchors) {
        anchor.id = id;
        note.anchors.append(anchor);
        quote.append(anchor.text);
    }
    note.body += QStringLiteral("\n%1\n").arg(Note::anchorLink(id, quote.join(QLatin1Char(' '))));
    m_loading = true;
    m_store->save(note);
    m_body->setMarkdownSource(note.body);
    m_loading = false;
    m_referenceBody = note.body;
    m_anchorRefCounts.clear();
    m_anchorCountsValid = false;
    m_sources->setKnownAnchors(note.anchors);
    refreshReferencedAnchors(note, note.body);
    m_status->setText(tr("Quote pinned at the end of the note"));
}

void MainWindow::onCursorAnchor()
{
    if (m_sourcesPending) {
        return; // runs again once the note's sources are loaded
    }
    const QString line = m_body->currentLineSource();

    static const QRegularExpression anchorToken(QStringLiteral("\\]\\(anchor:([a-z][a-z0-9]*)\\)"));
    const QRegularExpressionMatch anchorMatch = anchorToken.match(line);
    if (!anchorMatch.hasMatch()) {
        m_lastCursorAnchor.clear();
    }
    if (anchorMatch.hasMatch() && !m_currentId.isEmpty()) {
        // Resolve once per anchor line, not on every cursor move within it.
        const QString id = anchorMatch.captured(1);
        const QString key = m_currentId + QLatin1Char('#') + id;
        if (key == m_lastCursorAnchor) {
            return;
        }
        m_lastCursorAnchor = key;
        // Lazily move pieces whose block retired onto the active blocks.
        // Children keep the ID, so nothing in the body changes.
        const Note *note = m_store->note(m_currentId);
        if (!note) return;
        QVector<int> pieces = Note::anchorIndices(note->anchors, id);
        for (int k = int(pieces.size()) - 1; k >= 0; --k) {
            const SourceBlockRules::AnchorMigration migration =
                m_sources->migrateAnchorToActive(note->anchors.at(pieces.at(k)));
            if (migration.ok && !migration.children.isEmpty()) {
                migrateAnchorInNote(m_currentId, pieces.at(k), migration.children);
                note = m_store->note(m_currentId);
                if (!note) return;
            }
        }
        pieces = Note::anchorIndices(note->anchors, id);
        if (pieces.isEmpty()) return;
        const ResolveResult result = m_sources->resolveAnchor(note->anchors.at(pieces.first()));
        m_sources->showAnchor(result.anchor, result.status, result.matchCount);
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

