#include "liquidview.h"

#include "ocr.h"
#include "theme.h"

#include <QAction>
#include <QHelpEvent>
#include <QMenu>
#include <QPainter>
#include <QScrollBar>
#include <QTimer>
#include <QToolTip>

#include <algorithm>

// Formula layer of the Liquid view. Readings arrive per page from the
// background FormulaIndex (visible pages first); nothing here runs a model or
// touches a database. Per-paint work is one hash lookup per visible crop.

namespace {

// Crops that can hold formulas: the layout takes displayed formulas it cannot
// read for figures, and tables have them in cells.
bool isFormulaBlock(const SourceBlock &block)
{
    return block.recipe == QLatin1String("visual")
        && (block.kind == QLatin1String("formula") || block.kind == QLatin1String("figure")
            || block.kind == QLatin1String("table"));
}

QString wrapped(const FormulaRecord &record, const QString &latex)
{
    return record.kind == QLatin1String("inline") ? QStringLiteral("$") + latex + QStringLiteral("$")
                                                  : QStringLiteral("$$") + latex + QStringLiteral("$$");
}

} // namespace

void LiquidView::indexFormulaBlocks()
{
    m_formulaBlocksByPage.clear();
    m_blockFormulas.clear();
    m_formulaFlags.clear();
    m_proseByPage.clear();
    m_typesetBlocks.clear();
    m_inlines.clear();
    m_textHeights.clear();
    clearTypeset();
    for (int i = 0; i < m_blocks.size(); ++i) {
        if (isFormulaBlock(m_blocks.at(i))) m_formulaBlocksByPage[m_blocks.at(i).page].append(i);
        else if (SourceBlockRules::isTextRecipe(m_blocks.at(i).recipe)) m_proseByPage[m_blocks.at(i).page].append(i);
    }
    // The caller lays everything out afterwards.
    for (auto it = m_formulaPages.cbegin(); it != m_formulaPages.cend(); ++it) updateFormulaPage(it.key(), false);
}

FormulaStatus::Status LiquidView::formulaStatus(const FormulaRecord &record) const
{
    const int c = FormulaCorrectionStore::match(m_formulaCorrections, record.page, record.box);
    return FormulaStatus::of(record, c >= 0 ? &m_formulaCorrections.at(c) : nullptr);
}

QString LiquidView::formulaText(const FormulaRecord &record) const
{
    const int c = FormulaCorrectionStore::match(m_formulaCorrections, record.page, record.box);
    return FormulaStatus::text(record, c >= 0 ? &m_formulaCorrections.at(c) : nullptr);
}

void LiquidView::updateFormulaPage(int page, bool reflow)
{
    const QVector<FormulaRecord> records = m_formulaPages.value(page);
    for (const int index : m_formulaBlocksByPage.value(page)) {
        const QRectF box = m_blocks.at(index).box.adjusted(-2, -2, 2, 2);
        QVector<int> mine;
        int flags = 0;
        for (int r = 0; r < records.size(); ++r) {
            if (!box.contains(records.at(r).box.center())) continue;
            mine.append(r);
            if (formulaStatus(records.at(r)) == FormulaStatus::NeedsReview) ++flags;
        }
        if (mine.isEmpty()) m_blockFormulas.remove(index);
        else m_blockFormulas.insert(index, mine);
        if (flags) m_formulaFlags.insert(index, flags);
        else m_formulaFlags.remove(index);
        m_cropChars.remove(index); // text layer changes with the readings
        if (m_cropBlock == index) clearCropSelection();
    }
    updateTypesetPage(page, reflow);
}

void LiquidView::setFormulaPage(int page, const QVector<FormulaRecord> &records,
                                const FormulaPlacement &placement)
{
    m_formulaPages.insert(page, records);
    m_placements.insert(page, placement);
    updateFormulaPage(page, true);
    viewport()->update();
}

void LiquidView::setFormulaCorrections(const QVector<FormulaCorrection> &corrections)
{
    m_formulaCorrections = corrections;
    for (auto it = m_formulaPages.cbegin(); it != m_formulaPages.cend(); ++it) updateFormulaPage(it.key(), true);
    viewport()->update();
}

void LiquidView::clearFormulas()
{
    if (m_formulaPages.isEmpty() && m_formulaCorrections.isEmpty()) return;
    m_formulaPages.clear();
    m_formulaCorrections.clear();
    m_placements.clear();
    m_display.fill(QString());
    m_toDisplay.clear();
    m_toSource.clear();
    indexFormulaBlocks();
    m_width = -1; // text without its formulas: lay out again
    relayout();
    viewport()->update();
}

int LiquidView::formulaFlagCount() const
{
    int n = 0;
    for (const int flags : m_formulaFlags) n += flags;
    return n;
}

QVector<int> LiquidView::visiblePages() const
{
    QVector<int> pages;
    if (m_blocks.isEmpty() || m_tops.isEmpty()) return pages;
    const qreal scroll = verticalScrollBar()->value();
    const qreal h = viewport()->height();
    auto add = [&](qreal from, qreal to) {
        for (int i = indexAtY(qMax<qreal>(0, from)); i < m_blocks.size(); ++i) {
            if (m_tops.at(i) > to) break;
            const int page = m_blocks.at(i).page;
            if (!pages.contains(page)) pages.append(page);
        }
    };
    add(scroll, scroll + h);         // on screen, top to bottom
    add(scroll + h, scroll + 2 * h); // the next screen
    add(scroll - h, scroll);         // the previous one
    return pages;
}

void LiquidView::schedulePagesUpdate()
{
    // Throttled, not debounced: a long scroll still updates every 120 ms.
    if (m_pagesTimer && !m_pagesTimer->isActive()) m_pagesTimer->start();
}

void LiquidView::emitVisiblePages()
{
    const QVector<int> pages = visiblePages();
    if (pages == m_lastPages) return;
    m_lastPages = pages;
    emit visiblePagesChanged(pages);
}

bool LiquidView::formulaCropChars(int index, CropChars &out) const
{
    const auto formulas = m_blockFormulas.constFind(index);
    if (formulas == m_blockFormulas.cend()) return false;
    const SourceBlock &block = m_blocks.at(index);
    if (const Typeset *set = typeset(index)) {
        typesetChars(*set, block.box.topLeft(), out);
        return !out.boxes.isEmpty();
    }
    const QVector<FormulaRecord> &records = m_formulaPages[block.page];
    struct Item
    {
        QRectF box;
        QString text;
        bool formula = false;
    };
    QVector<Item> items;
    for (const int r : *formulas) {
        const FormulaRecord &record = records.at(r);
        const int c = FormulaCorrectionStore::match(m_formulaCorrections, block.page, record.box);
        const QString latex = FormulaStatus::text(record, c >= 0 ? &m_formulaCorrections.at(c) : nullptr);
        if (latex.isEmpty()) continue;
        items.append({record.box, wrapped(record, latex), true});
    }
    // Words of the crop outside every formula (prose, equation numbers).
    auto words = m_ocrWords.constFind(block.page);
    if (words == m_ocrWords.cend()) {
        QVector<QPair<QRectF, QString>> list;
        OcrPage page;
        if (block.docSha256.size() == 32
            && OcrCache::instance().page(block.docSha256, block.page, &page)) {
            list.reserve(page.words.size());
            for (const OcrWord &word : std::as_const(page.words)) list.append({word.box, word.text});
        }
        words = m_ocrWords.insert(block.page, list);
    }
    for (const auto &[box, text] : *words) {
        if (text.isEmpty() || !block.box.contains(box.center())) continue;
        bool covered = false;
        for (const Item &item : std::as_const(items)) {
            if (item.formula && item.box.adjusted(-1, -1, 1, 1).contains(box.center())) covered = true;
        }
        if (!covered) items.append({box, text, false});
    }
    // Reading order: rows by vertical overlap, left to right within a row.
    std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) {
        return a.box.center().y() < b.box.center().y();
    });
    QVector<QVector<Item>> rows;
    for (const Item &item : std::as_const(items)) {
        if (!rows.isEmpty()) {
            const QRectF &last = rows.last().first().box;
            const qreal overlap = qMin(last.bottom(), item.box.bottom()) - qMax(last.top(), item.box.top());
            if (overlap > 0.5 * qMin(last.height(), item.box.height())) {
                rows.last().append(item);
                continue;
            }
        }
        rows.append({item});
    }
    for (QVector<Item> &row : rows) {
        std::sort(row.begin(), row.end(), [](const Item &a, const Item &b) {
            return a.box.left() < b.box.left();
        });
        for (int k = 0; k < row.size(); ++k) {
            const Item &item = row.at(k);
            const char sep = out.boxes.isEmpty() ? 0 : (k == 0 ? '\n' : ' ');
            const QStringList chars = [&] {
                QStringList list;
                for (int i = 0; i < item.text.size(); ++i) {
                    if (item.text.at(i).isHighSurrogate() && i + 1 < item.text.size()) {
                        list << item.text.mid(i, 2);
                        ++i;
                    } else {
                        list << QString(item.text.at(i));
                    }
                }
                return list;
            }();
            const qreal step = item.box.width() / qMax<qsizetype>(1, chars.size());
            for (int c = 0; c < chars.size(); ++c) {
                out.sep.append(c == 0 ? sep : 0);
                out.boxes.append(QRectF(item.box.left() + c * step, item.box.top(), step,
                                        item.box.height()));
                out.chars.append(chars.at(c));
            }
        }
    }
    return !out.boxes.isEmpty();
}

QString LiquidView::cropText(int index) const
{
    const CropChars *chars = cropChars(index);
    if (!chars) return {};
    QString text;
    for (int k = 0; k < chars->chars.size(); ++k) {
        if (chars->sep.at(k)) text += QLatin1Char(chars->sep.at(k));
        text += chars->chars.at(k);
    }
    return text;
}

QRectF LiquidView::formulaBadge(int index, qreal top) const
{
    const QRectF area = visualArea(index, top);
    const qreal r = 8;
    return QRectF(area.right() + 6 - r, area.top() - 6 - r, 2 * r, 2 * r);
}

void LiquidView::paintFormulaBadge(QPainter *painter, int index, qreal top) const
{
    if (!m_formulaFlags.contains(index)) return;
    const QRectF badge = formulaBadge(index, top);
    painter->setPen(QPen(Theme::Surface, 1.5));
    painter->setBrush(Theme::Mark);
    painter->drawEllipse(badge);
    painter->setPen(QPen(QColor(0x2a, 0x22, 0x10), 1.6, Qt::SolidLine, Qt::RoundCap));
    // An exclamation mark: needs a look.
    const QPointF c = badge.center();
    painter->drawLine(c + QPointF(0, -4), c + QPointF(0, 1));
    painter->drawPoint(c + QPointF(0, 4));
}

int LiquidView::formulaAt(int index, const QPointF &viewPoint) const
{
    const auto formulas = m_blockFormulas.constFind(index);
    if (formulas == m_blockFormulas.cend()) return -1;
    const SourceBlock &block = m_blocks.at(index);
    const qreal top = textTop(index) - verticalScrollBar()->value();
    const QRectF area = visualArea(index, top);
    if (!area.contains(viewPoint)) return -1;
    const qreal scale = cropScale(index);
    const QPointF page = block.box.topLeft() + (viewPoint - area.topLeft()) / scale;
    if (const Typeset *set = typeset(index)) {
        int nearest = -1;
        qreal distance = 1e9;
        for (const Typeset::Item &item : set->items) {
            const qreal d = item.rect.contains(viewPoint - area.topLeft())
                ? -1 : QLineF(item.rect.center(), viewPoint - area.topLeft()).length();
            if (item.record >= 0 && d < distance) {
                distance = d;
                nearest = item.record;
            }
        }
        return nearest;
    }
    const QVector<FormulaRecord> &records = m_formulaPages[block.page];
    int best = -1;
    qreal bestDistance = 1e9;
    for (const int r : *formulas) {
        const QRectF box = records.at(r).box;
        if (box.contains(page)) return r;
        const qreal d = QLineF(box.center(), page).length();
        if (d < bestDistance) {
            bestDistance = d;
            best = r;
        }
    }
    return best;
}

void LiquidView::addFormulaActions(QMenu *menu, const QPoint &viewPoint, QAction **review,
                                   QAction **copyLatex, QAction **reviewAll, int *page,
                                   QRectF *box, QString *latex)
{
    *review = *copyLatex = *reviewAll = nullptr;
    int block = -1, offset = 0;
    if (positionAt(viewPoint, &block, &offset) && block >= 0) {
        int r = -1;
        if (isVisual(block)) r = formulaAt(block, viewPoint);
        else if (const Inline *item = inlineAt(block, offset)) r = item->record;
        if (r >= 0) {
            const FormulaRecord &record = m_formulaPages[m_blocks.at(block).page].at(r);
            const int c = FormulaCorrectionStore::match(m_formulaCorrections, record.page, record.box);
            *latex = FormulaStatus::text(record, c >= 0 ? &m_formulaCorrections.at(c) : nullptr);
            *page = record.page;
            *box = record.box;
            menu->addSeparator();
            *copyLatex = menu->addAction(tr("Copy formula as LaTeX"));
            *review = menu->addAction(tr("Review formula…"));
        }
    }
    if (!m_formulaPages.isEmpty()) {
        if (!*review) menu->addSeparator();
        const int flags = formulaFlagCount();
        *reviewAll = menu->addAction(flags > 0 ? tr("Review formulas (%1 need a look)…").arg(flags)
                                               : tr("Review formulas…"));
    }
}
