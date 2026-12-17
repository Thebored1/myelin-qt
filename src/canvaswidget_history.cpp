#include "canvaswidget.h"

#include "canvaswidget_p.h"

using namespace CanvasDetail;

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

void CanvasWidget::pushUndoSnapshot()
{
    pushHistoryState(currentHistoryEntry());
}

void CanvasWidget::restoreHistoryEntry(const HistoryEntry &entry)
{
    stopCameraAnimation();
    m_canvas = entry.canvas;
    m_drag = Drag::None;
    m_dragChanged = false;
    m_dragStartPositions.clear();
    m_textCaches.clear();
    m_focusedLinkObject.clear();
    m_selected = -1;
    m_selectionIds.clear();
    for (const QString &id : entry.selection) {
        if (objectIndexForId(id) >= 0) m_selectionIds.insert(id);
    }
    if (!entry.primaryId.isEmpty()) m_selected = objectIndexForId(entry.primaryId);
    if (m_selected < 0 && !m_selectionIds.isEmpty()) {
        m_selected = selectionIndices().value(0, -1);
    }
    rebuildSpatialIndex();
    recomputeContentHeight();
    m_routePos = m_canvas.views.isEmpty() ? 0
        : qBound<qreal>(0, m_routePos, qreal(m_canvas.views.size() - 1));
    if (m_mode == Mode::Read && !m_exploring && !m_canvas.views.isEmpty()) {
        applyRouteCamera();
    }
    emit selectionChanged();
    emit viewsChanged();
    update();
}

void CanvasWidget::undo()
{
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
    if (m_redoHistory.isEmpty()) return;
    const HistoryEntry current = currentHistoryEntry();
    HistoryEntry next = m_redoHistory.takeLast();
    m_undoHistory.append(current);
    if (m_undoHistory.size() > kHistoryLimit) m_undoHistory.removeFirst();
    restoreHistoryEntry(next);
    emit historyChanged();
    emit edited();
}
