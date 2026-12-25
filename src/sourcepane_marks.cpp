#include "sourcepane.h"
#include "sourcedock.h"

#include "historydialog.h"
#include "historystore.h"

#include <QApplication>
#include <QClipboard>
#include <QPdfBookmarkModel>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfPageNavigator>
#include <QPdfPageRenderer>
#include <QPdfView>
#include <QPdfWriter>
#include <QPageSize>

#include "anchor.h"
#include "imageview.h"
#include "liquidview.h"
#include "pdfselectionview.h"
#include "sourceblock.h"
#include "ocr.h"
#include "theme.h"

#include <QButtonGroup>
#include <QColorDialog>
#include <QCryptographicHash>
#include <QFileDialog>
#include <QDateTime>
#include <QFileInfo>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPdfSelection>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QStackedWidget>
#include <QPlainTextEdit>

#include <atomic>
#include <cstdio>
#include <memory>
#include <QThread>
#include <QTimer>
#include <QElapsedTimer>
#include <QEvent>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTreeView>
#include <QUuid>

#include <limits>
#include <QVBoxLayout>

#include <zlib.h>

#include <algorithm>

#include "sourcepane_p.h"

using namespace SourcePaneDetail;

void SourcePane::pruneOrphanedContent(const QVector<QString> &liveSourcePaths,
                                      const QVector<QByteArray> &keepDocs)
{
    if (m_blockIndex) {
        m_blockIndex->pruneOrphanedContent(liveSourcePaths, keepDocs, m_markStorePath);
    }
}

void SourcePane::loadSourceMarks()
{
    if (m_markSha.isEmpty() || !m_markStore) {
        m_pdfView->setAnnotations({});
        updateMarkButtons();
        return;
    }
    m_pdfView->setDocumentSha(m_markSha);
    m_pdfView->setAnnotations(m_markStore->load(m_markSha));
    updateMarkButtons();
}

void SourcePane::saveSourceMarks()
{
    if (m_markSha.isEmpty() || !m_markStore) return;
    QVector<SourceMark> marks = m_pdfView->annotations();
    // Text highlights use the same block substrate as note anchors. The
    // block may not have been loaded when the highlight was drawn, so fill
    // it in here without changing the page offsets.
    if (m_markSha == m_blockDocSha) {
        for (SourceMark &mark : marks) {
            if (mark.kind != SourceMarkKind::Highlight || !mark.blockId.isEmpty()) continue;
            if (const SourceBlock *block = blockForSpan(mark.page, mark.start, mark.end)) {
                mark.blockId = block->id;
                mark.blockStart = mark.start - block->textStart;
                mark.blockEnd = mark.end - block->textStart;
            }
        }
    }
    m_markStore->replaceAll(m_markSha, marks);
}

void SourcePane::updateMarkButtons()
{
    if (m_undoButton) m_undoButton->setEnabled(m_pdfView->canUndo());
    if (m_redoButton) m_redoButton->setEnabled(m_pdfView->canRedo());
    if (m_deleteMarkButton) m_deleteMarkButton->setEnabled(m_pdfView->hasSelectedMark());
    if (m_historyButton) {
        m_historyButton->setEnabled(m_history != nullptr && m_pdfDocument != nullptr
                                    && !m_markSha.isEmpty());
    }
}

void SourcePane::setHistoryStore(HistoryStore *store)
{
    m_history = store;
    m_pdfView->setHistoryStore(store);
    if (store) {
        connect(store, &HistoryStore::changed, this, &SourcePane::updateMarkButtons);
    }
    updateMarkButtons();
}

void SourcePane::openHistory()
{
    if (!m_history || !m_pdfDocument || m_markSha.isEmpty()
        || m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    m_pdfView->flushHistory();
    const QString title = QFileInfo(m_paths.at(m_index)).fileName();
    HistoryDialog dialog(m_history, QStringLiteral("marks"),
                         QString::fromLatin1(m_markSha.toHex()), title,
                         [this](qint64 id) { return m_pdfView->restoreHistoryRevision(id); },
                         this);
    dialog.exec();
    updateMarkButtons();
}


bool SourcePane::exportPdfTo(const QString &path, QString *error)
{
    if (!m_pdfDocument || m_index < 0 || m_index >= m_paths.size()) {
        if (error) *error = tr("No PDF is open.");
        return false;
    }
    return renderMarkedPdf(*m_pdfDocument, m_pdfView->annotations(), path, error);
}

void SourcePane::exportPdf()
{
    if (!m_pdfDocument || m_index < 0 || m_index >= m_paths.size()) return;
    QString path = QFileDialog::getSaveFileName(this, tr("Export PDF with marks"),
                                                QFileInfo(m_paths.at(m_index)).completeBaseName()
                                                    + QStringLiteral("-marked.pdf"),
                                                tr("PDF (*.pdf)"));
    if (path.isEmpty()) return;
    if (!path.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) path += QStringLiteral(".pdf");
    const QString sourcePath = m_paths.at(m_index);
    const QVector<SourceMark> marks = m_pdfView->annotations();
    m_statusLabel->show();
    m_statusLabel->setText(tr("Exporting flattened PDF…"));
    // Flattening renders every page at 2x; do it off the GUI thread so a long
    // paper never freezes the window.
    auto result = std::make_shared<QPair<bool, QString>>(false, QString());
    QThread *thread = QThread::create([sourcePath, marks, path, result] {
        QPdfDocument document;
        if (document.load(sourcePath) != QPdfDocument::Error::None) {
            result->second = QObject::tr("The PDF could not be opened.");
            return;
        }
        result->first = renderMarkedPdf(document, marks, path, &result->second);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [this, path, result] {
        if (!result->first) {
            QMessageBox::warning(this, tr("Export PDF"),
                                 result->second.isEmpty() ? tr("The PDF could not be written.")
                                                          : result->second);
            return;
        }
        m_statusLabel->show();
        m_statusLabel->setText(tr("Exported a flattened PDF with marks to %1")
                                   .arg(QFileInfo(path).fileName()));
    }, Qt::QueuedConnection);
    thread->start();
}

void SourcePane::refreshMarks()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    const QString path = m_paths.at(m_index);
    const bool isPdf = QFileInfo(path).suffix().toLower() == QStringLiteral("pdf");
    // Hashing is only needed when an anchor is actually drawn; a note with no
    // referenced quotes must not touch its source bytes at all.
    QByteArray sha;
    bool shaKnown = false;
    auto documentSha = [&]() -> const QByteArray & {
        if (!shaKnown) {
            sha = shaFor(path);
            shaKnown = true;
        }
        return sha;
    };
    QColor color(255, 214, 64, 170); // highlighter yellow

    QVector<PdfSelectionView::Mark> marks;
    QList<QTextEdit::ExtraSelection> extras;
    for (qsizetype i = 0; i < m_anchors.size(); ++i) {
        const Anchor &anchor = m_anchors.at(i);
        if (!m_referenced.value(i, false) || documentIndexFor(anchor) != m_index) {
            continue;
        }
        Anchor placed = anchor;
        if (anchor.sourceSha256 != documentSha()) {
            // Source changed: only mark what the ladder can place exactly.
            const ResolveResult result = resolveLoaded(anchor, sha);
            if (result.status != AnchorStatus::Exact && result.status != AnchorStatus::Relocated) {
                continue;
            }
            placed = result.anchor;
        }
        const int length = static_cast<int>(placed.end - placed.start);
        if (isPdf) {
            marks.append({placed.page, static_cast<int>(placed.start), length, color});
        } else {
            QTextDocument *doc = textDocument();
            QTextEdit::ExtraSelection extra;
            extra.cursor = QTextCursor(doc);
            const int last = doc->characterCount() - 1;
            extra.cursor.setPosition(qMin(static_cast<int>(placed.start), last));
            extra.cursor.setPosition(qMin(static_cast<int>(placed.end), last), QTextCursor::KeepAnchor);
            extra.format.setBackground(color);
            extras.append(extra);
        }
    }
    if (isPdf) {
        // Selection geometry depends only on the document bytes, so cache it
        // per (page,start,length): getSelectionAtIndex() extracts page text
        // and costs 4-18 ms per anchor on every render.
        m_pdfView->setMarks(marks, path + QLatin1Char('|')
                                       + QString::fromLatin1(documentSha().toHex()));
    } else if (m_plainShown) {
        m_plainView->setExtraSelections(extras);
    } else {
        mTextView->setExtraSelections(extras);
    }
}

void SourcePane::setSourceLabels(const QHash<QString, QString> &labels)
{
    if (labels != m_sourceLabels) {
        m_sourceLabels = labels;
        rebuildTabs();
    }
}

void SourcePane::setReferencedAnchors(const QVector<bool> &referenced)
{
    if (referenced == m_referenced) {
        return; // typing that doesn't touch a token costs nothing here
    }
    m_referenced = referenced;
    refreshMarks();
    refreshLiquidMarks();
}

void SourcePane::pruneBlocks(const QSet<QByteArray> &referenced)
{
    m_blockIndex->prune(referenced);
}

void SourcePane::assignBlocks(const QVector<BlockAssignment> &assignments)
{
    m_blockIndex->assignBlocks(assignments);
}

void SourcePane::setKnownAnchors(const QVector<Anchor> &anchors)
{
    m_anchors = anchors;
    // Version labels are derived, not stored: per source, each new hash
    // in anchor order is the next version.
    m_versions.clear();
    for (const Anchor &anchor : anchors) {
        versionFor(anchor.sourceUri, anchor.sourceSha256);
    }
    refreshMarks();
    refreshLiquidMarks();
}

quint32 SourcePane::versionFor(const QString &uri, const QByteArray &sha)
{
    QHash<QByteArray, quint32> &known = m_versions[uri];
    if (known.contains(sha)) {
        return known.value(sha);
    }
    quint32 highest = 0;
    for (quint32 version : std::as_const(known)) {
        highest = qMax(highest, version);
    }
    known.insert(sha, highest + 1);
    return highest + 1;
}

int SourcePane::documentIndexFor(const Anchor &anchor)
{
    // Identity first: the bytes the anchor was made against.
    for (int i = 0; i < m_paths.size(); ++i) {
        if (shaFor(m_paths.at(i)) == anchor.sourceSha256) {
            return i;
        }
    }
    // Otherwise the locator hint: the same file, possibly edited since.
    if (!anchor.sourceUri.isEmpty()) {
        for (int i = 0; i < m_paths.size(); ++i) {
            if (m_paths.at(i) == anchor.sourceUri) {
                return i;
            }
        }
    }
    return -1;
}

ResolveResult SourcePane::resolveAnchor(const Anchor &anchor)
{
    ResolveResult result;
    result.anchor = anchor;
    result.status = AnchorStatus::Broken;

    const int documentIndex = documentIndexFor(anchor);
    if (documentIndex < 0) {
        return result;
    }
    // Resolve against the anchor's own document, not whatever is on screen.
    if (documentIndex != m_index) {
        select(documentIndex);
    }
    const QString path = m_paths.at(documentIndex);
    const QByteArray currentSha = shaFor(path);
    return resolveLoaded(anchor, currentSha);
}

void SourcePane::pinQuote()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    if (!m_hasNote) {
        if (m_workspaceViewing) {
            if (m_liquidMode) {
                if (!m_liquidView->hasSelection()) {
                    QMessageBox::information(this, tr("Pin quote"),
                                             tr("Select the exact quote in the source first."));
                    return;
                }
                emit workspacePromotionRequested();
                if (m_hasNote) pinLiquidSelection();
                return;
            }
            const QString currentPath = m_paths.at(m_index);
            const bool isPdf = QFileInfo(currentPath).suffix().compare(
                                   QStringLiteral("pdf"), Qt::CaseInsensitive) == 0;
            const bool hasSel = isPdf
                ? (!m_pdfQuote.isEmpty() && m_pdfView->hasSelection())
                : (m_plainShown ? m_plainView->textCursor().hasSelection()
                                : mTextView->textCursor().hasSelection());
            if (!hasSel) {
                QMessageBox::information(
                    this, tr("Pin quote"),
                    isPdf ? tr("Drag over text in the PDF to select the exact quote.")
                          : tr("Select the exact quote in the source first."));
                return;
            }
            emit workspacePromotionRequested();
            if (!m_hasNote) return;
        } else {
            QMessageBox::information(this, tr("Pin quote"),
                                     tr("Open or create a note to pin a quote into."));
            return;
        }
    }
    if (m_liquidMode && m_liquidView->hasSelection()) {
        pinLiquidSelection();
        return;
    }

    const QString path = m_paths.at(m_index);
    const QByteArray sha = shaFor(path);
    if (sha.isEmpty()) {
        QMessageBox::warning(this, tr("Pin quote"), tr("The source file could not be read."));
        return;
    }

    const bool isPdf = QFileInfo(path).suffix().toLower() == QStringLiteral("pdf");
    int page = 0;
    int start = -1;
    int end = -1;
    QString pageText;
    if (isPdf) {
        if (m_pdfQuote.isEmpty() || !m_pdfView->hasSelection()) {
            QMessageBox::information(this, tr("Pin quote"),
                                     tr("Drag over text in the PDF to select the exact quote."));
            return;
        }
        // Page-local QPdfSelection indices: no text search, no guessing.
        page = m_pdfQuotePage;
        start = m_pdfQuoteStart;
        end = m_pdfQuoteEnd;
        pageText = m_pdfDocument->getAllText(page).text();
    } else {
        const QTextCursor cursor = m_plainShown ? m_plainView->textCursor()
                                                : mTextView->textCursor();
        if (!cursor.hasSelection()) {
            QMessageBox::information(this, tr("Pin quote"),
                                     tr("Select the exact quote in the source first."));
            return;
        }
        pageText = loadedText();
        start = cursor.selectionStart();
        end = cursor.selectionEnd();
    }

    // Text is sliced from the source by offsets, never typed or generated.
    // A quote that crosses paragraphs becomes one anchor per block, each
    // pointing at its block ID, exactly as a liquid selection does.
    if (m_blockPath != path) prefetchBlocksForCurrent();
    const QVector<Anchor> anchors = anchorsForSpan(pageText, page, start, end, sha, path);
    if (anchors.size() == 1 && anchors.first().text.trimmed().isEmpty()) {
        QMessageBox::warning(this, tr("Pin quote"), tr("The selection is empty."));
        return;
    }
    m_statusLabel->show();
    m_statusLabel->setText(anchors.size() == 1
        ? tr("Pinned p.%1 [%2–%3] of %4 v%5")
              .arg(page + 1).arg(anchors.first().start).arg(anchors.first().end)
              .arg(QFileInfo(path).fileName()).arg(versionFor(path, sha))
        : tr("Pinned %1 paragraphs from p.%2 of %3")
              .arg(anchors.size()).arg(page + 1).arg(QFileInfo(path).fileName()));
    emit quotesPinned(anchors);
}

void SourcePane::showAnchor(const Anchor &anchor, AnchorStatus status, int matchCount)
{
    if (m_paragraphHighlightActive) {
        m_paragraphHighlightActive = false;
        m_pdfView->clearSelection();
    }
    QColor color;
    switch (status) {
    case AnchorStatus::Exact:
        // All is well: say nothing (the green mark on the page is enough).
        m_statusLabel->clear();
        m_statusLabel->hide();
        color = Theme::Success; color.setAlpha(120);
        break;
    case AnchorStatus::Relocated:
        m_statusLabel->show(), m_statusLabel->setText(tr("Relocated — source changed; exact text found at p.%1 [%2–%3]")
                                   .arg(anchor.page + 1).arg(anchor.start).arg(anchor.end));
        color = Theme::Warning; color.setAlpha(130);
        break;
    case AnchorStatus::Ambiguous:
        m_statusLabel->show(), m_statusLabel->setText(tr("Ambiguous — %1 matching quotes, not re-anchored").arg(matchCount));
        break;
    case AnchorStatus::Broken:
        m_statusLabel->show(), m_statusLabel->setText(tr("Broken — quote not found in this source: “%1”")
                                   .arg(anchor.text.simplified().left(60)));
        break;
    }
    {
        // Status colour via palette (no stylesheet): red broken, amber ambiguous.
        QPalette pal = m_statusLabel->palette();
        pal.setColor(QPalette::WindowText,
                     status == AnchorStatus::Broken ? Theme::Danger
                     : status == AnchorStatus::Ambiguous ? Theme::Warning
                     : Theme::TextDim);
        m_statusLabel->setPalette(pal);
    }

    const int documentIndex = documentIndexFor(anchor);
    if (documentIndex < 0) {
        m_statusLabel->show(), m_statusLabel->setText(m_statusLabel->text() + tr("  •  source file is not bound to this note"));
        return;
    }
    if (documentIndex != m_index) {
        select(documentIndex);
    }
    const bool placeable = status == AnchorStatus::Exact || status == AnchorStatus::Relocated;

    if (m_liquidMode) {
        m_liquidTarget = {};
        if (placeable) {
            // Same status colour as the PDF view; block ID first, page
            // offsets for anchors made before blocks existed.
            m_liquidTarget.page = anchor.page;
            m_liquidTarget.start = int(anchor.start);
            m_liquidTarget.end = int(anchor.end);
            if (anchor.sourceSha256 == m_blockDocSha || status == AnchorStatus::Exact) {
                m_liquidTarget.blockId = anchor.blockId;
                m_liquidTarget.blockStart = int(anchor.blockStart);
                m_liquidTarget.blockEnd = int(anchor.blockEnd);
                m_liquidTarget.quote = anchor.text;
            }
            m_liquidTarget.color = color;
        }
        if (m_currentBlocks.isEmpty()) {
            requestBlocksForCurrent(); // applied when the blocks arrive
        } else {
            applyLiquidTarget(true);
        }
        m_stack->setCurrentWidget(m_liquidView);
        return;
    }

    if (QFileInfo(m_paths.at(documentIndex)).suffix().toLower() == QStringLiteral("pdf")) {
        QPdfPageNavigator *navigator = m_pdfView->pageNavigator();
        if (!placeable) {
            m_pdfView->clearHighlight();
            return;
        }
        const int length = static_cast<int>(anchor.end - anchor.start);
        if (applyOcrHighlights(anchor.page, static_cast<int>(anchor.start), length, color, false)) {
            if (navigator) {
                const OcrPage ocr = ocrPageFor(m_paths.at(documentIndex), anchor.page);
                const QVector<QRectF> boxes = ocr.boxesForRange(
                    static_cast<int>(anchor.start), static_cast<int>(anchor.end));
                const QPointF location = boxes.isEmpty()
                    ? QPointF() : boxes.first().topLeft() - QPointF(0, 40);
                navigator->jump(anchor.page, location);
            }
            return;
        }
        m_pdfView->setHighlight(anchor.page, static_cast<int>(anchor.start), length, color);
        const auto selection = m_pdfView->selectionAt(
            anchor.page, static_cast<int>(anchor.start), length);
        if (navigator) {
            const QPointF location = !selection || selection->boundingRectangle().isEmpty()
                ? QPointF()
                : selection->boundingRectangle().topLeft() - QPointF(0, 40);
            navigator->jump(anchor.page, location);
        }
    } else if (Ocr::isImagePath(m_paths.at(documentIndex))) {
        if (placeable) {
            applyOcrHighlights(0, static_cast<int>(anchor.start),
                               static_cast<int>(anchor.end - anchor.start), color, false);
        } else if (m_imageView) {
            m_imageView->clearHighlights();
        }
    } else if (placeable) {
        QTextDocument *doc = textDocument();
        const int last = doc->characterCount() - 1;
        QTextCursor cursor(doc);
        cursor.setPosition(qMin(static_cast<int>(anchor.start), last));
        cursor.setPosition(qMin(static_cast<int>(anchor.end), last), QTextCursor::KeepAnchor);
        if (m_plainShown) {
            m_plainView->setTextCursor(cursor);
            m_plainView->ensureCursorVisible();
        } else {
            mTextView->setTextCursor(cursor);
            mTextView->ensureCursorVisible();
        }
    }
}
