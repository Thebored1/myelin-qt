#include "ocrlayout.h"

#include <QRegularExpression>
#include <QSet>

#include <functional>

#include <algorithm>
#include <numeric>

namespace {

qreal medianOf(QVector<qreal> values)
{
    if (values.isEmpty()) return 0;
    const qsizetype mid = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + mid, values.end());
    return values.at(mid);
}

bool punctuationOnly(const QString &text)
{
    for (const QChar c : text) {
        if (c.isLetterOrNumber()) return false;
    }
    return !text.isEmpty();
}

bool hasLetter(const QString &text)
{
    for (const QChar c : text) {
        if (c.isLetter()) return true;
    }
    return false;
}

qreal overlap(qreal a0, qreal a1, qreal b0, qreal b1)
{
    return qMin(a1, b1) - qMax(a0, b0);
}

// Overlapping or touching figure boxes become one, transitively.
QVector<QRectF> mergeBoxes(QVector<QRectF> boxes, qreal slack)
{
    bool changed = true;
    while (changed) {
        changed = false;
        for (int i = 0; i < boxes.size() && !changed; ++i) {
            const QRectF grown = boxes.at(i).adjusted(-slack, -slack, slack, slack);
            for (int j = i + 1; j < boxes.size(); ++j) {
                if (!grown.intersects(boxes.at(j))) continue;
                boxes[i] = boxes.at(i).united(boxes.at(j));
                boxes.removeAt(j);
                changed = true;
                break;
            }
        }
    }
    return boxes;
}

struct Line
{
    QVector<OcrWord> words;
};

struct Para
{
    QVector<Line> lines;
    QRectF box;
    qreal letterHeight = 0;
    int confidenceSum = 0;
    int confidenceCount = 0;
    QString kind;
};

QString lineText(const Line &line)
{
    QString text;
    for (const OcrWord &word : line.words) {
        if (!text.isEmpty()) text += QLatin1Char(' ');
        text += word.text;
    }
    return text;
}

qreal letterHeightOf(const QVector<Line> &lines)
{
    QVector<qreal> heights;
    QVector<qreal> all;
    for (const Line &line : lines) {
        for (const OcrWord &word : line.words) {
            all.append(word.box.height());
            if (hasLetter(word.text)) heights.append(word.box.height());
        }
    }
    return medianOf(heights.isEmpty() ? all : heights);
}

QRectF lineBox(const Line &line)
{
    QRectF box;
    for (const OcrWord &word : line.words) box = box.isNull() ? word.box : box.united(word.box);
    return box;
}

QString paraText(const Para &para)
{
    QString text;
    for (const Line &line : para.lines) {
        if (!text.isEmpty()) text += QLatin1Char('\n');
        text += lineText(line);
    }
    return text;
}

Para makePara(const QVector<Line> &lines)
{
    Para para;
    para.lines = lines;
    for (const Line &line : lines) {
        for (const OcrWord &word : line.words) {
            para.box = para.box.isNull() ? word.box : para.box.united(word.box);
            para.confidenceSum += word.confidence;
            ++para.confidenceCount;
        }
    }
    para.letterHeight = letterHeightOf(lines);
    return para;
}

const QRegularExpression &captionPattern()
{
    static const QRegularExpression caption(
        QStringLiteral("^(fig\\.?|figure|table|plate|chart)\\s*[0-9ivxlc]"),
        QRegularExpression::CaseInsensitiveOption);
    return caption;
}

// Longest run of letters in a text.
int longestWord(const QString &text)
{
    int longest = 0;
    int run = 0;
    for (const QChar c : text) {
        run = c.isLetter() ? run + 1 : 0;
        longest = qMax(longest, run);
    }
    return longest;
}

// Figure labels read as text: a line or two of one- and two-letter tokens
// ("B Cc B oC", "m m'", "° ° °").
bool labelLike(const Para &para)
{
    if (para.lines.size() > 2) return false;
    const QString text = paraText(para);
    return longestWord(text) <= 2 && text.size() <= 40;
}

// Tables and formulas: shown as crops, never absorbed or reclassified.
bool structured(const QString &kind)
{
    return kind == QLatin1String("table") || kind == QLatin1String("formula")
        || kind == QLatin1String("listing");
}
bool structured(const Para &para) { return structured(para.kind); }

QString lettersOf(const QString &word)
{
    QString letters;
    for (const QChar c : word) {
        if (c.isLetter()) letters += c.toLower();
    }
    return letters;
}

// "46", "xiv", "149-151,": how a line of a table of contents or index ends.
bool endsInPageNumber(const QString &line)
{
    // Decided on the last characters first: this runs for every line read.
    qsizetype last = line.size() - 1;
    if (last > 0 && !line.at(last).isLetterOrNumber()) --last;
    if (last < 0 || !(line.at(last).isDigit() || QStringLiteral("ivxl").contains(line.at(last)))) return false;
    static const QRegularExpression number(
        QStringLiteral("(^|[\\s,])([0-9]{1,4}([-\\x{2013}~][0-9]{1,4})?|[ivxl]{1,6})[,;.]?$"));
    return number.match(line).hasMatch();
}

// Lines of a table of contents or an index: text, kept line by line.
bool listing(const QVector<Line> &lines, int atLeast)
{
    if (lines.size() < atLeast) return false;
    // Prose is told by its first lines, without looking at the rest.
    int plain = 0;
    for (const Line &line : lines) {
        plain += endsInPageNumber(line.words.last().text) ? 0 : 1;
        if (plain * 2 > lines.size()) return false;
    }
    int numbered = 0;
    int letters = 0;
    for (const Line &line : lines) {
        const QString text = lineText(line);
        if (text.size() > 90) return false;
        if (endsInPageNumber(text) && hasLetter(text)) ++numbered;
        for (const QChar c : text) letters += c.isLetter() ? 1 : 0;
    }
    return numbered * 2 >= lines.size() && letters >= 6 * lines.size();
}

bool endsSentence(const QString &text)
{
    QString t = text.trimmed();
    while (!t.isEmpty() && (t.back() == QLatin1Char(')') || t.back() == QLatin1Char('"')
                            || t.back() == QChar(0x201D) || t.back() == QChar(0x2019)
                            || t.back() == QLatin1Char('*'))) {
        t.chop(1);
    }
    if (t.isEmpty()) return false;
    const QChar c = t.back();
    return c == QLatin1Char('.') || c == QLatin1Char('?') || c == QLatin1Char('!')
        || c == QLatin1Char(':');
}

// "4 TRIANGLES", "REFLECTION 7": a capitalised running head carrying the
// page number.
bool numberedHead(const QString &text)
{
    static const QRegularExpression numbered(
        QStringLiteral("^\\d{1,4}\\s+\\S|\\S\\s+\\d{1,4}$"));
    const QString t = text.trimmed();
    if (t.size() > 80 || !numbered.match(t).hasMatch()) return false;
    int letters = 0;
    int upper = 0;
    for (const QChar c : t) {
        if (!c.isLetter()) continue;
        ++letters;
        if (c.isUpper()) ++upper;
    }
    return letters >= 3 && upper * 100 >= letters * 85;
}

// B continues A: Tesseract split a paragraph's first line off (a single
// full-width line followed by an unindented one), or a word is hyphenated
// across two of its paragraphs in the same column.
bool continues(const Para &a, const Para &b, qreal body)
{
    const qreal shorter = qMin(a.box.width(), b.box.width());
    if (shorter <= 0) return false;
    if (overlap(a.box.left(), a.box.right(), b.box.left(), b.box.right()) < shorter * 0.6) {
        return false;
    }
    const qreal gap = b.box.top() - a.box.bottom();
    if (gap < -0.5 * body || gap > 1.5 * body) return false;
    if (a.letterHeight <= 0 || b.letterHeight <= 0) return false;
    const qreal ratio = a.letterHeight / b.letterHeight;
    if (ratio < 0.75 || ratio > 1.33) return false;
    const QString last = lineText(a.lines.last());
    const QString first = lineText(b.lines.first());
    if (first.isEmpty() || numberedHead(last)) return false;
    if (a.lines.size() == 1 && a.box.right() >= b.box.right() - 1.5 * body
        && a.box.left() <= b.box.left() + 3 * body
        && b.box.left() <= a.box.left() + 0.5 * body && !endsSentence(last)) {
        return true;
    }
    return last.endsWith(QLatin1Char('-')) && first.at(0).isLower();
}


// --- Tables and formulas ----------------------------------------------------
// Tesseract cannot read mathematics and reads a table (a table of contents)
// as one paragraph per column. Both keep their OCR text (search, copy) but
// are shown as crops of the scan, so their layout survives.

bool proseWord(const QString &token)
{
    static const QSet<QString> shortWords{
        QStringLiteral("of"), QStringLiteral("to"), QStringLiteral("in"), QStringLiteral("is"),
        QStringLiteral("we"), QStringLiteral("be"), QStringLiteral("as"), QStringLiteral("at"),
        QStringLiteral("by"), QStringLiteral("or"), QStringLiteral("an"), QStringLiteral("on"),
        QStringLiteral("if"), QStringLiteral("it"), QStringLiteral("so"), QStringLiteral("no"),
        QStringLiteral("do"), QStringLiteral("up"), QStringLiteral("us"), QStringLiteral("he")};
    int letters = 0;
    int upper = 0;
    for (const QChar c : token) {
        if (c.isLetter()) {
            ++letters;
            if (c.isUpper()) ++upper;
        } else if (c != QLatin1Char('-') && c != QLatin1Char('\'') && c != QChar(0x2019)) {
            return false;
        }
    }
    if (letters == 2) return shortWords.contains(token.toLower());
    // "ABC", "IBC" are point labels; capitals are words from four letters.
    return letters >= 3 && (upper <= 1 || (upper == letters && letters >= 4));
}

bool markChar(char16_t c, bool *relation)
{
    switch (c) {
    case u'=': case u'<': case u'>': case u'\u2264': case u'\u2265': case u'\u2260':
    case u'\u2248': case u'\u2261':
        if (relation) *relation = true;
        return true;
    case u'+': case u'/': case u'^': case u'|': case u'\u2212': case u'\u00D7': case u'\u00F7':
    case u'\u2220': case u'\u0394': case u'\u00BD': case u'\u00BC': case u'\u00BE':
    case u'\u00B2': case u'\u00B3': case u'\u221A': case u'\u2211': case u'\u222B':
    case u'\u03C0': case u'\u00B0': case u'\u2192': case u'\u2013': case u'\u2014':
        return true;
    default:
        return false;
    }
}

// Operator and math-symbol characters in a token.
int mathMarks(const QString &token, bool *relation)
{
    int n = 0;
    for (const QChar c : token) {
        if (markChar(c.unicode(), relation)) ++n;
    }
    return n;
}

// A line that is mostly mathematics: a displayed formula, or prose so
// laden with symbols that its OCR is not worth reading.
bool formulaLine(const Line &line)
{
    // Prose without a digit or a math symbol is never a formula: decided
    // without tokenising (most lines of a book).
    bool candidate = false;
    for (const OcrWord &word : line.words) {
        for (const QChar c : word.text) {
            if (c.isDigit() || markChar(c.unicode(), nullptr)) {
                candidate = true;
                break;
            }
        }
        if (candidate) break;
    }
    if (!candidate) return false;
    int prose = 0;
    int math = 0;
    bool relation = false;
    int confidence = 0;
    int capitalWords = 0;
    int symbols = 0;
    static const QString wrappers = QStringLiteral("()[]{}\"'\u201C\u201D\u2018\u2019*");
    for (const OcrWord &word : line.words) {
        confidence += word.confidence;
        QString token = word.text;
        bool stopped = false;
        for (;;) {
            if (!token.isEmpty() && (token.back() == QLatin1Char(',') || token.back() == QLatin1Char('.')
                                     || token.back() == QLatin1Char(';') || token.back() == QLatin1Char(':'))) {
                stopped = stopped || token.back() == QLatin1Char('.');
                token.chop(1);
            } else if (!token.isEmpty() && wrappers.contains(token.back())) {
                token.chop(1);
            } else if (!token.isEmpty() && wrappers.contains(token.front())) {
                token.remove(0, 1);
            } else {
                break;
            }
        }
        if (token.isEmpty()) continue;
        if (proseWord(token)) {
            ++prose;
            int letters = 0;
            bool lower = false;
            for (const QChar c : token) {
                if (c.isLetter()) ++letters;
                lower = lower || c.isLower();
            }
            if (letters >= 4 && !lower) ++capitalWords;
            continue;
        }
        // Initials and abbreviations: "W.", "G.H.", "p."
        if (stopped && token.size() <= 4 && !token.contains(QLatin1Char('='))) {
            bool dotted = true;
            for (const QChar c : token) dotted = dotted && (c.isLetter() || c == QLatin1Char('.'));
            if (dotted) continue;
        }
        const int marks = mathMarks(token, &relation);
        bool digit = false;
        bool letter = false;
        int letters = 0;
        for (const QChar c : token) {
            digit = digit || c.isDigit();
            letter = letter || c.isLetter();
            if (c.isLetter()) ++letters;
        }
        if (marks > 0) {
            math += qMin(marks, 3);
            ++symbols;
        } else if (digit && letter) {
            ++math;           // 2bc, r2
            ++symbols;
        } else if (letters > 0 && letters <= 3 && token != QLatin1String("a")) {
            ++math;           // A, BC
        }
    }
    // Letters alone ("B C", "A, B, C") are labels or a list, not a formula.
    if (symbols == 0) return false;
    if (line.words.isEmpty()) return false;
    if (capitalWords >= 2) return false; // "1.4 THE MEDIANS AND THE CENTROID"
    if (captionPattern().match(lineText(line)).hasMatch()) return false;
    const int meanConfidence = confidence / int(line.words.size());
    if (math >= 2 && math >= prose) return true;
    if (relation && math >= 3 && prose <= 8) return true;
    return meanConfidence < 60 && math >= 1 && prose <= 3;
}

qreal lineCenterY(const Line &line)
{
    const QRectF box = lineBox(line);
    return box.center().y();
}

// Short-celled: no line runs on like prose.
bool cellColumn(const Para &para)
{
    for (const Line &line : para.lines) {
        if (line.words.size() > 8 || lineText(line).size() > 60) return false;
    }
    return true;
}

// Empty vertical bands crossing the whole text (the spine of a two-up
// scan): nothing joins across them.
QVector<QPair<qreal, qreal>> gutters(const QVector<Para> &paras, qreal body)
{
    QVector<QPair<qreal, qreal>> spans;
    for (const Para &para : paras) {
        for (const Line &line : para.lines) {
            for (const OcrWord &word : line.words) spans.append({word.box.left(), word.box.right()});
        }
    }
    std::sort(spans.begin(), spans.end());
    QVector<QPair<qreal, qreal>> out;
    if (spans.isEmpty()) return out;
    // The widest empty band, if it is wide and near the middle of the text
    // (a spine or a column gap, not the gap before a page-number column).
    const qreal left = spans.first().first;
    qreal right = left;
    for (const auto &span : std::as_const(spans)) right = qMax(right, span.second);
    qreal reach = spans.first().second;
    QPair<qreal, qreal> widest{0, 0};
    const qreal width = right - left;
    for (const auto &span : std::as_const(spans)) {
        // Only bands near the middle: a contents page has a wider one before
        // its page numbers.
        const qreal middle = (reach + span.first) / 2;
        if (span.first - reach > widest.second - widest.first && middle >= left + width * 0.3
            && middle <= right - width * 0.3) {
            widest = {reach, span.first};
        }
        reach = qMax(reach, span.second);
    }
    if (widest.second - widest.first >= 6 * body) out.append(widest);
    return out;
}

bool acrossGutter(const QRectF &a, const QRectF &b, const QVector<QPair<qreal, qreal>> &gutters)
{
    const qreal left = qMin(a.right(), b.right());
    const qreal right = qMax(a.left(), b.left());
    for (const auto &gutter : gutters) {
        if (gutter.first >= left - 0.01 && gutter.second <= right + 0.01) return true;
    }
    return false;
}

// Columns of one table: side by side, their lines on common rows.
bool sameRows(const Para &a, const Para &b, qreal body)
{
    if (overlap(a.box.left(), a.box.right(), b.box.left(), b.box.right()) > 0) return false;
    if (overlap(a.box.top(), a.box.bottom(), b.box.top(), b.box.bottom()) <= 0) return false;
    // Two columns of words are two columns of text (an index), not a table.
    auto wordy = [](const Para &para) {
        int letters = 0;
        for (const Line &line : para.lines) {
            for (const QChar c : lineText(line)) letters += c.isLetter() ? 1 : 0;
        }
        return letters >= 6 * para.lines.size();
    };
    if (wordy(a) && wordy(b)) return false;
    int aligned = 0;
    for (const Line &la : a.lines) {
        const qreal y = lineCenterY(la);
        for (const Line &lb : b.lines) {
            if (qAbs(lineCenterY(lb) - y) < 0.5 * body) {
                ++aligned;
                break;
            }
        }
    }
    if (aligned >= 2) return true;
    const qreal gap = qMax(a.box.left(), b.box.left()) - qMin(a.box.right(), b.box.right());
    // A cell Tesseract cut off its column ("Dual bases" beside "18.1").
    const int fewer = int(qMin(a.lines.size(), b.lines.size()));
    if (aligned >= 1 && aligned == fewer && qMax(a.lines.size(), b.lines.size()) >= 2
        && gap <= 4 * body) {
        return true;
    }
    // A one-row leader: "16 HYPERBOLIC GEOMETRY ........ 287".
    const bool shortCell = paraText(a).size() <= 6 || paraText(b).size() <= 6;
    return aligned == 1 && a.lines.size() == 1 && b.lines.size() == 1 && gap >= 6 * body
        && shortCell;
}

// The words of several column paragraphs regrouped into rows read left to
// right, top to bottom.
Para tableOf(const QVector<Para> &columns, qreal body)
{
    QVector<OcrWord> words;
    for (const Para &column : columns) {
        for (const Line &line : column.lines) words += line.words;
    }
    std::stable_sort(words.begin(), words.end(), [](const OcrWord &a, const OcrWord &b) {
        return a.box.center().y() < b.box.center().y();
    });
    QVector<Line> rows;
    qreal rowY = 0;
    for (const OcrWord &word : std::as_const(words)) {
        if (rows.isEmpty() || word.box.center().y() - rowY > 0.5 * body) {
            rows.append(Line{});
            rowY = word.box.center().y();
        }
        rows.last().words.append(word);
    }
    for (Line &row : rows) {
        std::stable_sort(row.words.begin(), row.words.end(), [](const OcrWord &a, const OcrWord &b) {
            return a.box.left() < b.box.left();
        });
    }
    Para table = makePara(rows);
    // Titles with their page numbers are a table of contents: text.
    // "466   INDEX" is a running head Tesseract read in two pieces.
    if (rows.size() == 1 && numberedHead(lineText(rows.first())) && !listing(rows, 1)) return table;
    static const QRegularExpression head(QStringLiteral("^[0-9]{1,4}\\s+[A-Z][A-Z -]+$"));
    if (rows.size() == 1 && head.match(lineText(rows.first())).hasMatch()) return table;
    table.kind = listing(rows, 1) ? QStringLiteral("listing") : QStringLiteral("table");
    return table;
}

QString classify(const Para &para, const QString &text, qreal body)
{
    const QString t = text.trimmed();
    if (t.isEmpty()) return QStringLiteral("paragraph");
    // "Figure 4.4a shows ..." running on is body text, not a caption.
    if (para.lines.size() <= 2 && t.size() <= 150 && captionPattern().match(t).hasMatch()) {
        return QStringLiteral("caption");
    }
    static const QRegularExpression bullet(QStringLiteral("^[\\x{2022}\\x{25E6}\\x{25AA}\\x{2013}\\x{2014}-]\\s"));
    if (bullet.match(t).hasMatch()) return QStringLiteral("list");
    const QChar end = t.back();
    const bool closed = end == QLatin1Char('.') || end == QLatin1Char(',')
        || end == QLatin1Char(';') || end == QLatin1Char(':');
    if (para.lines.size() <= 2 && t.size() <= 100 && !closed) {
        int letters = 0;
        int upper = 0;
        int visible = 0;
        for (const QChar c : t) {
            if (c.isSpace()) continue;
            ++visible;
            if (!c.isLetter()) continue;
            ++letters;
            if (c.isUpper()) ++upper;
        }
        // Words, not formulas: displayed math is tall too.
        const bool wordy = longestWord(t) >= 4 && letters * 100 >= visible * 70;
        // A large chapter number ("7") heads its chapter.
        const bool number = visible <= 3 && letters == 0;
        if (body > 0 && para.letterHeight >= body * 1.3 && (wordy || number)) {
            return QStringLiteral("heading");
        }
        // Small-caps / all-caps section titles are body height.
        if (wordy && upper * 100 >= letters * 85) return QStringLiteral("heading");
    }
    return QStringLiteral("paragraph");
}

// The printed book pages of a scan, as x ranges: two when a fold shows.
QVector<QPair<qreal, qreal>> bookPages(const OcrPage &raw, qreal body)
{
    Para all;
    Line everything;
    everything.words = raw.words;
    all.lines.append(everything);
    const QVector<QPair<qreal, qreal>> spine = gutters({all}, body);
    QVector<QPair<qreal, qreal>> sides;
    const qreal right = raw.pageSize.width();
    qreal wordsLeft = right, wordsRight = 0;
    for (const OcrWord &word : raw.words) {
        wordsLeft = qMin(wordsLeft, word.box.left());
        wordsRight = qMax(wordsRight, word.box.right());
    }
    if (spine.isEmpty() && wordsRight <= 0.55 * right) {
        sides.append({0, qMax(wordsRight, right / 2)}); // the facing page is a picture or blank
    } else if (spine.isEmpty() && wordsLeft >= 0.45 * right) {
        sides.append({qMin(wordsLeft, right / 2), right});
    } else if (spine.isEmpty()) {
        sides.append({0, right});
    } else {
        const qreal fold = (spine.first().first + spine.first().second) / 2;
        sides.append({0, fold});
        sides.append({fold, right});
    }
    return sides;
}

QVector<OcrWord> wordsOf(const OcrPage &page, const OcrParagraph &para)
{
    QVector<OcrWord> words;
    for (const OcrWord &word : page.words) {
        if (word.start >= para.start && word.end <= para.end) words.append(word);
    }
    return words;
}

} // namespace

namespace OcrLayout {

qreal bodyHeight(const OcrPage &page)
{
    QVector<qreal> confident;
    QVector<qreal> all;
    confident.reserve(page.words.size());
    for (const OcrWord &word : page.words) {
        if (word.box.height() <= 0) continue;
        all.append(word.box.height());
        if (word.confidence >= 70 && word.text.size() >= 2 && !punctuationOnly(word.text)) {
            confident.append(word.box.height());
        }
    }
    return medianOf(confident.size() >= 5 ? confident : all);
}

QVector<QRectF> contentsRegions(const OcrPage &raw)
{
    QVector<QRectF> regions;
    if (raw.status != OcrStatus::Recognized || raw.overlay || raw.words.size() < 12) return regions;
    const qreal body = bodyHeight(raw);
    if (body <= 0) return regions;
    const QVector<QPair<qreal, qreal>> sides = bookPages(raw, body);
    static const QRegularExpression number(QStringLiteral("^[0-9]{1,4}$"));
    for (const auto &side : std::as_const(sides)) {
        QVector<OcrWord> words;
        QRectF box;
        for (const OcrWord &word : raw.words) {
            const qreal x = word.box.center().x();
            if (x < side.first || x >= side.second || word.box.height() < 0.3 * body) continue;
            words.append(word);
            box |= word.box;
        }
        std::stable_sort(words.begin(), words.end(), [](const OcrWord &a, const OcrWord &b) {
            return a.box.center().y() < b.box.center().y();
        });
        // Rows; long ones are prose, whatever else is on the page.
        int rows = 0, inRow = 0, prose = 0, letters = 0, numbers = 0;
        bool headed = false;
        qreal y = -1e9;
        for (const OcrWord &word : std::as_const(words)) {
            if (word.box.center().y() - y > 0.6 * body) {
                ++rows;
                inRow = 0;
            }
            y = word.box.center().y();
            if (++inRow == 10) ++prose;
            for (const QChar c : word.text) letters += c.isLetter() ? 1 : 0;
            headed = headed || (rows <= 3
                && word.text.compare(QLatin1String("contents"), Qt::CaseInsensitive) == 0);
            if (number.match(word.text).hasMatch() && box.right() - word.box.right() <= 2.5 * body) {
                // A page number stands off its title.
                const bool apart = std::none_of(words.cbegin(), words.cend(), [&](const OcrWord &other) {
                    return other.box.right() < word.box.left()
                        && word.box.left() - other.box.right() < 2 * body
                        && qAbs(other.box.center().y() - word.box.center().y()) < 0.5 * body;
                });
                numbers += apart ? 1 : 0;
            }
        }
        if (rows < 5 || prose * 5 > rows || letters < 4 * rows) continue;
        if (!headed && (numbers < 5 || numbers * 5 < rows * 3)) continue;
        const qreal margin = 1.5 * body;
        // The whole side: a column of numbers may have been missed entirely.
        regions.append(QRectF(QPointF(side.first, box.top() - margin), QPointF(side.second, box.bottom() + margin))
                           .intersected(QRectF(QPointF(0, 0), raw.pageSize)));
    }
    return regions;
}

OcrPage refine(const OcrPage &raw)
{
    // Lettering over a picture has no page layout to repair, and its words
    // lie on the figure on purpose.
    if (raw.status != OcrStatus::Recognized || raw.overlay) return raw;
    const qreal body = bodyHeight(raw);
    if (body <= 0) {
        OcrPage out = raw;
        out.visuals = mergeBoxes(raw.visuals, 0);
        return out;
    }

    OcrPage out;
    out.status = raw.status;
    out.page = raw.page;
    out.pageSize = raw.pageSize;
    out.recipe = raw.recipe;
    out.engine = raw.engine;

    QVector<QRectF> visuals = mergeBoxes(raw.visuals, 0.3 * body);
    const QRectF pageRect(QPointF(0, 0), raw.pageSize);

    // Words per Tesseract paragraph and line (raw words are in text order;
    // a '\n' between two words starts a line). Tesseract's lines are kept:
    // they follow skewed scans, which a geometric regrouping would scramble.
    QVector<QVector<Line>> kept(raw.paragraphs.size());
    int p = 0;
    int lastEnd = -1;
    int lastPara = -1;
    for (const OcrWord &word : raw.words) {
        while (p < raw.paragraphs.size() && word.start >= raw.paragraphs.at(p).end) ++p;
        if (p >= raw.paragraphs.size()) break;
        if (word.start < raw.paragraphs.at(p).start) continue;
        const bool newLine = lastPara != p || lastEnd < 0
            || QStringView(raw.text).mid(lastEnd, word.start - lastEnd).contains(QLatin1Char('\n'));
        lastPara = p;
        lastEnd = word.end;
        if (newLine || kept.at(p).isEmpty()) kept[p].append(Line{});
        if (word.box.height() <= 0) continue;

        // Labels lying on a figure belong to its crop.
        int on = -1;
        for (int v = 0; v < visuals.size() && on < 0; ++v) {
            const qreal s = 0.3 * body;
            if (visuals.at(v).adjusted(-s, -s, s, s).contains(word.box.center())) on = v;
        }
        if (on >= 0) {
            visuals[on] = visuals.at(on).united(word.box);
            continue;
        }
        // Specks read as letters: i-dots of italics, dust, rules.
        if (!punctuationOnly(word.text) && word.box.height() < 0.3 * body) continue;
        // Garbage recognition beside a figure is a label the figure
        // detector missed: the crop grows over it. Elsewhere a low score is
        // usually real text read badly (math, names): it stays.
        if (word.confidence < 35) {
            bool label = false;
            for (QRectF &visual : visuals) {
                if (visual.adjusted(-body, -body, body, body).intersects(word.box)) {
                    visual = visual.united(word.box);
                    label = true;
                    break;
                }
            }
            if (label) continue;
        }
        kept[p].last().words.append(word);
    }
    // A low-scoring word lying over a confident one is a second reading of
    // the same ink (Tesseract reads some italic lines twice).
    QVector<QRectF> confident;
    for (const QVector<Line> &lines : std::as_const(kept)) {
        for (const Line &line : lines) {
            for (const OcrWord &word : line.words) {
                if (word.confidence >= 60) confident.append(word.box);
            }
        }
    }
    for (QVector<Line> &lines : kept) {
        for (Line &line : lines) {
            line.words.removeIf([&](const OcrWord &word) {
                if (word.confidence >= 35) return false;
                const qreal area = word.box.width() * word.box.height();
                for (const QRectF &other : std::as_const(confident)) {
                    const QRectF shared = word.box.intersected(other);
                    if (shared.width() * shared.height() >= area * 0.5) return true;
                }
                return false;
            });
        }
    }
    QVector<QRectF> figures = mergeBoxes(visuals, 0.3 * body);

    // A wide gap between two lines ends a paragraph: Tesseract glues a
    // running head onto the heading under it ("6 TRIANGLES / 1.3 PONS
    // ASINORUM"). A caption line under figure labels ("B / Figure 1.3b")
    // starts its own paragraph too.
    qreal contentTop = pageRect.bottom();
    for (const QVector<Line> &lines : std::as_const(kept)) {
        for (const Line &line : lines) {
            if (!line.words.isEmpty()) contentTop = qMin(contentTop, lineBox(line).top());
        }
    }
    QVector<QVector<Line>> pieces;
    QSet<int> listings; // pieces read row by row (Ocr::recognize)
    for (int k = 0; k < kept.size(); ++k) {
        const QVector<Line> &lines = kept.at(k);
        if (raw.paragraphs.at(k).kind == QLatin1String("listing")) {
            QVector<Line> rows;
            for (const Line &line : lines) {
                if (!line.words.isEmpty()) rows.append(line);
            }
            if (rows.isEmpty()) continue;
            listings.insert(int(pieces.size()));
            pieces.append(rows);
            continue;
        }
        QVector<Line> piece;
        qreal lastBottom = 0;
        bool labelsOnly = true;
        for (const Line &line : lines) {
            if (line.words.isEmpty()) continue;
            const QRectF box = lineBox(line);
            const QString text = lineText(line);
            const bool captionStart = labelsOnly && !piece.isEmpty()
                && captionPattern().match(text).hasMatch();
            const bool afterHead = piece.size() == 1
                && lineBox(piece.first()).top() <= contentTop + 1.5 * body
                && numberedHead(lineText(piece.first()));
            if (!piece.isEmpty()
                && (box.top() - lastBottom > 1.2 * body || captionStart || afterHead)) {
                pieces.append(piece);
                piece.clear();
                labelsOnly = true;
            }
            piece.append(line);
            labelsOnly = labelsOnly && text.size() <= 8;
            lastBottom = box.bottom();
        }
        if (!piece.isEmpty()) pieces.append(piece);
    }
    QVector<Para> paras;
    paras.reserve(pieces.size());
    for (int k = 0; k < pieces.size(); ++k) {
        Para para = makePara(pieces.at(k));
        if (listings.contains(k)) para.kind = QStringLiteral("listing");
        if (!paras.isEmpty() && para.kind.isEmpty() && paras.last().kind.isEmpty() && continues(paras.last(), para, body)) {
            paras.last() = makePara(paras.last().lines + para.lines);
            continue;
        }
        paras.append(para);
    }
    // Tables: column paragraphs sharing rows become one, row by row, in the
    // place of its first column.
    {
        QVector<int> parent(paras.size());
        for (int i = 0; i < parent.size(); ++i) parent[i] = i;
        std::function<int(int)> find = [&](int x) {
            return parent[x] == x ? x : parent[x] = find(parent[x]);
        };
        QVector<char> cells(paras.size(), 0);
        int cellCount = 0;
        for (int i = 0; i < paras.size(); ++i) {
            cells[i] = paras.at(i).kind.isEmpty() && cellColumn(paras.at(i)) ? 1 : 0;
            cellCount += cells.at(i);
        }
        const QVector<QPair<qreal, qreal>> spine =
            cellCount >= 2 ? gutters(paras, body) : QVector<QPair<qreal, qreal>>();
        for (int i = 0; i < paras.size(); ++i) {
            if (!cells.at(i)) continue;
            for (int j = i + 1; j < paras.size(); ++j) {
                if (cells.at(j) && !acrossGutter(paras.at(i).box, paras.at(j).box, spine)
                    && sameRows(paras.at(i), paras.at(j), body)) {
                    parent[find(j)] = find(i);
                }
            }
        }
        QHash<int, QVector<int>> groups;
        for (int i = 0; i < paras.size(); ++i) groups[find(i)].append(i);
        QVector<Para> grouped;
        grouped.reserve(paras.size());
        for (int i = 0; i < paras.size(); ++i) {
            const QVector<int> &group = groups.value(find(i));
            if (group.size() < 2) {
                grouped.append(paras.at(i));
            } else if (group.first() == i) {
                QVector<Para> columns;
                for (int member : group) columns.append(paras.at(member));
                grouped.append(tableOf(columns, body));
            }
        }
        paras = grouped;
    }
    // An index column: its entries keep their lines.
    {
        static const QRegularExpression entry(QStringLiteral(",\\s*[0-9]{1,4}([-\\x{2013}~][0-9]{1,4})?[,;.]?$"));
        auto isEntry = [](const Line &line) {
            const QString &word = line.words.last().text;
            const bool figures = std::any_of(word.cbegin(), word.cend(), [](QChar c) { return c.isDigit(); });
            return figures && entry.match(lineText(line)).hasMatch();
        };
        int lines = 0, entries = 0;
        for (const Para &para : std::as_const(paras)) {
            for (const Line &line : para.lines) {
                ++lines;
                entries += isEntry(line) ? 1 : 0;
            }
        }
        // On an index page every entry is one, however short its paragraph.
        const bool index = entries >= 15 && entries * 5 >= lines * 2;
        for (Para &para : paras) {
            if (!para.kind.isEmpty()) continue;
            const bool some = index && std::any_of(para.lines.cbegin(), para.lines.cend(), [&](const Line &line) {
                return isEntry(line);
            });
            if (some || listing(para.lines, 3)) para.kind = QStringLiteral("listing");
        }
    }
    // Formulas: a paragraph is cut around its mathematical lines; each run
    // of them is one formula.
    {
        QVector<Para> split;
        split.reserve(paras.size());
        for (const Para &para : std::as_const(paras)) {
            if (!para.kind.isEmpty()) {
                split.append(para);
                continue;
            }
            QVector<Line> run;
            bool runIsFormula = false;
            auto flush = [&] {
                if (run.isEmpty()) return;
                Para piece = makePara(run);
                if (runIsFormula) piece.kind = QStringLiteral("formula");
                split.append(piece);
                run.clear();
            };
            for (const Line &line : para.lines) {
                const bool formula = formulaLine(line);
                if (!run.isEmpty() && formula != runIsFormula) flush();
                runIsFormula = formula;
                run.append(line);
            }
            flush();
        }
        paras = split;
    }
    // A formula set on several lines (fractions, aligned equations) comes
    // out of Tesseract in pieces: touching formula pieces, and short scraps
    // lying on one ("sin A  sin B"), are one formula.
    {
        auto touches = [&](const Para &formula, const Para &other) {
            if (overlap(formula.box.left(), formula.box.right(), other.box.left(), other.box.right()) <= 0) {
                return false;
            }
            if (other.kind == QLatin1String("formula")) {
                return formula.box.adjusted(0, -0.8 * body, 0, 0.8 * body).intersects(other.box);
            }
            return other.kind.isEmpty() && other.lines.size() <= 2 && paraText(other).size() <= 25
                && formula.box.adjusted(0, -0.3 * body, 0, 0.3 * body).intersects(other.box);
        };
        bool changed = true;
        while (changed) {
            changed = false;
            for (int i = 0; i < paras.size() && !changed; ++i) {
                if (paras.at(i).kind != QLatin1String("formula")) continue;
                for (int j = 0; j < paras.size(); ++j) {
                    if (j == i || !touches(paras.at(i), paras.at(j))) continue;
                    QVector<Line> lines = paras.at(qMin(i, j)).lines + paras.at(qMax(i, j)).lines;
                    std::stable_sort(lines.begin(), lines.end(), [](const Line &a, const Line &b) {
                        return lineBox(a).top() < lineBox(b).top();
                    });
                    Para merged = makePara(lines);
                    merged.kind = QStringLiteral("formula");
                    paras[qMin(i, j)] = merged;
                    paras.removeAt(qMax(i, j));
                    changed = true;
                    break;
                }
            }
        }
    }
    for (Para &para : paras) {
        if (para.kind.isEmpty()) para.kind = classify(para, paraText(para), body);
    }

    // Tesseract misses many line drawings and reads their labels as text.
    // A caption with no figure above it gets one: the column band between
    // the nearest real text above and the caption. Labels inside it are
    // part of the drawing.
    QVector<char> absorbed(paras.size(), 0);
    for (int c = 0; c < paras.size(); ++c) {
        if (paras.at(c).kind != QLatin1String("caption")) continue;
        const QRectF caption = paras.at(c).box;
        int above = -1;
        for (int i = 0; i < paras.size(); ++i) {
            if (i == c || absorbed.at(i)) continue;
            const QRectF box = paras.at(i).box;
            if (box.bottom() > caption.top() + 0.3 * body) continue;
            if (overlap(box.left(), box.right(), caption.left(), caption.right()) <= 0) continue;
            const bool heading = paras.at(i).kind == QLatin1String("heading");
            if (!heading && ((labelLike(paras.at(i)) && !structured(paras.at(i)))
                             || box.width() < caption.width() * 2)) {
                continue;
            }
            if (above < 0 || box.bottom() > paras.at(above).box.bottom()) above = i;
        }
        qreal left = caption.left();
        qreal right = caption.right();
        qreal top = 0;
        if (above >= 0) {
            left = qMin(left, paras.at(above).box.left());
            right = qMax(right, paras.at(above).box.right());
            top = paras.at(above).box.bottom();
        } else {
            top = caption.top(); // nothing above: the figure starts the text
            for (const Para &para : std::as_const(paras)) top = qMin(top, para.box.top());
        }
        const QRectF band(QPointF(left, top + 0.3 * body),
                          QPointF(right, caption.top() - 0.3 * body));
        if (band.height() < 2 * body || band.width() <= 0) continue;
        bool detected = false;
        for (const QRectF &figure : std::as_const(figures)) {
            const QRectF shared = figure.intersected(band);
            if (shared.width() * shared.height() >= figure.width() * figure.height() * 0.2) {
                detected = true;
                break;
            }
        }
        if (!detected) figures.append(band);
        // In a band of our own everything is drawing (labels, formulas
        // set in the figure); beside a detected figure only labels are.
        for (int i = 0; i < paras.size(); ++i) {
            if (i != c && band.contains(paras.at(i).box.center()) && !structured(paras.at(i))
                && paras.at(i).kind != QLatin1String("heading")
                && paras.at(i).kind != QLatin1String("caption")
                && (!detected || labelLike(paras.at(i)))) {
                absorbed[i] = 1;
            }
        }
    }
    // Labels next to a figure (under it, beside it) join its crop.
    for (int i = 0; i < paras.size(); ++i) {
        if (absorbed.at(i) || !labelLike(paras.at(i)) || structured(paras.at(i))) continue;
        for (QRectF &figure : figures) {
            if (figure.adjusted(-body, -body, body, body).intersects(paras.at(i).box)) {
                figure = figure.united(paras.at(i).box);
                absorbed[i] = 1;
                break;
            }
        }
    }
    QVector<Para> placed;
    placed.reserve(paras.size());
    for (int i = 0; i < paras.size(); ++i) {
        if (!absorbed.at(i)) placed.append(paras.at(i));
    }
    paras = placed;
    out.visuals.clear();
    for (const QRectF &figure : mergeBoxes(figures, 0.3 * body)) {
        out.visuals.append(figure.intersected(pageRect));
    }

    out.text.reserve(raw.text.size());
    out.words.reserve(raw.words.size());
    out.paragraphs.reserve(paras.size());
    for (const Para &para : std::as_const(paras)) {
        if (!out.text.isEmpty()) out.text += QStringLiteral("\n\n");
        OcrParagraph result;
        result.start = int(out.text.size());
        for (int l = 0; l < para.lines.size(); ++l) {
            if (l > 0) out.text += QLatin1Char('\n');
            const Line &line = para.lines.at(l);
            for (int w = 0; w < line.words.size(); ++w) {
                if (w > 0) out.text += QLatin1Char(' ');
                OcrWord word = line.words.at(w);
                word.start = int(out.text.size());
                out.text += word.text;
                word.end = int(out.text.size());
                out.words.append(word);
            }
        }
        result.end = int(out.text.size());
        result.text = out.text.mid(result.start, result.end - result.start);
        result.box = para.box;
        result.kind = para.kind;
        result.confidence = para.confidenceCount > 0
            ? qRound(double(para.confidenceSum) / para.confidenceCount) : 0;
        out.paragraphs.append(result);
    }
    out.status = (!out.text.trimmed().isEmpty() || !out.visuals.isEmpty())
        ? OcrStatus::Recognized : OcrStatus::CompletedEmpty;
    return out;
}

QVector<EdgeLine> edgeLines(const OcrPage &page)
{
    QVector<EdgeLine> edges;
    if (page.paragraphs.isEmpty()) return edges;
    const qreal body = bodyHeight(page);
    if (body <= 0) return edges;
    qreal top = page.paragraphs.first().box.top();
    qreal bottom = page.paragraphs.first().box.bottom();
    for (const OcrParagraph &para : page.paragraphs) {
        top = qMin(top, para.box.top());
        bottom = qMax(bottom, para.box.bottom());
    }
    static const QRegularExpression roman(QStringLiteral("^[ivxlcdm]+$"),
                                          QRegularExpression::CaseInsensitiveOption);
    for (int i = 0; i < page.paragraphs.size(); ++i) {
        const OcrParagraph &para = page.paragraphs.at(i);
        if (para.text.contains(QLatin1Char('\n')) || para.text.size() > 80) continue;
        if (para.kind == QLatin1String("caption") || para.kind == QLatin1String("table")
            || para.kind == QLatin1String("formula") || para.kind == QLatin1String("listing")) {
            continue;
        }
        const bool atTop = para.box.top() <= top + 1.5 * body;
        const bool atBottom = para.box.bottom() >= bottom - 1.5 * body;
        if (!atTop && !atBottom) continue;
        // Running heads are body size or smaller; a chapter title is not.
        QVector<qreal> heights;
        QVector<qreal> all;
        for (const OcrWord &word : wordsOf(page, para)) {
            all.append(word.box.height());
            if (hasLetter(word.text)) heights.append(word.box.height());
        }
        if (medianOf(heights.isEmpty() ? all : heights) > body * 1.6) continue;
        // "xii Contents" and "Contents xiii" are the same head.
        QStringList tokens = para.text.simplified().split(QLatin1Char(' '));
        auto pageNumber = [&](const QString &token) {
            return token.size() <= 6 && roman.match(token).hasMatch();
        };
        if (tokens.size() > 1 && pageNumber(tokens.first())) tokens.removeFirst();
        if (tokens.size() > 1 && pageNumber(tokens.last())) tokens.removeLast();
        QString key;
        for (const QChar c : tokens.join(QString())) {
            if (c.isLetter()) key += c.toLower();
        }
        if (roman.match(key).hasMatch() && key.size() <= 6) key.clear();
        bool digits = false;
        for (const QChar c : para.text) digits = digits || c.isDigit();
        if (key.isEmpty() && !digits && !roman.match(para.text.trimmed()).hasMatch()) continue;
        // A numbered head is furniture even when its words never repeat.
        edges.append({i, key, numberedHead(para.text)});
    }
    return edges;
}

QVector<int> furniture(const OcrPage &page, const QHash<QString, int> &edgeKeyPages)
{
    QVector<int> result;
    for (const EdgeLine &edge : edgeLines(page)) {
        if (edge.key.isEmpty() || edge.numberedHead || edgeKeyPages.value(edge.key) >= 2) {
            result.append(edge.paragraph);
        }
    }
    return result;
}

void learnWords(const OcrPage &page, QHash<QString, int> *counts)
{
    for (const OcrWord &word : page.words) {
        if (word.confidence < 88) continue;
        const QString letters = lettersOf(word.text);
        if (letters.size() >= 3) ++(*counts)[letters];
    }
}

QVector<QRectF> tangledPages(const OcrPage &page)
{
    QVector<QRectF> regions;
    if (page.overlay || page.paragraphs.size() < 5) return regions;
    const qreal body = bodyHeight(page);
    if (body <= 0) return regions;
    const QVector<QPair<qreal, qreal>> sides = bookPages(page, body);
    for (const auto &side : sides) {
        auto onSide = [&](const QRectF &box) {
            return box.center().x() >= side.first && box.center().x() < side.second;
        };
        struct Piece { QRectF box; int words; bool tangled; };
        QVector<Piece> pieces;
        QRectF region;
        int words = 0, entries = 0;
        for (const OcrParagraph &para : page.paragraphs) {
            if (!onSide(para.box) || para.kind == QLatin1String("margin")) continue;
            region |= para.box;
            if (para.kind == QLatin1String("formula") || para.kind == QLatin1String("table")) continue;
            const int count = int(wordsOf(page, para).size());
            if (count < 5) continue;
            pieces.append({para.box, count, false});
            words += count;
            if (para.kind == QLatin1String("listing")) entries += count;
        }
        int crossings = 0;
        for (int i = 0; i < pieces.size(); ++i) {
            for (int j = i + 1; j < pieces.size(); ++j) {
                const QRectF shared = pieces.at(i).box.intersected(pieces.at(j).box);
                const qreal smaller = qMin(pieces.at(i).box.width() * pieces.at(i).box.height(),
                                           pieces.at(j).box.width() * pieces.at(j).box.height());
                if (shared.width() * shared.height() <= 0.25 * smaller) continue;
                ++crossings;
                pieces[i].tangled = pieces[j].tangled = true;
            }
        }
        int tangled = 0;
        for (const Piece &piece : std::as_const(pieces)) tangled += piece.tangled ? piece.words : 0;
        if (crossings < 5 || tangled * 5 < words * 2) continue;
        // An index: its columns touch, but each entry still reads on its own.
        if (entries * 2 >= words) continue;
        for (const QRectF &visual : page.visuals) {
            if (onSide(visual)) region |= visual;
        }
        regions.append(region.adjusted(-0.5 * body, -0.5 * body, 0.5 * body, 0.5 * body)
                           .intersected(QRectF(QPointF(0, 0), page.pageSize)));
    }
    return regions;
}

OcrPage withScans(const OcrPage &page, const QVector<QRectF> &tangled, const QSet<QString> &vocabulary)
{
    if (page.overlay) return page;
    OcrPage out = page;
    const qreal body = bodyHeight(page);
    QVector<char> shown(tangled.size(), 0);
    for (OcrParagraph &para : out.paragraphs) {
        if (para.kind == QLatin1String("margin")) continue;
        int region = -1;
        for (int r = 0; r < tangled.size() && region < 0; ++r) {
            if (tangled.at(r).contains(para.box.center())) region = r;
        }
        if (region >= 0) {
            // The whole book page once, in the place of its first paragraph.
            para.kind = shown.at(region) ? QStringLiteral("covered") : QStringLiteral("scan");
            if (!shown.at(region)) para.box = tangled.at(region);
            shown[region] = 1;
            continue;
        }
        // Without enough text to know the source's own words, nothing is told
        // apart from names and terms.
        if (vocabulary.size() < 300 || structured(para.kind) || para.kind == QLatin1String("caption")) continue;
        const QVector<OcrWord> words = wordsOf(page, para);
        if (words.isEmpty()) continue;
        int confidence = 0, real = 0, known = 0;
        bool figures = false;
        for (const OcrWord &word : words) {
            confidence += word.confidence;
            for (const QChar c : word.text) {
                figures = figures || c.isDigit() || c == QLatin1Char('_') || markChar(c.unicode(), nullptr);
            }
            const QString letters = lettersOf(word.text);
            if (letters.size() < 3) continue;
            ++real;
            known += vocabulary.contains(letters) ? 1 : 0;
        }
        confidence /= int(words.size());
        const bool strange = confidence < 75 && known * 2 < qMax(1, real);
        const bool unsure = confidence < 70 && words.size() >= 8;
        if (!strange && !unsure) continue;
        const qreal height = para.box.height();
        if ((words.size() <= 2 && para.box.width() * height < 2.2 * body * body)
            || height < (words.size() == 1 ? 0.8 : 0.62) * body) {
            para.kind = QStringLiteral("margin"); // a speck, or a line cut off by the scan's edge
        } else {
            // Mathematics read as text is a formula crop, so its formulas are
            // read and set as type; words are simply shown as printed.
            para.kind = figures ? QStringLiteral("formula") : QStringLiteral("scan");
        }
    }
    out.visuals.removeIf([&](const QRectF &visual) {
        return std::any_of(tangled.cbegin(), tangled.cend(),
                           [&](const QRectF &region) { return region.contains(visual.center()); });
    });
    return out;
}

OcrPage withDisplays(const OcrPage &page, const QVector<QRectF> &displays)
{
    if (displays.isEmpty()) return page;
    OcrPage out = page;
    out.paragraphs.clear();
    QVector<char> placed(displays.size(), 0);
    int nextWord = 0; // words and paragraphs both run in text order
    QVector<OcrWord> words = page.words;
    std::stable_sort(words.begin(), words.end(), [](const OcrWord &a, const OcrWord &b) {
        return a.start < b.start;
    });
    QVector<int> order(page.paragraphs.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        return page.paragraphs.at(a).start < page.paragraphs.at(b).start;
    });
    QVector<QPair<int, int>> range(page.paragraphs.size(), {0, 0});
    for (const int p : order) {
        const OcrParagraph &para = page.paragraphs.at(p);
        while (nextWord < words.size() && words.at(nextWord).start < para.start) ++nextWord;
        const int first = nextWord;
        while (nextWord < words.size() && words.at(nextWord).end <= para.end) ++nextWord;
        range[p] = {first, nextWord};
    }
    for (int p = 0; p < page.paragraphs.size(); ++p) {
        const OcrParagraph &para = page.paragraphs.at(p);
        const auto [first, last] = range.at(p);
        QVector<int> owner(last - first, -1);
        bool any = false;
        const bool crop = para.kind == QLatin1String("formula") || para.kind == QLatin1String("table")
            || para.kind == QLatin1String("listing");
        for (int w = first; !crop && w < last; ++w) {
            const QPointF center = words.at(w).box.center();
            for (int d = 0; d < displays.size(); ++d) {
                if (!displays.at(d).adjusted(-2, -2, 2, 2).contains(center)) continue;
                owner[w - first] = d;
                any = true;
                break;
            }
        }
        if (!any) {
            out.paragraphs.append(para);
            continue;
        }
        // The rest of the formula's row: its number, or a word beside it.
        for (int w = first; w < last; ++w) {
            if (owner.at(w - first) >= 0) continue;
            const QRectF box = words.at(w).box;
            for (int d = 0; d < displays.size() && owner.at(w - first) < 0; ++d) {
                if (!owner.contains(d)) continue;
                const qreal shared = qMin(box.bottom(), displays.at(d).bottom())
                    - qMax(box.top(), displays.at(d).top());
                if (shared >= 0.6 * box.height()) owner[w - first] = d;
            }
        }
        auto append = [&](int from, int to, int display) { // words [from, to)
            if (from >= to) return;
            OcrParagraph piece = para;
            piece.start = words.at(from).start;
            piece.end = words.at(to - 1).end;
            piece.text = page.text.mid(piece.start, piece.end - piece.start);
            piece.box = {};
            for (int w = from; w < to; ++w) piece.box |= words.at(w).box;
            if (display >= 0) {
                piece.kind = QStringLiteral("formula");
                piece.box |= displays.at(display);
            }
            out.paragraphs.append(piece);
        };
        for (int w = first; w < last;) {
            const int d = owner.at(w - first);
            int end = w + 1;
            while (end < last && owner.at(end - first) == d) ++end;
            if (d < 0) {
                append(w, end, -1);
            } else if (!placed.at(d)) {
                placed[d] = 1;
                append(w, end, d);
            } else {
                // More of a formula already cut (a fraction's other line):
                // the crop shows it, so it only widens that crop.
                for (OcrParagraph &piece : out.paragraphs) {
                    if (piece.kind == QLatin1String("formula") && piece.box.contains(displays.at(d))) {
                        for (int k = w; k < end; ++k) piece.box |= words.at(k).box;
                        break;
                    }
                }
            }
            w = end;
        }
    }
    return out;
}

} // namespace OcrLayout
