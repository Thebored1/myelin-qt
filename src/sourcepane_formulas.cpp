#include "sourcepane.h"

#include "formulaindex.h"
#include "formulareview.h"
#include "formulastore.h"
#include "liquidview.h"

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
    for (const SourceBlock &block : std::as_const(m_currentBlocks)) {
        // Scanned pages: also look for formulas the layout missed.
        if (block.recipe == QLatin1String("ocr")) blocks[block.page];
        if (block.recipe == QLatin1String("visual") && block.kind == QLatin1String("formula")) {
            blocks[block.page].append(block.box);
        }
    }
    if (m_formulaSha == m_blockDocSha && blocks == m_formulaBlocks) {
        m_formulaIndex->setVisiblePages(m_formulaSha, m_liquidView->visiblePages());
        return;
    }
    if (m_formulaSha != m_blockDocSha) {
        // A different source: readings and corrections start over.
        m_formulaRecords.clear();
        m_hiddenDisplays.clear();
        m_relaidPages.clear();
        m_liquidView->clearFormulas();
        if (m_formulaReview) m_formulaReview->close();
    }
    m_formulaSha = m_blockDocSha;
    m_formulaBlocks = blocks;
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
    m_formulaIndex->setDocument(path, m_formulaSha, blocks);
    m_formulaIndex->setVisiblePages(m_formulaSha, m_liquidView->visiblePages());
}

void SourcePane::onFormulaPage(const QByteArray &docSha, int page, const QVector<FormulaRecord> &records)
{
    if (docSha != m_formulaSha) return;
    m_formulaRecords.insert(page, records);
    m_liquidView->setFormulaPage(page, records);
    if (m_formulaReview) m_formulaReview->updatePage(page, records);
    noteHiddenDisplays(page, records);
}

void SourcePane::noteHiddenDisplays(int page, const QVector<FormulaRecord> &records)
{
    if (m_relaidPages.contains(page)) return;
    // A partial page is not stored yet, and the layout reads the store.
    if (std::any_of(records.cbegin(), records.cend(), [](const FormulaRecord &r) { return r.partial; })) return;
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
        m_formulaReview = new FormulaReviewDialog(m_formulaFixes, m_paths.at(m_index), m_formulaRecords,
                                                  window());
        m_formulaReview->setAttribute(Qt::WA_DeleteOnClose);
        connect(m_formulaReview, &QObject::destroyed, this, [this] { m_formulaReview = nullptr; });
    }
    m_formulaReview->focusFormula(page, box);
    m_formulaReview->show();
    m_formulaReview->raise();
    m_formulaReview->activateWindow();
}
