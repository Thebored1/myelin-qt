#include "liquidview.h"

#include "latexrender.h"
#include "pdfiumlib.h"
#include "theme.h"

#include <QApplication>
#include <QFile>
#include <QFontMetricsF>
#include <QMutexLocker>
#include <QPainter>
#include <QPdfDocument>
#include <QPointer>
#include <QScrollBar>
#include <QTextLayout>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>
#include <cmath>

// Formulas set as type. A crop whose readings are all trusted, and which holds
// nothing else than them and plain words, is drawn as mathematics in the
// reading font size instead of the scan. A trusted formula inside a sentence
// replaces its OCR characters on screen; a doubtful one is shown as the piece
// of the scan. Display only: blocks, offsets, marks and anchors keep the
// source's text.
//
// Drawing a formula (~0.3 ms) happens once per text size: sizes are kept for
// layout, pictures in a bounded cache.

namespace {

constexpr qreal kMathScale = 1.12;        // XITS is smaller than the reading face
constexpr qreal kPageScale = 1.6;         // page points -> pixels at zoom 1, as crops
constexpr qreal kColumnGap = 9;           // page points; wider than a word space
constexpr int kInkCacheKb = 24 * 1024;
constexpr qreal kSmallest = 0.6;          // narrower than this, show the scan

} // namespace

qreal LiquidView::readingPixels(const QString &kind) const
{
    return fontFor(kind).pointSizeF() * logicalDpiY() / 72.0;
}

LiquidView::MathSize LiquidView::mathSize(const QString &latex, qreal pixels, bool display) const
{
    const qreal dpr = devicePixelRatioF();
    const int size = qRound(pixels * dpr * 4); // quarter pixels
    const QString key = latex + QChar(0x1F) + QString::number(size) + (display ? QLatin1Char('d') : QLatin1Char('t'));
    const auto known = m_mathSizes.constFind(key);
    if (known != m_mathSizes.cend()) return known.value();
    MathSize out;
    const LatexRender::Result r = LatexRender::render(latex, size / 4.0, Theme::Text, Qt::transparent, display);
    if (r.error.isEmpty() && !r.image.isNull()) {
        out.size = QSizeF(r.image.width() / dpr, r.image.height() / dpr);
        out.baseline = r.baseline / dpr;
        keepMath(key, r.image);
    }
    m_mathSizes.insert(key, out);
    return out;
}

void LiquidView::keepMath(const QString &key, QImage image) const
{
    image.setDevicePixelRatio(devicePixelRatioF());
    if (m_mathImages.maxCost() != kInkCacheKb) m_mathImages.setMaxCost(kInkCacheKb);
    m_mathImages.insert(key, new QImage(image), std::max(1, int(image.sizeInBytes() / 1024)));
}

void LiquidView::drawMath(QPainter *painter, const QPointF &at, const QString &latex, qreal pixels,
                          bool display) const
{
    const qreal dpr = devicePixelRatioF();
    const int size = qRound(pixels * dpr * 4);
    const QString key = latex + QChar(0x1F) + QString::number(size) + (display ? QLatin1Char('d') : QLatin1Char('t'));
    if (!m_mathImages.contains(key)) {
        const LatexRender::Result r = LatexRender::render(latex, size / 4.0, Theme::Text, Qt::transparent, display);
        if (r.image.isNull()) return;
        keepMath(key, r.image);
    }
    // Whole device pixels: the glyphs are already antialiased.
    const QPointF snapped(std::round(at.x() * dpr) / dpr, std::round(at.y() * dpr) / dpr);
    if (const QImage *image = m_mathImages.object(key)) painter->drawImage(snapped, *image);
}

// ------------------------------------------------------------ whole crops

bool LiquidView::shownAsText(int page, int start, int end) const
{
    for (const int index : m_proseByPage.value(page)) {
        const SourceBlock &block = m_blocks.at(index);
        if (start >= block.textStart && end <= block.textEnd) return true;
    }
    return false;
}

QVector<int> LiquidView::cropFormulas(int index) const
{
    const int page = m_blocks.at(index).page;
    QVector<int> mine = m_blockFormulas.value(index);
    const auto placement = m_placements.constFind(page);
    if (placement == m_placements.cend()) return mine;
    for (const FormulaPlacement::Span &span : placement->spans) {
        if (mine.contains(span.record) && shownAsText(page, span.start, span.end)) mine.removeOne(span.record);
    }
    return mine;
}

QVector<FormulaPlacement::Word> LiquidView::cropWords(int index) const
{
    QVector<FormulaPlacement::Word> out;
    const SourceBlock &block = m_blocks.at(index);
    const auto placement = m_placements.constFind(block.page);
    if (placement == m_placements.cend()) return out;
    for (const FormulaPlacement::Word &word : placement->words) {
        if (!block.box.contains(word.box.center())) continue;
        if (word.start >= 0 && shownAsText(block.page, word.start, word.start + int(word.text.size()))) continue;
        out.append(word);
    }
    return out;
}

bool LiquidView::canTypeset(int index) const
{
    const SourceBlock &block = m_blocks.at(index);
    if (block.recipe != QLatin1String("visual")
        || (block.kind != QLatin1String("formula") && block.kind != QLatin1String("figure"))) {
        return false;
    }
    const QVector<int> mine = cropFormulas(index);
    const auto placement = m_placements.constFind(block.page);
    if (mine.isEmpty() || placement == m_placements.cend()) return false;
    const QVector<FormulaRecord> &records = m_formulaPages[block.page];
    for (const int r : mine) {
        const FormulaStatus::Status status = formulaStatus(records.at(r));
        if (status != FormulaStatus::Trusted && status != FormulaStatus::Corrected) return false;
    }
    for (const QRectF &stray : placement->strays) {
        if (block.box.contains(stray.center()) || block.box.intersected(stray).width() > 6) return false;
    }
    const QVector<FormulaPlacement::Word> words = cropWords(index);
    return std::all_of(words.cbegin(), words.cend(), FormulaPlace::plainWord);
}

const LiquidView::Typeset *LiquidView::typeset(int index) const
{
    if (!m_typesetBlocks.contains(index)) return nullptr;
    const auto known = m_typesets.constFind(index);
    if (known != m_typesets.cend()) return known->items.isEmpty() ? nullptr : &known.value();
    Typeset &out = m_typesets[index]; // no items = stays a crop
    const SourceBlock &block = m_blocks.at(index);
    const QVector<FormulaRecord> &records = m_formulaPages[block.page];
    QVector<Typeset::Item> items;
    for (const int r : cropFormulas(index)) {
        Typeset::Item item;
        item.record = r;
        item.source = records.at(r).box;
        item.text = formulaText(records.at(r));
        item.display = records.at(r).kind != QLatin1String("inline");
        if (item.text.isEmpty()) return nullptr;
        items.append(item);
    }
    for (const FormulaPlacement::Word &word : cropWords(index)) {
        Typeset::Item item;
        item.source = word.box;
        item.text = word.text;
        items.append(item);
    }
    // Lines of the crop, left to right.
    std::stable_sort(items.begin(), items.end(), [](const Typeset::Item &a, const Typeset::Item &b) {
        return a.source.center().y() < b.source.center().y();
    });
    QVector<QVector<int>> rows;
    for (int i = 0; i < items.size(); ++i) {
        // Scans lean: compared with the nearest item of the line, not its first.
        bool joined = false;
        if (!rows.isEmpty()) {
            const QRectF &box = items.at(i).source;
            QRectF line;
            qreal nearest = 1e9;
            for (const int k : rows.last()) {
                const QRectF &other = items.at(k).source;
                const qreal gap = std::max({0.0, other.left() - box.right(), box.left() - other.right()});
                if (gap < nearest) {
                    nearest = gap;
                    line = other;
                }
            }
            const qreal shared = std::min(line.bottom(), box.bottom()) - std::max(line.top(), box.top());
            joined = shared > 0.5 * std::min(line.height(), box.height());
        }
        if (joined) rows.last().append(i);
        else rows.append(QVector<int>{i});
    }
    for (QVector<int> &row : rows) {
        std::sort(row.begin(), row.end(), [&](int a, int b) {
            return items.at(a).source.left() < items.at(b).source.left();
        });
    }
    const QFont words = fontFor(QStringLiteral("paragraph"));
    const QFontMetricsF fm(words);
    const qreal em = readingPixels(QStringLiteral("paragraph"));
    const qreal space = fm.horizontalAdvance(QLatin1Char(' '));
    const qreal room = std::max<qreal>(120, viewport()->width() - 24);
    // The printed gaps first; if that is too wide, tighter ones, then smaller type.
    auto arrange = [&](qreal pixels, qreal gaps) {
        qreal y = 0, right = 0;
        qreal left = 1e9;
        for (const Typeset::Item &item : std::as_const(items)) left = std::min(left, item.source.left());
        for (const QVector<int> &row : std::as_const(rows)) {
            qreal ascent = 0, descent = 0, x = 0;
            qreal printed = -1; // right edge of the item before, on the page
            for (const int i : row) {
                Typeset::Item &item = items[i];
                QSizeF size(fm.horizontalAdvance(item.text), fm.ascent() + fm.descent());
                qreal baseline = fm.ascent();
                if (item.record >= 0) {
                    const MathSize math = mathSize(item.text, pixels, item.display);
                    if (math.size.isEmpty()) return QSizeF();
                    size = math.size;
                    baseline = math.baseline;
                }
                const qreal wanted = (item.source.left() - left) * kPageScale * m_zoom * gaps;
                // Printed columns stay columns; between words, a space.
                const bool column = printed < 0 || item.source.left() - printed > kColumnGap;
                if (printed >= 0) x += (column ? 0.7 * em : item.record < 0 ? space : 1.3 * space);
                if (column) x = std::max(x, wanted);
                printed = item.source.right();
                item.rect = QRectF(QPointF(x, baseline), size); // y: baseline for now
                x += size.width();
                right = std::max(right, item.rect.right());
                ascent = std::max(ascent, baseline);
                descent = std::max(descent, size.height() - baseline);
            }
            for (const int i : row) items[i].rect.moveTop(y + ascent - items.at(i).rect.top());
            y += ascent + descent + 0.45 * em;
        }
        return QSizeF(right, y - 0.45 * em);
    };
    qreal pixels = em * kMathScale;
    QSizeF size;
    for (const qreal gaps : {1.0, 0.5, 0.0}) {
        size = arrange(pixels, gaps);
        if (size.isEmpty() || size.width() <= room) break;
    }
    if (size.width() > room) {
        const qreal factor = std::max(kSmallest, room / size.width() * 0.98);
        pixels *= factor;
        size = arrange(pixels, 0);
    }
    if (size.isEmpty() || size.width() > room) return nullptr;
    out.items = items;
    out.size = size;
    out.pixels = pixels;
    return &out;
}

void LiquidView::drawTypeset(QPainter *painter, const Typeset &set, const QPointF &origin) const
{
    painter->setPen(Theme::Text);
    const QFont words = fontFor(QStringLiteral("paragraph"));
    const qreal ascent = QFontMetricsF(words).ascent();
    for (const Typeset::Item &item : set.items) {
        if (item.record >= 0) {
            drawMath(painter, origin + item.rect.topLeft(), item.text, set.pixels, item.display);
        } else {
            painter->setFont(words);
            painter->drawText(origin + item.rect.topLeft() + QPointF(0, ascent), item.text);
        }
    }
}

void LiquidView::typesetChars(const Typeset &set, const QPointF &origin, CropChars &out) const
{
    qreal line = -1;
    for (const Typeset::Item &item : set.items) {
        const bool sameRow = !out.boxes.isEmpty() && item.rect.top() < line;
        const char sep = out.boxes.isEmpty() ? 0 : sameRow ? ' ' : '\n';
        line = std::max(sameRow ? line : 0, item.rect.bottom());
        const QRectF rect = item.rect.translated(origin);
        if (item.record >= 0) {
            // One unit: half a formula is not LaTeX.
            const QString mark = item.display ? QStringLiteral("$$") : QStringLiteral("$");
            out.sep.append(sep);
            out.boxes.append(rect);
            out.chars.append(mark + item.text + mark);
            continue;
        }
        const qreal step = rect.width() / item.text.size();
        for (int c = 0; c < item.text.size(); ++c) {
            out.sep.append(c == 0 ? sep : 0);
            out.boxes.append(QRectF(rect.left() + c * step, rect.top(), step, rect.height()));
            out.chars.append(QString(item.text.at(c)));
        }
    }
}

// ------------------------------------------------------ inside sentences

QVector<LiquidView::Inline> LiquidView::inlinesFor(int index) const
{
    QVector<Inline> out;
    const SourceBlock &block = m_blocks.at(index);
    const auto placement = m_placements.constFind(block.page);
    if (!SourceBlockRules::isTextRecipe(block.recipe) || block.kind == QLatin1String("code")
        || placement == m_placements.cend()) {
        return out;
    }
    const QVector<FormulaRecord> &records = m_formulaPages[block.page];
    for (const FormulaPlacement::Span &span : placement->spans) {
        if (span.start < block.textStart || span.end > block.textEnd || span.record >= records.size()) continue;
        if (span.start == block.textEnd && span.start != span.end) continue;
        const FormulaRecord &record = records.at(span.record);
        const FormulaStatus::Status status = formulaStatus(record);
        if (status == FormulaStatus::Pending) continue;
        Inline item;
        item.start = span.start - block.textStart;
        item.end = span.end - block.textStart;
        item.record = span.record;
        item.box = record.box;
        item.latex = formulaText(record);
        item.doubtful = status == FormulaStatus::NeedsReview;
        if (item.latex.isEmpty()) continue;
        // The sentence's own punctuation after it is not doubled.
        // A text layer often has a space before it ("Zi , and").
        int next = item.end;
        while (next < block.text.size() && next < item.end + 3 && block.text.at(next).isSpace()) ++next;
        if (next < block.text.size() && item.end > item.start && !item.doubtful
            && QStringLiteral(".,;:").contains(block.text.at(next))) {
            const QChar mark = block.text.at(next);
            const bool ellipsis = mark == QLatin1Char('.') && next + 1 < block.text.size()
                && (block.text.at(next + 1) == mark || block.text.at(next + 1) == QLatin1Char(' '))
                && block.text.mid(next, 4).count(mark) > 1;
            if (!ellipsis) {
                item.end = next;
                if (item.latex.size() > 1 && item.latex.endsWith(mark)) item.latex.chop(1);
            }
        }
        out.append(item);
    }
    return out;
}

const LiquidView::Inline *LiquidView::inlineAt(int index, int offset) const
{
    const auto it = m_inlines.constFind(index);
    if (it == m_inlines.cend()) return nullptr;
    for (const Inline &item : it.value()) {
        if (offset >= item.start && offset < std::max(item.end, item.start + 1)) return &item;
    }
    return nullptr;
}

// The size of each formula of a block, and the text formats that make room
// for it: one hidden letter, spaced out to the formula's width.
QList<QTextLayout::FormatRange> LiquidView::inlineFormats(int index, const QFont &font) const
{
    QList<QTextLayout::FormatRange> formats;
    const auto it = m_inlines.find(index);
    if (it == m_inlines.end()) return formats;
    const QFontMetricsF fm(font);
    const qreal letter = fm.horizontalAdvance(QLatin1Char('x'));
    const qreal width = columnWidth();
    const qreal pixels = readingPixels(m_blocks.at(index).kind) * kMathScale;
    for (Inline &item : it.value()) {
        item.pixels = pixels;
        MathSize math;
        if (!item.doubtful) {
            math = mathSize(item.latex, pixels, false);
            if (math.size.width() > width) {
                item.pixels = pixels * std::max(0.3, width / math.size.width() * 0.98);
                math = mathSize(item.latex, item.pixels, false);
            }
            if (math.size.isEmpty()) item.doubtful = true; // cannot be drawn: the scan
        }
        if (item.doubtful) {
            const qreal scale = std::min(1.5 * m_zoom, width / std::max<qreal>(1, item.box.width() + 2));
            math.size = QSizeF((item.box.width() + 2) * scale, (item.box.height() + 2) * scale);
            math.baseline = math.size.height() / 2 + 0.3 * pixels;
        }
        item.size = math.size;
        item.baseline = math.baseline;
        QTextLayout::FormatRange range;
        range.start = item.shown;
        range.length = 1;
        range.format.setFont(font);
        range.format.setFontLetterSpacingType(QFont::AbsoluteSpacing);
        range.format.setFontLetterSpacing(item.size.width() + 1 - letter);
        range.format.setForeground(Qt::transparent);
        formats.append(range);
    }
    return formats;
}

void LiquidView::drawInlines(QPainter *painter, int index, QTextLayout *l, const QPointF &at)
{
    const auto it = m_inlines.constFind(index);
    if (it == m_inlines.cend()) return;
    for (const Inline &item : it.value()) {
        const QTextLine line = l->lineForTextPosition(item.shown);
        if (!line.isValid()) continue;
        const qreal x = at.x() + line.cursorToX(item.shown);
        const qreal y = at.y() + line.y() + line.ascent() - item.baseline;
        if (y > viewport()->height() || y + item.size.height() < 0) continue;
        if (!item.doubtful) {
            drawMath(painter, QPointF(x, y), item.latex, item.pixels, false);
            continue;
        }
        painter->setPen(Qt::NoPen);
        painter->setBrush(Qt::white);
        painter->drawRoundedRect(QRectF(QPointF(x, y), item.size), 2, 2);
        const QPair<int, int> key(m_blocks.at(index).page, item.record);
        const auto piece = m_inlineCrops.constFind(key);
        if (piece != m_inlineCrops.cend()) {
            if (!piece->isNull()) painter->drawImage(QRectF(QPointF(x, y), item.size), *piece);
            continue;
        }
        m_inlineCrops.insert(key, QImage()); // asked for
        const QRectF box = item.box.adjusted(-1, -1, 1, 1);
        const qreal scale = item.size.width() / box.width() * devicePixelRatioF();
        const quint64 generation = m_inlineCropGeneration;
        renderRegion(m_blocks.at(index).page, box, scale, [this, key, generation](const QImage &image) {
            if (generation != m_inlineCropGeneration) return;
            m_inlineCrops.insert(key, image);
            viewport()->update();
        });
    }
}

// What a reader copies from [from, to) of the shown text: LaTeX for formulas.
QString LiquidView::shownText(int index, int from, int to) const
{
    const QString &shown = display(index);
    const auto it = m_inlines.constFind(index);
    if (it == m_inlines.cend()) return shown.mid(from, to - from);
    QString out;
    for (const Inline &item : it.value()) {
        if (item.shown < from || item.shown >= to) continue;
        out += QStringView(shown).mid(from, item.shown - from);
        out += QLatin1Char('$') + item.latex + QLatin1Char('$');
        from = item.shown + 1;
    }
    out += QStringView(shown).mid(from, std::max(0, to - from));
    return out;
}

// ---------------------------------------------------------- page updates

// Fresh readings of a page: which crops are now type and which sentences hold
// formulas. Only blocks that change are laid out again, with the reading
// position held.
void LiquidView::updateTypesetPage(int page, bool reflow)
{
    QVector<int> changed;
    QHash<int, QVector<Inline>> fresh;
    for (const int index : m_formulaBlocksByPage.value(page)) {
        const bool now = canTypeset(index);
        const bool was = m_typesetBlocks.contains(index);
        if (!now && !was) continue;
        if (now && was) {
            // Same formulas, same setting: nothing moves.
            const auto set = m_typesets.constFind(index);
            if (set != m_typesets.cend() && !set->items.isEmpty()) {
                const QVector<FormulaRecord> &records = m_formulaPages[page];
                const QVector<int> mine = cropFormulas(index);
                int formulas = 0;
                bool same = true;
                for (const Typeset::Item &item : set->items) {
                    if (item.record < 0) continue;
                    ++formulas;
                    same = same && mine.contains(item.record) && records.at(item.record).box == item.source
                        && formulaText(records.at(item.record)) == item.text;
                }
                if (same && formulas == mine.size()) continue;
            }
        }
        changed.append(index);
    }
    for (const int index : m_proseByPage.value(page)) {
        const QVector<Inline> items = inlinesFor(index);
        const auto old = m_inlines.constFind(index);
        const bool same = old == m_inlines.cend()
            ? items.isEmpty()
            : items.size() == old->size() && std::equal(items.cbegin(), items.cend(), old->cbegin(),
                  [](const Inline &a, const Inline &b) {
                      return a.start == b.start && a.end == b.end && a.record == b.record
                          && a.latex == b.latex && a.box == b.box;
                  });
        if (same) continue;
        fresh.insert(index, items);
        changed.append(index);
    }
    if (changed.isEmpty()) return;
    reflow = reflow && m_exact.size() == m_blocks.size() && m_tops.size() == m_blocks.size() + 1;
    if (reflow && m_hold.block < 0) captureHold(); // before the text changes
    for (const int index : std::as_const(changed)) {
        if (isVisual(index)) {
            m_typesets.remove(index);
            m_cropChars.remove(index);
            if (canTypeset(index)) m_typesetBlocks.insert(index);
            else m_typesetBlocks.remove(index);
        } else {
            if (fresh.value(index).isEmpty()) m_inlines.remove(index);
            else m_inlines.insert(index, fresh.value(index));
            m_display[index] = QString();
            m_toDisplay.remove(index);
            m_toSource.remove(index);
            delete m_layouts.take(index);
        }
        if (reflow) m_exact[index] = 0; // the old height stands in until measured
    }
    if (!reflow) return;
    const int first = indexAtY(verticalScrollBar()->value());
    const int last = indexAtY(verticalScrollBar()->value() + 2 * viewport()->height());
    const bool inView = std::any_of(changed.cbegin(), changed.cend(),
                                    [&](int i) { return i >= first && i <= last; });
    if (inView) makeVisibleExact();
    m_refineCursor = 0;
    if (!m_refineTimer->isActive()) m_refineTimer->start();
}

void LiquidView::clearTypeset()
{
    m_typesets.clear();
    m_inlineCrops.clear();
    ++m_inlineCropGeneration;
}

// Renders a page region off the GUI thread; `done` runs on it, if the view
// still exists. One worker: pdfium is serialised by its mutex anyway.
void LiquidView::renderRegion(int page, const QRectF &box, qreal scale,
                              const std::function<void(const QImage &)> &done)
{
    if (!m_pdf && !m_image.isNull()) {
        const QImage piece = m_image.copy(box.toAlignedRect());
        if (!piece.isNull()) {
            done(piece.scaled(piece.size() * scale, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        }
        return;
    }
    if (!m_pdf || !m_pdfiumDoc || m_sourcePath.isEmpty()) return;
    static QThreadPool *pool = [] {
        auto *p = new QThreadPool;
        p->setMaxThreadCount(1);
        return p;
    }();
    const std::shared_ptr<PdfiumDoc> doc = m_pdfiumDoc;
    const QPointer<LiquidView> guard(this);
    pool->start([doc, guard, page, box, scale, done] {
        QImage image;
        {
            QMutexLocker lock(&Pdfium::mutex());
            const Pdfium::Api *pdf = Pdfium::api();
            if (!pdf || doc->closed) return;
            if (!doc->document) {
                doc->document = pdf->LoadDocument(QFile::encodeName(doc->path).constData(), nullptr);
            }
            if (!doc->document) return;
            image = Pdfium::renderRegion(static_cast<FPDF_DOCUMENT>(doc->document), page, box, scale);
        }
        QMetaObject::invokeMethod(qApp, [guard, done, image] {
            if (guard) done(image);
        }, Qt::QueuedConnection);
    });
}
