#include "pdfselectionview.h"

#include "historystore.h"

#include <QJsonArray>
#include <QJsonDocument>

namespace {

QString scopeFor(const QByteArray &sha)
{
    return QString::fromLatin1(sha.toHex());
}

} // namespace

QString PdfSelectionView::marksSnapshotJson() const
{
    QJsonArray array;
    for (const SourceMark &mark : m_annotations) array.append(mark.toJson());
    return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}

void PdfSelectionView::setHistoryStore(HistoryStore *store)
{
    if (m_history == store) return;
    m_history = store;
}

bool PdfSelectionView::hasHistory() const
{
    return m_history && !m_docSha.isEmpty()
        && m_history->hasAny(QStringLiteral("marks"), scopeFor(m_docSha));
}

void PdfSelectionView::flushPendingMarksHistory()
{
    if (!m_history || !m_pendingHistory || m_docSha.isEmpty()) {
        m_pendingHistory = false;
        m_pendingHistorySummary.clear();
        return;
    }
    const QString summary = m_pendingHistorySummary;
    m_pendingHistory = false;
    m_pendingHistorySummary.clear();
    m_history->record(QStringLiteral("marks"), scopeFor(m_docSha),
                      marksSnapshotJson().toUtf8(), summary);
}

void PdfSelectionView::flushHistory()
{
    flushPendingMarksHistory();
}

bool PdfSelectionView::canUndo() const
{
    if (m_history && !m_docSha.isEmpty()) {
        if (m_pendingHistory) return true;
        return m_history->canUndo(QStringLiteral("marks"), scopeFor(m_docSha));
    }
    return !m_undo.isEmpty();
}

bool PdfSelectionView::canRedo() const
{
    if (m_history && !m_docSha.isEmpty()) {
        if (m_pendingHistory) return false;
        return m_history->canRedo(QStringLiteral("marks"), scopeFor(m_docSha));
    }
    return !m_redo.isEmpty();
}

void PdfSelectionView::restoreFromMarksBytes(const QByteArray &bytes)
{
    QVector<SourceMark> restored;
    const QJsonArray array = QJsonDocument::fromJson(bytes).array();
    for (const QJsonValue &value : array) {
        SourceMark mark = SourceMark::fromJson(value.toObject());
        if (mark.docSha256.isEmpty()) mark.docSha256 = m_docSha;
        if (mark.isValid()) restored.append(mark);
    }
    m_annotations = restored;
    m_selectedMark = -1;
    m_activeHandle = -1;
    m_pendingHistory = false;
    m_pendingHistorySummary.clear();
    rebuildAnnotationIndex();
    viewport()->update();
}

void PdfSelectionView::undo()
{
    if (m_history && !m_docSha.isEmpty()) {
        flushPendingMarksHistory();
        qint64 newId = 0;
        if (!m_history->undo(QStringLiteral("marks"), scopeFor(m_docSha), &newId)) return;
        const HistoryStore::Revision rev = m_history->revision(
            QStringLiteral("marks"), scopeFor(m_docSha), newId);
        const QByteArray bytes = m_history->snapshot(rev);
        if (bytes.isEmpty()) return;
        restoreFromMarksBytes(bytes);
        commitAnnotations();
        return;
    }
    if (m_undo.isEmpty()) return;
    m_redo.append(m_annotations);
    m_annotations = m_undo.takeLast();
    m_selectedMark = -1;
    m_activeHandle = -1;
    commitAnnotations();
}

void PdfSelectionView::redo()
{
    if (m_history && !m_docSha.isEmpty()) {
        flushPendingMarksHistory();
        qint64 newId = 0;
        if (!m_history->redo(QStringLiteral("marks"), scopeFor(m_docSha), &newId)) return;
        const HistoryStore::Revision rev = m_history->revision(
            QStringLiteral("marks"), scopeFor(m_docSha), newId);
        const QByteArray bytes = m_history->snapshot(rev);
        if (bytes.isEmpty()) return;
        restoreFromMarksBytes(bytes);
        commitAnnotations();
        return;
    }
    if (m_redo.isEmpty()) return;
    m_undo.append(m_annotations);
    m_annotations = m_redo.takeLast();
    m_selectedMark = -1;
    m_activeHandle = -1;
    commitAnnotations();
}

bool PdfSelectionView::restoreHistoryRevision(qint64 revisionId)
{
    if (!m_history || m_docSha.isEmpty()) return false;
    flushPendingMarksHistory();
    const QString scope = scopeFor(m_docSha);
    const qint64 newId = m_history->restore(QStringLiteral("marks"), scope, revisionId);
    if (newId <= 0) return false;
    const HistoryStore::Revision rev = m_history->revision(QStringLiteral("marks"), scope, newId);
    const QByteArray bytes = m_history->snapshot(rev);
    if (bytes.isEmpty()) return false;
    restoreFromMarksBytes(bytes);
    commitAnnotations();
    return true;
}
