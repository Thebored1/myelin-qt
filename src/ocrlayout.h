#pragma once

#include "ocr.h"

#include <QHash>
#include <QSet>
#include <QVector>

// Layout repair for Tesseract output. The OCR cache keeps Tesseract's raw
// page (its recipe is the cache key); every reader gets the refined page,
// computed here deterministically on load. Improving this layer therefore
// never re-runs recognition: bump kLayoutVersion and the block recipe.
namespace OcrLayout {

inline constexpr quint32 kLayoutVersion = 3; // 3: contents and index lines are text

// Pure: same raw page -> same refined page. Keeps Tesseract's paragraph
// (reading) order, drops speck/garbage words and words lying on figures,
// grows figures over their labels, keeps Tesseract's lines, re-joins
// paragraphs whose first line Tesseract split off, and classifies kinds by
// letter height. Text, paragraph and word offsets stay mutually exact.
OcrPage refine(const OcrPage &raw);

// The printed book pages of a scan that are a table of contents (page units):
// rows ending in a column of page numbers, or headed "Contents". Tesseract
// loses many of their numbers in its automatic page mode; Ocr::recognize reads
// these regions again row by row. Pure; empty for ordinary pages.
QVector<QRectF> contentsRegions(const OcrPage &raw);

// Typical body letter height of a page in page units (median word box
// height of confident words); 0 when the page has no words.
qreal bodyHeight(const OcrPage &page);

// The page with every displayed formula of `displays` (page units, from the
// formula detector) that Tesseract read as prose as a paragraph of its own,
// kind "formula". The page text and all offsets stay as they are: a paragraph
// is only cut around the formula's lines. Words on the formula's own row (its
// number) go with it. Pure.
OcrPage withDisplays(const OcrPage &page, const QVector<QRectF> &displays);

// Where the text of a scan is not worth reading, Liquid shows the scan.
// Counts a page's surely read words (three letters up, lowercased).
void learnWords(const OcrPage &page, QHash<QString, int> *counts);
// Book pages whose lines Tesseract tore apart (a page lying askew, close
// columns): many of their paragraphs lie across each other. Pure.
QVector<QRectF> tangledPages(const OcrPage &page);
// The page with each tangled book page as one paragraph of kind "scan" (its
// other paragraphs "covered"), and unsure paragraphs of words the source does
// not otherwise use as "scan", or "formula" when mathematics; specks become
// "margin". Text and offsets stay as they are. Pure.
OcrPage withScans(const OcrPage &page, const QVector<QRectF> &tangled, const QSet<QString> &vocabulary);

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
