#include "mainwindow.h"

#include "historydialog.h"
#include "historystore.h"
#include "markdowneditor.h"
#include "note.h"
#include "notestore.h"
#include "canvasstore.h"
#include "canvascuration.h"
#include "canvaswidget.h"
#include "theme.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QTimer>

namespace {

QByteArray noteHistoryBytes(const Note &note)
{
    QJsonObject object = note.toJson();
    object.remove(QStringLiteral("modified"));
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QString formatHistoryBytes(qint64 bytes)
{
    if (bytes < 1024 * 1024) return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
}

} // namespace

void MainWindow::flushNoteHistory()
{
    if (m_historyTimer) m_historyTimer->stop();
    if (!m_history || !m_history->isOpen() || m_pendingHistoryNoteId.isEmpty()) return;
    const QString id = m_pendingHistoryNoteId;
    const QString summary = m_pendingHistorySummary.isEmpty()
        ? QStringLiteral("Edited note") : m_pendingHistorySummary;
    m_pendingHistoryNoteId.clear();
    m_pendingHistorySummary.clear();
    const Note *note = m_store->note(id);
    if (!note) return;
    m_history->record(QStringLiteral("note"), id, noteHistoryBytes(*note), summary);
}

void MainWindow::initializeNoteHistory(const Note &note)
{
    if (!m_history || !m_history->isOpen() || note.id.isEmpty()) return;
    const QByteArray bytes = noteHistoryBytes(note);
    if (!m_history->hasAny(QStringLiteral("note"), note.id)) {
        m_history->record(QStringLiteral("note"), note.id, bytes, QStringLiteral("Initial note"));
        return;
    }
    const QByteArray current = m_history->currentSnapshot(QStringLiteral("note"), note.id);
    if (current.isEmpty()) {
        m_history->record(QStringLiteral("note"), note.id, bytes, QStringLiteral("Opened note"));
    } else if (current != bytes) {
        m_history->record(QStringLiteral("note"), note.id, bytes,
                          QStringLiteral("Recovered note state"));
    }
}

void MainWindow::ensureNoteHistoryCurrent(const QString &summary)
{
    if (!m_history || !m_history->isOpen() || m_currentId.isEmpty()) return;
    saveCurrentEditor(); // persists dirty title/body; triggers onNoteSaved pending
    flushNoteHistory();
    const Note *note = m_store->note(m_currentId);
    if (!note) return;
    const QByteArray bytes = noteHistoryBytes(*note);
    if (m_history->currentSnapshot(QStringLiteral("note"), note->id) != bytes) {
        m_history->record(QStringLiteral("note"), note->id, bytes,
                          summary.isEmpty() ? QStringLiteral("Edited note") : summary);
    }
}

void MainWindow::applyNoteHistoryRevision(qint64 revisionId)
{
    if (!m_history || m_currentId.isEmpty()) return;
    const HistoryStore::Revision rev = m_history->revision(
        QStringLiteral("note"), m_currentId, revisionId);
    if (rev.id <= 0) return;
    const QByteArray bytes = m_history->snapshot(rev);
    if (bytes.isEmpty()) return;
    const QJsonDocument document = QJsonDocument::fromJson(bytes);
    if (!document.isObject()) return;
    Note restored = Note::fromJson(document.object());
    restored.id = m_currentId;
    const QString id = m_currentId;
    if (m_historyTimer) m_historyTimer->stop();
    m_pendingHistoryNoteId.clear();
    m_pendingHistorySummary.clear();
    m_applyingHistory = true;
    if (!m_store->save(restored, true)) {
        m_applyingHistory = false;
        return;
    }
    loadNoteIntoEditor(id);
    m_applyingHistory = false;
    m_status->setText(tr("Restored revision from %1")
                          .arg(rev.created.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
}

void MainWindow::noteUndo()
{
    if (!m_history || m_currentId.isEmpty()) return;
    ensureNoteHistoryCurrent(QStringLiteral("Edited note"));
    qint64 newId = 0;
    if (!m_history->undo(QStringLiteral("note"), m_currentId, &newId)) return;
    applyNoteHistoryRevision(newId);
}

void MainWindow::noteRedo()
{
    if (!m_history || m_currentId.isEmpty()) return;
    ensureNoteHistoryCurrent(QStringLiteral("Edited note"));
    qint64 newId = 0;
    if (!m_history->redo(QStringLiteral("note"), m_currentId, &newId)) return;
    applyNoteHistoryRevision(newId);
}

void MainWindow::openNoteHistory()
{
    if (!m_history || !m_history->isOpen() || m_currentId.isEmpty()) return;
    ensureNoteHistoryCurrent(QStringLiteral("Edited note"));
    const Note *note = m_store->note(m_currentId);
    if (!note) return;
    const QString id = m_currentId;
    const QString title = note->displayTitle();
    HistoryDialog dialog(m_history, QStringLiteral("note"), id, title,
        [this, id](qint64 revisionId) {
            if (!m_history || m_currentId != id) return false;
            const qint64 newId = m_history->restore(QStringLiteral("note"), id, revisionId);
            if (newId <= 0) return false;
            applyNoteHistoryRevision(newId);
            return true;
        }, this);
    dialog.exec();
}

void MainWindow::openCanvasHistory()
{
    if (!m_history || !m_history->isOpen() || !m_canvas || m_currentCanvasId.isEmpty()) return;
    flushPendingSave();
    if (!m_canvas) return;
    m_canvas->flushHistory();
    const QString id = m_currentCanvasId;
    const CanvasWork *canvas = m_canvases->canvas(id);
    const QString title = canvas ? canvas->displayTitle() : QStringLiteral("Canvas");
    HistoryDialog dialog(m_history, QStringLiteral("canvas"), id, title,
        [this](qint64 revisionId) {
            if (!m_canvas) return false;
            const bool ok = m_canvas->restoreHistoryRevision(revisionId);
            if (ok) saveCurrentCanvas();
            return ok;
        }, this,
        [this, id](qint64 revisionId) {
            if (!m_canvas || m_currentCanvasId != id) return false;
            const HistoryStore::Revision rev = m_history->revision(
                QStringLiteral("canvas"), id, revisionId);
            if (rev.id <= 0) return false;
            const QByteArray bytes = m_history->snapshot(rev);
            if (bytes.isEmpty()) return false;
            QString name, role, decision;
            bool show = true;
            QWidget *promptParent = QApplication::activeModalWidget();
            if (!promptParent) promptParent = this;
            if (!promptStageMetadata(promptParent, &name, &role, &decision, &show)) return true;
            QString error;
            if (!m_canvas->captureStage(name, role, decision, show, bytes, &error)) {
                QMessageBox::warning(this, tr("Pin as stage"),
                                     error.isEmpty() ? tr("Could not pin this revision.") : error);
                return false;
            }
            m_canvas->flushHistory();
            saveCurrentCanvas();
            return true;
        });
    dialog.exec();
}

void MainWindow::onHistoryLarge(qint64 bytes, qint64 limit)
{
    if (m_historyNoticeShown) return;
    m_historyNoticeShown = true;
    QTimer::singleShot(0, this, [this, bytes, limit] {
        if (!m_historyNoticeShown) return;
        auto *box = new QMessageBox(QMessageBox::Information,
            tr("History has grown large"),
            tr("Local history is using %1 (notification limit %2).\n"
               "Open History in a note, canvas or PDF source header to view revisions "
               "and delete older history. Your live work is not changed.")
                .arg(formatHistoryBytes(bytes), formatHistoryBytes(limit)),
            QMessageBox::Ok, this);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setModal(false);
        box->show();
    });
}
