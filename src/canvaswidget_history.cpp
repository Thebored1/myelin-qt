#include "canvaswidget.h"

#include "canvaswidget_p.h"
#include "canvasstore.h"
#include "historystore.h"

#include <QJsonDocument>
#include <QJsonObject>

using namespace CanvasDetail;

namespace {

QByteArray canvasSnapshotBytes(const CanvasWork &canvas)
{
    QJsonObject object = canvas.toJson();
    object.remove(QStringLiteral("modified"));
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

} // namespace

CanvasWidget::HistoryEntry CanvasWidget::currentHistoryEntry() const
{
    HistoryEntry entry;
    entry.canvas = m_canvas;
    const int primary = primaryIndex();
    if (primary >= 0) entry.primaryId = m_canvas.objects.at(primary).id;
    for (int index : selectionIndices()) {
        if (index >= 0 && index < m_canvas.objects.size()) {
            entry.selection.append(m_canvas.objects.at(index).id);
        }
    }
    return entry;
}

void CanvasWidget::pushHistoryState(const HistoryEntry &entry)
{
    if (!m_undoHistory.isEmpty()
        && m_undoHistory.last().canvas.toJson() == entry.canvas.toJson()) {
        return;
    }
    m_undoHistory.append(entry);
    if (m_undoHistory.size() > kHistoryLimit) m_undoHistory.removeFirst();
    m_redoHistory.clear();
    emit historyChanged();
}

void CanvasWidget::setHistoryStore(HistoryStore *store)
{
    if (m_history == store) return;
    if (m_history) disconnect(m_history, nullptr, this, nullptr);
    m_history = store;
    if (m_history) {
        connect(m_history, &HistoryStore::changed, this, &CanvasWidget::historyChanged);
        connect(m_history, &HistoryStore::changed, this, [this] { update(); });
    }
    emit historyChanged();
}

void CanvasWidget::pushUndoSnapshot(const QString &summary, bool coalesce)
{
    if (m_history) {
        if (m_canvas.id.isEmpty()) return;
        // Coalesce only a continuing gesture with the same label. Two
        // discrete commands with the same label ("Add text", "Capture stage",
        // "Move objects" by keyboard) must remain two revisions.
        if (m_pendingHistory && !(coalesce && m_pendingHistorySummary == summary)) {
            flushPendingHistory();
        }
        m_pendingHistory = true;
        m_pendingHistorySummary = summary;
        emit historyChanged();
        return;
    }
    pushHistoryState(currentHistoryEntry());
}

void CanvasWidget::flushPendingHistory()
{
    if (!m_history || !m_pendingHistory) return;
    const QString summary = m_pendingHistorySummary;
    m_pendingHistory = false;
    m_pendingHistorySummary.clear();
    if (m_canvas.id.isEmpty()) return;
    m_history->record(QStringLiteral("canvas"), m_canvas.id, canvasSnapshotBytes(m_canvas),
                      summary);
    emit historyChanged();
}

void CanvasWidget::flushHistory()
{
    flushPendingHistory();
}

bool CanvasWidget::canUndo() const
{
    if (m_history) {
        if (m_canvas.id.isEmpty()) return false;
        if (m_pendingHistory) return true;
        return m_history->canUndo(QStringLiteral("canvas"), m_canvas.id);
    }
    return !m_undoHistory.isEmpty();
}

bool CanvasWidget::canRedo() const
{
    if (m_history) {
        if (m_canvas.id.isEmpty() || m_pendingHistory) return false;
        return m_history->canRedo(QStringLiteral("canvas"), m_canvas.id);
    }
    return !m_redoHistory.isEmpty();
}

void CanvasWidget::restoreHistoryEntry(const HistoryEntry &entry)
{
    stopCameraAnimation();
    m_canvas = entry.canvas;
    m_drag = Drag::None;
    m_dragChanged = false;
    m_dragStartPositions.clear();
    m_textCaches.clear();
    m_visualCache.clear();
    m_focusedLinkObject.clear();
    rebuildSpatialIndex();
    m_selected = -1;
    m_selectionIds.clear();
    for (const QString &id : entry.selection) {
        if (objectIndexForId(id) >= 0) m_selectionIds.insert(id);
    }
    if (!entry.primaryId.isEmpty()) m_selected = objectIndexForId(entry.primaryId);
    if (m_selected < 0 && !m_selectionIds.isEmpty()) {
        m_selected = selectionIndices().value(0, -1);
    }
    recomputeContentHeight();
    m_routePos = m_canvas.views.isEmpty() ? 0
        : qBound<qreal>(0, m_routePos, qreal(m_canvas.views.size() - 1));
    if (m_mode == Mode::Read && !m_exploring && !m_canvas.views.isEmpty()) {
        applyRouteCamera();
    }
    emit selectionChanged();
    emit viewsChanged();
    emit historyRestored();
    update();
}

CanvasWork CanvasWidget::canvasFromSnapshot(const QByteArray &bytes) const
{
    QJsonObject json = QJsonDocument::fromJson(bytes).object();
    CanvasStore::bindLegacySources(json, m_canvas.sourceHashes);
    return CanvasWork::fromJson(json);
}

bool CanvasWidget::restoreFromCanvasBytes(const QByteArray &bytes)
{
    HistoryEntry entry;
    entry.canvas = canvasFromSnapshot(bytes);
    if (entry.canvas.id != m_canvas.id) return false;
    for (const QString &id : std::as_const(m_selectionIds)) {
        for (const CanvasObject &object : entry.canvas.objects) {
            if (object.id == id) {
                entry.selection.append(id);
                break;
            }
        }
    }
    if (m_selected >= 0 && m_selected < m_canvas.objects.size()) {
        const QString primaryId = m_canvas.objects.at(m_selected).id;
        for (const CanvasObject &object : entry.canvas.objects) {
            if (object.id == primaryId) {
                entry.primaryId = primaryId;
                break;
            }
        }
    }
    restoreHistoryEntry(entry);
    return true;
}

void CanvasWidget::undo()
{
    if (m_history) {
        if (m_canvas.id.isEmpty()) return;
        flushPendingHistory();
        qint64 newId = 0;
        if (!m_history->undo(QStringLiteral("canvas"), m_canvas.id, &newId)) return;
        const HistoryStore::Revision rev = m_history->revision(
            QStringLiteral("canvas"), m_canvas.id, newId);
        const QByteArray bytes = m_history->snapshot(rev);
        if (bytes.isEmpty() || !restoreFromCanvasBytes(bytes)) {
            m_history->redo(QStringLiteral("canvas"), m_canvas.id); // stay on what is shown
            return;
        }
        emit historyChanged();
        emit edited();
        return;
    }
    if (m_undoHistory.isEmpty()) return;
    const HistoryEntry current = currentHistoryEntry();
    const HistoryEntry previous = m_undoHistory.takeLast();
    m_redoHistory.append(current);
    if (m_redoHistory.size() > kHistoryLimit) m_redoHistory.removeFirst();
    restoreHistoryEntry(previous);
    emit historyChanged();
    emit edited();
}

void CanvasWidget::redo()
{
    if (m_history) {
        if (m_canvas.id.isEmpty()) return;
        flushPendingHistory();
        qint64 newId = 0;
        if (!m_history->redo(QStringLiteral("canvas"), m_canvas.id, &newId)) return;
        const HistoryStore::Revision rev = m_history->revision(
            QStringLiteral("canvas"), m_canvas.id, newId);
        const QByteArray bytes = m_history->snapshot(rev);
        if (bytes.isEmpty() || !restoreFromCanvasBytes(bytes)) {
            m_history->undo(QStringLiteral("canvas"), m_canvas.id); // stay on what is shown
            return;
        }
        emit historyChanged();
        emit edited();
        return;
    }
    if (m_redoHistory.isEmpty()) return;
    const HistoryEntry current = currentHistoryEntry();
    HistoryEntry next = m_redoHistory.takeLast();
    m_undoHistory.append(current);
    if (m_undoHistory.size() > kHistoryLimit) m_undoHistory.removeFirst();
    restoreHistoryEntry(next);
    emit historyChanged();
    emit edited();
}

bool CanvasWidget::restoreHistoryRevision(qint64 revisionId)
{
    if (!m_history || m_canvas.id.isEmpty()) return false;
    flushPendingHistory();
    // Read it before recording the restore, so a bad snapshot changes nothing.
    const QByteArray stored = m_history->snapshot(m_history->revision(
        QStringLiteral("canvas"), m_canvas.id, revisionId));
    if (canvasFromSnapshot(stored).id != m_canvas.id) return false;
    const qint64 newId = m_history->restore(QStringLiteral("canvas"), m_canvas.id, revisionId);
    if (newId <= 0) return false;
    const HistoryStore::Revision rev = m_history->revision(
        QStringLiteral("canvas"), m_canvas.id, newId);
    const QByteArray bytes = m_history->snapshot(rev);
    if (bytes.isEmpty() || !restoreFromCanvasBytes(bytes)) return false;
    emit historyChanged();
    emit edited();
    return true;
}

void CanvasWidget::setTitle(const QString &title)
{
    if (m_canvas.title == title) return;
    m_canvas.title = title;
    if (m_history) {
        if (m_pendingHistory && m_pendingHistorySummary != QLatin1String("Rename canvas")) {
            flushPendingHistory();
        }
        m_pendingHistory = true;
        m_pendingHistorySummary = QStringLiteral("Rename canvas");
        emit historyChanged();
    }
}
