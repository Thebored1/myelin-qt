#include "pdftextpage.h"

#include "pdfiumlib.h"
#include "sourceblock.h"

#include <algorithm>

namespace {

FormulaLatex::SetLetter styleOf(const Pdfium::Api *pdf, FPDF_TEXTPAGE text, int index, QChar c)
{
    using FormulaLatex::SetLetter;
    SetLetter out;
    char name[96] = {0};
    int flags = 0;
    pdf->TextGetFontInfo(text, index, name, sizeof(name) - 1, &flags);
    const QByteArray font = QByteArray(name).toLower();
    auto has = [&](std::initializer_list<const char *> parts) {
        return std::any_of(parts.begin(), parts.end(), [&](const char *part) { return font.contains(part); });
    };
    // Big operators and brackets are "letters" of the extension font.
    if (has({"cmex", "mathextension", "euex", "mtex"})) return out;
    const bool symbols = has({"cmsy", "cmbsy", "mathsymbols", "eusm", "rsfs", "txsy", "pxsy"});
    if (symbols && c == QLatin1Char('>')) {
        out.letter = QChar(0x22A4); // the transpose sign's place in TeX's symbol font
        return out;
    }
    if (!c.isLetter() || c.unicode() > 0x03FF) return out;
    out.letter = c;
    if (symbols) out.style = SetLetter::Script;
    else if (has({"cmmib", "bolditalic", "boldital", "mathitalicbold"})) out.style = SetLetter::BoldItalic;
    else if (has({"cmbx", "cmb1", "bold", "medi"})) out.style = SetLetter::Bold;
    return out;
}

} // namespace

PdfTextPage readPdfTextPage(FPDF_DOCUMENT document, int pageNumber, const QString &qtText,
                            const QVector<QPair<int, int>> &prose)
{
    PdfTextPage out;
    const Pdfium::Api *pdf = Pdfium::api();
    FPDF_PAGE page = pdf && document ? pdf->LoadPage(document, pageNumber) : nullptr;
    if (!page) return out;
    const qreal height = pdf->GetPageHeightF(page);
    out.letters.status = OcrStatus::Recognized;
    out.letters.page = pageNumber;
    out.letters.pageSize = QSizeF(pdf->GetPageWidthF(page), height);
    out.letters.text = qtText;
    out.words = out.letters;
    FPDF_TEXTPAGE text = pdf->TextLoadPage(page);
    const QString mine = Pdfium::pageText(text);
    const QVector<int> map = alignPdfText(mine, qtText);
    QRectF previous;
    bool gap = true;
    for (int i = 0; i < mine.size() && !map.isEmpty(); ++i) {
        const QChar c = mine.at(i);
        if (c.isSpace() || pdf->TextIsGenerated(text, i) == 1) {
            gap = true;
            continue;
        }
        FS_RECTF r {};
        if (!pdf->TextGetLooseCharBox(text, i, &r)) continue;
        const QRectF box(r.left, height - r.top, r.right - r.left, r.top - r.bottom);
        if (box.width() <= 0 || box.height() <= 0) continue;
        OcrWord letter;
        letter.box = box;
        letter.start = map.at(i);
        letter.end = letter.start + 1;
        letter.text = qtText.mid(letter.start, 1);
        if (letter.text.isEmpty()) continue; // past the end of a page text cut short
        letter.confidence = 100;
        out.letters.words.append(letter);
        out.styles.append(styleOf(pdf, text, i, letter.text.at(0)));
        const bool sameLine = !previous.isNull() && box.top() < previous.bottom() && box.bottom() > previous.top()
            && box.left() >= previous.left();
        if (gap || !sameLine || out.words.words.isEmpty() || letter.start != out.words.words.last().end) {
            out.words.words.append(letter);
        } else {
            OcrWord &word = out.words.words.last();
            word.end = letter.end;
            word.text += letter.text;
            word.box |= box;
        }
        gap = false;
        previous = box;
    }
    if (text) pdf->TextClosePage(text);
    pdf->ClosePage(page);
    for (const auto &[start, end] : prose) {
        OcrParagraph para;
        para.start = start;
        para.end = end;
        para.text = qtText.mid(start, end - start);
        for (const OcrWord &word : std::as_const(out.words.words)) {
            if (word.start >= start && word.end <= end) para.box |= word.box;
        }
        out.letters.paragraphs.append(para);
        out.words.paragraphs.append(para);
    }
    out.valid = !out.words.words.isEmpty();
    return out;
}
