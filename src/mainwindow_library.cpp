// Home sidebar Sources library: collect source uses (GUI thread, O(uses), no
// file access), group them by SHA-256 on a single worker thread, then fill
// the list. A clicked source filters Home's table to the works that use it.

#include "mainwindow.h"

#include "canvasstore.h"
#include "documentstore.h"
#include "homewidgets.h"
#include "note.h"
#include "notestore.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QThreadPool>
#include <QUrl>

MainWindow::~MainWindow()
{
    // Stop and join the library worker before members go away: it posts its
    // result back to this window.
    if (m_libraryCancel) m_libraryCancel->store(true);
    if (m_libraryPool) m_libraryPool->waitForDone();
}

void MainWindow::refreshSourceLibrary()
{
    if (!m_sourceLibrary) return;
    QVector<SourceLibrary::Use> uses;
    uses.reserve(m_store->notes().size() + m_documents->documents().size()
                 + m_canvases->canvases().size());
    for (const Note &note : m_store->notes()) {
        for (const QString &path : note.documents) {
            const auto info = note.sourceInfo.constFind(path);
            uses.append({path, note.id, note.displayTitle(), SourceLibrary::WorkKind::Note,
                         info != note.sourceInfo.constEnd() ? info->title : QString()});
        }
    }
    for (const SourceDocument &document : m_documents->documents()) {
        uses.append({document.path, document.id, document.displayTitle(),
                     SourceLibrary::WorkKind::Document, document.displayTitle()});
    }
    for (const CanvasWork &canvas : m_canvases->canvases()) {
        QSet<QString> seen;
        for (const CanvasObject &object : canvas.objects) {
            if (object.kind != QLatin1String("source") || object.sourcePath.isEmpty()) continue;
            if (seen.contains(object.sourcePath)) continue;
            seen.insert(object.sourcePath);
            uses.append({object.sourcePath, canvas.id, canvas.displayTitle(),
                         SourceLibrary::WorkKind::Canvas, QString()});
        }
    }
    QByteArray signature = SourceLibrary::signature(uses);
    if (signature == m_librarySignature) return;
    m_librarySignature = std::move(signature);

    if (!m_libraryPool) {
        m_libraryPool = new QThreadPool(this);
        m_libraryPool->setMaxThreadCount(1); // builds run in order; stale ones cancel
    }
    if (m_libraryCancel) m_libraryCancel->store(true);
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    m_libraryCancel = cancel;
    QPointer<MainWindow> self(this);
    m_libraryPool->start([uses = std::move(uses), cancel, self]() {
        QVector<SourceLibrary::Entry> entries = SourceLibrary::build(uses, cancel.get());
        if (cancel->load()) return;
        // The destructor cancels and joins this pool first, so `self` is
        // still alive whenever the flag is clear.
        QMetaObject::invokeMethod(self.data(), [self, cancel, entries = std::move(entries)]() mutable {
            if (!self || cancel->load()) return;
            self->applySourceLibrary(std::move(entries));
        }, Qt::QueuedConnection);
    });
}

void MainWindow::applySourceLibrary(QVector<SourceLibrary::Entry> entries)
{
    m_libraryEntries = std::move(entries);
    SourceLibrary::populate(m_sourceLibrary, m_libraryEntries, m_sourceFilterSha);
    const bool empty = m_libraryEntries.isEmpty();
    m_sourceLibrary->setVisible(!empty);
    m_libraryEmpty->setVisible(empty);
    m_librarySection->setText(empty ? tr("SOURCES")
                                    : tr("SOURCES · %1").arg(m_libraryEntries.size()));
    // Keep an active filter in step with the new grouping (works may have
    // gained or lost the source); drop it if the source is gone.
    if (!m_sourceFilterSha.isEmpty()) {
        QSet<QString> works;
        bool found = false;
        for (const SourceLibrary::Entry &entry : m_libraryEntries) {
            if (entry.sha != m_sourceFilterSha) continue;
            found = true;
            works = QSet<QString>(entry.workIds.cbegin(), entry.workIds.cend());
            break;
        }
        if (!found) {
            setSourceFilter({});
        } else if (works != m_sourceFilterWorks) {
            m_sourceFilterWorks = works;
            rebuildRecent();
        }
    }
}

void MainWindow::setSourceFilter(const QByteArray &sha)
{
    m_sourceFilterSha.clear();
    m_sourceFilterWorks.clear();
    for (const SourceLibrary::Entry &entry : m_libraryEntries) {
        if (!sha.isEmpty() && entry.sha == sha) {
            m_sourceFilterSha = sha;
            m_sourceFilterWorks = QSet<QString>(entry.workIds.cbegin(), entry.workIds.cend());
            break;
        }
    }
    if (m_sourceFilterSha.isEmpty()) {
        m_sourceLibrary->clearSelection();
        m_sourceLibrary->setCurrentRow(-1);
    }
    updateHomeCrumb();
    populateWorkList(true);
    rebuildRecent();
}

void MainWindow::updateHomeCrumb()
{
    if (!m_sourceFilterSha.isEmpty()) {
        for (const SourceLibrary::Entry &entry : m_libraryEntries) {
            if (entry.sha != m_sourceFilterSha) continue;
            m_crumb->setText(tr("Work using “%1”").arg(entry.name));
            break;
        }
        m_sourceFilterClear->show();
        return;
    }
    static const char *names[] = {"All work", "Notes", "Documents", "Images", "Canvases"};
    const int index = m_workFilter ? qBound(0, m_workFilter->currentIndex(), 4) : 0;
    const int mediaIndex = m_homeTabs ? qBound(0, m_homeTabs->current(), 4) : 0;
    static const char *mediaNames[] = {"All", "Docs", "Images", "PDFs", "Other"};
    if (mediaIndex == 0) {
        m_crumb->setText(tr(names[index]));
    } else if (index == 0) {
        m_crumb->setText(tr(mediaNames[mediaIndex]));
    } else {
        m_crumb->setText(tr("%1 · %2").arg(tr(names[index]), tr(mediaNames[mediaIndex])));
    }
    m_sourceFilterClear->hide();
}

void MainWindow::showSourceLibraryMenu(const QPoint &pos)
{
    QListWidgetItem *item = m_sourceLibrary->itemAt(pos);
    if (!item) return;
    const QByteArray sha = item->data(SourceLibrary::ShaRole).toByteArray();
    const SourceLibrary::Entry *entry = nullptr;
    for (const SourceLibrary::Entry &candidate : m_libraryEntries) {
        if (candidate.sha == sha) {
            entry = &candidate;
            break;
        }
    }
    if (!entry) return;
    const SourceLibrary::Entry chosen = *entry; // the list may be rebuilt while the menu is open
    QMenu menu(this);
    menu.addAction(tr("Show work using it"), this, [this, sha] { setSourceFilter(sha); });
    if (chosen.workIds.size() == 1) {
        menu.addAction(tr("Open “%1”").arg(chosen.workTitles.first()), this, [this, chosen] {
            openWork(chosen.workIds.first());
            showNoteScreen();
        });
    }
    menu.addSeparator();
    if (!chosen.paths.isEmpty()) {
        menu.addAction(tr("Open file in its application"), this, [chosen] {
            // A read-only private copy; the original is never touched.
            QDesktopServices::openUrl(QUrl::fromLocalFile(chosen.paths.first()));
        });
    }
    menu.addAction(tr("Copy SHA-256"), this, [chosen] {
        QApplication::clipboard()->setText(QString::fromLatin1(chosen.sha.toHex()));
    });
    menu.exec(m_sourceLibrary->viewport()->mapToGlobal(pos));
}
