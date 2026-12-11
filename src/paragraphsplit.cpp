#include "paragraphsplit.h"

#include <QRegularExpression>

namespace {

struct Range { int start; int end; };

bool blank(const QString &text, int start, int end)
{
    for (int i = start; i < end; ++i) {
        if (!text.at(i).isSpace()) return false;
    }
    return true;
}

// Split [start,end) at sentence ends once it grows past `soft`, never past
// `hard`. Returns the ranges in order.
QVector<Range> sentenceChunks(const QString &text, int start, int end)
{
    constexpr int soft = 900;
    constexpr int hard = 1500;
    QVector<Range> out;
    int from = start;
    while (from < end) {
        int limit = qMin(from + hard, end);
        if (limit == end) {
            out.append({from, end});
            break;
        }
        int cut = -1;
        // Prefer the last sentence boundary between soft and hard; a full
        // stop followed by whitespace is the strongest signal.
        for (int i = qMin(from + soft, limit - 1); i < limit; ++i) {
            const QChar c = text.at(i);
            if ((c == QLatin1Char('.') || c == QLatin1Char('!') || c == QLatin1Char('?'))
                && (i + 1 >= end || text.at(i + 1).isSpace())) {
                cut = i + 1;
            }
        }
        if (cut < 0) {
            // No sentence end: cut at a word boundary near the soft limit.
            for (int i = qMin(from + soft, limit - 1); i < limit; ++i) {
                if (text.at(i).isSpace()) cut = i;
            }
        }
        if (cut <= from) cut = limit;
        out.append({from, cut});
        from = cut;
    }
    return out;
}

} // namespace

QVector<PdfParagraph> ParagraphSplit::splitPage(const QString &pageText, int page)
{
    QVector<Range> blocks;
    int lineStart = 0;
    int blockStart = 0;
    bool haveBlock = false;
    for (int i = 0; i <= pageText.size(); ++i) {
        const bool atEnd = i == pageText.size();
        if (!atEnd && pageText.at(i) != QLatin1Char('\n') && pageText.at(i) != QLatin1Char('\r')) {
            continue;
        }
        const int lineEnd = i;
        // \r\n: the following \n produces an empty line, which is fine.
        if (blank(pageText, lineStart, lineEnd)) {
            if (haveBlock && blockStart < lineStart) {
                blocks.append({blockStart, lineStart});
            }
            haveBlock = false;
        } else if (!haveBlock) {
            blockStart = lineStart;
            haveBlock = true;
        }
        lineStart = i + 1;
    }
    if (haveBlock) {
        blocks.append({blockStart, pageText.size()});
    }
    if (blocks.isEmpty() && !pageText.trimmed().isEmpty()) {
        blocks.append({0, pageText.size()});
    }

    // Trim, merge tiny fragments (headings, captions) into the following
    // block, and leave one-text-page documents usable.
    QVector<Range> merged;
    for (int i = 0; i < blocks.size(); ++i) {
        Range r = blocks.at(i);
        while (r.start < r.end && pageText.at(r.start).isSpace()) ++r.start;
        while (r.end > r.start && pageText.at(r.end - 1).isSpace()) --r.end;
        if (r.start >= r.end) continue;
        if (!merged.isEmpty() && r.end - r.start < 90
            && merged.last().end - merged.last().start + (r.end - r.start) < 1600) {
            merged.last().end = r.end;
            continue;
        }
        if (i + 1 < blocks.size() && r.end - r.start < 90) {
            Range next = blocks.at(i + 1);
            while (next.start < next.end && pageText.at(next.start).isSpace()) ++next.start;
            if (next.start < next.end && next.end - r.start < 1600) {
                blocks[i + 1].start = r.start;
                continue;
            }
        }
        merged.append(r);
    }

    QVector<PdfParagraph> out;
    for (const Range &range : merged) {
        for (const Range &chunk : sentenceChunks(pageText, range.start, range.end)) {
            int start = chunk.start;
            int end = chunk.end;
            while (start < end && pageText.at(start).isSpace()) ++start;
            while (end > start && pageText.at(end - 1).isSpace()) --end;
            if (end - start < 40) continue;
            PdfParagraph paragraph;
            paragraph.page = page;
            paragraph.start = start;
            paragraph.end = end;
            paragraph.text = pageText.mid(start, end - start);
            out.append(paragraph);
        }
    }
    return out;
}

QString ParagraphSplit::normalizeForEmbedding(const QString &text)
{
    QString normalized = text.simplified();
    // pdfium marks words hyphenated across lines with U+FFFE; rejoin them so
    // the embedding sees "research", not "re search".
    normalized.replace(QChar(0xFFFE), QString());
    normalized.replace(QChar(0x00AD), QString());
    return normalized;
}