#pragma once

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QPair>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

// Formula recognition for scanned pages (derived data, like OCR text).
//
// Pipeline per page, all on the formula worker thread:
//  1. PP-DocLayoutV3 (Apache-2.0) finds display/inline formulas and equation
//     numbers on the page render; a scan with two book pages side by side is
//     also searched one page at a time.
//  2. Each formula that belongs to a formula block of the page is cut out of
//     the render with connected-component trimming: ink mostly outside the
//     detector box (neighbouring lines and words) is whitened, glyphs at
//     letter spacing that the box clipped are taken back in.
//  3. Two readers read it independently ("a" and "b"): Pix2Text MFR 1.5 and
//     MFR 1.0 (MIT) trained further on formulas set and worn like old books
//     (tools/formula-training); greedy decoding with token probabilities.
//     Where they differ, both also read four slightly altered views of the
//     crop and the most frequent reading is shown (still flagged).
//  4. Agreement (normalised LaTeX), confidence and a render-and-compare
//     score decide whether the reading is trusted or flagged for review;
//     that status is computed when read, never stored.
//
// Models ship with the app (resources/formula-models, installed under
// share/myelin-notes/models/formula) and are pinned by SHA-256 in
// resources/formula-models.json. Without them, formulas stay scan crops.

struct FormulaReading
{
    QString latex;
    double meanProb = 0;   // geometric mean of chosen-token probabilities
    double minProb = 0;    // least confident token
    int tokens = 0;
};

struct FormulaRecord
{
    int page = 0;
    int index = 0;          // reading order on the page
    QString kind;           // "display", "inline" or "block" (detector missed it)
    QRectF box;             // page points (PDF) or image pixels
    QString latexA;         // first reader
    QString latexB;         // second reader
    double probA = 0;
    double probB = 0;
    double minA = 0;
    double minB = 0;
    double matchA = -1;     // render-and-compare similarity of A, -1 does not render
    double matchB = -1;
    // When the readers differ, both read four more views of the crop (margins,
    // stroke weight); how many of the ten readings each candidate got.
    int votesA = 0;
    int votesB = 0;
    // Only the first reader has read it so far (shown at once; never stored).
    bool partial = false;

    bool agreed() const;
    // The reading shown and copied when no correction exists.
    QString best() const;
    double bestMatch() const;
};

struct FormulaDetection
{
    QRectF box;             // page units
    QString label;          // display_formula, inline_formula, formula_number, ...
    float score = 0;
};

namespace FormulaLatex {
// Canonical symbol sequence for comparing readings: spacing, sizing, font
// family and environment layout are dropped; bold, symbols and structure stay.
QString normalize(const QString &latex);
// The same without the sentence's punctuation after the formula, which is not
// part of it (some books set the full stop raised, beside a fraction bar).
QString comparable(const QString &latex);
bool agree(const QString &a, const QString &b);
// The reading has a sign both recognisers are known to see where this kind of
// book prints something else: \\dagger for a small 1/2 or a bold t, \\sharp
// for a fraction, \\bullet for a bold letter, D_x for a worn D_\\infty. Never trusted, even when both
// agree on it. Adjoints (A^\\dagger) and subscripts are left alone.
bool misread(const QString &latex);
// How many things speak against a reading; decides between two that differ.
int doubts(const QString &latex);
// How a letter of a formula is set, as far as the PDF's own fonts tell.
struct SetLetter
{
    QChar letter;                    // Latin or Greek; '\u22A4' for a transpose sign
    enum Style { Plain, BoldItalic, Bold, Script } style = Plain;
};
// A reading of a formula from a page with a text layer, with bold and script
// letters as the page's fonts have them; recognisers often drop them. Only
// when the reading has exactly the page's letters, else unchanged.
QString withPageStyles(const QString &latex, const QVector<SetLetter> &letters, bool *confirmed = nullptr);
// The recognisers' spaced token output written as ordinary LaTeX
// ("1 8 0 ^ { \\circ }" -> "180^{\\circ}"). Math mode ignores those spaces,
// so the formula is unchanged; a space stays only after a control word that
// is followed by a letter.
QString tidy(const QString &latex);
// A crop that holds only a letter or two has no line to judge height by, and
// is sometimes read as a lone superscript or subscript ("^ { b ) }"). A script
// needs something to stand on, so such a reading is its content.
QString unscripted(const QString &latex);
} // namespace FormulaLatex

namespace FormulaImage {
// Pillow-compatible separable resample (bicubic a = -0.5 with antialiasing,
// 8-bit fixed point, horizontal pass first), so the models see exactly the
// input they were evaluated with. `gray` is Format_Grayscale8.
QImage resizeBicubic(const QImage &gray, int width, int height);
// Cut `box` (page units, `scale` pixels per unit) out of a grayscale page
// render, keeping only ink that belongs to it. Null when nothing is left.
// `lineCap` = height of one text line in page units (12 for PDF points).
QImage cutFormula(const QImage &gray, qreal scale, const QRectF &box, qreal lineCap = 12);
// A letter read on its own whose capital has the same shape (c o s u v w x z):
// the recognisers see every crop at one size, so its case is told by its
// height against the other letters of its line on the page. The reading with
// the right case; unchanged when it is not such a letter or the line gives no
// scale. `box` in page units.
QString withLetterCase(const QImage &gray, qreal scale, const QRectF &box, const QString &latex);
// Four slightly different views of a crop (margins, thicker, thinner, softer
// strokes) for settling a disagreement between the readers.
QVector<QImage> alternativeViews(const QImage &crop);
} // namespace FormulaImage

namespace FormulaModels {
struct File
{
    QString role;
    QString filename;
    qint64 sizeBytes = 0;
    QString sha256;
};
QJsonObject manifest();
QVector<File> files();
// Where the models may be, in order: $MYELIN_FORMULA_MODELS alone if set, else
// the installed app's share folder, the source tree, AppDataLocation.
QStringList directories();
// Paths by role when every pinned file is present with the right size.
bool locate(QHash<QString, QString> *paths, QString *error = nullptr);
// Pipeline + model identity; changes whenever a model or the pipeline does.
QString recipe();
} // namespace FormulaModels

// Byte-level BPE decoder for the recognisers' tokenizer.json.
class FormulaTokenizer
{
public:
    bool load(const QString &path, bool cleanUpSpaces, QString *error = nullptr);
    QString decode(const QVector<qint64> &ids) const;
    int size() const { return int(m_tokens.size()); }

private:
    QVector<QString> m_tokens;
    QVector<bool> m_special;
    bool m_cleanUp = false;
};

class FormulaEngine
{
public:
    FormulaEngine();
    ~FormulaEngine();

    // Verifies the pinned models (SHA-256, once) and loads the sessions.
    bool init(QString *error = nullptr, const std::atomic<bool> *cancel = nullptr);
    bool ready() const;

    QVector<FormulaDetection> detect(const QImage &gray, qreal scale,
                                     const std::atomic<bool> *cancel = nullptr,
                                     QString *error = nullptr);
    // model 0 = first reader (a), 1 = second reader (b)
    FormulaReading read(int model, const QImage &crop, const std::atomic<bool> *cancel = nullptr,
                        QString *error = nullptr);

    // Every formula of one page: those of `formulaBlocks` (page units), the
    // other displayed ones (the page layout takes many for prose or figures) and
    // those inside sentences, in reading order, read by both models. `scale` = pixels per unit of
    // `gray`; `lineCap` = one text line in units (12 for PDF points). Returns false when cancelled or on a model error.
    // `partial`, when set, gets every record of the page as it stands (unread
    // ones empty, unfinished ones flagged partial): after each first-pass
    // reading of the crops and displays, and with `cropsDone` once those are
    // settled. The formulas inside sentences are read last.
    // Regions of the next pages that hold no mathematics whatever they look
    // like (program code): detections there are not read.
    void setExcluded(const QVector<QRectF> &boxes);
    bool processPage(const QImage &gray, qreal scale, qreal lineCap, int page,
                     const QVector<QRectF> &formulaBlocks, QVector<FormulaRecord> *out,
                     const std::atomic<bool> *cancel = nullptr, QString *error = nullptr,
                     const std::function<void(const QVector<FormulaRecord> &, bool cropsDone)> &partial = {});

    // The book pages of a scan that has two side by side, cut to their printed
    // height; empty for a single page. Told by the print (wider than tall,
    // with an empty gap near the middle), not by the sheet's shape. Pure.
    static QVector<QRect> printedPages(const QImage &gray);
    // Formulas found page by page, plus those only the whole scan showed. Pure.
    static QVector<FormulaDetection> mergeDetections(QVector<FormulaDetection> pages,
                                                     const QVector<FormulaDetection> &whole);

    // Settles a disagreement: `readings` are every reading of the formula, the
    // two in `record` included. The most frequent one becomes a candidate of
    // `record` if it was not, and the votes are set. Pure.
    static void settle(FormulaRecord *record, const QVector<QPair<int, FormulaReading>> &readings);

    // Which detector formulas belong to which formula blocks (pure; tests).
    static QVector<FormulaRecord> assign(const QVector<FormulaDetection> &detections,
                                         const QVector<QRectF> &formulaBlocks, int page,
                                         bool everyDisplay = false, bool everyInline = false);

    // Render-and-compare hook: similarity in [0, 1] of the LaTeX rendered
    // next to the scan crop, or -1 when it cannot be rendered.
    // `display` renders display style (limits above/below big operators).
    static double renderMatch(const QString &latex, const QImage &crop, bool display = false);

private:
    QVector<FormulaDetection> detectRegion(const QImage &gray, qreal scale,
                                           const std::atomic<bool> *cancel, QString *error);

    struct Private;
    std::unique_ptr<Private> d;
};
