#include "ocroverlay.h"

#include <algorithm>

namespace OcrOverlay {

namespace {

constexpr int kMinConfidence = 70;

QString letters(const QString &text)
{
    QString out;
    for (const QChar c : text) {
        if (c.isLetterOrNumber()) out += c.toLower();
    }
    return out;
}

// Shared area as a part of the smaller box.
qreal overlap(const QRectF &a, const QRectF &b)
{
    const QRectF both = a.intersected(b);
    const qreal smaller = qMin(a.width() * a.height(), b.width() * b.height());
    return smaller > 0 ? both.width() * both.height() / smaller : 0;
}

bool sameLine(const QRectF &a, const QRectF &b)
{
    const qreal tall = qMax(a.height(), b.height());
    const qreal small = qMin(a.height(), b.height());
    const qreal shared = qMin(a.bottom(), b.bottom()) - qMax(a.top(), b.top());
    const qreal gap = qMax(a.left(), b.left()) - qMin(a.right(), b.right());
    return shared >= 0.5 * small && gap < 1.5 * tall && tall < 3 * small;
}

bool nextLine(const QRectF &a, const QRectF &b)
{
    const qreal tall = qMax(a.height(), b.height());
    const qreal gap = qMax(a.top(), b.top()) - qMin(a.bottom(), b.bottom());
    const qreal shared = qMin(a.right(), b.right()) - qMax(a.left(), b.left());
    return shared > 0 && gap < 1.2 * tall && tall < 2 * qMin(a.height(), b.height());
}

// Groups 0..n-1 by a symmetric relation (n is a picture's few words).
template <typename Related>
QVector<QVector<int>> groups(int n, Related related)
{
    QVector<QVector<int>> out;
    QVector<char> seen(n, 0);
    for (int i = 0; i < n; ++i) {
        if (seen.at(i)) continue;
        QVector<int> group{i};
        seen[i] = 1;
        for (int g = 0; g < group.size(); ++g) {
            for (int j = 0; j < n; ++j) {
                if (seen.at(j) || !related(group.at(g), j)) continue;
                seen[j] = 1;
                group.append(j);
            }
        }
        out.append(group);
    }
    return out;
}

QVector<OcrWord> bestReading(const QVector<QVector<OcrWord>> &readings, qreal *score)
{
    QVector<OcrWord> best;
    *score = 0;
    for (const QVector<OcrWord> &reading : readings) {
        QVector<OcrWord> kept;
        QVector<OcrWord> rest;
        for (const OcrWord &word : reading) {
            const QString key = letters(word.text);
            if (key.isEmpty() || word.confidence < kMinConfidence) continue;
            // Texture reads as a different word at every threshold; lettering
            // reads the same, or scores high.
            int agreeing = 0;
            for (const QVector<OcrWord> &other : readings) {
                agreeing += std::any_of(other.cbegin(), other.cend(), [&](const OcrWord &o) {
                    return o.confidence >= 50 && letters(o.text) == key
                        && overlap(o.box, word.box) > 0.5;
                });
            }
            const bool trusted = (key.size() >= 3 && agreeing >= 2)
                || (key.size() >= 4 && word.confidence >= 85);
            (trusted ? kept : rest).append(word);
        }
        if (kept.isEmpty()) continue;
        // Short words count beside a trusted one, longer ones also on the
        // line above or below it.
        for (bool grew = true; grew;) {
            grew = false;
            for (int i = rest.size() - 1; i >= 0; --i) {
                const OcrWord word = rest.at(i);
                const bool longWord = letters(word.text).size() >= 5;
                if (!std::any_of(kept.cbegin(), kept.cend(), [&](const OcrWord &k) {
                        return sameLine(word.box, k.box) || (longWord && nextLine(word.box, k.box));
                    })) {
                    continue;
                }
                kept.append(word);
                rest.removeAt(i);
                grew = true;
            }
        }
        qreal total = 0;
        for (const OcrWord &word : std::as_const(kept)) {
            total += letters(word.text).size() * (word.confidence - 50) / 50.0;
        }
        if (total > *score) {
            *score = total;
            best = kept;
        }
    }
    return best;
}

} // namespace

QImage mask(const QImage &image, bool light, int threshold, qreal scale)
{
    if (image.isNull()) return {};
    QImage out(image.width() + 2 * kMargin, image.height() + 2 * kMargin, QImage::Format_Grayscale8);
    if (out.isNull()) return {};
    out.fill(255);
    qint64 ink = 0;
    for (int y = 0; y < image.height(); ++y) {
        const QRgb *source = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        uchar *target = out.scanLine(y + kMargin) + kMargin;
        for (int x = 0; x < image.width(); ++x) {
            const QRgb c = light ? source[x] : ~source[x];
            if (qMin(qRed(c), qMin(qGreen(c), qBlue(c))) >= threshold) {
                target[x] = 0;
                ++ink;
            }
        }
    }
    const qint64 area = qint64(image.width()) * image.height();
    if (ink * 2000 < area || ink * 10 > area * 9) return {};
    if (qFuzzyCompare(scale, 1.0)) return out;
    return out.scaled(qMax(1, qRound(out.width() * scale)), qMax(1, qRound(out.height() * scale)),
                      Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

QVector<OcrWord> choose(const QVector<QVector<OcrWord>> &light,
                        const QVector<QVector<OcrWord>> &dark)
{
    qreal lightScore = 0;
    qreal darkScore = 0;
    QVector<OcrWord> words = bestReading(light, &lightScore);
    QVector<OcrWord> other = bestReading(dark, &darkScore);
    if (darkScore > lightScore) words.swap(other);
    const int count = int(words.size());
    for (const OcrWord &word : std::as_const(other)) {
        const bool covered = std::any_of(words.cbegin(), words.cbegin() + count,
            [&](const OcrWord &w) { return overlap(w.box, word.box) > 0.3; });
        if (!covered) words.append(word);
    }
    return words;
}

void compose(const QVector<OcrWord> &words, OcrPage *page)
{
    page->text.clear();
    page->paragraphs.clear();
    page->words.clear();

    struct Line { QVector<int> words; QRectF box; };
    QVector<Line> lines;
    for (QVector<int> &group : groups(int(words.size()), [&](int a, int b) {
             return sameLine(words.at(a).box, words.at(b).box);
         })) {
        std::sort(group.begin(), group.end(), [&](int a, int b) {
            return words.at(a).box.left() < words.at(b).box.left();
        });
        QRectF box;
        for (int i : std::as_const(group)) box = box.united(words.at(i).box);
        lines.append({group, box});
    }
    std::sort(lines.begin(), lines.end(), [](const Line &a, const Line &b) {
        return a.box.top() < b.box.top();
    });
    for (QVector<int> &group : groups(int(lines.size()), [&](int a, int b) {
             return nextLine(lines.at(a).box, lines.at(b).box);
         })) {
        std::sort(group.begin(), group.end());
        if (!page->text.isEmpty()) page->text += QStringLiteral("\n\n");
        OcrParagraph paragraph;
        paragraph.start = int(page->text.size());
        int confidence = 0;
        int count = 0;
        for (int l : std::as_const(group)) {
            if (page->text.size() > paragraph.start) page->text += QLatin1Char('\n');
            const Line &line = lines.at(l);
            for (int k = 0; k < line.words.size(); ++k) {
                if (k > 0) page->text += QLatin1Char(' ');
                OcrWord word = words.at(line.words.at(k));
                word.start = int(page->text.size());
                page->text += word.text;
                word.end = int(page->text.size());
                paragraph.box = paragraph.box.united(word.box);
                confidence += word.confidence;
                ++count;
                page->words.append(word);
            }
        }
        paragraph.end = int(page->text.size());
        paragraph.text = page->text.mid(paragraph.start);
        paragraph.confidence = count > 0 ? confidence / count : 0;
        page->paragraphs.append(paragraph);
    }
}

} // namespace OcrOverlay
