#include "formulaplace.h"

#include <QPainter>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace {

qreal overlap(qreal a0, qreal a1, qreal b0, qreal b1)
{
    return std::max<qreal>(0, std::min(a1, b1) - std::max(a0, b0));
}

// Share of `word` on the formula's line and inside its width.
bool sameLine(const QRectF &word, const QRectF &formula)
{
    const qreal shared = overlap(word.top(), word.bottom(), formula.top(), formula.bottom());
    return shared >= 0.5 * std::min(word.height(), formula.height());
}

bool joins(QChar c) { return c.isLetterOrNumber(); }

// The detector sometimes takes a quoted word for a formula, or the "if" before
// one into it. Such a reading is words, set worse than the OCR text.
bool readsWords(const QString &latex, QStringView text)
{
    static const QRegularExpression quoted(QStringLiteral("[`\"\\x{201C}\\x{201D}]|''"));
    if (latex.contains(quoted)) return true;
    static const QRegularExpression first(QStringLiteral("^\\W*([A-Za-z][a-z]+)\\b"));
    static const QSet<QString> common{
        QStringLiteral("and"), QStringLiteral("are"), QStringLiteral("as"), QStringLiteral("at"),
        QStringLiteral("but"), QStringLiteral("by"), QStringLiteral("for"), QStringLiteral("from"),
        QStringLiteral("has"), QStringLiteral("if"), QStringLiteral("in"), QStringLiteral("is"),
        QStringLiteral("let"), QStringLiteral("of"), QStringLiteral("on"), QStringLiteral("or"),
        QStringLiteral("since"), QStringLiteral("so"), QStringLiteral("that"), QStringLiteral("the"),
        QStringLiteral("then"), QStringLiteral("to"), QStringLiteral("we"), QStringLiteral("when"),
        QStringLiteral("where"), QStringLiteral("with")};
    const QRegularExpressionMatch word = first.match(text.toString());
    if (!word.hasMatch() || !common.contains(word.captured(1).toLower())) return false;
    QString letters = latex;
    letters.remove(QRegularExpression(QStringLiteral("\\\\[A-Za-z]+|[^A-Za-z]")));
    return letters.startsWith(word.captured(1), Qt::CaseInsensitive);
}

} // namespace

namespace FormulaPlace {

QVector<QRectF> strayInk(const QImage &input, qreal scale, qreal lineCap,
                         const QVector<FormulaRecord> &records, const OcrPage &text)
{
    if (input.isNull() || scale <= 0 || lineCap <= 0) return {};
    const qreal unit = lineCap / 12.0; // one point, in page units
    QImage gray = input.convertToFormat(QImage::Format_Grayscale8);
    gray.detach();
    gray.setDevicePixelRatio(1);
    {
        QPainter painter(&gray);
        auto cover = [&](const QRectF &box, qreal grow) {
            const QRectF b = box.adjusted(-grow, -grow, grow, grow);
            painter.fillRect(QRectF(b.topLeft() * scale, b.size() * scale).toAlignedRect(), Qt::white);
        };
        for (const FormulaRecord &r : records) cover(r.box, 1.5 * unit);
        for (const OcrWord &w : text.words) cover(w.box, 0.8 * unit);
    }
    // Ink per one-point cell, then cells joined into marks.
    const int cell = std::max(1, int(std::lround(scale * unit)));
    const int cols = (gray.width() + cell - 1) / cell;
    const int rows = (gray.height() + cell - 1) / cell;
    QVector<int> ink(cols * rows, 0);
    for (int y = 0; y < gray.height(); ++y) {
        const uchar *row = gray.constScanLine(y);
        int *line = ink.data() + (y / cell) * cols;
        for (int x = 0; x < gray.width(); ++x) {
            if (row[x] < 128) ++line[x / cell];
        }
    }
    const int enough = int(1.2 * cell * cell); // more than a full stop
    QVector<QRectF> strays;
    QVector<int> stack;
    for (int start = 0; start < ink.size(); ++start) {
        if (ink.at(start) <= 0) continue;
        int total = 0, x0 = cols, x1 = -1, y0 = rows, y1 = -1;
        stack = {start};
        total += ink.at(start);
        ink[start] = 0;
        while (!stack.isEmpty()) {
            const int at = stack.takeLast();
            const int cx = at % cols, cy = at / cols;
            x0 = std::min(x0, cx);
            x1 = std::max(x1, cx);
            y0 = std::min(y0, cy);
            y1 = std::max(y1, cy);
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    const int nx = cx + dx, ny = cy + dy;
                    if (nx < 0 || ny < 0 || nx >= cols || ny >= rows) continue;
                    int &there = ink[ny * cols + nx];
                    if (there <= 0) continue;
                    total += there;
                    there = 0;
                    stack.append(ny * cols + nx);
                }
            }
        }
        if (total < enough) continue;
        const QRectF box(x0 * cell / scale, y0 * cell / scale, (x1 - x0 + 1) * cell / scale,
                         (y1 - y0 + 1) * cell / scale);
        // A letter the detector's box clipped: the crop cutter takes it back
        // in, so it was read (FormulaImage::cutFormula).
        if (box.width() <= lineCap && box.height() <= 1.2 * lineCap) {
            const QRectF reach = box.adjusted(-2.2 * unit, -2.5 * unit, 2.2 * unit, 2.5 * unit);
            const bool clipped = std::any_of(records.cbegin(), records.cend(), [&](const FormulaRecord &r) {
                return r.box.intersects(reach);
            });
            if (clipped) continue;
        }
        strays.append(box);
    }
    return strays;
}

FormulaPlacement place(const QVector<FormulaRecord> &records, const OcrPage &text, const OcrPage *words)
{
    FormulaPlacement out;
    auto paragraphAt = [&](int offset) -> const OcrParagraph * {
        for (const OcrParagraph &p : text.paragraphs) {
            if (offset >= p.start && offset < p.end) return &p;
        }
        return nullptr;
    };
    auto prose = [](const OcrParagraph *p) {
        return p && p->kind != QLatin1String("table") && p->kind != QLatin1String("formula");
    };
    for (int r = 0; r < records.size(); ++r) {
        const FormulaRecord &record = records.at(r);
        if (record.kind != QLatin1String("inline")) continue;
        const QRectF &box = record.box;
        // What the reading prints, commands and scripts' signs left out.
        static const QRegularExpression markup(QStringLiteral("\\\\([A-Za-z]+|.)|[\\s{}^_]"));
        QString plain = record.best().remove(markup);
        if (plain.isEmpty()) plain = QStringLiteral("?");
        int start = -1, end = -1;
        bool torn = false;
        const OcrWord *before = nullptr, *after = nullptr;
        for (const OcrWord &word : text.words) {
            if (word.box.width() <= 0 || word.end <= word.start || !sameLine(word.box, box)) continue;
            const qreal shared = overlap(word.box.left(), word.box.right(), box.left(), box.right());
            if (shared <= 0.12 * std::min(word.box.width(), box.width())) {
                if (word.box.center().x() < box.center().x()) {
                    if (!before || word.box.right() > before->box.right()) before = &word;
                } else if (!after || word.box.left() < after->box.left()) {
                    after = &word;
                }
                continue;
            }
            // The characters of the word inside the formula, each taken as an
            // equal share of it.
            const int n = word.end - word.start;
            const qreal step = word.box.width() / n;
            const QStringView letters = QStringView(text.text).mid(word.start, n);
            int from = 0, to = n;
            if (word.box.left() < box.left() - 0.6 * step) {
                from = std::clamp(int(std::lround((box.left() - word.box.left()) / step)), 0, n);
            }
            if (word.box.right() > box.right() + 0.6 * step) {
                to = std::clamp(int(std::lround((box.right() - word.box.left()) / step)), 0, n);
            }
            // An edge inside a word must fall where a formula can end: beside
            // punctuation, within a character of the estimate, or at the very
            // letter the reading starts or ends with ("withn" for "with n").
            auto snap = [&](int at, bool leading) {
                if (at <= 0 || at >= n) return at;
                for (const int k : {at, at + 1, at - 1, at + 2, at - 2}) {
                    if (k <= 0 || k >= n) continue;
                    if (!joins(letters.at(k - 1)) || !joins(letters.at(k))) return k;
                }
                const QChar edge = leading ? plain.front() : plain.back();
                for (const int k : {at, at + 1, at - 1}) {
                    if (k > 0 && k < n && edge.isLetter() && letters.at(leading ? k : k - 1) == edge) return k;
                }
                return -1;
            };
            from = snap(from, true);
            to = snap(to, false);
            if (from < 0 || to < 0) {
                torn = true;
                break;
            }
            // Closing punctuation of the sentence stays text.
            if (from >= to) continue;
            const int s = word.start + from, e = word.start + to;
            start = start < 0 ? s : std::min(start, s);
            end = std::max(end, e);
        }
        if (torn) continue;
        if (start < 0) {
            // Nothing read there: the formula goes between its neighbours.
            if (before && (!after || box.left() - before->box.right() <= after->box.left() - box.right()
                           || after->start >= before->end)) {
                start = end = before->end;
            } else if (after) {
                start = end = after->start;
            } else {
                continue;
            }
            const OcrParagraph *p = paragraphAt(start > 0 && before && start == before->end ? start - 1 : start);
            if (!prose(p) || !p->box.adjusted(-6, -6, 6, 6).contains(box.center())) continue;
        } else {
            const OcrParagraph *p = paragraphAt(start);
            if (!prose(p) || end > p->end) continue;
            // Every word between the ends must be the formula's: another
            // line's words in between mean the reading order differs.
            const bool foreign = std::any_of(text.words.cbegin(), text.words.cend(), [&](const OcrWord &w) {
                return w.start >= start && w.end <= end
                    && overlap(w.box.left(), w.box.right(), box.left(), box.right()) <= 0;
            });
            if (foreign || readsWords(record.best(), QStringView(text.text).mid(start, end - start))) continue;
        }
        out.spans.append({r, start, end});
    }
    std::sort(out.spans.begin(), out.spans.end(), [](const FormulaPlacement::Span &a, const FormulaPlacement::Span &b) {
        return a.start != b.start ? a.start < b.start : a.end < b.end;
    });
    // Two formulas claiming the same characters: neither is sure.
    for (int i = 1; i < out.spans.size();) {
        if (out.spans.at(i).start < out.spans.at(i - 1).end) {
            out.spans.remove(i - 1, 2);
            i = std::max(1, i - 1);
        } else {
            ++i;
        }
    }
    for (const OcrWord &word : (words ? words : &text)->words) {
        const QPointF center = word.box.center();
        const bool inside = std::any_of(records.cbegin(), records.cend(), [&](const FormulaRecord &r) {
            return r.box.adjusted(-1, -1, 1, 1).contains(center);
        });
        if (!inside && !word.text.isEmpty()) out.words.append({word.box, word.text, word.confidence, word.start});
    }
    return out;
}

bool plainWord(const FormulaPlacement::Word &word)
{
    static const QRegularExpression number(
        QStringLiteral("^[(\\[]?[0-9]{1,3}([.:][0-9]{1,3})*['*a-z]?[)\\]]?[.,]?$"));
    static const QRegularExpression letters(QStringLiteral(
        "^[(]?([A-Z]?[a-z]{2,}|[A-Z][a-z]|a|A)(['\\x{2019}]s|-[a-z]{2,})?[)]?[,.;:]{0,2}$"));
    static const QRegularExpression points(QStringLiteral("^[A-Z]{1,4}[,.;:]?$")); // AB, W
    if (number.match(word.text).hasMatch()) return word.confidence >= 70;
    if (points.match(word.text).hasMatch()) return word.confidence >= 85;
    return word.confidence >= 60 && letters.match(word.text).hasMatch();
}

} // namespace FormulaPlace
