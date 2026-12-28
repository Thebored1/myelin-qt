// Formula recognition: normalisation, image pre-processing, detection
// assignment, tokenizer, stores (schema versions, golden snapshot), history of
// corrections across restarts, the Liquid text layer, and (when the pinned
// models are installed) the real recognisers on a scanned crop.

#include "formulaengine.h"
#include "formulaindex.h"
#include "formulareview.h"
#include "formulastore.h"
#include "historystore.h"
#include "latexrender.h"
#include "liquidview.h"
#include "onnxlib.h"
#include "pdfiumlib.h"
#include "pdftextpage.h"
#include "theme.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QPageSize>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QPdfWriter>
#include <QPushButton>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QScrollBar>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <memory>

#include <sqlite3.h>

class FormulaTest : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
    }

    void normalizeAgreement()
    {
        using FormulaLatex::agree;
        // Spacing, bracing, font family and environment layout are style.
        QVERIFY(agree(QStringLiteral("\\angle \\, B I C \\, = \\, 9 0 ^ { \\circ } \\, + \\, \\frac { 1 } { 2 } A ,"),
                      QStringLiteral("\\angle B I C = 9 0 ^ { \\circ } \\, + \\, { \\frac { 1 } { 2 } } A,")));
        QVERIFY(agree(QStringLiteral("{ \\bf r } + a { \\bf p }"), QStringLiteral("\\mathbf { r } + a \\mathbf { p }")));
        QVERIFY(agree(QStringLiteral("\\mathrm { s i n } A"), QStringLiteral("\\sin A")));
        QVERIFY(agree(QStringLiteral("r \\leqslant 4"), QStringLiteral("r \\leq 4")));
        QVERIFY(agree(QStringLiteral("a ^ { \\prime } x"), QStringLiteral("a ' x")));
        QVERIFY(agree(QStringLiteral("\\begin{array} { l } { x = 1 } \\\\ { y = 2 } \\end{array}"),
                      QStringLiteral("\\begin{aligned} x & = 1 \\\\ y & = 2 \\end{aligned}")));
        // Symbols, bold and structure are content.
        QVERIFY(!agree(QStringLiteral("s = \\sharp ( a + b )"), QStringLiteral("s = \\frac { 1 } { 2 } ( a + b )")));
        QVERIFY(!agree(QStringLiteral("\\mathbf { T } = H"), QStringLiteral("T = H")));
        QVERIFY(!agree(QStringLiteral("\\frac { a b } { c }"), QStringLiteral("\\frac { a } { b c }")));
        QVERIFY(!agree(QStringLiteral("x ^ { 2 }"), QStringLiteral("x _ { 2 }")));
        QVERIFY(!agree(QString(), QString()));
        // Tidy writes ordinary LaTeX and never changes the formula.
        using FormulaLatex::tidy;
        QCOMPARE(tidy(QStringLiteral("1 8 0 ^ { \\circ }")), QStringLiteral("180^{\\circ}"));
        QCOMPARE(tidy(QStringLiteral("\\frac { 1 } { 2 } \\, b c \\sin A")), QStringLiteral("\\frac{1}{2}\\,bc\\sin A"));
        const QString raw = QStringLiteral("\\Delta \\; = \\; \\mathrm { T h u s } ~ x _ { a }");
        QVERIFY(agree(tidy(raw), raw));
    }

    // Same mathematics written two ways agrees; different brackets do not.
    void normalizeMatrixAndNames()
    {
        using FormulaLatex::agree;
        QVERIFY(agree("\\begin{vmatrix} a & b \\\\ c & d \\end{vmatrix}",
                      "\\left| \\begin{array}{cc} a & b \\\\ c & d \\end{array} \\right|"));
        QVERIFY(!agree("\\begin{vmatrix} a & b \\end{vmatrix}", "\\begin{Vmatrix} a & b \\end{Vmatrix}"));
        QVERIFY(!agree("\\begin{vmatrix} a & b \\end{vmatrix}", "\\begin{pmatrix} a & b \\end{pmatrix}"));
        QVERIFY(agree("\\coth r", "\\operatorname { c o t h } r"));
        QVERIFY(agree("\\sum _ { 1 } ^ { n } x", "\\Sigma _ { 1 } ^ { n } x"));
        QVERIFY(!agree("A \\barwedge B", "A \\doublebarwedge B"));
        QVERIFY(agree("\\frac { 3 } { 5 } .", "\\frac { 3 } { 5 } \\cdot"));
        QVERIFY(agree("a = b ,", "a = b"));
        QVERIFY(!agree("a \\cdot b", "a b"));
        QVERIFY(!agree(".", ","));
    }

    // A lone script has nothing to stand on: the reading is its content.
    void loneScriptIsItsContent()
    {
        using FormulaLatex::unscripted;
        QCOMPARE(unscripted("^ { b ) }"), QStringLiteral("b )"));
        QCOMPARE(unscripted("_ { \\theta } ,"), QStringLiteral("\\theta ,"));
        const QStringList kept{"x ^ { 2 }", "^ { 2 } R", "^ { \\prime }", "a", "", "^"};
        for (const QString &s : kept) QCOMPARE(unscripted(s), s);
    }

    void resizeMatchesPillow()
    {
        // Golden values from Pillow: Image.resize((9, 13), BICUBIC) of this
        // 23 x 7 image. The recognisers were evaluated on Pillow's resample.
        const QList<int> src = {0,37,74,111,148,185,222,3,40,77,114,151,188,225,6,43,80,117,154,191,228,9,46,91,139,187,235,27,75,123,171,219,11,59,107,155,60,108,156,204,252,44,92,140,188,236,182,241,44,103,162,221,24,196,255,58,117,176,235,151,210,13,72,131,190,249,165,224,27,17,87,157,227,41,224,38,108,178,105,175,245,59,242,56,126,196,10,193,7,77,147,74,108,189,14,95,33,114,195,133,214,39,233,58,139,77,158,239,64,2,83,164,102,183,8,199,35,127,76,168,4,209,45,250,86,178,127,219,168,4,96,45,137,229,178,14,219,55,34,137,240,200,47,7,110,70,173,133,236,196,43,3,106,209,169,16,232,79,39,142,102};
        const QList<int> expected = {22,129,153,43,168,112,63,189,68,58,133,141,65,142,109,106,159,108,128,139,120,109,96,105,186,106,181,164,133,128,137,113,128,161,141,186,171,125,147,152,162,160,86,209,149,131,145,129,149,178,152,95,157,121,85,158,108,140,175,133,123,80,100,100,103,132,143,140,140,108,83,102,121,59,151,148,118,142,91,110,108,115,80,132,150,149,119,87,148,111,114,109,105,153,170,97,99,161,110,129,131,71,158,157,82,134,124,102,137,142,54,161,149,75,153,104,98};
        QImage image(23, 7, QImage::Format_Grayscale8);
        for (int y = 0; y < 7; ++y) {
            for (int x = 0; x < 23; ++x) image.scanLine(y)[x] = uchar(src.at(y * 23 + x));
        }
        const QImage out = FormulaImage::resizeBicubic(image, 9, 13);
        QCOMPARE(out.size(), QSize(9, 13));
        for (int y = 0; y < 13; ++y) {
            for (int x = 0; x < 9; ++x) QCOMPARE(int(out.constScanLine(y)[x]), expected.at(y * 9 + x));
        }
    }

    void cutKeepsOnlyTheFormula()
    {
        // A page at 4 px/pt: the formula box holds two glyphs, a third glyph
        // just left of the box at letter spacing (clipped by the detector),
        // a word of the line above dipping into the padding and a word of
        // prose far right on the same line.
        QImage page(800, 400, QImage::Format_Grayscale8);
        page.fill(255);
        QPainter p(&page);
        p.fillRect(QRect(200, 200, 30, 40), Qt::black); // inside
        p.fillRect(QRect(250, 200, 30, 40), Qt::black); // inside
        p.fillRect(QRect(162, 200, 34, 40), Qt::black); // clipped neighbour glyph, gap 4 px
        p.fillRect(QRect(200, 150, 80, 44), Qt::black); // line above, mostly outside
        p.fillRect(QRect(500, 200, 60, 40), Qt::black); // a word far right
        p.end();
        const QRectF box(200 / 4.0, 199 / 4.0, 82 / 4.0, 42 / 4.0);
        const QImage crop = FormulaImage::cutFormula(page, 4.0, box);
        QVERIFY(!crop.isNull());
        // Kept: x 162..280 and y 200..240 plus an 8 px margin.
        QCOMPARE(crop.size(), QSize(118 + 16, 40 + 16));
        auto dark = [&](int x, int y) { return crop.pixelColor(x, y).lightness() < 128; };
        QVERIFY(dark(8 + 5, 8 + 5));     // the clipped glyph came back
        QVERIFY(dark(8 + 43, 8 + 20));   // first glyph
        QVERIFY(!dark(8 + 60, 2));       // nothing of the line above
    }

    void assignToBlocks()
    {
        QVector<FormulaDetection> d;
        d.append({QRectF(100, 100, 200, 20), QStringLiteral("display_formula"), 0.9f});
        d.append({QRectF(150, 102, 40, 12), QStringLiteral("inline_formula"), 0.6f});   // nested
        d.append({QRectF(100, 106, 200, 20), QStringLiteral("display_formula"), 0.5f}); // duplicate
        d.append({QRectF(100, 300, 50, 10), QStringLiteral("inline_formula"), 0.8f});   // other block
        d.append({QRectF(100, 500, 50, 10), QStringLiteral("text"), 0.9f});
        const QVector<QRectF> blocks = {QRectF(90, 95, 230, 40), QRectF(90, 295, 100, 20),
                                        QRectF(90, 600, 100, 20)};
        const QVector<FormulaRecord> r = FormulaEngine::assign(d, blocks, 3);
        QCOMPARE(r.size(), 3);
        QCOMPARE(r.at(0).box, QRectF(100, 100, 200, 20));
        QCOMPARE(r.at(0).kind, QStringLiteral("display"));
        QCOMPARE(r.at(1).kind, QStringLiteral("inline"));
        QCOMPARE(r.at(2).kind, QStringLiteral("block")); // detector missed it: whole block
        QCOMPARE(r.at(2).box, QRectF(90, 600, 100, 20));
        QCOMPARE(r.at(2).index, 2);
        QCOMPARE(r.at(0).page, 3);
    }

    // Displays outside every formula block are read too (the page layout takes
    // many for prose or figures); inline formulas there are not.
    void everyDisplayIsRead()
    {
        auto fd = [](const char *label, const QRectF &box) {
            FormulaDetection d;
            d.label = QString::fromLatin1(label);
            d.box = box;
            d.score = 0.9f;
            return d;
        };
        const QVector<FormulaDetection> found{fd("display_formula", QRectF(10, 10, 100, 12)),
                                              fd("display_formula", QRectF(10, 200, 100, 12)),
                                              fd("inline_formula", QRectF(10, 300, 20, 8))};
        const QVector<QRectF> blocks{QRectF(5, 5, 200, 20)};
        QCOMPARE(FormulaEngine::assign(found, blocks, 0).size(), 1);
        const QVector<FormulaRecord> all = FormulaEngine::assign(found, blocks, 0, true);
        QCOMPARE(all.size(), 2);
        QCOMPARE(all.at(1).box, QRectF(10, 200, 100, 12));
        QCOMPARE(all.at(1).index, 1);
        QCOMPARE(FormulaEngine::assign(found, {}, 0, true).size(), 2);
    }

    // A formula the layout took for a figure shows its reading on the crop.
    void figureCropsCarryFormulas()
    {
        SourceBlock figure;
        figure.recipe = QStringLiteral("visual");
        figure.kind = QStringLiteral("figure");
        figure.box = QRectF(72, 100, 400, 40);
        figure.id = "g";
        LiquidView view;
        view.resize(500, 600);
        view.setBlocks({figure});
        FormulaRecord r;
        r.kind = QStringLiteral("display");
        r.box = QRectF(150, 110, 200, 16);
        r.latexA = r.latexB = QStringLiteral("p = OP \\times OQ");
        r.matchA = r.matchB = 0.5;
        view.setFormulaPage(0, {r});
        QVERIFY(view.cropText(0).contains(QStringLiteral("$$p=OP\\times OQ$$")));
    }

    // A lone O is a capital by its height on the line, not by its shape.
    // A scanned line: "If S2 is (RT)?, then x-axis" with word boxes 10 units a letter.
    static OcrPage scannedLine(const QStringList &words)
    {
        OcrPage page;
        page.status = OcrStatus::Recognized;
        page.pageSize = QSizeF(600, 800);
        qreal x = 50;
        for (const QString &text : words) {
            if (!page.text.isEmpty()) page.text += QLatin1Char(' ');
            OcrWord word;
            word.text = text;
            word.start = int(page.text.size());
            word.end = word.start + int(text.size());
            word.box = QRectF(x, 100, 10 * text.size(), 12);
            word.confidence = 95;
            page.text += text;
            page.words.append(word);
            x += 10 * text.size() + 10;
        }
        OcrParagraph p;
        p.text = page.text;
        p.end = int(page.text.size());
        p.box = QRectF(50, 100, x - 60, 12);
        page.paragraphs.append(p);
        return page;
    }

    static FormulaRecord trusted(const QString &kind, const QRectF &box, const QString &latex)
    {
        FormulaRecord r;
        r.kind = kind;
        r.box = box;
        r.latexA = r.latexB = latex;
        r.matchA = r.matchB = 0.8;
        return r;
    }

    void formulasFindTheirWords()
    {
        const OcrPage page = scannedLine({QStringLiteral("If"), QStringLiteral("S2"), QStringLiteral("is"),
                                          QStringLiteral("(RT)?,"), QStringLiteral("the"), QStringLiteral("x-axis"),
                                          QStringLiteral("nth")});
        auto box = [&](int word, int from, int to) {
            const QRectF b = page.words.at(word).box;
            return QRectF(b.left() + 10 * from, 99, 10 * (to - from), 14);
        };
        auto textOf = [&](const FormulaPlacement &p, int k) {
            return page.text.mid(p.spans.at(k).start, p.spans.at(k).end - p.spans.at(k).start);
        };
        const QString in = QStringLiteral("inline"), x = QStringLiteral("x");
        FormulaPlacement p = FormulaPlace::place({trusted(in, box(1, 0, 2), x), trusted(in, box(3, 0, 5), x),
                                                  trusted(in, box(5, 0, 1), x)}, page);
        QCOMPARE(p.spans.size(), 3);
        QCOMPARE(textOf(p, 0), QStringLiteral("S2"));
        QCOMPARE(textOf(p, 1), QStringLiteral("(RT)?")); // the sentence keeps its comma
        QCOMPARE(textOf(p, 2), QStringLiteral("x"));
        // An edge inside a run of letters is not trusted: the OCR text stays.
        QVERIFY(FormulaPlace::place({trusted(in, box(6, 0, 1), x)}, page).spans.isEmpty());
        // Unless the reading itself says which letter it is.
        p = FormulaPlace::place({trusted(in, box(6, 0, 1), QStringLiteral("n"))}, page);
        QCOMPARE(p.spans.size(), 1);
        QCOMPARE(textOf(p, 0), QStringLiteral("n"));
        // Two claims on the same characters: neither.
        QVERIFY(FormulaPlace::place({trusted(in, box(1, 0, 2), x), trusted(in, box(1, 0, 2).adjusted(0, 0, 1, 0), x)},
                                    page).spans.isEmpty());
        // Nothing read there: between its neighbours.
        OcrPage gap = page;
        gap.words.removeAt(1);
        p = FormulaPlace::place({trusted(in, box(1, 0, 2), x)}, gap);
        QCOMPARE(p.spans.size(), 1);
        QCOMPARE(p.spans.at(0).start, p.spans.at(0).end);
        QCOMPARE(p.spans.at(0).start, 2);
        // Beside a displayed formula: loose words, plain or not.
        QVERIFY(FormulaPlace::plainWord({{}, QStringLiteral("3.61"), 95}));
        QVERIFY(FormulaPlace::plainWord({{}, QStringLiteral("whence"), 95}));
        QVERIFY(!FormulaPlace::plainWord({{}, QStringLiteral("3.61"), 40}));
        QVERIFY(!FormulaPlace::plainWord({{}, QStringLiteral("4B,,"), 95}));
    }

    void unreadInkIsNoticed()
    {
        QImage gray(1200, 800, QImage::Format_Grayscale8); // 4 pixels per point
        gray.fill(255);
        QPainter painter(&gray);
        painter.fillRect(400, 200, 200, 40, Qt::black);  // the formula
        painter.fillRect(100, 200, 80, 40, Qt::black);   // a word
        painter.fillRect(608, 205, 20, 30, Qt::black);   // a letter the box clipped
        painter.fillRect(900, 200, 4, 4, Qt::black);     // a speck
        painter.end();
        OcrPage text;
        OcrWord word;
        word.box = QRectF(25, 50, 20, 10);
        text.words.append(word);
        const QVector<FormulaRecord> records{trusted(QStringLiteral("display"), QRectF(100, 50, 50, 10), QStringLiteral("x"))};
        QVERIFY(FormulaPlace::strayInk(gray, 4, 12, records, text).isEmpty());
        painter.begin(&gray);
        painter.fillRect(400, 400, 200, 4, Qt::black);   // a line of a drawing
        painter.end();
        const QVector<QRectF> strays = FormulaPlace::strayInk(gray, 4, 12, records, text);
        QCOMPARE(strays.size(), 1);
        QVERIFY(strays.at(0).contains(QPointF(125, 100.5)));
    }

    void trustedCropsAreSetAsType()
    {
        if (!LatexRender::available()) QSKIP("LaTeX renderer unavailable");
        SourceBlock crop;
        crop.recipe = QStringLiteral("visual");
        crop.kind = QStringLiteral("formula");
        crop.box = QRectF(72, 100, 400, 40);
        crop.id = "f";
        LiquidView view;
        view.resize(700, 600);
        view.setBlocks({crop});
        const FormulaRecord good = trusted(QStringLiteral("display"), QRectF(200, 105, 200, 20),
                                           QStringLiteral("A B = A ^ { \\prime } B ^ { \\prime }"));
        FormulaPlacement placement;
        placement.words = {{QRectF(75, 108, 20, 10), QStringLiteral("3.61"), 96}};
        view.setFormulaPage(0, {good}, placement);
        QVERIFY(view.isTypeset(0));
        const QString copied = view.cropText(0);
        QVERIFY2(copied.startsWith(QStringLiteral("3.61 $$")) && copied.endsWith(QStringLiteral("$$")), qPrintable(copied));
        // Any doubt keeps the scan: ink nothing read, an odd word, readers
        // that differ, or LaTeX that cannot be drawn.
        FormulaPlacement stray = placement;
        stray.strays = {QRectF(420, 110, 20, 10)};
        view.setFormulaPage(0, {good}, stray);
        QVERIFY(!view.isTypeset(0));
        FormulaPlacement odd = placement;
        odd.words[0].text = QStringLiteral("4B,,");
        view.setFormulaPage(0, {good}, odd);
        QVERIFY(!view.isTypeset(0));
        FormulaRecord differ = good;
        differ.latexB = QStringLiteral("A B = C");
        view.setFormulaPage(0, {differ}, placement);
        QVERIFY(!view.isTypeset(0));
        QCOMPARE(view.formulaFlagCount(), 1);
        // The user's correction settles it.
        FormulaCorrection fix;
        fix.box = good.box;
        fix.latex = QStringLiteral("AB=A'B'");
        view.setFormulaCorrections({fix});
        QVERIFY(view.isTypeset(0));
        QVERIFY(view.cropText(0).contains(QStringLiteral("$$AB=A'B'$$")));
        // Too wide for any size worth reading: the scan.
        view.setFormulaCorrections({});
        FormulaRecord wide = good;
        wide.latexA = wide.latexB = QStringLiteral("x + ").repeated(120) + QStringLiteral("x");
        view.setFormulaPage(0, {wide}, placement);
        QVERIFY(!view.isTypeset(0));
    }

    void reviewIsNotAWindow()
    {
        QTemporaryDir dir;
        FormulaCorrectionStore store(dir.filePath(QStringLiteral("fixes.sqlite")));
        QVERIFY(store.open());
        FormulaCorrections fixes(&store, nullptr);
        fixes.load(QByteArray(32, 'r'));
        FormulaRecord differ = trusted(QStringLiteral("display"), QRectF(10, 10, 100, 12), QStringLiteral("a = b"));
        differ.latexB = QStringLiteral("a = c");
        Theme::apply(*qApp); // widths as in the app
        QWidget host;
        host.resize(420, 700);
        FormulaReviewPanel panel(&fixes, dir.filePath(QStringLiteral("none.pdf")), {{0, {differ}}}, &host);
        QVERIFY(!panel.isWindow());
        host.show();
        panel.resize(420, 700); // beside a note: nothing forces it wider
        QVERIFY2(panel.minimumSizeHint().width() <= 460, qPrintable(QString::number(panel.minimumSizeHint().width())));
        QSignalSpy closed(&panel, &FormulaReviewPanel::closed);
        panel.findChild<QPushButton *>(QStringLiteral("FormulaReviewBack"))->click();
        QCOMPARE(closed.count(), 1);
    }

    void lettersAreSetAsThePageHasThem()
    {
        using FormulaLatex::SetLetter;
        const QVector<SetLetter> page{{QLatin1Char('Z'), SetLetter::BoldItalic}, {QChar(0x22A4)}, {},
                                      {QLatin1Char('i')}, {QChar(0x039B), SetLetter::BoldItalic}};
        bool confirmed = false;
        QCOMPARE(FormulaLatex::tidy(FormulaLatex::withPageStyles(
                     QStringLiteral("Z _ { i } ^ { \\mathrm { T } } \\Lambda"), page, &confirmed)),
                 QStringLiteral("\\boldsymbol{Z}_{i}^{\\mathrm{\\top}}\\boldsymbol{\\Lambda}"));
        QVERIFY(confirmed);
        // Two readings that differ only in style agree once set right.
        const QVector<SetLetter> script{{QLatin1Char('J')}};
        QVERIFY(FormulaLatex::agree(FormulaLatex::withPageStyles(QStringLiteral("j"), script),
                                    QStringLiteral("j")));
        QCOMPARE(FormulaLatex::withPageStyles(QStringLiteral("\\mathcal { J }"), script), QStringLiteral("{ J }"));
        // Environments keep their names in one piece, or they no longer render.
        const QVector<SetLetter> matrix{{QLatin1Char('Z'), SetLetter::BoldItalic}};
        QCOMPARE(FormulaLatex::withPageStyles(QStringLiteral("\\begin{matrix} Z \\end{matrix}"), matrix),
                 QStringLiteral("\\begin{matrix} \\boldsymbol { Z } \\end{matrix}"));
        // Other letters than the page's: not touched.
        QCOMPARE(FormulaLatex::withPageStyles(QStringLiteral("Y _ { i }"), page, &confirmed), QStringLiteral("Y _ { i }"));
        QVERIFY(!confirmed);
    }

    void transposeIsOneSign()
    {
        QVERIFY(FormulaLatex::agree(QStringLiteral("\\Lambda _ { i } ^ { \\top } ,"),
                                    QStringLiteral("\\Lambda _ { i } ^ { \\mathrm { T } },")));
        QVERIFY(!FormulaLatex::agree(QStringLiteral("a \\top b"), QStringLiteral("a T b")));
    }

    void oddCharactersCostOnlyThemselves()
    {
        // One tall bracket without a code used to discard the geometry of its
        // whole page, which then came out as a single paragraph.
        const QString qt = QStringLiteral("of length m = p+1 2 \uFFFE, consists of (x))");
        QString pdfium = qt;
        pdfium[qt.indexOf(QChar(0xFFFE))] = QChar(0x0001);
        QVector<int> map = alignPdfText(pdfium, qt);
        QCOMPARE(map.size(), pdfium.size() + 1);
        QCOMPARE(map.at(int(pdfium.indexOf(QStringLiteral("consists")))), int(qt.indexOf(QStringLiteral("consists"))));
        // A last character the page text cuts off.
        map = alignPdfText(qt, qt.chopped(1));
        QVERIFY(!map.isEmpty());
        QCOMPARE(map.at(3), 3);
        QVERIFY(map.at(qt.size() - 1) < qt.size() - 1);
        // Texts that really differ are still refused.
        QVERIFY(alignPdfText(QStringLiteral("entirely different words here"), QStringLiteral("0123456789")).isEmpty());
    }

    void linesGoOnAfterAFraction()
    {
        // Measured on a paper: "of length m = (p+1" and "2), consists of".
        const QRectF before(81, 526, 201, 14), after(271, 528, 251, 14);
        QVERIFY(lineGoesOnAfterFraction(before, after, 10));
        QVERIFY(!lineGoesOnAfterFraction(before, QRectF(81, 542, 441, 11), 10));   // the next line
        QVERIFY(!lineGoesOnAfterFraction(before, QRectF(300, 526, 222, 14), 10));  // another column
        QVERIFY(!lineGoesOnAfterFraction(QRectF(81, 516, 201, 11), after, 10));    // the line above
    }

    void nativePagesHoldFormulas()
    {
        // A PDF with a text layer: its letters place the readings.
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("native.pdf"));
        {
            QPdfWriter writer(path);
            writer.setPageSize(QPageSize(QPageSize::A4));
            writer.setResolution(72);
            QPainter painter(&writer);
            painter.setFont(QFont(QStringLiteral("DejaVu Serif"), 11));
            painter.drawText(QPointF(60, 100), QStringLiteral("The matrix Zk holds one column for each level."));
            painter.drawText(QPointF(200, 140), QStringLiteral("Zk = AB"));
            painter.drawText(QPointF(60, 180), QStringLiteral("Here every row belongs to one observation only."));
        }
        QPdfDocument document;
        QCOMPARE(document.load(path), QPdfDocument::Error::None);
        const QString text = document.getAllText(0).text();
        const int at = int(text.indexOf(QStringLiteral("Zk")));
        QVERIFY(at > 0);
        PdfTextPage page;
        {
            QMutexLocker lock(&Pdfium::mutex());
            const Pdfium::Api *pdf = Pdfium::api();
            QVERIFY(pdf);
            FPDF_DOCUMENT raw = pdf->LoadDocument(QFile::encodeName(path).constData(), nullptr);
            page = readPdfTextPage(raw, 0, text, {{0, int(text.indexOf(QStringLiteral("level.")) + 6)}});
            // A page text cut short by its last character still reads.
            QVERIFY(readPdfTextPage(raw, 0, text.chopped(1), {}).valid);
            pdf->CloseDocument(raw);
        }
        QVERIFY(page.valid);
        QRectF box;
        for (const OcrWord &letter : page.letters.words) {
            if (letter.start == at || letter.start == at + 1) box |= letter.box;
        }
        const FormulaPlacement placement = FormulaPlace::place(
            {trusted(QStringLiteral("inline"), box, QStringLiteral("Z _ { k }"))}, page.letters, &page.words);
        QCOMPARE(placement.spans.size(), 1);
        QCOMPARE(placement.spans.at(0).start, at);
        QCOMPARE(placement.spans.at(0).end, at + 2);
        QVERIFY(std::any_of(placement.words.cbegin(), placement.words.cend(),
                            [](const FormulaPlacement::Word &word) { return word.text == QLatin1String("matrix"); }));

        // The displayed one, once found on the page, is a formula block.
        const QByteArray sha(32, 'n');
        QRectF display;
        for (const OcrWord &letter : page.letters.words) {
            if (letter.start > text.lastIndexOf(QStringLiteral("Zk")) - 1
                && letter.start < text.indexOf(QStringLiteral("Here"))) {
                display |= letter.box;
            }
        }
        {
            FormulaStore store(FormulaStore::defaultPath());
            QVERIFY(store.open());
            QVERIFY(store.storePage(sha, 0, FormulaModels::recipe(),
                                    {trusted(QStringLiteral("display"), display, QStringLiteral("Z _ { k } = A B"))}));
        }
        QString error;
        QStringList kinds;
        for (const SourceBlock &block : SourceBlockExtractor::extract(path, sha, {}, &error)) kinds << block.kind;
        QCOMPARE(kinds, QStringList({QStringLiteral("paragraph"), QStringLiteral("formula"), QStringLiteral("paragraph")}));
    }

    void nativeSentencesHoldFormulas()
    {
        if (!LatexRender::available()) QSKIP("LaTeX renderer unavailable");
        SourceBlock text;
        text.recipe = QStringLiteral("text");
        text.kind = QStringLiteral("paragraph");
        text.text = QStringLiteral("where Z>Z isblock diagonal");
        text.textEnd = int(text.text.size());
        text.displaySpaces = {12}; // "is|block": a space the page text lacks
        text.box = QRectF(72, 72, 300, 20);
        text.id = "n";
        LiquidView view;
        view.resize(700, 400);
        view.setBlocks({text});
        FormulaPlacement placement;
        placement.spans = {{0, 6, 9}};
        view.setFormulaPage(0, {trusted(QStringLiteral("inline"), QRectF(90, 72, 20, 12),
                                        QStringLiteral("Z ^ { \\top } Z"))}, placement);
        QCOMPARE(view.inlineFormulaCount(0), 1);
        view.selectSpan("n", 0, int(text.text.size()));
        QCOMPARE(view.selectedText(), QStringLiteral("where $Z^{\\top}Z$ is block diagonal"));
        QCOMPARE(view.selectionSpans().at(0).text, text.text);
    }

    void contentsKeepTheirLines()
    {
        SourceBlock toc;
        toc.recipe = QStringLiteral("ocr");
        toc.kind = QStringLiteral("listing");
        toc.text = QStringLiteral("4 CRYSTALLOGRAPHY 50\n4.1 Lattices 50\n9.5 The formula x = 0 143");
        toc.textEnd = int(toc.text.size());
        toc.box = QRectF(72, 72, 300, 30);
        toc.id = "c";
        LiquidView view;
        view.resize(700, 400);
        view.setBlocks({toc});
        // Three printed lines are three lines, and copy as three.
        QVERIFY(view.contentHeight() > 3 * QFontMetricsF(view.font()).height());
        view.selectSpan("c", 0, int(toc.text.size()));
        QCOMPARE(view.selectedText(), toc.text);
        const QVector<LiquidView::SelectionSpan> spans = view.selectionSpans();
        QCOMPARE(spans.size(), 1);
        QCOMPARE(spans.at(0).text, toc.text);
    }

    void sentencesHoldFormulas()
    {
        if (!LatexRender::available()) QSKIP("LaTeX renderer unavailable");
        SourceBlock text;
        text.recipe = QStringLiteral("ocr");
        text.kind = QStringLiteral("paragraph");
        text.text = QStringLiteral("If S? is a translation, so is TT.");
        text.textStart = 40;
        text.textEnd = 40 + int(text.text.size());
        text.box = QRectF(72, 72, 400, 20);
        text.id = "t";
        QVector<SourceBlock> blocks{text};
        for (int i = 1; i < 60; ++i) {
            SourceBlock more = text;
            more.page = i;
            more.id = QByteArray::number(i);
            blocks.append(more);
        }
        LiquidView view;
        view.resize(700, 400);
        view.setBlocks(blocks);
        const QVector<FormulaRecord> records{
            trusted(QStringLiteral("inline"), QRectF(90, 72, 20, 12), QStringLiteral("S ^ { 2 }"))};
        FormulaPlacement placement;
        placement.spans = {{0, 43, 45}};
        view.setFormulaPage(0, records, placement);
        QCOMPARE(view.inlineFormulaCount(0), 1);
        // Copy gives LaTeX; the quote's offsets and text stay the source's.
        view.selectSpan("t", 0, 23);
        QCOMPARE(view.selectedText(), QStringLiteral("If $S^{2}$ is a translation,"));
        const QVector<LiquidView::SelectionSpan> spans = view.selectionSpans();
        QCOMPARE(spans.size(), 1);
        QCOMPARE(spans.at(0).pageStart, 40);
        QCOMPARE(spans.at(0).pageEnd, 63);
        QCOMPARE(spans.at(0).text, text.text.left(23));
        // A tall formula makes room for itself; the place being read holds.
        view.verticalScrollBar()->setValue(view.verticalScrollBar()->maximum() / 2);
        const QPair<int, int> before = view.topTextPosition();
        const qreal height = view.contentHeight();
        const QVector<FormulaRecord> tall{trusted(QStringLiteral("inline"), QRectF(90, 72, 20, 12),
                                                  QStringLiteral("\\frac { \\frac { a } { b } } { \\frac { c } { d } }"))};
        view.setFormulaPage(0, tall, placement);
        QTRY_VERIFY(view.contentHeight() > height + 4);
        QCOMPARE(view.topTextPosition(), before);
        // Not settled yet: the OCR text stays.
        FormulaRecord pending = records.at(0);
        pending.partial = true;
        view.setFormulaPage(0, {pending}, placement);
        QCOMPARE(view.inlineFormulaCount(0), 0);
    }

    void loneLetterCase()
    {
        QImage page(900, 80, QImage::Format_Grayscale8);
        page.fill(255);
        auto letter = [&](int x, int height) { // on the baseline y = 60
            for (int y = 60 - height; y < 60; ++y) std::memset(page.scanLine(y) + x, 0, 9);
        };
        for (int k = 0; k < 30; ++k) letter(20 + k * 14, k % 4 == 3 ? 27 : 17); // text: x-height 17, tall 27
        letter(480, 26); // the letter itself
        const QRectF tall(478 / 4.0, 32 / 4.0, 13 / 4.0, 30 / 4.0);
        using FormulaImage::withLetterCase;
        QCOMPARE(withLetterCase(page, 4.0, tall, QStringLiteral("o ,")), QStringLiteral("O ,"));
        QCOMPARE(withLetterCase(page, 4.0, tall, QStringLiteral("o ^ { \\prime }")), QStringLiteral("O ^ { \\prime }"));
        QCOMPARE(withLetterCase(page, 4.0, tall, QStringLiteral("o + 1")), QStringLiteral("o + 1"));
        QCOMPARE(withLetterCase(page, 4.0, tall, QStringLiteral("a")), QStringLiteral("a"));
        letter(520, 17);
        const QRectF small(518 / 4.0, 41 / 4.0, 13 / 4.0, 21 / 4.0);
        QCOMPARE(withLetterCase(page, 4.0, small, QStringLiteral("X")), QStringLiteral("x"));
        QCOMPARE(withLetterCase(page, 4.0, small, QStringLiteral("x")), QStringLiteral("x"));
    }

    void tokenizerDecodes()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("tokenizer.json"));
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(R"({"added_tokens":[{"id":0,"content":"<pad>","special":true},{"id":1,"content":"<s>","special":true},{"id":2,"content":"</s>","special":true}],
                 "model":{"type":"BPE","vocab":{"<pad>":0,"<s>":1,"</s>":2,"\\frac":3,"Ġ{":4,"Ġ1":5,"Ġ}":6,"Ġ,":7,"Ġx":8}}})");
        f.close();
        FormulaTokenizer t;
        QVERIFY(t.load(path, false));
        QCOMPARE(t.decode({1, 3, 4, 5, 6, 8, 7, 2}), QStringLiteral("\\frac { 1 } x ,"));
        FormulaTokenizer clean;
        QVERIFY(clean.load(path, true));
        QCOMPARE(clean.decode({1, 8, 7, 2}), QStringLiteral("x,"));
    }

    void storeRoundTripAndSchema()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("formula.sqlite"));
        const QByteArray sha(32, 'a');
        FormulaRecord r;
        r.page = 4;
        r.kind = QStringLiteral("display");
        r.box = QRectF(1, 2, 3, 4);
        r.latexA = QStringLiteral("x");
        r.latexB = QStringLiteral("x");
        r.probA = 0.9;
        r.matchA = 0.5;
        {
            FormulaStore store(path);
            QVERIFY(store.open());
            QCOMPARE(store.schemaVersion(), FormulaStore::kSchemaVersion);
            QVERIFY(store.storePage(sha, 4, QStringLiteral("r1"), {r}));
            QVERIFY(store.storePage(sha, 5, QStringLiteral("r1"), {}));       // a page without formulas
            QVERIFY(store.storePage(sha, 4, QStringLiteral("old"), {r}));
        }
        {
            FormulaStore store(path); // restart
            QVERIFY(store.open());
            QCOMPARE(store.donePages(sha, QStringLiteral("r1")), (QSet<int>{4, 5}));
            const QVector<FormulaRecord> back = store.page(sha, 4, QStringLiteral("r1"));
            QCOMPARE(back.size(), 1);
            QCOMPARE(back.at(0).box, r.box);
            QCOMPARE(back.at(0).latexA, r.latexA);
            QCOMPARE(back.at(0).matchA, 0.5);
            QVERIFY(store.pruneRecipes(sha, QStringLiteral("r1")));
            QVERIFY(!store.hasPage(sha, 4, QStringLiteral("old")));
            int removed = 0;
            QVERIFY(store.pruneDocumentsExcept({}, &removed));
            QCOMPARE(removed, 1);
            QVERIFY(store.donePages(sha, QStringLiteral("r1")).isEmpty());
        }
        // A newer schema is refused, never rewritten.
        sqlite3 *db = nullptr;
        QCOMPARE(sqlite3_open(path.toUtf8().constData(), &db), SQLITE_OK);
        sqlite3_exec(db, "PRAGMA user_version = 99", nullptr, nullptr, nullptr);
        sqlite3_close(db);
        FormulaStore future(path);
        QString error;
        QVERIFY(!future.open(&error));
        QVERIFY(error.contains(QStringLiteral("99")));
    }

    void snapshotGoldenAndFuture()
    {
        QFile golden(QStringLiteral(MYELIN_SOURCE_DIR "/tests/fixtures/formula_corrections_v1.json"));
        QVERIFY(golden.open(QIODevice::ReadOnly));
        QVector<FormulaCorrection> list;
        QString error;
        QVERIFY2(FormulaCorrectionStore::fromSnapshot(golden.readAll(), &list, &error), qPrintable(error));
        QCOMPARE(list.size(), 2);
        QCOMPARE(list.at(0).page, 14);
        QCOMPARE(list.at(1).confirmed, true);
        QCOMPARE(list.at(0).box, QRectF(96.5, 183.2, 120.25, 12.5));
        // Canonical: re-encoding the golden file is stable.
        QVector<FormulaCorrection> again;
        QVERIFY(FormulaCorrectionStore::fromSnapshot(FormulaCorrectionStore::snapshot(list), &again));
        QCOMPARE(FormulaCorrectionStore::snapshot(again), FormulaCorrectionStore::snapshot(list));
        QVERIFY(!FormulaCorrectionStore::fromSnapshot(
            R"({"schema_version":2,"corrections":[]})", &again, &error));
        QVERIFY(error.contains(QStringLiteral("2")));
        QVERIFY(!FormulaCorrectionStore::fromSnapshot("[]", &again));
    }

    void correctionsHistoryAcrossRestart()
    {
        QTemporaryDir dir;
        const QString storePath = dir.filePath(QStringLiteral("formulacorrections.sqlite"));
        const QString historyPath = dir.filePath(QStringLiteral("history.sqlite"));
        const QByteArray sha(32, 'c');
        const QRectF box(10, 20, 100, 12);
        {
            FormulaCorrectionStore store(storePath);
            QVERIFY(store.open());
            QCOMPARE(store.schemaVersion(), FormulaCorrectionStore::kSchemaVersion);
            HistoryStore history(historyPath);
            QVERIFY(history.open());
            FormulaCorrections fixes(&store, &history);
            fixes.load(sha);
            QVERIFY(fixes.list().isEmpty());
            QVERIFY(fixes.set(2, box, QStringLiteral("x = 1"), false));
            QVERIFY(fixes.set(2, box.translated(0.5, 0), QStringLiteral("x = 2"), false)); // same formula
            QCOMPARE(fixes.list().size(), 1);
            QVERIFY(fixes.undo());
            QCOMPARE(fixes.list().at(0).latex, QStringLiteral("x = 1"));
        }
        {
            // Restart: cursor and redo persist; live state was saved.
            FormulaCorrectionStore store(storePath);
            QVERIFY(store.open());
            HistoryStore history(historyPath);
            QVERIFY(history.open());
            FormulaCorrections fixes(&store, &history);
            fixes.load(sha);
            QCOMPARE(fixes.list().size(), 1);
            QCOMPARE(fixes.list().at(0).latex, QStringLiteral("x = 1"));
            QVERIFY(fixes.canRedo());
            QVERIFY(fixes.redo());
            QCOMPARE(fixes.list().at(0).latex, QStringLiteral("x = 2"));
            QVERIFY(fixes.undo());
            QVERIFY(fixes.undo()); // back to "no corrections"
            QVERIFY(fixes.list().isEmpty());
            // Non-destructive restore of the newest revision.
            const QVector<HistoryStore::Revision> revs =
                history.revisions(QStringLiteral("formulas"), QString::fromLatin1(sha.toHex()));
            QVERIFY(revs.size() >= 3);
            qint64 newest = 0;
            for (const auto &rev : revs) newest = qMax(newest, rev.id);
            const int before = int(revs.size());
            QVERIFY(fixes.restoreHistoryRevision(newest));
            QCOMPARE(fixes.list().at(0).latex, QStringLiteral("x = 2"));
            QCOMPARE(history.revisions(QStringLiteral("formulas"), QString::fromLatin1(sha.toHex())).size(),
                     before + 1);
            QVERIFY(fixes.remove(2, box));
            QVERIFY(fixes.list().isEmpty());
        }
        {
            // Reconcile: the live store changed behind history's back (a
            // crash between the two writes): opening records a recovery.
            FormulaCorrectionStore store(storePath);
            QVERIFY(store.open());
            FormulaCorrection c;
            c.page = 7;
            c.box = box;
            c.latex = QStringLiteral("y");
            QVERIFY(store.replaceAll(sha, {c}));
            HistoryStore history(historyPath);
            QVERIFY(history.open());
            const int before = int(history.revisions(QStringLiteral("formulas"),
                                                     QString::fromLatin1(sha.toHex())).size());
            FormulaCorrections fixes(&store, &history);
            fixes.load(sha);
            QCOMPARE(history.revisions(QStringLiteral("formulas"), QString::fromLatin1(sha.toHex())).size(),
                     before + 1);
            QCOMPARE(history.currentSnapshot(QStringLiteral("formulas"), QString::fromLatin1(sha.toHex())),
                     FormulaCorrectionStore::snapshot({c}));
            // Deleting history never changes live work.
            history.deleteAll(QStringLiteral("formulas"), QString::fromLatin1(sha.toHex()));
            QCOMPARE(store.corrections(sha).size(), 1);
        }
    }

    void statusRules()
    {
        FormulaRecord r;
        r.latexA = QStringLiteral("x = 1");
        r.latexB = QStringLiteral("x=1");
        r.matchA = r.matchB = 0.7;
        QCOMPARE(FormulaStatus::of(r, nullptr), FormulaStatus::Trusted);
        r.matchA = r.matchB = -1; // does not render
        QCOMPARE(FormulaStatus::of(r, nullptr), FormulaStatus::NeedsReview);
        r.latexB = QStringLiteral("x = l");
        r.matchA = 0.7;
        r.matchB = 0.9;
        QCOMPARE(FormulaStatus::of(r, nullptr), FormulaStatus::NeedsReview);
        r.probA = 0.98;
        r.probB = 0.91;
        QCOMPARE(r.best(), r.latexA); // the more confident one, whatever renders closer
        FormulaRecord first = r;
        first.partial = true; // only the first reader so far: shown, not flagged
        first.latexB.clear();
        QCOMPARE(FormulaStatus::of(first, nullptr), FormulaStatus::Pending);
        FormulaCorrection c;
        c.latex = QStringLiteral("x = 1");
        QCOMPARE(FormulaStatus::of(r, &c), FormulaStatus::Corrected);
        QCOMPARE(FormulaStatus::text(r, &c), QStringLiteral("x = 1"));
    }

    void chooserPicksTheBetterReading()
    {
        // Real disagreements (Coxeter): readings, confidences, render scores.
        struct Case { const char *a; const char *b; double pa, pb, ma, mb; bool wantB; };
        const Case cases[] = {
            // The less confident reading has the misread symbol.
            {"s = \\sharp ( a + b + c ) ,", "s = \\frac { 1 } { 2 } ( a + b + c ) ,", 0.9182, 0.9801, 0.9051, 0.0, true},
            {"A _ { \\mathbf { 1 } } , A _ { 2 }", "A _ { 1 } , A _ { 2 }", 0.9715, 0.9985, 0.8896, 0.8883, true},
            {"\\frac { a z + b } { c z + d } = a c ^ { - 1 } + \\frac { 1 } { c + }",
             "\\frac { a z + b } { c z + d } = a c ^ { - 1 }", 0.9855, 0.9644, 0.7702, 0.6528, false},
            // A reading that is not LaTeX loses however confident it is.
            {"\\root \\of { g } n", "\\surd g n", 0.99, 0.95, -1, 0.4682, true},
            {"r ^ { i }", "\\r ^ { i }", 0.93, 0.96, 0.84, -1, false},
            // Known misreadings outweigh confidence.
            {"i + j \\equiv 0 , l , 3", "i + j \\equiv 0 , 1 , 3", 0.9562, 0.9083, 0.9159, 0.7026, true},
            {"\\Sigma r _ { i }", "\\Sigma \\bullet _ { i }", 0.9656, 0.9711, 0.5272, 0.3107, false},
            {"\\lor g K = 0", "\\sqrt { g } K = 0", 0.9739, 0.9490, 0.8389, 0.6303, true},
            {"^ { ( 0 , q ) }", "( 0 , q )", 0.9886, 0.9631, 0.9729, 0.9969, true},
        };
        for (const Case &c : cases) {
            FormulaRecord r;
            r.latexA = QString::fromLatin1(c.a);
            r.latexB = QString::fromLatin1(c.b);
            r.probA = c.pa;
            r.probB = c.pb;
            r.matchA = c.ma;
            r.matchB = c.mb;
            QCOMPARE(r.best(), c.wantB ? r.latexB : r.latexA);
            QCOMPARE(FormulaStatus::of(r, nullptr), FormulaStatus::NeedsReview);
        }
        FormulaRecord one;
        one.latexA = QStringLiteral("x");
        QCOMPARE(one.best(), one.latexA);
        // An ordinary "or", and l where letters are listed, are not doubted.
        QCOMPARE(FormulaLatex::doubts(QStringLiteral("p \\lor q")), 0);
        QCOMPARE(FormulaLatex::doubts(QStringLiteral("k , l , m")), 0);
    }

    // A scan with two book pages side by side is also searched page by page:
    // at the detector's fixed size, lines of a whole spread went missing.
    void spreadIsSearchedPageByPage()
    {
        auto lines = [](QImage *image, int left, int right, int top, int bottom) {
            for (int y = top; y < bottom; ++y) {
                if ((y - top) % 12 < 7) std::memset(image->scanLine(y) + left, 0, size_t(right - left));
            }
        };
        QImage upright(600, 900, QImage::Format_Grayscale8);
        upright.fill(255);
        QVERIFY(FormulaEngine::printedPages(upright).isEmpty()); // blank
        lines(&upright, 60, 540, 80, 820);
        QVERIFY(FormulaEngine::printedPages(upright).isEmpty()); // one full page
        QImage shortPage(600, 900, QImage::Format_Grayscale8);
        shortPage.fill(255);
        lines(&shortPage, 60, 540, 80, 280); // a chapter's last lines: wide, but no gap
        QVERIFY(FormulaEngine::printedPages(shortPage).isEmpty());

        // Coxeter's scans: the spread sits in the middle of an upright sheet.
        for (const QSize &sheet : {QSize(1200, 1600), QSize(1200, 900)}) {
            QImage spread(sheet, QImage::Format_Grayscale8);
            spread.fill(255);
            lines(&spread, 50, 560, 200, 700);
            lines(&spread, 640, 1150, 300, 400);
            const QVector<QRect> pages = FormulaEngine::printedPages(spread);
            QCOMPARE(pages.size(), 2);
            const int margin = sheet.height() / 45;
            QCOMPARE(pages.at(0).left(), 0);
            QVERIFY(pages.at(0).right() >= 560 && pages.at(1).left() <= 640);
            QCOMPARE(pages.at(1).left(), pages.at(0).right() + 1);
            QCOMPARE(pages.at(0).top(), 200 - margin);
            QCOMPARE(pages.at(1).top(), 300 - margin);
            QVERIFY(pages.at(1).height() < pages.at(0).height());
        }

        auto fd = [](const char *label, const QRectF &box) {
            FormulaDetection d;
            d.label = QString::fromLatin1(label);
            d.box = box;
            d.score = 0.9f;
            return d;
        };
        const QVector<FormulaDetection> own{fd("display_formula", QRectF(10, 10, 100, 12)),
                                            fd("display_formula", QRectF(10, 24, 100, 12)),
                                            fd("text", QRectF(0, 100, 200, 100))};
        const QVector<FormulaDetection> whole{fd("display_formula", QRectF(10, 24, 100, 12)), // known
                                              fd("display_formula", QRectF(10, 120, 100, 12)), // new, inside text
                                              fd("text", QRectF(0, 300, 200, 100))}; // not a formula
        const QVector<FormulaDetection> merged = FormulaEngine::mergeDetections(own, whole);
        QCOMPARE(merged.size(), 4);
        QCOMPARE(merged.last().box, QRectF(10, 120, 100, 12));
    }

    // Readers that differ are settled by the most frequent of all readings.
    void disagreementIsSettledByVote()
    {
        auto reading = [](const char *latex, double prob) {
            FormulaReading r;
            r.latex = QString::fromLatin1(latex);
            r.meanProb = prob;
            return r;
        };
        FormulaRecord r;
        r.latexA = QStringLiteral("x = u");
        r.probA = 0.99;
        r.latexB = QStringLiteral("x = \\dot { u }");
        r.probB = 0.90;
        r.matchA = r.matchB = 0.5;
        QCOMPARE(r.best(), r.latexA); // without votes: the more confident one
        FormulaRecord second = r;
        FormulaEngine::settle(&second, {{0, reading("x = u", 0.99)}, {1, reading("x = \\dot { u }", 0.9)},
                                        {0, reading("x = \\dot u", 0.9)}});
        QCOMPARE(second.votesA, 1);
        QCOMPARE(second.votesB, 2);
        QCOMPARE(second.best(), second.latexB);
        QCOMPARE(FormulaStatus::of(second, nullptr), FormulaStatus::NeedsReview); // still flagged
        // A reading neither gave at first can win.
        FormulaRecord third = r;
        FormulaEngine::settle(&third, {{0, reading("x = u", 0.99)}, {1, reading("x = \\dot { u }", 0.9)},
                                       {0, reading("x = \\ddot { u }", 0.9)}, {1, reading("x = \\ddot { u }", 0.9)}});
        QCOMPARE(third.best(), QStringLiteral("x = \\ddot { u }"));

        QImage crop(60, 20, QImage::Format_Grayscale8);
        crop.fill(255);
        for (int y = 5; y < 15; ++y) crop.scanLine(y)[30] = 0;
        const QVector<QImage> views = FormulaImage::alternativeViews(crop);
        QCOMPARE(views.size(), 4);
        for (const QImage &v : views) QVERIFY(v.width() >= crop.width() && v.height() >= crop.height() && v != crop);
    }

    // formula.sqlite written by the previous version opens with its readings.
    void storeUpgradesFromV1()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("formula.sqlite"));
        QFile sql(QStringLiteral(MYELIN_SOURCE_DIR "/tests/fixtures/formula_store_v1.sql"));
        QVERIFY(sql.open(QIODevice::ReadOnly));
        sqlite3 *db = nullptr;
        QCOMPARE(sqlite3_open(path.toUtf8().constData(), &db), SQLITE_OK);
        QCOMPARE(sqlite3_exec(db, sql.readAll().constData(), nullptr, nullptr, nullptr), SQLITE_OK);
        sqlite3_close(db);
        FormulaStore store(path);
        QVERIFY(store.open());
        QCOMPARE(store.schemaVersion(), 3);
        const QVector<FormulaRecord> back = store.page(QByteArray(32, 'a'), 4, QStringLiteral("r1"));
        QCOMPARE(back.size(), 1);
        QCOMPARE(back.at(0).latexA, QStringLiteral("x = 1"));
        QCOMPARE(back.at(0).votesA, 0);
        FormulaRecord voted = back.at(0);
        voted.votesA = 7;
        voted.votesB = 3;
        QVERIFY(store.storePage(QByteArray(32, 'a'), 4, QStringLiteral("r1"), {voted}));
        QCOMPARE(store.page(QByteArray(32, 'a'), 4, QStringLiteral("r1")).at(0).votesA, 7);
        QCOMPARE(store.page(QByteArray(32, 'a'), 4, QStringLiteral("r1")).at(0).votesB, 3);
    }

    void agreedMisreadingIsFlagged()
    {
        using FormulaLatex::misread;
        // A small raised 1/2 that both recognisers read as a dagger.
        FormulaRecord r;
        r.latexA = QStringLiteral("\\Delta = [ s ( s - a ) ( s - b ) ( s - c ) ] ^ { \\dagger } .");
        r.latexB = QStringLiteral("\\Delta=[s(s-a)(s-b)(s-c)]^{\\dagger}.");
        r.matchA = r.matchB = 0.8;
        QVERIFY(r.agreed());
        QCOMPARE(FormulaStatus::of(r, nullptr), FormulaStatus::NeedsReview);
        FormulaCorrection c;
        c.latex = QStringLiteral("\\Delta=[s(s-a)(s-b)(s-c)]^{\\frac{1}{2}}.");
        QCOMPARE(FormulaStatus::of(r, &c), FormulaStatus::Corrected);
        QVERIFY(misread(QStringLiteral("( a + b ) ^ \\dagger")));
        QVERIFY(misread(QStringLiteral("\\left| x \\right| ^ { \\ddagger }")));
        QVERIFY(misread(QStringLiteral("d = \\tau \\mathbf { \\dagger } + \\lambda p")));
        QVERIFY(misread(QStringLiteral("s = \\sharp ( a + b )")));
        // Real uses of the same signs stay trusted.
        QVERIFY(!misread(QStringLiteral("A ^ { \\dagger } A = 1")));
        QVERIFY(!misread(QStringLiteral("\\hat { a } ^ { \\dagger } | 0 \\rangle")));
        QVERIFY(!misread(QStringLiteral("H _ { \\bullet } ( X )")));
        QVERIFY(!misread(QStringLiteral("X ^ { \\sharp }")));
        QVERIFY(!misread(QStringLiteral("[ s ( s - a ) ] ^ { \\frac { 1 } { 2 } }")));
    }

    void renderMatchScores()
    {
        if (!LatexRender::available()) QSKIP("LaTeX renderer unavailable");
        // A rendered formula compared with itself matches; a different one less.
        const LatexRender::Result r = LatexRender::render(QStringLiteral("x ^ { 2 } + 1 = 0"), 40, Qt::black, Qt::white);
        QVERIFY(r.error.isEmpty());
        const double same = FormulaEngine::renderMatch(QStringLiteral("x ^ { 2 } + 1 = 0"), r.image);
        const double other = FormulaEngine::renderMatch(QStringLiteral("\\sum _ { i } y _ { i } \\geq 7"), r.image);
        QVERIFY2(same > 0.9, qPrintable(QString::number(same)));
        QVERIFY2(other < same - 0.2, qPrintable(QString::number(other)));
        QCOMPARE(FormulaEngine::renderMatch(QStringLiteral("\\notacommand { x }"), r.image), -1.0);
    }

    void liquidTextLayer()
    {
        SourceBlock text;
        text.recipe = QStringLiteral("text");
        text.kind = QStringLiteral("paragraph");
        text.text = QStringLiteral("Since the angles add up, we have");
        text.textEnd = int(text.text.size());
        text.page = 0;
        text.box = QRectF(72, 72, 400, 20);
        text.id = "t";
        SourceBlock formula;
        formula.recipe = QStringLiteral("visual");
        formula.kind = QStringLiteral("formula");
        formula.page = 0;
        formula.box = QRectF(72, 100, 400, 40);
        formula.id = "f";
        LiquidView view;
        view.resize(500, 600);
        view.setBlocks({text, formula});
        FormulaRecord a;
        a.page = 0;
        a.kind = QStringLiteral("display");
        a.box = QRectF(150, 102, 200, 16);
        a.latexA = QStringLiteral("A + B + C = 180 ^ { \\circ }");
        a.latexB = a.latexA;
        a.matchA = a.matchB = 0.8;
        FormulaRecord b = a;
        b.index = 1;
        b.box = QRectF(150, 120, 200, 16);
        b.latexA = QStringLiteral("s = \\sharp ( a + b )");
        b.latexB = QStringLiteral("s = \\frac { 1 } { 2 } ( a + b )");
        view.setFormulaPage(0, {a, b});
        QCOMPARE(view.formulaFlagCount(), 1);
        const QString layer = view.cropText(1);
        QVERIFY2(layer.contains(QStringLiteral("$$A+B+C=180^{\\circ}$$")), qPrintable(layer));
        QVERIFY2(layer.indexOf(QStringLiteral("180")) < layer.indexOf(QStringLiteral("s=")), qPrintable(layer));
        // A correction replaces the reading and clears the flag.
        FormulaCorrection fix;
        fix.page = 0;
        fix.box = b.box;
        fix.latex = QStringLiteral("s = \\frac 1 2 ( a + b )");
        view.setFormulaCorrections({fix});
        QCOMPARE(view.formulaFlagCount(), 0);
        QVERIFY(view.cropText(1).contains(QStringLiteral("$$s = \\frac 1 2 ( a + b )$$")));
        QVERIFY(view.visiblePages().contains(0));
    }

    void realModels()
    {
        // Runs wherever ONNX Runtime loads: the pinned models ship with the
        // source tree. Skipped on platforms without the runtime library.
        if (!Onnx::available() || !FormulaModels::locate(nullptr)) QSKIP("formula models not installed");
        FormulaEngine engine;
        QString error;
        QVERIFY2(engine.init(&error), qPrintable(error));
        const QImage crop(QStringLiteral(MYELIN_SOURCE_DIR "/tests/fixtures/formula_crop_180.png"));
        QVERIFY(!crop.isNull());
        const FormulaReading a = engine.read(0, crop.convertToFormat(QImage::Format_Grayscale8));
        const FormulaReading b = engine.read(1, crop.convertToFormat(QImage::Format_Grayscale8));
        // Exactly what Pix2Text produces in Python for this crop.
        QCOMPARE(a.latex, QStringLiteral("A ~ + ~ B ~ + ~ C ~ = ~ 1 8 0 ^ { \\circ }"));
        QCOMPARE(b.latex, QStringLiteral("A ~ + ~ B ~ + ~ C ~ = ~ 1 8 0 ^ { \\circ }"));
        QVERIFY(a.meanProb > 0.9);
        QVERIFY(FormulaLatex::agree(a.latex, b.latex));
    }

    void quitDuringRender()
    {
        if (!Onnx::available() || !FormulaModels::locate(nullptr)) QSKIP("formula models not installed");
        // Stopping while a page renders must not run recognition on it.
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("pages.pdf"));
        const QImage crop(QStringLiteral(MYELIN_SOURCE_DIR "/tests/fixtures/formula_crop_180.png"));
        QHash<int, QVector<QRectF>> blocks;
        {
            QPdfWriter writer(path);
            writer.setPageSize(QPageSize(QPageSize::A4));
            writer.setPageMargins(QMarginsF());
            writer.setResolution(72);
            QPainter painter(&writer);
            for (int page = 0; page < 2; ++page) {
                if (page > 0) writer.newPage();
                for (int row = 0; row < 12; ++row) {
                    const QRectF box(100, 40 + row * 60, 200, 200.0 * crop.height() / crop.width());
                    painter.drawImage(box, crop);
                    blocks[page].append(box);
                }
            }
        }
        auto index = std::make_unique<FormulaIndex>(dir.filePath(QStringLiteral("formula.sqlite")));
        QEventLoop loop;
        bool firstDone = false;
        connect(index.get(), &FormulaIndex::progress, &loop, [&](const QString &, int done, int) {
            if (done < 1) return;
            firstDone = true;
            loop.quit();
        });
        QTimer::singleShot(120000, &loop, &QEventLoop::quit);
        index->setDocument(path, QByteArray(32, 'q'), blocks);
        loop.exec();
        QVERIFY(firstDone);
        QThread::msleep(5); // the worker is now rendering page 2
        QElapsedTimer timer;
        timer.start();
        index.reset();
        const qint64 elapsed = timer.elapsed();
        qInfo("quit during render: %lld ms", static_cast<long long>(elapsed));
        QVERIFY(elapsed < 500);
    }
};

QTEST_MAIN(FormulaTest)
#include "formula_test.moc"
