#include "sourcepane.h"
#include "sourcedock.h"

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
#include <QRegularExpression>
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

#include <utility>
#include <algorithm>

#include "sourcepane_p.h"

using namespace SourcePaneDetail;

void SourcePane::applyLiquidState(bool enabled)
{
    m_liquidMode = enabled;
    if (!m_liquidButton) return;
    const QSignalBlocker blocker(m_liquidButton);
    m_liquidButton->setText(enabled ? tr("Liquid ✓") : tr("Liquid"));
    m_liquidButton->setChecked(enabled);
}

void SourcePane::setLiquidMode(bool enabled)
{
    const bool wasLiquid = m_liquidMode && m_stack->currentWidget() == m_liquidView;
    applyLiquidState(enabled);
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    // Each source remembers its own reading mode.
    storeLiquidFor(m_paths.at(m_index), enabled);
    const QString suffix = QFileInfo(m_paths.at(m_index)).suffix().toLower();
    const bool isPdf = suffix == QStringLiteral("pdf");
    const bool isImage = Ocr::isImagePath(m_paths.at(m_index));
    if (enabled) {
        // Keep the reading place: what is at the top of the original view
        // is at the top of the liquid column.
        m_pendingLiquidPage = -1;
        m_pendingLiquidOffset = -1;
        if (isPdf) {
            const int pages = m_pdfDocument ? m_pdfDocument->pageCount() : 0;
            for (int page = 0; page < pages; ++page) {
                const QRectF rect = m_pdfView->pageRect(page);
                if (rect.bottom() > 0) {
                    const qreal points = m_pdfDocument->pagePointSize(page).height();
                    m_pendingLiquidPage = page;
                    m_pendingLiquidY = rect.height() > 0 ? qMax<qreal>(0, -rect.top())
                                                               * points / rect.height()
                                                         : 0;
                    break;
                }
            }
        } else {
            const QTextCursor top = m_plainShown ? m_plainView->cursorForPosition(QPoint(4, 4))
                                                 : mTextView->cursorForPosition(QPoint(4, 4));
            m_pendingLiquidOffset = top.position();
        }
        if (m_pdfTools) m_pdfTools->hide();
        requestBlocksForCurrent();
        m_stack->setCurrentWidget(m_liquidView);
        m_liquidView->setFocus();
    } else {
        if (wasLiquid) {
            const LiquidView::Position position = m_liquidView->topPosition();
            if (isPdf && position.page >= 0) {
                if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
                    navigator->jump(position.page, QPointF(0, position.y));
                }
            } else if (!isPdf && !isImage && !m_liquidView->blocks().isEmpty()) {
                // Text sources: the top block's first character.
                for (const SourceBlock &block : m_liquidView->blocks()) {
                    if (block.box.top() >= position.y && block.textStart >= 0) {
                        QTextDocument *doc = textDocument();
                        QTextCursor cursor(doc);
                        cursor.setPosition(qMin(block.textStart, doc->characterCount() - 1));
                        QAbstractScrollArea *view = m_plainShown
                            ? static_cast<QAbstractScrollArea *>(m_plainView)
                            : static_cast<QAbstractScrollArea *>(mTextView);
                        const QRect rect = m_plainShown ? m_plainView->cursorRect(cursor)
                                                        : mTextView->cursorRect(cursor);
                        view->verticalScrollBar()->setValue(view->verticalScrollBar()->value()
                                                            + rect.top());
                        break;
                    }
                }
            }
        }
        showOriginalView();
        if (m_pdfTools) m_pdfTools->setVisible(isPdf);
    }
}

void SourcePane::showOriginalView()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    if (QFileInfo(m_paths.at(m_index)).suffix().compare(QStringLiteral("pdf"),
                                                       Qt::CaseInsensitive) == 0) {
        m_stack->setCurrentWidget(m_pdfView);
        if (m_pdfTools) m_pdfTools->setVisible(true);
    } else {
        m_stack->setCurrentWidget(m_plainShown ? static_cast<QWidget *>(m_plainView)
                                               : static_cast<QWidget *>(mTextView));
    }
}

void SourcePane::requestBlocksForCurrent()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    const QString path = m_paths.at(m_index);
    if (m_blockPath == path && !m_currentBlocks.isEmpty()) {
        if (m_liquidView->blocks().isEmpty()
            || m_liquidView->blocks().constFirst().docSha256 != m_blockDocSha) {
            m_liquidView->setBlocks(m_currentBlocks);
            refreshLiquidMarks();
        }
        startFormulas();
        applyLiquidTarget(m_pendingLiquidPage < 0 && m_pendingLiquidOffset < 0);
        if (m_pendingLiquidPage >= 0) {
            m_liquidView->scrollToPosition({m_pendingLiquidPage, m_pendingLiquidY});
        } else if (m_pendingLiquidOffset >= 0) {
            if (const SourceBlock *block = blockForSpan(0, m_pendingLiquidOffset, m_pendingLiquidOffset)) {
                m_liquidView->scrollToSpan(block->id, 0);
            }
        }
        m_pendingLiquidPage = m_pendingLiquidOffset = -1;
        return;
    }
    prefetchBlocksForCurrent();
    m_liquidView->setBlocks({});
    m_liquidView->setPlaceholder(tr("Reflowing the source…"));
}

void SourcePane::prefetchBlocksForCurrent()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    const QString path = m_paths.at(m_index);
    if (m_blockPath == path && (!m_currentBlocks.isEmpty() || m_blockRequestedPath == path)) {
        return;
    }
    const QByteArray sha = shaFor(path);
    m_blockPath = path;
    m_blockRequestedPath = path;
    m_blockDocSha = sha;
    m_currentBlocks.clear();
    m_blockIndexById.clear();
    m_blocksByPage.clear();
    m_ocrBlocksByPage.clear();
    if (sha.isEmpty()) {
        m_blockRequestedPath.clear();
        return;
    }
    m_blockIndex->request(path, sha);
}

void SourcePane::applyLiquidTarget(bool scroll)
{
    const LiquidTarget &t = m_liquidTarget;
    if (t.page < 0 && t.blockId.isEmpty()) {
        m_liquidView->clearAnchorHighlight();
        return;
    }
    QVector<LiquidView::Mark> marks;
    // Active block ID: one exact span. A retired block ID falls through to
    // the page offsets, which are recipe-independent.
    if (!t.blockId.isEmpty() && m_blockIndexById.contains(t.blockId)) {
        const SourceBlock &block = m_currentBlocks.at(m_blockIndexById.value(t.blockId));
        const int start = qBound(0, t.blockStart, int(block.text.size()));
        const int end = qBound(start, t.blockEnd, int(block.text.size()));
        const QString recipe = t.derived ? QStringLiteral("ocr") : QStringLiteral("text");
        if (block.recipe == recipe && end > start
            && QStringView(block.text).mid(start, end - start) == t.quote) {
            marks.append({block.id, start, end, t.color});
        }
    }
    // Page offsets: every active block the span covers. This is what makes
    // an old anchor (or a paragraph that breaks across blocks) highlight
    // exactly like the PDF view's one-selection overlay.
    if (marks.isEmpty() && t.page >= 0 && t.start >= 0) {
        const auto &pageMap = t.derived ? m_ocrBlocksByPage : m_blocksByPage;
        for (int index : pageMap.value(t.page)) {
            const SourceBlock &block = m_currentBlocks.at(index);
            const int start = qMax(t.start, block.textStart);
            const int end = qMin(t.end, block.textEnd);
            if (end > start) {
                marks.append({block.id, start - block.textStart, end - block.textStart, t.color});
            }
        }
    }
    if (marks.isEmpty()) {
        m_liquidView->clearAnchorHighlight();
        return;
    }
    m_liquidView->setHighlights(marks, t.transient);
    if (t.select) {
        m_liquidView->selectSpans(marks);
    }
    if (scroll) {
        m_liquidView->scrollToSpan(marks.first().blockId, marks.first().start);
    }
}

void SourcePane::onBlocksReady(const QString &path, const QByteArray &docSha,
                               const QVector<SourceBlock> &blocks)
{
    if (path != m_blockPath || docSha != m_blockDocSha) {
        return;
    }
    m_currentBlocks = blocks;
    m_blockIndexById.clear();
    m_blocksByPage.clear();
    m_ocrBlocksByPage.clear();
    for (int i = 0; i < m_currentBlocks.size(); ++i) {
        const SourceBlock &block = m_currentBlocks.at(i);
        m_blockIndexById.insert(block.id, i);
        if (block.recipe == QLatin1String("text") && block.textStart >= 0) {
            m_blocksByPage[block.page].append(i);
        } else if (block.recipe == QLatin1String("ocr") && block.textStart >= 0) {
            m_ocrBlocksByPage[block.page].append(i);
        }
    }
    for (auto *maps : {&m_blocksByPage, &m_ocrBlocksByPage}) {
        for (QVector<int> &indices : *maps) {
            std::sort(indices.begin(), indices.end(), [this](int a, int b) {
                return m_currentBlocks.at(a).textStart < m_currentBlocks.at(b).textStart;
            });
        }
    }
    if (m_blockRequestedPath == path) m_blockRequestedPath.clear();
    if (std::exchange(m_relayoutRequested, false) && !m_liquidView->blocks().isEmpty()
        && m_liquidView->blocks().constFirst().docSha256 == docSha) {
        // Same source, some paragraphs now cut around their formulas: stay put.
        const LiquidView::Position position = m_liquidView->topPosition();
        m_liquidView->setBlocks(m_currentBlocks);
        refreshLiquidMarks();
        if (position.page >= 0) m_liquidView->scrollToPosition(position);
    }
    if (m_liquidMode && m_index >= 0 && m_index < m_paths.size() && m_paths.at(m_index) == path) {
        requestBlocksForCurrent();
    }
}

void SourcePane::onBlocksFailed(const QString &path, const QString &error)
{
    if (path != m_blockPath) {
        return;
    }
    if (m_blockRequestedPath == path) m_blockRequestedPath.clear();
    m_liquidView->setBlocks({});
    m_liquidView->setPlaceholder(error);
}

void SourcePane::onBlocksProgress(const QString &path, int page, int pages)
{
    if (path == m_blockPath && m_currentBlocks.isEmpty()) {
        m_liquidView->setPlaceholder(tr("Reflowing… page %1 of %2").arg(page).arg(pages));
    }
}

const SourceBlock *SourcePane::blockForSpan(int page, int start, int end) const
{
    // Binary search the page's blocks (sorted by textStart) for the one
    // that contains [start, end).
    auto it = m_blocksByPage.constFind(page);
    if (it == m_blocksByPage.cend()) return nullptr;
    const QVector<int> &indices = it.value();
    auto after = std::upper_bound(indices.cbegin(), indices.cend(), start, [this](int value, int index) {
        return value < m_currentBlocks.at(index).textStart;
    });
    if (after == indices.cbegin()) return nullptr;
    const SourceBlock &block = m_currentBlocks.at(*(after - 1));
    return block.textStart <= start && block.textEnd >= end ? &block : nullptr;
}

QVector<Anchor> SourcePane::anchorsForSpan(const QString &pageText, int page, int start, int end,
                                           const QByteArray &sha, const QString &path) const
{
    QVector<Anchor> anchors;
    if (sha == m_blockDocSha) {
        for (int index : m_blocksByPage.value(page)) {
            const SourceBlock &block = m_currentBlocks.at(index);
            if (block.recipe != QLatin1String("text")) continue;
            int s = qMax(start, block.textStart);
            int e = qMin(end, block.textEnd);
            while (s < e && pageText.at(s).isSpace()) ++s;
            while (e > s && pageText.at(e - 1).isSpace()) --e;
            if (e <= s) continue;
            Anchor anchor = AnchorResolver::make(pageText, page, s, e, sha, path);
            anchor.blockId = block.id;
            anchor.blockStart = quint32(s - block.textStart);
            anchor.blockEnd = quint32(e - block.textStart);
            anchors.append(anchor);
        }
    }
    if (anchors.isEmpty()) {
        anchors.append(AnchorResolver::make(pageText, page, start, end, sha, path));
    }
    return anchors;
}

void SourcePane::refreshLiquidMarks()
{
    QVector<LiquidView::Mark> marks;
    if (m_index < 0 || m_currentBlocks.isEmpty()) {
        m_liquidView->setMarks(marks);
        return;
    }
    const QColor color(255, 214, 64, 150); // the PDF view's highlighter yellow
    for (qsizetype i = 0; i < m_anchors.size(); ++i) {
        if (!m_referenced.value(i, false)) {
            continue;
        }
        const Anchor &anchor = m_anchors.at(i);
        if (documentIndexFor(anchor) != m_index) {
            continue;
        }
        if (anchor.sourceSha256 != m_blockDocSha) {
            // Source changed: place the exact text with the same resolver the
            // PDF view uses, then split the relocated span over active
            // blocks. Marking raw old offsets would paint the wrong words.
            const ResolveResult result = resolveLoaded(anchor, m_blockDocSha);
            if (result.status != AnchorStatus::Exact
                && result.status != AnchorStatus::Relocated) {
                continue;
            }
            for (int index : m_blocksByPage.value(result.anchor.page)) {
                const SourceBlock &block = m_currentBlocks.at(index);
                const int s = qMax(int(result.anchor.start), block.textStart);
                const int e = qMin(int(result.anchor.end), block.textEnd);
                if (e > s) {
                    marks.append({block.id, s - block.textStart, e - block.textStart, color});
                }
            }
            continue;
        }
        // 1. Its own active block.
        auto own = m_blockIndexById.constFind(anchor.blockId);
        if (own != m_blockIndexById.cend()) {
            const SourceBlock &block = m_currentBlocks.at(own.value());
            const int start = qBound(0, int(anchor.blockStart), int(block.text.size()));
            const int end = qBound(start, int(anchor.blockEnd), int(block.text.size()));
            // The block span counts only if it still holds the quote.
            if (block.recipe == QLatin1String("text") && end > start
                && QStringView(block.text).mid(start, end - start) == anchor.text) {
                marks.append({block.id, start, end, color});
                continue;
            }
        }
        // 2. Same bytes, no own block (pinned before blocks): an active block
        // that holds the page span is checked against the quote for free.
        bool placed = false;
        for (int index : m_blocksByPage.value(anchor.page)) {
            const SourceBlock &block = m_currentBlocks.at(index);
            if (block.recipe != QLatin1String("text") || int(anchor.start) < block.textStart
                || int(anchor.end) > block.textEnd) {
                continue;
            }
            const int s = int(anchor.start) - block.textStart;
            const int e = int(anchor.end) - block.textStart;
            if (e > s && QStringView(block.text).mid(s, e - s) == anchor.text) {
                marks.append({block.id, s, e, color});
                placed = true;
            }
            break;
        }
        if (placed) continue;
        // 3. Otherwise the resolver checks the quote against the page text,
        // then the span is split over whichever active blocks it covers.
        const ResolveResult result = resolveLoaded(anchor, m_blockDocSha);
        if (result.status != AnchorStatus::Exact && result.status != AnchorStatus::Relocated) {
            continue;
        }
        for (int index : m_blocksByPage.value(result.anchor.page)) {
            const SourceBlock &block = m_currentBlocks.at(index);
            const int s = qMax(int(result.anchor.start), block.textStart);
            const int e = qMin(int(result.anchor.end), block.textEnd);
            if (e > s) marks.append({block.id, s - block.textStart, e - block.textStart, color});
        }
    }
    m_liquidView->setMarks(marks);
}

void SourcePane::pinLiquidSelection()
{
    const QString path = m_paths.at(m_index);
    const QByteArray sha = shaFor(path);
    if (sha.isEmpty() || sha != m_blockDocSha) {
        return;
    }
    const auto spans = m_liquidView->selectionSpans();
    if (spans.isEmpty()) {
        return;
    }
    const bool isPdf = QFileInfo(path).suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0;
    QVector<Anchor> anchors;
    for (const LiquidView::SelectionSpan &span : spans) {
        // OCR text is derived, never an ordinary verified anchor.
        const SourceBlock *spanBlock = nullptr;
        const auto own = m_blockIndexById.constFind(span.blockId);
        if (own != m_blockIndexById.cend()) spanBlock = &m_currentBlocks.at(own.value());
        if (!spanBlock || spanBlock->recipe != QLatin1String("text")) continue;
        QString pageText;
        if (isPdf) {
            if (!m_pdfDocument || span.page < 0 || span.page >= m_pdfDocument->pageCount()) continue;
            pageText = nativePageTextFor(path, span.page);
        } else {
            pageText = loadedText();
        }
        Anchor anchor = AnchorResolver::make(pageText, span.page, span.pageStart, span.pageEnd,
                                             sha, path);
        // The block holds the same characters; refuse anything else.
        if (anchor.text != span.text || anchor.text.trimmed().isEmpty()) continue;
        anchor.blockId = span.blockId;
        anchor.blockStart = quint32(span.blockStart);
        anchor.blockEnd = quint32(span.blockEnd);
        anchors.append(anchor);
    }
    if (anchors.isEmpty()) {
        return;
    }
    m_statusLabel->show();
    m_statusLabel->setText(anchors.size() == 1
        ? tr("Pinned p.%1 [%2–%3] of %4 v%5")
              .arg(anchors.first().page + 1).arg(anchors.first().start).arg(anchors.first().end)
              .arg(QFileInfo(path).fileName()).arg(versionFor(path, sha))
        : tr("Pinned %1 paragraphs of %2").arg(anchors.size()).arg(QFileInfo(path).fileName()));
    m_liquidView->clearSelection();
    emit quotesPinned(anchors);
}


void SourcePane::refreshOcrSource(const QString &path)
{
    if (path.isEmpty() || m_index < 0 || m_index >= m_paths.size()
        || m_paths.at(m_index) != path) {
        return;
    }
    m_pageTexts.clear();
    if (m_blockPath == path && !m_blockDocSha.isEmpty()) {
        m_blockRequestedPath.clear();
        m_blockIndex->request(path, m_blockDocSha, true);
        if (m_liquidMode) m_liquidView->setPlaceholder(tr("Reflowing OCR text…"));
    } else {
        prefetchBlocksForCurrent();
    }
    if (!m_findQuery.isEmpty() && m_findHits.isEmpty()) {
        find(m_findQuery, 0);
    }
}

bool SourcePane::showSearchHit(const QString &path, int page, const QString &query,
                               int start, int end, bool ocrDerived)
{
    const int index = m_paths.indexOf(path);
    if (index < 0) return false;
    select(index);
    const bool isPdf = QFileInfo(path).suffix().compare(QStringLiteral("pdf"),
                                                       Qt::CaseInsensitive) == 0;
    const bool isImage = Ocr::isImagePath(path);
    if (start >= 0 && end > start) {
        return showParagraph(path, page, start, end, ocrDerived);
    }
    if (isImage) page = 0;
    auto findQuery = [](const QString &text, const QString &query, qsizetype *at,
                        qsizetype *length) {
        const QString trimmed = query.trimmed();
        if (trimmed.isEmpty() || text.isEmpty()) return false;
        qsizetype found = text.indexOf(trimmed, 0, Qt::CaseInsensitive);
        qsizetype matchedLength = trimmed.size();
        if (found < 0) {
            // FTS tokens split identifiers/punctuation differently from the
            // literal query (JAVA_HOME vs JAVA HOME, multi-word terms broken
            // by a line wrap). Highlight the longest query token that is
            // actually present on the page.
            static const QRegularExpression tokenPattern(QStringLiteral("[\\p{L}\\p{N}]+"));
            QStringList tokens;
            for (const QRegularExpressionMatch &m : tokenPattern.globalMatch(trimmed)) {
                const QString token = m.captured(0);
                if (token.size() >= 2 && !tokens.contains(token)) tokens.append(token);
            }
            std::stable_sort(tokens.begin(), tokens.end(), [](const QString &a, const QString &b) {
                return a.size() > b.size();
            });
            for (const QString &token : std::as_const(tokens)) {
                found = text.indexOf(token, 0, Qt::CaseInsensitive);
                if (found >= 0) {
                    matchedLength = token.size();
                    break;
                }
            }
            if (found < 0) {
                const QStringList words = trimmed.split(QRegularExpression(QStringLiteral("\\s+")),
                                                        Qt::SkipEmptyParts);
                for (const QString &word : words) {
                    if (word.size() < 2) continue;
                    found = text.indexOf(word, 0, Qt::CaseInsensitive);
                    if (found >= 0) {
                        matchedLength = word.size();
                        break;
                    }
                }
            }
        }
        if (found < 0) return false;
        if (at) *at = found;
        if (length) *length = matchedLength;
        return true;
    };
    if (isPdf) {
        qsizetype at = -1;
        qsizetype length = 0;
        const QString native = nativePageTextFor(path, page);
        if (findQuery(native, query, &at, &length)) {
            return showParagraph(path, page, int(at), int(at + length), false);
        }
        const QString ocr = ocrPageFor(path, page).text;
        if (findQuery(ocr, query, &at, &length)) {
            return showParagraph(path, page, int(at), int(at + length), true);
        }
    } else if (isImage) {
        qsizetype at = -1;
        qsizetype length = 0;
        if (findQuery(imageOcrText(path), query, &at, &length)) {
            return showParagraph(path, page, int(at), int(at + length), true);
        }
    } else {
        qsizetype at = -1;
        qsizetype length = 0;
        if (findQuery(loadedText(), query, &at, &length)) {
            return showParagraph(path, 0, int(at), int(at + length), false);
        }
    }
    // No exact term on this page (FTS prefix/snippet can differ): still take
    // the reader to the page.
    if (isPdf) jumpToPage(page);
    else if (isImage) {
        m_imageView->clearHighlights();
        m_pdfView->clearHighlight();
    }
    return true;
}

bool SourcePane::showParagraph(const QString &path, int page, int start, int end,
                               bool ocrDerived)
{
    const int index = m_paths.indexOf(path);
    if (index < 0) {
        return false;
    }
    select(index);

    if (m_liquidMode) {
        // Transient, selected (so Copy / Pin quote work), scrolled into view.
        QColor color = Theme::Violet;
        color.setAlpha(110);
        m_liquidTarget = {};
        m_liquidTarget.derived = ocrDerived;
        m_liquidTarget.page = page;
        m_liquidTarget.start = start;
        m_liquidTarget.end = end;
        m_liquidTarget.color = color;
        m_liquidTarget.transient = true;
        m_liquidTarget.select = true;
        m_paragraphHighlightActive = true;
        if (m_currentBlocks.isEmpty()) {
            requestBlocksForCurrent();
        } else {
            applyLiquidTarget(true);
        }
        m_stack->setCurrentWidget(m_liquidView);
        m_statusLabel->show();
        m_statusLabel->setText(tr("Found paragraph — p.%1. Pin quote to cite.").arg(page + 1));
        QPalette pal = m_statusLabel->palette();
        pal.setColor(QPalette::WindowText, Theme::TextDim);
        m_statusLabel->setPalette(pal);
        return true;
    }

    const int length = qMax(0, end - start);
    QColor color = Theme::Violet;
    color.setAlpha(110);
    const bool isPdf = QFileInfo(path).suffix().compare(QStringLiteral("pdf"),
                                                       Qt::CaseInsensitive) == 0;
    if (isPdf) {
        if (length <= 0) {
            return false;
        }
        if (ocrDerived) {
            if (!applyOcrHighlights(page, start, length, color, true)) return false;
            m_paragraphHighlightActive = true;
            if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
                const OcrPage ocr = ocrPageFor(path, page);
                const QVector<QRectF> boxes = ocr.boxesForRange(start, start + length);
                const QPointF location = boxes.isEmpty()
                    ? QPointF()
                    : boxes.first().topLeft() - QPointF(0, 40);
                navigator->jump(page, location);
            }
        } else {
            m_pdfView->setHighlight(page, start, length, color, true);
            m_paragraphHighlightActive = true;
            // Real selection, not just a painted overlay: after the jump the
            // quote can be copied or pinned from the PDF's context menu.
            m_pdfView->selectSpan(page, start, length);
            if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
                const auto selection = m_pdfView->selectionAt(page, start, length);
                const QPointF location = !selection || selection->boundingRectangle().isEmpty()
                    ? QPointF()
                    : selection->boundingRectangle().topLeft() - QPointF(0, 40);
                navigator->jump(page, location);
            }
        }
    } else if (Ocr::isImagePath(path)) {
        if (length > 0 && applyOcrHighlights(0, start, length, color, true)) {
            m_paragraphHighlightActive = true;
        }
    } else {
        // Text sources are not indexed semantically yet; keep the fallback
        // useful by selecting the same character span in the text view.
        QTextDocument *doc = textDocument();
        const int last = doc->characterCount() - 1;
        QTextCursor cursor(doc);
        cursor.setPosition(qMin(start, last));
        cursor.setPosition(qMin(end, last), QTextCursor::KeepAnchor);
        if (m_plainShown) {
            m_plainView->setTextCursor(cursor);
            m_plainView->ensureCursorVisible();
        } else {
            mTextView->setTextCursor(cursor);
            mTextView->ensureCursorVisible();
        }
    }

    m_statusLabel->show();
    m_statusLabel->setText(tr("Found paragraph — p.%1. Select it and Pin quote to cite.")
                               .arg(page + 1));
    QPalette pal = m_statusLabel->palette();
    pal.setColor(QPalette::WindowText, Theme::TextDim);
    m_statusLabel->setPalette(pal);
    return true;
}

SourceBlockRules::AnchorMigration SourcePane::migrateAnchorToActive(const Anchor &anchor) const
{
    if (m_currentBlocks.isEmpty() || m_blockDocSha != anchor.sourceSha256) {
        return {};
    }
    if (m_blockIndexById.contains(anchor.blockId)) {
        return {}; // already on an active block
    }
    return SourceBlockRules::migrateAnchorToBlocks(anchor, m_currentBlocks);
}

Anchor SourcePane::anchorForSpan(const QString &path, int page, int start, int end)
{
    const int index = m_paths.indexOf(path);
    if (index < 0) {
        return {};
    }
    if (index != m_index) {
        select(index);
    }
    const QByteArray sha = shaFor(path);
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (Ocr::isImagePath(path)) return {}; // images have no native character offsets
    QString pageText;
    if (suffix == QStringLiteral("pdf")) {
        if (!m_pdfDocument || page < 0 || page >= m_pdfDocument->pageCount()) {
            return {};
        }
        // Ordinary anchors use the native text layer; OCR text is derived.
        pageText = nativePageTextFor(path, page);
    } else {
        pageText = loadedText();
        page = 0;
    }
    if (pageText.isEmpty()) {
        return {};
    }
    Anchor anchor = AnchorResolver::make(pageText, page, start, end, sha, path);
    if (anchor.text.trimmed().isEmpty()) {
        return {};
    }
    if (sha == m_blockDocSha) {
        if (const SourceBlock *block = blockForSpan(page, start, end);
            block && block->recipe == QLatin1String("text")) {
            anchor.blockId = block->id;
            anchor.blockStart = quint32(start - block->textStart);
            anchor.blockEnd = quint32(end - block->textStart);
        }
    }
    return anchor;
}

void SourcePane::clearParagraphHighlight()
{
    if (!m_paragraphHighlightActive) {
        return;
    }
    m_paragraphHighlightActive = false;
    m_pdfView->clearSelection();
    m_pdfView->clearHighlight();
    if (m_imageView) m_imageView->clearHighlights();
    m_pdfQuote.clear();
    if (m_liquidView->hasTransientHighlight()) {
        m_liquidView->clearAnchorHighlight();
        m_liquidView->clearSelection();
    }
    if (m_liquidTarget.transient) m_liquidTarget = {};
    if (m_statusLabel->text().startsWith(tr("Found paragraph"))) {
        m_statusLabel->clear();
        m_statusLabel->hide();
    }
}

void SourcePane::clearTransientHighlightUnlessInside(QWidget *clicked)
{
    if (!m_paragraphHighlightActive) {
        return;
    }
    if (clicked == m_pdfView || (m_pdfView && clicked == m_pdfView->viewport())
        || clicked == m_liquidView || clicked == m_liquidView->viewport()) {
        return; // the view decides whether the click hit the span
    }
    clearParagraphHighlight();
}
