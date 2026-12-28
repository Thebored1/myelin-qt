#pragma once

#include "formulaengine.h"
#include "ocr.h"

#include <QPair>
#include <QString>
#include <QVector>

#include "fpdfview.h"

// The text layer of a PDF page in the shape OCR pages have, so that formula
// readings find their place in native text as they do in scanned text.
// Offsets are QtPdf's page-text offsets, boxes come from pdfium.
struct PdfTextPage
{
    OcrPage letters; // one "word" per character: edges fall exactly
    OcrPage words;
    // Per entry of letters.words: how it is set. A null letter is no letter
    // (a digit, a sign, a piece of a big operator).
    QVector<FormulaLatex::SetLetter> styles;
    bool valid = false;
};

// `prose`: the character ranges Liquid shows as text (its paragraphs). The
// caller holds Pdfium::mutex().
PdfTextPage readPdfTextPage(FPDF_DOCUMENT document, int page, const QString &qtText,
                            const QVector<QPair<int, int>> &prose);
