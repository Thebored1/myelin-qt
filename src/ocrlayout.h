#pragma once

#include "ocr.h"

#include <QHash>
#include <QVector>

// Layout repair for Tesseract output. The OCR cache keeps Tesseract's raw
// page (its recipe is the cache key); every reader gets the refined page,
// computed here deterministically on load. Improving this layer therefore
// never re-runs recognition: bump kLayoutVersion and the block recipe.
namespace OcrLayout {

inline constexpr quint32 kLayoutVersion = 2;

// Pure: same raw page -> same refined page. Keeps Tesseract's paragraph
// (reading) order, drops speck/garbage words and words lying on figures,
// grows figures over their labels, keeps Tesseract's lines, re-joins
// paragraphs whose first line Tesseract split off, and classifies kinds by
// letter height. Text, paragraph and word offsets stay mutually exact.
OcrPage refine(const OcrPage &raw);

// Typical body letter height of a page in page units (median word box
// height of confident words); 0 when the page has no words.
qreal bodyHeight(const OcrPage &page);

// The page with every displayed formula of `displays` (page units, from the
// formula detector) that Tesseract read as prose as a paragraph of its own,
// kind "formula". The page text and all offsets stay as they are: a paragraph
// is only cut around the formula's lines. Words on the formula's own row (its
// number) go with it. Pure.
OcrPage withDisplays(const OcrPage &page, const QVector<QRectF> &displays);

// Page furniture (running headers, page numbers) can only be told from
// headings across pages: a short single line at the top or bottom edge of
// the text whose letters repeat on other pages' edges, or that is only a
// page number.
struct EdgeLine
{
    int paragraph = -1;
    QString key;      // letters only, lowercased; empty for a page number
    bool numberedHead = false;  // capitalised and carrying a page number
};
QVector<EdgeLine> edgeLines(const OcrPage &page);

// Paragraph indices of `page` that are furniture, given how many pages of
// the document carry each edge key.
QVector<int> furniture(const OcrPage &page, const QHash<QString, int> &edgeKeyPages);

} // namespace OcrLayout
