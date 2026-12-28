#include "sourcepane.h"

#include "formulaindex.h"
#include "formulareview.h"
#include "formulastore.h"
#include "liquidview.h"

#include <QStackedWidget>
#include <QTimer>
#include <QFileInfo>
#include <QMessageBox>

// Formula layer of the source pane: the Liquid view reports the pages in
// view, the FormulaIndex reads those pages' formulas first (then the rest of
// the source in the background) and hands back stored or fresh readings.
// Corrections are the user's data, with local history (kind "formulas").

void SourcePane::setFormulaIndex(FormulaIndex *index)
{
    if (m_formulaIndex == index) return;
    m_formulaIndex = index;
    if (!index) return;
    connect(index, &FormulaIndex::pageReady, this, &SourcePane::onFormulaPage);
    connect(index, &FormulaIndex::finished, this, [this](const QString &, const QByteArray &docSha) {
        if (docSha == m_formulaSha) relayoutFormulas(true);
    });
    connect(m_liquidView, &LiquidView::visiblePagesChanged, this, [this](const QVector<int> &pages) {
        if (m_formulaIndex && !m_formulaSha.isEmpty()) m_formulaIndex->setVisiblePages(m_formulaSha, pages);
    });
    connect(m_liquidView, &LiquidView::formulaReviewRequested, this, &SourcePane::openFormulaReview);
}

void SourcePane::startFormulas()
{
    if (!m_formulaIndex || m_blockDocSha.isEmpty()) return;
    QHash<int, QVector<QRectF>> blocks;
    // Pages with a text layer: those that show mathematics (a displayed
    // formula, a Greek letter, an operator), not every page of a novel.
    QHash<int, FormulaIndex::NativePage> nativePages;
    if (m_blockPath.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
        QSet<int> mathematical;
        for (const SourceBlock &block : std::as_const(m_currentBlocks)) {
            const bool formula = block.recipe == QLatin1String("visual") && block.kind == QLatin1String("formula");
            const bool signs = block.recipe == QLatin1String("text") && block.kind != QLatin1String("code")
                && std::any_of(block.text.cbegin(), block.text.cend(), [](QChar c) {
                       const char16_t u = c.unicode();
                       return (u >= 0x0391 && u <= 0x03F6) || (u >= 0x2200 && u <= 0x22FF);
                   });
            if (formula || signs) mathematical.insert(block.page);
        }
        for (const SourceBlock &block : std::as_const(m_currentBlocks)) {
            if (block.recipe != QLatin1String("text") || !mathematical.contains(block.page)) continue;
            blocks[block.page];
            FormulaIndex::NativePage &page = nativePages[block.page];
            if (block.kind == QLatin1String("code")) page.code.append(block.box);
            else page.prose.append({block.textStart, block.textEnd});
        }
    }
    for (const SourceBlock &block : std::as_const(m_currentBlocks)) {
        // Scanned pages: also look for formulas the layout missed.
        if (block.recipe == QLatin1String("ocr")) blocks[block.page];
        if (block.recipe == QLatin1String("visual") && block.kind == QLatin1String("formula")) {
            blocks[block.page].append(block.box);
        }
    }
    if (m_formulaSha == m_blockDocSha && blocks == m_formulaBlocks && nativePages == m_formulaNative) {
        m_formulaIndex->setVisiblePages(m_formulaSha, m_liquidView->visiblePages());
        return;
    }
    if (m_formulaSha != m_blockDocSha) {
        // A different source: readings and corrections start over.
        m_formulaRecords.clear();
        m_hiddenDisplays.clear();
        m_relaidPages.clear();
        m_liquidView->clearFormulas();
        closeFormulaReview();
    }
    m_formulaSha = m_blockDocSha;
    m_formulaBlocks = blocks;
    m_formulaNative = nativePages;
    if (blocks.isEmpty() || !FormulaIndex::modelsInstalled()) {
        m_formulaIndex->clearDocument();
        return;
    }
    if (!m_formulaFixStore) {
        m_formulaFixStore = std::make_unique<FormulaCorrectionStore>(FormulaCorrectionStore::defaultPath());
        QString error;
        if (!m_formulaFixStore->open(&error)) qWarning("formula corrections: %s", qPrintable(error));
    }
    if (!m_formulaFixes) {
        m_formulaFixes = new FormulaCorrections(m_formulaFixStore.get(), m_history, this);
        connect(m_formulaFixes, &FormulaCorrections::changed, this,
                [this](const QVector<FormulaCorrection> &corrections) {
            if (m_formulaFixes->docSha() == m_formulaSha) m_liquidView->setFormulaCorrections(corrections);
        });
    }
    if (m_formulaFixes->docSha() != m_formulaSha) m_formulaFixes->load(m_formulaSha);
    const QString path = (m_index >= 0 && m_index < m_paths.size()) ? m_paths.at(m_index) : QString();
    // The worker serves stored pages at once and reads the rest lazily.
    m_formulaIndex->setDocument(path, m_formulaSha, blocks, nativePages);
    m_formulaIndex->setVisiblePages(m_formulaSha, m_liquidView->visiblePages());
}

void SourcePane::onFormulaPage(const QByteArray &docSha, int page, const QVector<FormulaRecord> &records,
                               const FormulaPlacement &placement)
{
    if (docSha != m_formulaSha) return;
    m_formulaRecords.insert(page, records);
    m_liquidView->setFormulaPage(page, records, placement);
    if (m_formulaReview) m_formulaReview->updatePage(page, records);
    // An unfinished page is not stored yet, and the layout reads the store.
    if (placement.complete) noteHiddenDisplays(page, records);
}

void SourcePane::noteHiddenDisplays(int page, const QVector<FormulaRecord> &records)
{
    if (m_relaidPages.contains(page)) return;
    bool hidden = false;
    for (const FormulaRecord &record : records) {
        if (record.kind != QLatin1String("display")) continue;
        const QPointF center = record.box.center();
        bool shown = false;
        for (const SourceBlock &block : std::as_const(m_currentBlocks)) {
            if (block.page == page && block.recipe == QLatin1String("visual") && block.box.contains(center)) {
                shown = true;
                break;
            }
        }
        if (!shown) hidden = true;
    }
    if (!hidden) return;
    m_hiddenDisplays.insert(page);
    if (!m_relayoutTimer) {
        m_relayoutTimer = new QTimer(this);
        m_relayoutTimer->setSingleShot(true);
        m_relayoutTimer->setInterval(1500); // stored pages arrive in a burst
        connect(m_relayoutTimer, &QTimer::timeout, this, [this] { relayoutFormulas(false); });
    }
    if (!m_relayoutTimer->isActive()) m_relayoutTimer->start();
}

void SourcePane::relayoutFormulas(bool all)
{
    // While the source is still being read, only for a page in view; the rest
    // follow together at the end, so the text does not keep moving.
    if (m_hiddenDisplays.isEmpty() || m_formulaSha != m_blockDocSha || m_blockPath.isEmpty()) return;
    if (!all) {
        const QVector<int> visible = m_liquidView->visiblePages();
        if (std::none_of(visible.cbegin(), visible.cend(),
                         [this](int page) { return m_hiddenDisplays.contains(page); })) {
            return;
        }
    }
    m_relaidPages += m_hiddenDisplays;
    m_hiddenDisplays.clear();
    m_relayoutRequested = true;
    m_blockIndex->request(m_blockPath, m_blockDocSha, true);
}

void SourcePane::openFormulaReview(int page, const QRectF &box)
{
    if (!m_formulaFixes || m_formulaSha.isEmpty() || m_index < 0 || m_index >= m_paths.size()) return;
    if (!m_formulaReview) {
        // In the place of the reading view, not a window of its own.
        m_formulaReview = new FormulaReviewPanel(m_formulaFixes, m_paths.at(m_index), m_formulaRecords, m_stack);
        m_stack->addWidget(m_formulaReview);
        connect(m_formulaReview, &FormulaReviewPanel::closed, this, [this] {
            m_stack->setCurrentWidget(m_liquidView);
            m_liquidView->setFocus();
        });
        // Whatever else the pane shows next (another source, the PDF, a
        // search hit) ends the review; readings are saved one by one.
        connect(m_stack, &QStackedWidget::currentChanged, m_formulaReview, [this] {
            if (m_formulaReview && m_stack->currentWidget() != m_formulaReview) closeFormulaReview();
        });
    }
    m_formulaReview->focusFormula(page, box);
    m_stack->setCurrentWidget(m_formulaReview);
    m_formulaReview->setFocus();
}

void SourcePane::closeFormulaReview()
{
    FormulaReviewPanel *review = std::exchange(m_formulaReview, nullptr);
    if (!review) return;
    if (m_stack->currentWidget() == review) m_stack->setCurrentWidget(m_liquidView);
    m_stack->removeWidget(review);
    review->deleteLater();
}
