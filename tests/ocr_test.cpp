// OCR + image indexing tests: Tesseract is linked directly (no Python) and
// results are cached by source SHA + page + recipe, never stored as source
// bytes.

#include "anchor.h"
#include "ocr.h"
#include "ocrindex.h"
#include "ocrlayout.h"
#include "liquidview_p.h"
#include "searchindex.h"
#include "sourceblock.h"
#include "sourcepane.h"
#include "liquidview.h"
#include "imageview.h"
#include "pdfselectionview.h"
#include "mainwindow.h"
#include "documentstore.h"
#include "homewidgets.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFont>
#include <QImage>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfView>
#include <QPdfWriter>
#include <QPageSize>
#include <QFile>
#include <QDir>
#include <QJsonObject>
#include <QJsonDocument>
#include <QLineEdit>
#include <QListWidget>
#include <QStackedWidget>
#include <QTest>
#include <QTimer>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <cmath>
#include <cstdio>
#include <sqlite3.h>
#include <memory>
#ifdef Q_OS_LINUX
#include <sys/stat.h>
#include <fcntl.h>
#endif

static int failures = 0;

static void check(bool condition, const char *what)
{
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

static QImage textImage(const QString &text)
{
    QImage image(1600, 420, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter p(&image);
    p.setPen(Qt::black);
    QFont f(QStringLiteral("DejaVu Sans"));
    f.setPixelSize(58);
    p.setFont(f);
    p.drawText(QRect(70, 100, 1460, 220), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, text);
    p.end();
    return image;
}

static QImage darkScreenshotImage(const QString &text)
{
    QImage image(1500, 560, QImage::Format_RGB32);
    image.fill(QColor(28, 31, 36));
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    // A dark-mode chat/code style bubble and cursor.
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(48, 55, 66));
    p.drawRoundedRect(QRect(45, 40, 1410, 300), 22, 22);
    p.setBrush(QColor(71, 121, 186));
    p.drawRoundedRect(QRect(45, 390, 780, 120), 22, 22);
    p.setPen(QColor(226, 230, 238));
    QFont f(QStringLiteral("DejaVu Sans"));
    f.setPixelSize(52);
    p.setFont(f);
    p.drawText(QRect(90, 85, 1310, 210), Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap,
               text);
    p.setPen(QColor(240, 244, 250));
    p.drawText(QRect(85, 415, 700, 70), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("darkmode screenshot"));
    p.end();
    return image;
}

static QImage tallTextImage(const QString &text)
{
    QImage image(1600, 1400, QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter p(&image);
    p.setPen(Qt::black);
    QFont f(QStringLiteral("DejaVu Sans"));
    f.setPixelSize(64);
    p.setFont(f);
    p.drawText(QRect(80, 180, 1440, 1000), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, text);
    p.end();
    return image;
}

// A raw Tesseract page built by hand: paragraphs in Tesseract's order, each a
// list of lines of (word, box, confidence). Text/offsets as recognize() makes
// them ("\n" between lines, "\n\n" between paragraphs).
struct RawWord { QString text; QRectF box; int confidence = 95; };
using RawLine = QVector<RawWord>;
static OcrPage rawPage(int pageIndex, const QVector<QVector<RawLine>> &paragraphs,
                       const QVector<QRectF> &visuals = {})
{
    OcrPage page;
    page.status = OcrStatus::Recognized;
    page.page = pageIndex;
    page.pageSize = QSizeF(612, 792);
    page.visuals = visuals;
    for (const QVector<RawLine> &lines : paragraphs) {
        if (!page.text.isEmpty()) page.text += QStringLiteral("\n\n");
        OcrParagraph para;
        para.start = int(page.text.size());
        for (int l = 0; l < lines.size(); ++l) {
            if (l > 0) page.text += QLatin1Char('\n');
            for (int w = 0; w < lines.at(l).size(); ++w) {
                if (w > 0) page.text += QLatin1Char(' ');
                const RawWord &raw = lines.at(l).at(w);
                OcrWord word;
                word.text = raw.text;
                word.box = raw.box;
                word.confidence = raw.confidence;
                word.start = int(page.text.size());
                page.text += raw.text;
                word.end = int(page.text.size());
                page.words.append(word);
                para.box = para.box.isNull() ? raw.box : para.box.united(raw.box);
            }
        }
        para.end = int(page.text.size());
        para.text = page.text.mid(para.start, para.end - para.start);
        page.paragraphs.append(para);
    }
    return page;
}

// Words laid left to right from x on a baseline at y, 6 pt tall.
static RawLine words(const QString &line, qreal x, qreal y, qreal height = 6)
{
    RawLine out;
    for (const QString &w : line.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        const qreal width = w.size() * 4.2;
        out.append({w, QRectF(x, y, width, height)});
        x += width + 3;
    }
    return out;
}

// A two-up scan page like Coxeter p. 4-5: two columns, a running head on
// each, a first line Tesseract split off, i-dot specks read as a line
// inside a sentence, a drawing Tesseract missed (only its labels came out)
// with its caption, and a word hyphenated across lines.
static OcrPage twoUpScan(int pageIndex, const QString &leftHead, const QString &rightHead)
{
    RawLine specky = words(QStringLiteral("Then we no longer need the"), 343, 541);
    for (const QString &speck : {QStringLiteral("i"), QStringLiteral("inci"), QStringLiteral("ition")}) {
        specky.append({speck, QRectF(460 + specky.size() * 9, 541, 6, 0.7)});
    }
    specky += words(QStringLiteral("questionable principle"), 441, 541);
    return rawPage(pageIndex, {
        {words(leftHead, 14, 195)},
        {words(QStringLiteral("Of the thirteen books the first six may be very briefly described as deal-"), 13, 206),
         words(QStringLiteral("ing respectively with triangles and rectangles and circles and the rest."), 13, 215)},
        {{{QStringLiteral("B"), QRectF(60, 300, 5, 6)}, {QStringLiteral("C"), QRectF(200, 300, 5, 6)}}},
        {words(QStringLiteral("Figure 1.3a"), 130, 330)},
        {words(QStringLiteral("The pedagogical difficulty is sometimes avoided by joining things up here."), 15, 345)},
        {words(rightHead, 448, 192)},
        {words(QStringLiteral("1.26 If ABC is a triangle with D on the side BC extended, while D' is"), 352, 375)},
        {words(QStringLiteral("analogously related to another triangle so that the two are congruent."), 343, 384),
         specky,
         words(QStringLiteral("of superposition in order to prove Euclid I.4 here."), 343, 550)},
    });
}


int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir sandbox;
    qputenv("XDG_DATA_HOME", sandbox.filePath(QStringLiteral("data")).toUtf8());
    qputenv("XDG_CONFIG_HOME", sandbox.filePath(QStringLiteral("config")).toUtf8());
    qputenv("XDG_CACHE_HOME", sandbox.filePath(QStringLiteral("cache")).toUtf8());
    qputenv("HOME", sandbox.filePath(QStringLiteral("home")).toUtf8());
    qputenv("MYELIN_DISABLE_PARAGRAPH_INDEX", "1");
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Myelin Notes"));
    QApplication::setOrganizationName(QStringLiteral("Myelin"));


    // OCR layout repair (pure; no Tesseract): reading order, specks,
    // split first lines, running heads, figures Tesseract missed.
    {
        const OcrPage raw = twoUpScan(10, QStringLiteral("4 TRIANGLES"), QStringLiteral("CONGRUENCE"));
        const OcrPage page = OcrLayout::refine(raw);
        check(page.valid(), "refined scan page stays valid");
        bool exact = true;
        for (const OcrParagraph &para : page.paragraphs) {
            exact = exact && page.text.mid(para.start, para.end - para.start) == para.text;
        }
        for (const OcrWord &word : page.words) {
            exact = exact && page.text.mid(word.start, word.end - word.start) == word.text;
        }
        check(exact, "refined paragraph and word offsets index the refined text exactly");
        check(page.text.indexOf(QStringLiteral("Of the thirteen")) < page.text.indexOf(QStringLiteral("analogously")),
              "the left column is read before the right column");
        check(!page.text.contains(QStringLiteral(" inci ")) && !page.text.contains(QStringLiteral(" ition"))
                  && page.text.contains(QStringLiteral("need the questionable")),
              "i-dot specks read as words are dropped");
        int merged = -1;
        for (int i = 0; i < page.paragraphs.size(); ++i) {
            if (page.paragraphs.at(i).text.startsWith(QStringLiteral("1.26 If ABC"))) merged = i;
        }
        check(merged >= 0 && page.paragraphs.at(merged).text.contains(QStringLiteral("analogously"))
                  && page.paragraphs.at(merged).kind == QLatin1String("paragraph"),
              "a first line Tesseract split off rejoins its paragraph and is not a heading");
        bool caption = false;
        for (const OcrParagraph &para : page.paragraphs) {
            if (para.text == QLatin1String("Figure 1.3a")) caption = para.kind == QLatin1String("caption");
        }
        check(caption, "a figure caption is a caption");
        bool figure = false;
        for (const QRectF &visual : page.visuals) {
            figure = figure || (visual.top() >= 220 && visual.bottom() <= 330 && visual.left() <= 20
                                && visual.contains(QPointF(62, 303)));
        }
        check(figure, "a drawing Tesseract missed becomes a figure above its caption");
        check(!page.text.contains(QStringLiteral("B C")), "the drawing's labels join the figure");
        check(OcrLayout::refine(raw).text == page.text, "refinement is deterministic");

        const OcrPage next = OcrLayout::refine(
            twoUpScan(11, QStringLiteral("6 TRIANGLES"), QStringLiteral("CONGRUENCE")));
        QHash<QString, int> keys;
        for (const OcrPage *p : {&page, &next}) {
            QSet<QString> pageKeys;
            for (const OcrLayout::EdgeLine &edge : OcrLayout::edgeLines(*p)) pageKeys.insert(edge.key);
            for (const QString &key : pageKeys) ++keys[key];
        }
        QStringList furniture;
        for (int i : OcrLayout::furniture(page, keys)) furniture.append(page.paragraphs.at(i).text);
        check(furniture.contains(QStringLiteral("4 TRIANGLES")) && furniture.contains(QStringLiteral("CONGRUENCE"))
                  && furniture.size() == 2,
              "running heads repeated across pages are furniture, nothing else is");
        const OcrPage single = OcrLayout::refine(
            twoUpScan(12, QStringLiteral("8 TRIANGLES"), QStringLiteral("REFLECTION 7")));
        QStringList alone;
        for (int i : OcrLayout::furniture(single, {})) alone.append(single.paragraphs.at(i).text);
        check(alone.contains(QStringLiteral("REFLECTION 7")) && alone.contains(QStringLiteral("8 TRIANGLES")),
              "a capitalised head carrying a page number is furniture on its own");

        // Tables of contents: Tesseract reads one paragraph per column; the
        // rows come back, and a two-up spine is never crossed.
        {
            QVector<QVector<RawLine>> columns;
            for (qreal x : {20.0, 345.0}) {     // left and right book page
                QVector<RawLine> numbers, titles, pages;
                for (int r = 0; r < 3; ++r) {
                    const qreal y = 300 + r * 9;
                    numbers.append(words(QStringLiteral("19.%1").arg(r + 1), x, y));
                    titles.append(words(r == 0 ? QStringLiteral("The use of two parameters on a surface")
                                               : QStringLiteral("Directions on a surface"), x + 25, y));
                    pages.append(words(QString::number(342 + r * 3), x + 205, y));
                }
                columns += {numbers, titles, pages};
            }
            const OcrPage toc = OcrLayout::refine(rawPage(5, columns));
            int listings = 0;
            bool rows = false;
            for (const OcrParagraph &para : toc.paragraphs) {
                if (para.kind != QLatin1String("listing")) continue;
                ++listings;
                rows = rows || para.text.startsWith(QStringLiteral("19.1 The use of two parameters on a surface 342\n19.2"));
            }
            check(listings == 2 && rows,
                  "a contents page is text, row by row, one listing per book page");
            // Its page numbers stand further off than the book pages do.
            const QVector<QRectF> regions = OcrLayout::contentsRegions(rawPage(5, columns));
            check(regions.isEmpty(), "three rows are not enough to call a page contents");
            QVector<QVector<RawLine>> full;
            for (qreal x : {20.0, 320.0}) {
                QVector<RawLine> titles, pages;
                for (int r = 0; r < 8; ++r) {
                    titles.append(words(QStringLiteral("Regular tessellations"), x + 25, 300 + r * 9));
                    pages.append(words(QString::number(342 + r * 3), x + 240, 300 + r * 9));
                }
                full += {titles, pages};
            }
            const QVector<QRectF> both = OcrLayout::contentsRegions(rawPage(5, full));
            check(both.size() == 2 && both.at(0).right() < 330 && both.at(1).left() > 280,
                  "each book page of a contents scan is found, split at the fold");
            const OcrPage split = OcrLayout::refine(rawPage(5, full));
            bool crossed = false;
            for (const OcrParagraph &para : split.paragraphs) crossed = crossed || para.box.width() > 300;
            check(!crossed, "nothing joins across the fold of a contents scan");
            // Two index columns side by side are text, not a table.
            QVector<RawLine> left, second;
            for (int r = 0; r < 6; ++r) {
                left.append(words(QStringLiteral("Abscissa, 109"), 20, 300 + r * 9));
                second.append(words(QStringLiteral("Areal coordinates, 218-221"), 150, 300 + r * 9));
            }
            const OcrPage index = OcrLayout::refine(rawPage(6, {left, second}));
            check(index.paragraphs.size() == 2 && index.paragraphs.at(0).kind == QLatin1String("listing")
                      && index.paragraphs.at(1).kind == QLatin1String("listing")
                      && index.paragraphs.at(0).text.startsWith(QStringLiteral("Abscissa, 109\nAbscissa, 109")),
                  "index columns stay separate and keep one entry a line");
        }
        // A page lying askew: its lines come out torn into paragraphs lying
        // across each other, and the scan is shown instead.
        {
            QVector<QVector<RawLine>> torn, even;
            for (int r = 0; r < 8; ++r) {
                const QString line = QStringLiteral("find expressions for the radius of the circle");
                torn.append({words(line, 20, 300 + r * 9), words(line, 20, 318 + r * 9)});
                even.append({words(line, 20, 300 + r * 40)});
            }
            OcrPage askew = rawPage(3, torn);
            check(OcrLayout::tangledPages(askew).size() == 1, "a page of torn lines is recognised");
            check(OcrLayout::tangledPages(rawPage(3, even)).isEmpty(), "an ordinary page is not");
            const OcrPage shown = OcrLayout::withScans(askew, OcrLayout::tangledPages(askew), {});
            int scans = 0, covered = 0;
            for (const OcrParagraph &para : shown.paragraphs) {
                scans += para.kind == QLatin1String("scan") ? 1 : 0;
                covered += para.kind == QLatin1String("covered") ? 1 : 0;
            }
            check(scans == 1 && covered == 7 && shown.text == askew.text && shown.words.size() == askew.words.size(),
                  "it is shown as one scan, with its text kept for search");
            for (OcrParagraph &para : askew.paragraphs) para.kind = QStringLiteral("listing");
            check(OcrLayout::tangledPages(askew).isEmpty(), "an index stays text");
        }
        // Words the source never uses, read with little confidence, are shown
        // as printed; sure ones, and anything in a short source, stay text.
        {
            QSet<QString> vocabulary{QStringLiteral("gather"), QStringLiteral("round")};
            for (int i = 0; i < 400; ++i) {
                vocabulary.insert(QStringLiteral("word") + QChar(u'a' + i % 26) + QChar(u'a' + i / 26));
            }
            OcrPage page = rawPage(4, {{words(QStringLiteral("dn ationns fel Aneel"), 20, 300)},
                                       {words(QStringLiteral("dn ationns fel Aneel"), 20, 340)},
                                       {words(QStringLiteral("gather round gather round"), 20, 380)},
                                       {words(QStringLiteral("OP _ek/k = OQ"), 20, 420)}});
            for (OcrWord &word : page.words) {
                word.confidence = word.box.top() > 330 && word.box.top() < 370 ? 95 : 40;
            }
            const OcrPage shown = OcrLayout::withScans(page, {}, vocabulary);
            QStringList kinds;
            for (const OcrParagraph &para : shown.paragraphs) kinds << para.kind;
            check(kinds.size() == 4 && kinds.at(0) == QLatin1String("scan") && kinds.at(1) == QLatin1String("paragraph")
                      && kinds.at(2) == QLatin1String("paragraph") && kinds.at(3) == QLatin1String("formula"),
                  "garbled words are shown as the scan, garbled mathematics as a formula");
            const OcrPage untouched = OcrLayout::withScans(page, {}, {QStringLiteral("gather")});
            check(untouched.paragraphs.at(0).kind == QLatin1String("paragraph"),
                  "a source too short to know its words keeps its text");
        }
        // Mathematics: formula lines are cut out of their paragraph (shown
        // as the scan); prose, headings, citations and captions are not.
        {
            const OcrPage math = OcrLayout::refine(rawPage(14, {
                {words(QStringLiteral("In describing a triangle ABC it is customary to call the sides"), 20, 200),
                 words(QStringLiteral("a = BC, b = CA, c = AB,"), 80, 209),
                 words(QStringLiteral("the semiperimeter"), 20, 218),
                 words(QStringLiteral("s = (a + b + c)/2,"), 100, 227),
                 words(QStringLiteral("the angles A, B, C, and the area of the triangle."), 20, 236)},
                {words(QStringLiteral("1.4 THE MEDIANS AND THE CENTROID"), 20, 260)},
                {words(QStringLiteral("G.H. Hardy [2, p. 26]"), 150, 280)},
                {words(QStringLiteral("Figure 5.4a Figure 5.4b"), 100, 300)},
            }));
            QStringList formulas;
            QString heading;
            for (const OcrParagraph &para : math.paragraphs) {
                if (para.kind == QLatin1String("formula")) formulas.append(para.text);
                if (para.kind == QLatin1String("heading")) heading = para.text;
            }
            check(formulas == QStringList({QStringLiteral("a = BC, b = CA, c = AB,"),
                                           QStringLiteral("s = (a + b + c)/2,")}),
                  "displayed formulas become formula blocks, prose and citations do not");
            check(heading == QLatin1String("1.4 THE MEDIANS AND THE CENTROID"),
                  "a capitalised section title is a heading, not a formula");
            check(math.text.contains(QStringLiteral("s = (a + b + c)/2,")),
                  "formula text stays in the page for search");
        }

        // The formula detector finds displays Tesseract read as prose: their
        // lines become a formula paragraph (with the equation number on the
        // row), the page text and every offset stay as they were.
        {
            const OcrPage page = OcrLayout::refine(rawPage(3, {
                {words(QStringLiteral("In the notation of vectors this becomes the relation"), 20, 200),
                 words(QStringLiteral("dr dx dy which is"), 90, 212),
                 words(QStringLiteral("where the letters have the meaning given above."), 20, 224)},
            }));
            QRectF display;
            for (const OcrWord &word : page.words) {
                if (word.box.center().y() > 208 && word.box.center().y() < 222 && word.text != QLatin1String("is")) {
                    display |= word.box;
                }
            }
            const OcrPage cut = OcrLayout::withDisplays(page, {display});
            QStringList kinds, texts;
            bool exact = true;
            for (const OcrParagraph &para : cut.paragraphs) {
                kinds.append(para.kind);
                texts.append(para.text);
                exact = exact && cut.text.mid(para.start, para.end - para.start) == para.text;
            }
            check(kinds == QStringList({QStringLiteral("paragraph"), QStringLiteral("formula"),
                                        QStringLiteral("paragraph")}),
                  "a detected display is cut out of its paragraph");
            check(texts.value(1) == QLatin1String("dr dx dy which is"), "the rest of its row goes with it");
            check(exact && cut.text == page.text && cut.words.size() == page.words.size(),
                  "cutting out displays leaves the page text and offsets alone");
            check(OcrLayout::withDisplays(page, {}).paragraphs.size() == page.paragraphs.size()
                      && OcrLayout::withDisplays(page, {QRectF(400, 700, 50, 10)}).paragraphs.size()
                             == page.paragraphs.size(),
                  "displays elsewhere change nothing");
        }

        // Display-only dehyphenation of OCR text.
        const QString hyphenated = QStringLiteral("deal-\ning with");
        const QString shown = LiquidDetail::displayText(hyphenated, false, true);
        check(shown.size() == hyphenated.size() && shown.at(4) == QChar(0x00AD) && shown.at(5) == QChar(0x200B),
              "OCR line-break hyphen shows as a soft hyphen, offsets unchanged");
        check(LiquidDetail::displayText(hyphenated).at(4) == QLatin1Char('-'),
              "native text keeps its printed hyphen");
        check(LiquidDetail::displayText(QStringLiteral("well-\nKnown"), false, true).at(4) == QLatin1Char('-'),
              "a hyphen before a capital stays");
    }

    QString ocrError;
    const bool available = Ocr::available(&ocrError);
    check(available, qPrintable(QStringLiteral("Tesseract OCR is available: %1").arg(ocrError)));

    if (available) {
        OcrCache::instance().setDatabasePath(sandbox.filePath(QStringLiteral("ocr.sqlite")));
        const QImage image = textImage(QStringLiteral(
            "The quick brown fox jumps over the lazy dog. Geometry is searchable."));
        const OcrPage page = Ocr::recognize(image, QSizeF(image.width(), image.height()), 0);
        check(page.valid(), "Tesseract recognizes text from an image");
        check(page.text.contains(QStringLiteral("quick"), Qt::CaseInsensitive),
              "OCR page text contains the rendered word");
        check(!page.paragraphs.isEmpty() && !page.words.isEmpty(),
              "OCR page carries paragraphs and word boxes");
        bool wordOffsets = !page.words.isEmpty();
        for (const OcrWord &word : page.words) {
            if (word.start < 0 || word.end <= word.start || word.end > page.text.size()
                || page.text.mid(word.start, word.end - word.start) != word.text) {
                wordOffsets = false;
                break;
            }
        }
        check(wordOffsets, "OCR words index exact page-text offsets");
        const QVector<QRectF> boxes = page.boxesForRange(
            int(page.text.indexOf(QStringLiteral("quick"))), int(page.text.indexOf(QStringLiteral("quick"))) + 5);
        check(!boxes.isEmpty() && boxes.first().isValid(), "OCR hit boxes cover search offsets");

        const QString imagePath = sandbox.filePath(QStringLiteral("scan.png"));
        check(image.save(imagePath), "synthetic scan is writable");
        const QByteArray sha = AnchorResolver::fileSha256(imagePath);
        check(OcrCache::instance().storePage(sha, page), "OCR page can be stored in the cache");

        QString error;
        const QVector<SourceBlock> blocks = SourceBlockExtractor::extract(
            imagePath, sha, {}, &error);
        bool hasOcr = false;
        bool hasText = false;
        for (const SourceBlock &block : blocks) {
            if (block.recipe == QLatin1String("ocr")) {
                hasOcr = true;
                if (block.text.contains(QStringLiteral("geometry"), Qt::CaseInsensitive)) hasText = true;
                if (block.textEnd > 0
                    && page.text.mid(block.textStart, block.textEnd - block.textStart) != block.text) {
                    hasText = false;
                }
            }
        }
        check(hasOcr && hasText, "image extraction yields OCR blocks with page-local offsets");

        OcrPage cached;
        check(OcrCache::instance().page(sha, 0, &cached)
                  && cached.text == OcrLayout::refine(page).text,
              "OCR page is cached by source SHA + recipe and read layout-refined");

        // Liquid blocks of a two-up scan: Tesseract's column order, running
        // heads as margin blocks, the figure placed right before its caption.
        {
            const QString blank = sandbox.filePath(QStringLiteral("two-up-scan.pdf"));
            {
                QPdfWriter writer(blank);
                writer.setPageSize(QPageSize(QPageSize::Letter));
                QPainter painter(&writer);
                painter.fillRect(QRect(0, 0, 10, 10), Qt::white);
                writer.newPage();
                painter.fillRect(QRect(0, 0, 10, 10), Qt::white);
                writer.newPage();
                painter.fillRect(QRect(0, 0, 10, 10), Qt::white);
            }
            const QByteArray scanSha = AnchorResolver::fileSha256(blank);
            const QString recipe = Ocr::recipe();
            const QStringList heads{QStringLiteral("4 TRIANGLES"), QStringLiteral("6 TRIANGLES"),
                                    QStringLiteral("8 TRIANGLES")};
            for (int i = 0; i < 3; ++i) {
                OcrPage raw = twoUpScan(i, heads.at(i), QStringLiteral("CONGRUENCE"));
                raw.recipe = recipe;
                check(OcrCache::instance().storePage(scanSha, raw), "two-up scan page is cached");
            }
            bool pending = true;
            QString error;
            const QVector<SourceBlock> blocks = SourceBlockExtractor::extract(
                blank, scanSha, {}, &error, &pending);
            QVector<SourceBlock> first;
            for (const SourceBlock &block : blocks) {
                if (block.page == 0) first.append(block);
            }
            auto at = [&](const QString &prefix) {
                for (int i = 0; i < first.size(); ++i) {
                    if (first.at(i).text.startsWith(prefix)) return i;
                }
                return -1;
            };
            int figure = -1;
            for (int i = 0; i < first.size(); ++i) {
                if (first.at(i).recipe == QLatin1String("visual")) figure = i;
            }
            const int head = at(QStringLiteral("4 TRIANGLES"));
            const int rightHead = at(QStringLiteral("CONGRUENCE"));
            check(!pending && head >= 0 && first.at(head).kind == QLatin1String("margin")
                      && rightHead >= 0 && first.at(rightHead).kind == QLatin1String("margin"),
                  "running heads of a scan are margin blocks, hidden from Liquid");
            check(at(QStringLiteral("Of the thirteen")) < at(QStringLiteral("The pedagogical"))
                      && at(QStringLiteral("The pedagogical")) < at(QStringLiteral("1.26 If ABC")),
                  "scan blocks follow the columns, not the page height");
            check(figure >= 0 && figure + 1 == at(QStringLiteral("Figure 1.3a")),
                  "the figure comes right before its caption");
            bool formulaCrop = false;
            bool formulaText = false;
            for (const SourceBlock &block : blocks) {
                if (block.kind == QLatin1String("formula")) {
                    formulaCrop = formulaCrop || block.recipe == QLatin1String("visual");
                    formulaText = formulaText || block.recipe != QLatin1String("visual");
                }
            }
            Q_UNUSED(formulaCrop);
            check(!formulaText, "formula blocks are never reflowed text");
            int orders = 0;
            for (int i = 0; i < first.size(); ++i) orders += first.at(i).order == i ? 1 : 0;
            check(orders == first.size(), "block order is the reading order without gaps");
        }

        SearchIndex index(sandbox.filePath(QStringLiteral("search.sqlite")));
        index.indexSource(QStringLiteral("doc-image"), imagePath);
        index.flush();
        const QVector<SearchIndex::Hit> hits = index.search(QStringLiteral("geometry"), 10);
        bool imageHit = false;
        for (const SearchIndex::Hit &hit : hits) {
            if (hit.kind == SearchIndex::Hit::Page && hit.path == imagePath && hit.page == 0) {
                imageHit = true;
            }
        }
        check(imageHit, "global FTS search finds OCR text in an image");
    }


    if (available) {
        OcrCache::instance().setDatabasePath(sandbox.filePath(QStringLiteral("ocr.sqlite")));
        // A scanned PDF (an image drawn into a PDF page): QtPdf has no text
        // layer, so OCR must supply both search text and Liquid blocks.
        const QString scanPdf = sandbox.filePath(QStringLiteral("scanned.pdf"));
        {
            QPdfWriter writer(scanPdf);
            writer.setResolution(72);
            writer.setPageSize(QPageSize(QPageSize::A4));
            QPainter p(&writer);
            const QImage scan = textImage(QStringLiteral(
                "Scanned geometry page with unique ocrword and searchable prose."));
            p.drawImage(QRectF(40, 90, 515, 135), scan);
            p.end();
        }
        {
            QPdfDocument doc;
            check(doc.load(scanPdf) == QPdfDocument::Error::None, "scanned PDF fixture loads");
            check(doc.pageCount() == 1, "scanned PDF has one page");
            check(Ocr::needsOcr(doc.getAllText(0).text()), "scanned PDF has no usable text layer");
            const QByteArray sha = AnchorResolver::fileSha256(scanPdf);
            QString error;
            {
                OcrIndex ocr;
                bool done = false;
                QObject::connect(&ocr, &OcrIndex::finished,
                                 [&](const QString &path, const QByteArray &) {
                    if (path == scanPdf) done = true;
                });
                ocr.request(scanPdf);
                QElapsedTimer waitTimer;
                waitTimer.start();
                while (!done && waitTimer.elapsed() < 15000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(5);
                }
                check(done, "background OCR finishes a scanned PDF");
                OcrPage cached;
                check(OcrCache::instance().page(sha, 0, &cached) && cached.valid(),
                      "background OCR stores the scanned page by source hash");
            }
            const QVector<SourceBlock> blocks = SourceBlockExtractor::extract(
                scanPdf, sha, {}, &error);
            bool hasOcrBlock = false;
            bool hasWord = false;
            for (const SourceBlock &block : blocks) {
                if (block.recipe == QLatin1String("ocr")) {
                    hasOcrBlock = true;
                    if (block.text.contains(QStringLiteral("ocrword"), Qt::CaseInsensitive)) {
                        hasWord = true;
                    }
                }
            }
            check(hasOcrBlock && hasWord, "scanned PDF extracts OCR text blocks");

            SearchIndex index(sandbox.filePath(QStringLiteral("scan-search.sqlite")));
            index.indexSource(QStringLiteral("doc-scan"), scanPdf);
            index.flush();
            const QVector<SearchIndex::Hit> hits = index.search(QStringLiteral("ocrword"), 10);
            bool pageHit = false;
            for (const SearchIndex::Hit &hit : hits) {
                if (hit.kind == SearchIndex::Hit::Page && hit.path == scanPdf && hit.page == 0) {
                    pageHit = true;
                }
            }
            check(pageHit, "global search finds OCR text in a scanned PDF");

            SourceBlockStore store(sandbox.filePath(QStringLiteral("scan-blocks.sqlite")));
            check(store.open(&error), "scanned PDF block store opens");
            check(store.ingestAll(sha, blocks,
                                  {{QStringLiteral("text"), SourceBlockRules::kTextRecipeVersion},
                                   {QStringLiteral("visual"), SourceBlockRules::kVisualRecipeVersion},
                                   {QStringLiteral("ocr"), SourceBlockRules::kOcrRecipeVersion}},
                                  &error),
                  "OCR blocks ingest into block store");
            bool activeOcr = false;
            for (const SourceBlock &block : store.activeAll(sha)) {
                if (block.recipe == QLatin1String("ocr")) activeOcr = true;
            }
            check(activeOcr, "OCR blocks become active in the shared block store");
        }
        // Scanned PDF in the real SourcePane: Ctrl+F finds the OCR term,
        // highlights OCR boxes, and Liquid reflows OCR blocks.
        {
            SourcePane pane;
            pane.resize(900, 700);
            pane.show();
            pane.loadNoteDocuments({scanPdf}, false);
            int found = -1;
            bool searching = false;
            QObject::connect(&pane, &SourcePane::findCount,
                             [&](int, int total, bool more) { found = total; searching = more; });
            pane.find(QStringLiteral("ocrword"), 0);
            QElapsedTimer timer;
            timer.start();
            while ((searching || found < 0) && timer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            check(found > 0, "Ctrl+F finds OCR text in a scanned PDF");
            PdfSelectionView *pdfView = nullptr;
            for (QPdfView *view : pane.findChildren<QPdfView *>()) {
                pdfView = dynamic_cast<PdfSelectionView *>(view);
                if (pdfView) break;
            }
            check(pdfView != nullptr && pdfView->hasOcrHighlight(),
                  "OCR search hit highlights boxes on the PDF page");
            pane.setLiquidMode(true);
            LiquidView *liquid = pane.findChild<LiquidView *>();
            timer.restart();
            while (liquid && liquid->blocks().isEmpty() && timer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            bool liquidOcr = false;
            if (liquid) {
                for (const SourceBlock &block : liquid->blocks()) {
                    if (block.recipe == QLatin1String("ocr")) liquidOcr = true;
                }
            }
            check(liquidOcr, "Liquid mode has OCR blocks for the scanned PDF");
        }
        // Standalone image as a first-class medium: viewer, OCR, Liquid.
        {
            const QString imagePath = sandbox.filePath(QStringLiteral("standalone.png"));
            const QImage image = textImage(QStringLiteral(
                "Standalone image with unique imageword and fuzzy prose."));
            check(image.save(imagePath), "standalone image fixture is writable");
            const QByteArray imageSha = AnchorResolver::fileSha256(imagePath);
            {
                OcrIndex ocr;
                bool done = false;
                QObject::connect(&ocr, &OcrIndex::finished,
                                 [&](const QString &path, const QByteArray &) {
                    if (path == imagePath) done = true;
                });
                ocr.request(imagePath);
                QElapsedTimer waitTimer;
                waitTimer.start();
                while (!done && waitTimer.elapsed() < 15000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(5);
                }
                OcrPage cached;
                check(done && OcrCache::instance().page(imageSha, 0, &cached) && cached.valid(),
                      "background OCR indexes a standalone image");
            }
            SourcePane pane;
            pane.resize(700, 600);
            pane.show();
            pane.loadNoteDocuments({imagePath}, false);
            ImageSourceView *imageView = pane.findChild<ImageSourceView *>();
            check(imageView != nullptr && !imageView->image().isNull(),
                  "standalone image opens in the image reader");
            int found = -1;
            bool searching = false;
            QObject::connect(&pane, &SourcePane::findCount,
                             [&](int, int total, bool more) { found = total; searching = more; });
            pane.find(QStringLiteral("imageword"), 0);
            QElapsedTimer timer;
            timer.start();
            while ((searching || found < 0) && timer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            check(found > 0, "Ctrl+F finds OCR text in a standalone image");
            pane.setLiquidMode(true);
            LiquidView *liquid = pane.findChild<LiquidView *>();
            timer.restart();
            while (liquid && liquid->blocks().isEmpty() && timer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            bool imageLiquid = false;
            if (liquid) {
                for (const SourceBlock &block : liquid->blocks()) {
                    if (block.recipe == QLatin1String("ocr")
                        && block.text.contains(QStringLiteral("imageword"), Qt::CaseInsensitive)) {
                        imageLiquid = true;
                    }
                }
            }
            check(imageLiquid, "image Liquid mode reflows OCR paragraph blocks");
        }
        // Home global search: a standalone image imported as a Document is
        // indexed by OCR and shown in Home's search results.
        {
            const QString imagePath = sandbox.filePath(QStringLiteral("home-ocr.png"));
            const QImage image = textImage(QStringLiteral(
                "Homepage OCR media search with unique homeword phrase."));
            check(image.save(imagePath), "home search image fixture is writable");
            DocumentStore documents;
            const SourceDocument created = documents.createFromFile(imagePath);
            check(!created.id.isEmpty(), "standalone image becomes a Document");
            OcrCache::instance().setDatabasePath(sandbox.filePath(QStringLiteral("ocr.sqlite")));
            MainWindow window;
            window.resize(1100, 760);
            window.show();
            // Wait for background OCR + FTS indexing to produce the page hit.
            const QByteArray sha = AnchorResolver::fileSha256(created.path);
            QElapsedTimer timer;
            timer.start();
            OcrPage page;
            while (!OcrCache::instance().page(sha, 0, &page) && timer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(10);
            }
            QLineEdit *search = nullptr;
            for (QLineEdit *line : window.findChildren<QLineEdit *>()) {
                if (line->placeholderText() == QStringLiteral("Search all media…")) {
                    search = line;
                    break;
                }
            }
            check(search != nullptr, "Home exposes the global search field");
            QListWidget *resultsWidget = window.findChild<QListWidget *>(
                QStringLiteral("HomeSearchResults"));
            HomeSearchList *results = static_cast<HomeSearchList *>(resultsWidget);
            check(results != nullptr, "Home exposes global media search results");
            if (search && results) {
                // Let the search index worker finish writing the OCR page.
                QApplication::processEvents();
                timer.restart();
                while (timer.elapsed() < 1500) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(10);
                }
                search->setText(QStringLiteral("homeword"));
                bool populated = false;
                timer.restart();
                while (!populated && timer.elapsed() < 8000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(10);
                    populated = results->count() > 0;
                }
                check(populated, "Home global search finds OCR text in imported media");
                bool hasPath = false;
                for (int i = 0; i < results->count(); ++i) {
                    if (results->item(i)->data(HomeSearch::PathRole).toString() == created.path
                        || results->item(i)->data(HomeSearch::WorkIdRole).toString() == created.id) {
                        hasPath = true;
                    }
                }
                check(hasPath, "Home search result points at the standalone image document");
                if (hasPath && results->count() > 0) {
                    const QRect rect = results->visualItemRect(results->item(0));
                    QTest::mouseClick(results->viewport(), Qt::LeftButton, {}, rect.center());
                    QApplication::processEvents(QEventLoop::AllEvents, 50);
                    SourcePane *pane = window.findChild<SourcePane *>();
                    check(pane != nullptr && pane->documents().contains(created.path),
                          "activating a Home search hit opens the image document");
                }
            }
        }
    }


    if (available) {
        // Dark-mode screenshots / code windows are primary media: OCR must
        // not reject them by appearance before recognition.
        {
            const QImage dark = darkScreenshotImage(
                QStringLiteral("Dark mode chat mentions zephyrquill and a colour palette."));
            const OcrPage darkPage = Ocr::recognize(
                dark, QSizeF(dark.width(), dark.height()), 0);
            check(darkPage.status == OcrStatus::Recognized && darkPage.valid(),
                  "dark-mode screenshot is not gated out before OCR");
            check(darkPage.text.contains(QStringLiteral("zephyrquill"), Qt::CaseInsensitive),
                  "OCR reads text from a dark screenshot");
            const QString darkPath = sandbox.filePath(QStringLiteral("dark-chat.png"));
            check(dark.save(darkPath), "dark screenshot fixture is writable");
            const QByteArray darkSha = AnchorResolver::fileSha256(darkPath);
            OcrIndex darkOcr;
            bool darkDone = false;
            QObject::connect(&darkOcr, &OcrIndex::finished,
                             [&](const QString &path, const QByteArray &) {
                if (path == darkPath) darkDone = true;
            });
            darkOcr.request(darkPath);
            QElapsedTimer darkTimer;
            darkTimer.start();
            while (!darkDone && darkTimer.elapsed() < 15000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(5);
            }
            OcrPage cachedDark;
            check(darkDone && OcrCache::instance().page(darkSha, 0, &cachedDark)
                      && cachedDark.text.contains(QStringLiteral("zephyrquill"),
                                                  Qt::CaseInsensitive),
                  "dark screenshot is OCR-indexed in the background");
            SearchIndex darkIndex(sandbox.filePath(QStringLiteral("dark-search.sqlite")));
            darkIndex.indexSource(QStringLiteral("dark-doc"), darkPath);
            darkIndex.flush();
            bool darkHit = false;
            for (const SearchIndex::Hit &hit : darkIndex.search(QStringLiteral("zephyrquill"), 5)) {
                if (hit.kind == SearchIndex::Hit::Page && hit.path == darkPath) darkHit = true;
            }
            check(darkHit, "global search finds dark screenshot text");
        }

        // Cancellation and failure are not completed empty classifications;
        // never cache a poisoned skip marker for them.
        {
            const QImage dark = darkScreenshotImage(QStringLiteral("Cancellation probe text."));
            const OcrPage cancelled = Ocr::recognize(
                dark, QSizeF(dark.width(), dark.height()), 0, [] { return true; });
            check(cancelled.status == OcrStatus::Cancelled && !cancelled.completed()
                      && !cancelled.valid(),
                  "cancelled recognition is not a completed empty classification");
            const QString corruptPath = sandbox.filePath(QStringLiteral("corrupt-image.png"));
            QFile corrupt(corruptPath);
            check(corrupt.open(QIODevice::WriteOnly), "corrupt image fixture is writable");
            corrupt.write("not an image");
            corrupt.close();
            const QByteArray corruptSha = AnchorResolver::fileSha256(corruptPath);
            QString corruptError;
            const OcrPage failed = OcrCache::instance().ensureImagePage(
                corruptPath, corruptSha, &corruptError);
            check(failed.status == OcrStatus::Failed
                      && !OcrCache::instance().checked(corruptSha, 0),
                  "failed OCR writes no skip marker into the cache");

            // Cancel a real background OCR job between progress and completion:
            // the worker must leave no checked/skip marker for a later retry.
            QImage dense(2400, 2400, QImage::Format_RGB32);
            dense.fill(Qt::white);
            {
                QPainter p(&dense);
                p.setPen(Qt::black);
                QFont f(QStringLiteral("DejaVu Sans"));
                f.setPixelSize(32);
                p.setFont(f);
                for (int line = 0; line < 55; ++line) {
                    p.drawText(QRect(40, 30 + line * 42, 2320, 40),
                               Qt::AlignLeft | Qt::AlignVCenter,
                               QStringLiteral("Cancellation dense page line %1 with prose words "
                                              "for recognition timing.").arg(line));
                }
            }
            const QString cancelPath = sandbox.filePath(QStringLiteral("cancel-dense.png"));
            check(dense.save(cancelPath), "dense cancellation fixture is writable");
            const QByteArray cancelSha = AnchorResolver::fileSha256(cancelPath);
            bool progressSeen = false;
            {
                std::unique_ptr<OcrIndex> ocr(new OcrIndex);
                QObject::connect(ocr.get(), &OcrIndex::progress,
                                 [&](const QString &path, int, int) {
                    if (path == cancelPath) progressSeen = true;
                });
                ocr->request(cancelPath);
                QElapsedTimer cancelTimer;
                cancelTimer.start();
                while (!progressSeen && cancelTimer.elapsed() < 5000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 5);
                    QThread::msleep(1);
                }
                ocr.reset(); // stop + cancel recognition, wait cooperatively
            }
            OcrPage cancelPage;
            check(progressSeen && !OcrCache::instance().checked(cancelSha, 0)
                      && !OcrCache::instance().page(cancelSha, 0, &cancelPage),
                  "cancelled OCR job writes no checked/skip marker into the cache");
        }

        // Recipe identity includes the traineddata bytes and preprocessing /
        // orientation identity; changing them invalidates cached pages.
        {
            const QString baseRecipe = Ocr::recipe();
            check(baseRecipe.contains(QStringLiteral("data="))
                      && baseRecipe.contains(QStringLiteral("pre="))
                      && baseRecipe.contains(QStringLiteral("orient=")),
                  "OCR recipe records traineddata hash and preprocessing/orientation");
            const QString systemTess = Ocr::tessdataPath();
            const QString sourceData = systemTess + QStringLiteral("/eng.traineddata");
            const QString alternateData = systemTess + QStringLiteral("/osd.traineddata");
            QTemporaryDir tessDir;
            const QString copyData = tessDir.filePath(QStringLiteral("eng.traineddata"));
            check(QFile::copy(sourceData, copyData), "traineddata copy is writable");
            const QByteArray savedPrefix = qgetenv("MYELIN_TESSDATA_PREFIX");
            qputenv("MYELIN_TESSDATA_PREFIX", tessDir.path().toUtf8());
            check(Ocr::recipe() == baseRecipe,
                  "identical traineddata bytes keep the same OCR recipe");
            const QByteArray recipeSha(32, 'R');
            OcrPage recipePage = Ocr::recognize(
                darkScreenshotImage(QStringLiteral("Recipe cache probe text.")),
                QSizeF(1500, 560), 0);
            recipePage.page = 0;
            check(OcrCache::instance().storePage(recipeSha, recipePage),
                  "recipe test page is cached");
            // Replace one byte while preserving size and mtime exactly: the
            // digest must still change (no metadata-based memoization).
            {
                QFileInfo beforeInfo(copyData);
                const qint64 beforeSize = beforeInfo.size();
                const qint64 beforeMtime = beforeInfo.lastModified().toMSecsSinceEpoch();
#ifdef Q_OS_LINUX
                struct stat st {};
                stat(QFile::encodeName(copyData).constData(), &st);
#endif
                QFile mutate(copyData);
                check(mutate.open(QIODevice::ReadWrite), "traineddata copy opens for same-meta edit");
                mutate.seek(100);
                const char oldByte = mutate.read(1).at(0);
                mutate.seek(100);
                mutate.write(QByteArray(1, char(uchar(oldByte) ^ 0x5A)));
                mutate.close();
#ifdef Q_OS_LINUX
                const struct timespec times[2] = {st.st_atim, st.st_mtim};
                utimensat(AT_FDCWD, QFile::encodeName(copyData).constData(), times, 0);
#endif
                const QFileInfo afterInfo(copyData);
                check(afterInfo.size() == beforeSize
                          && afterInfo.lastModified().toMSecsSinceEpoch() == beforeMtime,
                      "traineddata replacement preserves size and mtime");
            }
            const QString changedRecipe = Ocr::recipe();
            check(changedRecipe != baseRecipe,
                  "same-metadata traineddata byte change changes the OCR recipe");
            OcrPage afterChange;
            check(!OcrCache::instance().page(recipeSha, 0, &afterChange),
                  "traineddata change invalidates cached OCR lookup");
            QFile::remove(copyData);
            check(QFile::copy(sourceData, copyData), "traineddata copy restores");
            check(Ocr::recipe() == baseRecipe,
                  "restoring traineddata restores the recipe identity");
            check(OcrCache::instance().page(recipeSha, 0, &afterChange),
                  "old cached page is readable again for identical bytes");

            // The loaded Tesseract engine must follow the digest as well, not
            // just the cache key: replace with a different model and verify
            // the old model is no longer used, then restore and recognize.
            const QImage reloadImage = textImage(QStringLiteral(
                "Engine reloadword verification phrase for Tesseract."));
            const OcrPage engineBefore = Ocr::recognize(
                reloadImage, QSizeF(reloadImage.width(), reloadImage.height()), 0);
            check(engineBefore.valid()
                      && engineBefore.text.contains(QStringLiteral("reloadword"),
                                                    Qt::CaseInsensitive),
                  "engine recognizes with the original traineddata");
            QFile::remove(copyData);
            check(QFile::copy(alternateData, copyData),
                  "alternate traineddata replaces the language file");
            const OcrPage engineReplaced = Ocr::recognize(
                reloadImage, QSizeF(reloadImage.width(), reloadImage.height()), 0);
            check(engineReplaced.recipe != engineBefore.recipe
                      && !(engineReplaced.valid()
                           && engineReplaced.text.contains(QStringLiteral("reloadword"),
                                                           Qt::CaseInsensitive)),
                  "engine reinitializes after traineddata digest changes");
            QFile::remove(copyData);
            check(QFile::copy(sourceData, copyData), "original traineddata restores");
            const OcrPage engineRestored = Ocr::recognize(
                reloadImage, QSizeF(reloadImage.width(), reloadImage.height()), 0);
            check(engineRestored.recipe == engineBefore.recipe && engineRestored.valid()
                      && engineRestored.text.contains(QStringLiteral("reloadword"),
                                                      Qt::CaseInsensitive),
                  "engine reinitializes when the original traineddata returns");

            qputenv("MYELIN_OCR_LANG", "osd");
            check(Ocr::recipe() != baseRecipe, "language changes invalidate the OCR recipe");
            qunsetenv("MYELIN_OCR_LANG");
            if (savedPrefix.isNull()) qunsetenv("MYELIN_TESSDATA_PREFIX");
            else qputenv("MYELIN_TESSDATA_PREFIX", savedPrefix);
        }

        // Mixed PDF: native header/footer text over the old 24-char threshold
        // but a large scanned image body. Geometry-aware classification must
        // OCR it, index the body, and never treat OCR text as an ordinary
        // native verified anchor.
        {
            const QString mixedPdf = sandbox.filePath(QStringLiteral("mixed-scan.pdf"));
            const QString nativeToken = QStringLiteral("NVHDR7391");
            QString nativeHeader = nativeToken + QLatin1Char(' ');
            for (int i = 0; i < 60; ++i) {
                nativeHeader += QStringLiteral("Native Header Text ");
            }
            {
                QPdfWriter writer(mixedPdf);
                writer.setResolution(72);
                writer.setPageSize(QPageSize(QPageSize::A4));
                QPainter p(&writer);
                QFont nf(QStringLiteral("DejaVu Sans"));
                nf.setPointSizeF(4.5);
                p.setFont(nf);
                p.setPen(Qt::black);
                p.drawText(QRectF(20, 5, 555, 70), Qt::TextWordWrap, nativeHeader);
                const QImage body = tallTextImage(QStringLiteral(
                    "Mixed scanned body with unique mixedbodyword phrase for OCR. "
                    "This page has a native header and a raster body, so the page "
                    "classifier must decide from image coverage rather than trusting "
                    "the native header glyphs alone."));
                p.drawImage(QRectF(25, 130, 545, 480), body);
                p.end();
            }
            QPdfDocument nativeDoc;
            check(nativeDoc.load(mixedPdf) == QPdfDocument::Error::None,
                  "mixed PDF fixture loads");
            const QString nativeText = nativeDoc.getAllText(0).text();
            check(!Ocr::needsOcr(nativeText),
                  "mixed fixture native header crosses the text-only threshold");
            check(nativeText.contains(nativeToken)
                      && !nativeText.contains(QStringLiteral("mixedbodyword")),
                  "mixed fixture native layer has the exact header but not the body text");
            const QByteArray mixedSha = AnchorResolver::fileSha256(mixedPdf);
            {
                OcrIndex mixedOcr;
                bool mixedDone = false;
                QObject::connect(&mixedOcr, &OcrIndex::finished,
                                 [&](const QString &path, const QByteArray &) {
                    if (path == mixedPdf) mixedDone = true;
                });
                mixedOcr.request(mixedPdf);
                QElapsedTimer mixedTimer;
                mixedTimer.start();
                while (!mixedDone && mixedTimer.elapsed() < 20000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(5);
                }
                check(mixedDone, "mixed PDF background OCR finishes");
            }
            OcrPage mixedPage;
            check(OcrCache::instance().page(mixedSha, 0, &mixedPage)
                      && mixedPage.text.contains(QStringLiteral("mixedbodyword"),
                                                 Qt::CaseInsensitive),
                  "mixed PDF geometry classification OCRs the scanned body");
            SearchIndex mixedIndex(sandbox.filePath(QStringLiteral("mixed-search.sqlite")));
            mixedIndex.indexSource(QStringLiteral("mixed-doc"), mixedPdf);
            mixedIndex.flush();
            bool mixedBodyHit = false;
            for (const SearchIndex::Hit &hit : mixedIndex.search(QStringLiteral("mixedbodyword"), 5)) {
                if (hit.kind == SearchIndex::Hit::Page && hit.path == mixedPdf) mixedBodyHit = true;
            }
            check(mixedBodyHit, "mixed PDF body is searchable");
            bool mixedHeaderHit = false;
            for (const SearchIndex::Hit &hit : mixedIndex.search(nativeToken, 5)) {
                if (hit.kind == SearchIndex::Hit::Page && hit.path == mixedPdf) mixedHeaderHit = true;
            }
            check(mixedHeaderHit, "mixed PDF exact native header remains searchable");
            const QVector<SourceBlock> mixedBlocks = SourceBlockExtractor::extract(
                mixedPdf, mixedSha, {}, nullptr);
            const SourceBlock *nativeBlock = nullptr;
            bool mixedOcrBlock = false;
            for (const SourceBlock &block : mixedBlocks) {
                if (block.recipe == QLatin1String("text")
                    && block.text.contains(nativeToken)) {
                    nativeBlock = &block;
                }
                if (block.recipe == QLatin1String("ocr")
                    && block.text.contains(QStringLiteral("mixedbodyword"), Qt::CaseInsensitive)) {
                    mixedOcrBlock = true;
                }
            }
            check(nativeBlock != nullptr,
                  "mixed PDF extraction preserves the exact native header block");
            check(mixedOcrBlock,
                  "mixed PDF extraction keeps OCR blocks for the scanned body only");
            if (nativeBlock) {
                const int headerAt = int(nativeText.indexOf(nativeToken));
                Anchor nativeAnchor = AnchorResolver::make(
                    nativeText, 0, headerAt, headerAt + nativeToken.size(), mixedSha, mixedPdf);
                nativeAnchor.blockId = nativeBlock->id;
                nativeAnchor.blockStart = quint32(headerAt - nativeBlock->textStart);
                nativeAnchor.blockEnd = quint32(headerAt + nativeToken.size() - nativeBlock->textStart);
                const ResolveResult nativeResolved = AnchorResolver::resolvePdf(
                    nativeAnchor, &nativeDoc, mixedSha);
                check(nativeResolved.status == AnchorStatus::Exact,
                      "native header anchor still resolves exactly on the mixed page");

                SourcePane mixedPane;
                mixedPane.resize(900, 700);
                mixedPane.show();
                mixedPane.loadNoteDocuments({mixedPdf}, false);
                mixedPane.setLiquidMode(true);
                LiquidView *mixedLiquid = mixedPane.findChild<LiquidView *>();
                QElapsedTimer liquidTimer;
                liquidTimer.start();
                while (mixedLiquid && mixedLiquid->blocks().isEmpty()
                       && liquidTimer.elapsed() < 15000) {
                    QApplication::processEvents(QEventLoop::AllEvents, 10);
                    QThread::msleep(5);
                }
                bool liquidNative = false;
                bool liquidOcr = false;
                if (mixedLiquid) {
                    for (const SourceBlock &block : mixedLiquid->blocks()) {
                        if (block.recipe == QLatin1String("text")
                            && block.text.contains(nativeToken)) liquidNative = true;
                        if (block.recipe == QLatin1String("ocr")
                            && block.text.contains(QStringLiteral("mixedbodyword"),
                                                   Qt::CaseInsensitive)) liquidOcr = true;
                    }
                    mixedPane.showAnchor(nativeAnchor, AnchorStatus::Exact, 1);
                    QApplication::processEvents();
                    check(mixedLiquid->highlightCount() > 0,
                          "native header anchor appears in Liquid on the mixed page");
                }
                check(liquidNative && liquidOcr,
                      "mixed Liquid view carries both exact native text and OCR body blocks");
            }
            if (mixedPage.valid()) {
                const int at = int(mixedPage.text.indexOf(QStringLiteral("mixedbodyword")));
                if (at >= 0) {
                    const Anchor ocrAnchor = AnchorResolver::make(
                        mixedPage.text, 0, at, at + 13, mixedSha, mixedPdf);
                    const ResolveResult resolved = AnchorResolver::resolvePdf(
                        ocrAnchor, &nativeDoc, mixedSha);
                    check(resolved.status != AnchorStatus::Exact,
                          "OCR body text does not resolve as an ordinary native anchor");
                }
            }
        }
    }

    // White lettering over a busy picture: page OCR reads nothing, the overlay
    // pass does; the same picture without lettering stays empty.
    {
        QImage picture(900, 560, QImage::Format_RGB32);
        quint32 seed = 7;
        for (int y = 0; y < picture.height(); ++y) {
            QRgb *line = reinterpret_cast<QRgb *>(picture.scanLine(y));
            for (int x = 0; x < picture.width(); ++x) {
                seed = seed * 1664525u + 1013904223u;
                const int noise = int(seed >> 27);
                line[x] = qRgb(int(120 + 60 * std::sin(x / 23.0) * std::cos(y / 31.0)) + noise,
                               int(80 + 50 * std::sin((x + 2 * y) / 37.0)) + noise,
                               int(60 + 40 * std::cos((2 * x - y) / 29.0)) + noise);
            }
        }
        const QSizeF size(picture.size());
        const OcrPage bare = Ocr::recognizePicture(picture, size, 0);
        check(bare.completed() && bare.text.trimmed().isEmpty() && !bare.overlay,
              "a picture without lettering yields no text");

        QPainter painter(&picture);
        QFont font(QStringLiteral("DejaVu Serif"));
        font.setPixelSize(84);
        painter.setFont(font);
        painter.setPen(Qt::white);
        painter.drawText(QRect(0, 130, 900, 120), Qt::AlignCenter, QStringLiteral("Quiet Harbour"));
        painter.drawText(QRect(0, 250, 900, 120), Qt::AlignCenter, QStringLiteral("Morning"));
        painter.end();
        const OcrPage titled = Ocr::recognizePicture(picture, size, 0);
        check(titled.valid() && titled.overlay
                  && titled.text.simplified().contains(QStringLiteral("Quiet Harbour Morning")),
              "lettering over a picture is read as one phrase");
        bool boxed = !titled.words.isEmpty();
        for (const OcrWord &word : titled.words) {
            boxed = boxed && titled.text.mid(word.start, word.end - word.start) == word.text
                && QRectF(100, 120, 700, 260).contains(word.box);
        }
        check(boxed, "overlay words carry exact offsets and boxes in image pixels");
        const OcrPage refined = OcrLayout::refine(OcrPage::fromJson(titled.toJson()));
        check(refined.overlay && refined.text == titled.text && refined.visuals.size() == 1,
              "overlay text survives the cache and layout pass, with the picture kept as a figure");
        const OcrPage cancelled = Ocr::recognizePicture(picture, size, 0, [] { return true; });
        check(cancelled.status == OcrStatus::Cancelled, "the overlay pass can be cancelled");

        // In Liquid the picture is the block to look at; its text is not
        // repeated in the reading column.
        const QString path = sandbox.filePath(QStringLiteral("titled-picture.png"));
        check(picture.save(path), "titled picture fixture is writable");
        const QByteArray sha = AnchorResolver::fileSha256(path);
        int finishes = 0;
        QVector<bool> changes;
        OcrIndex ocr;
        QObject::connect(&ocr, &OcrIndex::finished,
                         [&](const QString &, const QByteArray &, bool changed) {
            ++finishes;
            changes.append(changed);
        });
        for (int round = 1; round <= 2; ++round) {
            ocr.request(path);
            QElapsedTimer timer;
            timer.start();
            while (finishes < round && timer.elapsed() < 30000) {
                QApplication::processEvents(QEventLoop::AllEvents, 10);
                QThread::msleep(2);
            }
        }
        check(changes == QVector<bool>({true, false}),
              "OCR reports a change only when it cached something new");
        QString error;
        int figures = 0;
        bool textInColumn = false;
        for (const SourceBlock &block : SourceBlockExtractor::extract(path, sha, {}, &error)) {
            if (block.kind == QLatin1String("figure")) ++figures;
            else if (block.kind != QLatin1String("margin")) textInColumn = true;
        }
        check(figures == 1 && !textInColumn, "Liquid shows a titled picture as one figure");
    }

    // ocr.sqlite 0 -> 1: recognized and multi-page rows keep their text under
    // the new recipe; single pages without text are read again.
    {
        const QString path = sandbox.filePath(QStringLiteral("ocr-v0.sqlite"));
        const QString recipe = Ocr::recipe();
        const QString before = recipe.left(recipe.lastIndexOf(QStringLiteral("|overlay=")));
        const QByteArray withText(32, 'a');
        const QByteArray noText(32, 'b');
        const QByteArray book(32, 'c');
        const QByteArray other(32, 'd');
        sqlite3 *db = nullptr;
        sqlite3_open(path.toUtf8().constData(), &db);
        sqlite3_exec(db, "CREATE TABLE ocr_pages(doc_sha BLOB NOT NULL, page INTEGER NOT NULL, "
                         "recipe TEXT NOT NULL, data TEXT NOT NULL, PRIMARY KEY(doc_sha, page));"
                         "CREATE TABLE ocr_docs(doc_sha BLOB PRIMARY KEY, recipe TEXT NOT NULL, "
                         "page_count INTEGER NOT NULL DEFAULT 0);", nullptr, nullptr, nullptr);
        auto insert = [&](const QByteArray &sha, int page, const QString &rowRecipe,
                          const QByteArray &data) {
            sqlite3_stmt *stmt = nullptr;
            sqlite3_prepare_v2(db, "INSERT INTO ocr_pages VALUES (?1, ?2, ?3, ?4)", -1, &stmt, nullptr);
            sqlite3_bind_blob(stmt, 1, sha.constData(), int(sha.size()), SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 2, page);
            const QByteArray r = rowRecipe.toUtf8();
            sqlite3_bind_text(stmt, 3, r.constData(), int(r.size()), SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 4, data.constData(), int(data.size()), SQLITE_TRANSIENT);
            sqlite3_step(stmt);
            sqlite3_finalize(stmt);
        };
        const QByteArray words = "{\"status\":3,\"text\":\"kept\",\"words\":[{\"text\":\"kept\"}]}";
        insert(withText, 0, before, words);
        insert(noText, 0, before, "");
        insert(book, 0, before, "");
        insert(book, 1, before, words);
        insert(other, 0, QStringLiteral("another engine"), words);
        // 1 -> 2: a contents page is dropped, to be read again row by row;
        // a page that only mentions contents stays.
        const QByteArray toc(32, 'e');
        {
            QVector<RawLine> titles, pages;
            for (int r = 0; r < 8; ++r) {
                titles.append(::words(r == 0 ? QStringLiteral("Contents") : QStringLiteral("Regular tessellations"),
                                     45, 300 + r * 9));
                pages.append(::words(QString::number(342 + r * 3), 260, 300 + r * 9));
            }
            const OcrPage contents = rawPage(0, {titles, pages});
            insert(toc, 0, before, QJsonDocument(contents.toJson()).toJson(QJsonDocument::Compact));
            const OcrPage prose = rawPage(1, {{::words(QStringLiteral(
                "The contents of this chapter are used again in the second part of the book"), 20, 300)}});
            insert(toc, 1, before, QJsonDocument(prose.toJson()).toJson(QJsonDocument::Compact));
        }
        sqlite3_close(db);
        OcrCache &cache = OcrCache::instance();
        const QString restore = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
            + QStringLiteral("/ocr.sqlite");
        cache.setDatabasePath(path);
        check(cache.checked(withText, 0, recipe), "migration keeps a recognized image");
        check(!cache.checked(noText, 0, recipe), "migration re-reads an image without text");
        check(cache.checkedPages(book, recipe) == 2, "migration keeps every page of a document");
        check(!cache.checked(other, 0, recipe), "migration leaves other engines' pages stale");
        check(!cache.checked(toc, 0, recipe), "migration re-reads a contents page");
        check(cache.checked(toc, 1, recipe), "migration keeps a page that only mentions contents");
        cache.setDatabasePath(restore);
    }

    // A file deleted while queued still finishes (Home counts outstanding
    // files), and cache totals are counted on the worker.
    {
        OcrIndex ocr;
        const QString missing = sandbox.filePath(QStringLiteral("deleted-while-queued.pdf"));
        bool finished = false;
        int documents = -1;
        int pages = -1;
        QObject::connect(&ocr, &OcrIndex::finished, [&](const QString &path, const QByteArray &sha) {
            if (path == missing && sha.isEmpty()) finished = true;
        });
        QObject::connect(&ocr, &OcrIndex::statsReady, [&](int d, int p) {
            documents = d;
            pages = p;
        });
        ocr.request(missing);
        ocr.requestStats();
        QElapsedTimer timer;
        timer.start();
        while ((!finished || pages < 0) && timer.elapsed() < 5000) {
            QApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(2);
        }
        check(finished, "a file deleted while queued for OCR is reported finished");
        int expectedDocs = 0;
        int expectedPages = 0;
        OcrCache::instance().stats(&expectedDocs, &expectedPages);
        check(documents == expectedDocs && pages == expectedPages,
              "OCR totals are counted on the worker and match the cache");
    }

    if (failures == 0) std::printf("ocr tests ok\n");
    else std::printf("ocr tests failed (%d failures)\n", failures);
    return failures == 0 ? 0 : 1;
}
