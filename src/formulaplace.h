#pragma once

#include "formulaengine.h"
#include "ocr.h"

#include <QImage>
#include <QRectF>
#include <QString>
#include <QVector>

// Where a page's formula readings belong in its text, so that the Liquid view
// can set them as type instead of showing the scan. Derived, never an anchor:
// the page text and its offsets stay exactly the OCR's.
struct FormulaPlacement
{
    struct Word
    {
        QRectF box;
        QString text;
        int confidence = 0;
        int start = -1;     // page-text offset
    };
    // A formula inside a sentence takes the place of these characters of the
    // page text; start == end when OCR read nothing there.
    struct Span
    {
        int record = -1;
        int start = 0;
        int end = 0;
    };
    // Ink neither a formula nor an OCR word accounts for. A crop holding some
    // is never replaced by its readings: something would go missing.
    QVector<QRectF> strays;
    // OCR words outside every formula: a crop's equation numbers, its "and".
    QVector<Word> words;
    QVector<Span> spans;
    // False while the page's formulas are still being read.
    bool complete = true;
};

namespace FormulaPlace {

// Pure. `lineCap` = one text line in page units (12 for PDF points),
// `scale` = pixels of `gray` per page unit.
QVector<QRectF> strayInk(const QImage &gray, qreal scale, qreal lineCap,
                         const QVector<FormulaRecord> &records, const OcrPage &text);

// Pure: spans and loose words (strays are left empty). A formula whose edge
// falls inside an OCR word gets no span: the OCR text stays.
// `words`, when given, are the page's whole words, `text` holding its single
// letters (native text: PdfTextPage).
FormulaPlacement place(const QVector<FormulaRecord> &records, const OcrPage &text,
                       const OcrPage *words = nullptr);

// A word that may stand beside a typeset formula as read: an equation number
// or a plain word, read with confidence.
bool plainWord(const FormulaPlacement::Word &word);

} // namespace FormulaPlace
