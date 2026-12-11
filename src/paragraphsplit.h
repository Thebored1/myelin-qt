#pragma once

#include <QString>
#include <QVector>

// One paragraph of a PDF page. start/end are page-local character offsets
// into QPdfDocument::getAllText(page), the same coordinate system anchors
// use, so a hit can be highlighted with QPdfSelection and pinned as a quote.
struct PdfParagraph
{
    int page = 0;
    int start = 0;
    int end = 0;
    QString text; // exactly pageText.mid(start, end - start)
};

namespace ParagraphSplit {

QVector<PdfParagraph> splitPage(const QString &pageText, int page);

// Text sent to the embedding model: whitespace collapsed, nothing invented.
QString normalizeForEmbedding(const QString &text);

} // namespace ParagraphSplit