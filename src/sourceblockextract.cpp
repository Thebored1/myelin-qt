#include "sourceblock.h"

#include "paragraphsplit.h"
#include "pdfiumlib.h"
#include "formulastore.h"
#include "ocr.h"
#include "ocrlayout.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QMutexLocker>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QRegularExpression>
#include <QTextDocument>
#include <QThread>

#include <algorithm>
#include <memory>
#include <cmath>

namespace {

// ---------------------------------------------------------------------------
// PDF geometry, pdfplumber-style: characters with boxes -> visual lines ->
// blocks, read natively through pdfium (pdfiumlib.h). Character indices are
// QtPdf's page-text indices, the coordinate system of every anchor; pdfium's
// own text is aligned to it character by character.

struct PLine
{
    int c0 = 0;       // first visible char (pdfium index)
    int c1 = 0;       // one past the last visible char
    QRectF box;
    qreal size = 0;   // dominant loose-box height: the font size proxy
    int visible = 0;
    int bold = 0;
    int mono = 0;             // characters in a monospace font
    int math = 0;             // characters in a mathematics font
    qreal firstWordRight = 0; // where the line's first word ends
    bool firstWordDone = false;
};

struct PBlock
{
    int l0 = 0;       // first line
    int l1 = 0;       // one past the last line
    QRectF box;
    qreal size = 0;
    int visible = 0;
    int bold = 0;
    int mono = 0;
    QString kind;
};

bool xOverlap(const QRectF &a, const QRectF &b, qreal fraction)
{
    const qreal overlap = qMin(a.right(), b.right()) - qMax(a.left(), b.left());
    return overlap > fraction * qMin(a.width(), b.width());
}

const QRegularExpression &captionPattern()
{
    static const QRegularExpression re(QStringLiteral(
        "^(Figure|Fig\\.|Table|Algorithm|Listing|Chart|Exhibit)\\s*[A-Z]?\\d+[a-z]?(\\s*[:.|]|\\s*$|\\s*\\n)"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

const QRegularExpression &sectionPattern()
{
    static const QRegularExpression re(QStringLiteral(
        "^((\\d+(\\.\\d+)*\\.?)|([A-Z]\\.)|([IVX]+\\.))\\s+\\S"));
    return re;
}

bool startsWithBullet(const QString &text)
{
    static const QRegularExpression re(QStringLiteral(
        "^([\\x{2022}\\x{2023}\\x{25E6}\\x{2043}\\x{2219}\\x{25AA}\\x{25CF}\\-\\*]|\\(?[a-z0-9]\\)|\\d+\\.)\\s"));
    return re.match(text).hasMatch();
}

QByteArray visualFingerprint(const QString &text)
{
    return QCryptographicHash::hash(SourceBlockRules::normalizeForId(text).toUtf8(),
                                    QCryptographicHash::Sha256);
}

bool skippable(QChar c)
{
    return c.isSpace() || c == QChar(0xFFFE) || c == QChar(0x00AD);
}

// pdfium index -> QtPdf index. Identity when the two texts agree (almost
// every page); otherwise a two-pointer walk that tolerates whitespace and
// hyphen-marker differences. A few odd characters (a symbol one of the two
// cannot name, a last character QtPdf cuts off) cost only themselves; empty
// result: the texts really differ, so geometry cannot be trusted for this page.
QVector<int> alignText(const QString &mine, const QString &qt, QVector<int> *gaps = nullptr)
{
    QVector<int> map(mine.size() + 1);
    if (mine == qt) {
        for (int i = 0; i <= mine.size(); ++i) map[i] = i;
        return map;
    }
    if (qt.isEmpty()) return {};
    int j = 0;
    int strays = 0;
    const int allowed = 2 + int(mine.size()) / 400;
    for (int i = 0; i < mine.size(); ++i) {
        if (j < qt.size() && mine.at(i) == qt.at(j)) {
            map[i] = j++;
            // One character of pdfium's, two code units of the text's.
            if (mine.at(i).isHighSurrogate() && j < qt.size() && qt.at(j).isLowSurrogate()
                && (i + 1 >= mine.size() || !mine.at(i + 1).isLowSurrogate())) {
                ++j;
            }
            continue;
        }
        if (skippable(mine.at(i))) {
            map[i] = qMin(j, int(qt.size()));
            // A space pdfium sees between two glyphs that QtPdf runs together.
            if (gaps && mine.at(i) == QLatin1Char(' ') && j > 0 && j < qt.size()
                && !qt.at(j).isSpace() && !qt.at(j - 1).isSpace()
                && (gaps->isEmpty() || gaps->last() != j)) {
                gaps->append(j);
            }
            continue;
        }
        while (j < qt.size() && skippable(qt.at(j))) ++j;
        int found = -1;
        for (int k = j; k < qMin(int(qt.size()), j + 8); ++k) {
            if (qt.at(k) == mine.at(i)) {
                found = k;
                break;
            }
        }
        if (found < 0) {
            if (++strays > allowed) return {};
            map[i] = qMin(j, int(qt.size()) - 1);
            continue;
        }
        map[i] = found;
        j = found + 1;
    }
    map[mine.size()] = int(qt.size());
    return map;
}

QString classifyPdfBlock(const PBlock &block, const QString &text, qreal bodySize)
{
    const QString trimmed = text.trimmed();
    if (block.visible > 0 && block.mono * 10 >= block.visible * 9) return QStringLiteral("code");
    if (captionPattern().match(trimmed).hasMatch()) return QStringLiteral("caption");
    const int lines = block.l1 - block.l0;
    const bool bigger = block.size > bodySize * 1.12;
    const bool smaller = block.size < bodySize * 0.88;
    const bool bold = block.visible > 0 && block.bold * 10 >= block.visible * 9;
    const bool terminal = trimmed.endsWith(QLatin1Char('.')) || trimmed.endsWith(QLatin1Char(','))
        || trimmed.endsWith(QLatin1Char(';')) || trimmed.endsWith(QLatin1Char(':'));
    if (bigger && lines <= 4 && trimmed.size() < 220) return QStringLiteral("heading");
    if (bold && !smaller && lines <= 2 && trimmed.size() < 120 && !terminal) {
        return QStringLiteral("heading");
    }
    if (!smaller && lines <= 2 && trimmed.size() < 90 && !terminal
        && sectionPattern().match(trimmed).hasMatch()) {
        return QStringLiteral("heading");
    }
    if (smaller) return QStringLiteral("note");
    if (startsWithBullet(trimmed)) return QStringLiteral("list");
    return QStringLiteral("paragraph");
}

// Text sources and the no-geometry fallback: one block per paragraph
// (blank-line separated); long paragraphs cut at a sentence end. Every
// character belongs to exactly one block; nothing is dropped or merged.
QVector<SourceBlock> blocksFromPlainText(const QString &text, const QByteArray &docSha,
                                         bool markdown, int page = 0, int firstOrder = 0)
{
    QVector<SourceBlock> blocks;
    auto emitRange = [&](int start, int end) {
        while (start < end && text.at(start).isSpace()) ++start;
        while (end > start && text.at(end - 1).isSpace()) --end;
        if (start >= end) return;
        SourceBlock block;
        block.docSha256 = docSha;
        block.recipe = QStringLiteral("text");
        block.recipeVersion = SourceBlockRules::kTextRecipeVersion;
        block.page = page;
        block.order = firstOrder + int(blocks.size());
        // Synthetic box: no geometry, the order is the position. Identity
        // still includes it, so two equal paragraphs get different IDs.
        block.box = QRectF(0, block.order, 0, 0);
        block.textStart = start;
        block.textEnd = end;
        block.text = text.mid(start, end - start);
        const int newline = int(block.text.indexOf(QLatin1Char('\n')));
        const QString first = newline < 0 ? block.text : block.text.left(newline);
        if (markdown && first.startsWith(QLatin1Char('#'))) {
            block.kind = QStringLiteral("heading");
        } else if (startsWithBullet(first)) {
            block.kind = QStringLiteral("list");
        } else if (newline < 0 && block.text.size() < 80 && block.text.at(0).isUpper()
                   && !block.text.endsWith(QLatin1Char('.')) && !block.text.endsWith(QLatin1Char(','))) {
            block.kind = QStringLiteral("heading");
        } else {
            block.kind = QStringLiteral("paragraph");
        }
        block.id = SourceBlockRules::makeTextId(docSha, page, block.box, block.text,
                                                block.recipeVersion);
        blocks.append(block);
    };
    auto emitParagraph = [&](int start, int end) {
        constexpr int kSoft = 1500;
        constexpr int kHard = 3000;
        while (end - start > kHard) {
            int cut = -1;
            for (int i = start + kSoft; i < start + kHard && cut < 0; ++i) {
                const QChar c = text.at(i);
                if ((c == QLatin1Char('.') || c == QLatin1Char('!') || c == QLatin1Char('?'))
                    && text.at(i + 1).isSpace()) {
                    cut = i + 1;
                }
            }
            for (int i = start + kHard; i > start + kSoft && cut < 0; --i) {
                if (text.at(i).isSpace()) cut = i;
            }
            if (cut < 0) cut = start + kHard;
            emitRange(start, cut);
            start = cut;
        }
        emitRange(start, end);
    };

    int paragraphStart = 0;
    int lineStart = 0;
    bool inParagraph = false;
    for (int i = 0; i <= text.size(); ++i) {
        if (i < text.size() && text.at(i) != QLatin1Char('\n')) continue;
        bool blank = true;
        for (int k = lineStart; k < i; ++k) {
            if (!text.at(k).isSpace()) {
                blank = false;
                break;
            }
        }
        const bool heading = markdown && !blank && text.at(lineStart) == QLatin1Char('#');
        if (blank || heading) {
            if (inParagraph) emitParagraph(paragraphStart, lineStart);
            inParagraph = false;
            if (heading) emitRange(lineStart, i);
        } else if (!inParagraph) {
            paragraphStart = lineStart;
            inParagraph = true;
        }
        lineStart = i + 1;
    }
    if (inParagraph) emitParagraph(paragraphStart, int(text.size()));
    return blocks;
}

// One PDF page. qtText is QPdfDocument::getAllText(page).text().
QVector<SourceBlock> pdfPageBlocks(const Pdfium::Api *pdf, FPDF_DOCUMENT doc, int page,
                                   const QString &qtText, const QSizeF &pageSize,
                                   const QByteArray &docSha, const QVector<QRectF> &displays = {})
{
    QVector<SourceBlock> out;
    auto makeVisual = [&](const QRectF &box, const QString &labels) {
        SourceBlock block;
        block.docSha256 = docSha;
        block.recipe = QStringLiteral("visual");
        block.recipeVersion = SourceBlockRules::kVisualRecipeVersion;
        block.page = page;
        block.box = box.intersected(QRectF(QPointF(0, 0), pageSize));
        block.textStart = -1;
        block.textEnd = -1;
        block.text = labels;
        block.kind = QStringLiteral("figure");
        block.visualFingerprint = visualFingerprint(labels);
        block.id = SourceBlockRules::makeVisualId(docSha, page, block.box,
                                                  block.visualFingerprint, block.recipeVersion);
        return block;
    };
    auto textOnly = [&] {
        return blocksFromPlainText(qtText, docSha, false, page);
    };
    if (!pdf || !doc) return textOnly();

    QMutexLocker lock(&Pdfium::mutex());
    FPDF_PAGE pdfPage = pdf->LoadPage(doc, page);
    if (!pdfPage) return textOnly();
    const double pageHeight = pdf->GetPageHeightF(pdfPage);
    const double pageArea = pdf->GetPageWidthF(pdfPage) * pageHeight;
    auto toQt = [pageHeight](double left, double top, double right, double bottom) {
        return QRectF(left, pageHeight - top, right - left, top - bottom);
    };

    // Figures first: image objects, and clusters of vector paths.
    QVector<QRectF> regions;
    QVector<QRectF> panels;
    QVector<QRectF> tallTables; // rule runs taller than 60% of the page
    {
        QVector<QRectF> clusters;
        QVector<int> clusterPaths;
        QVector<QRectF> rules; // thin horizontal lines: table rules
        const int objects = pdf->PageCountObjects(pdfPage);
        for (int i = 0; i < objects; ++i) {
            FPDF_PAGEOBJECT object = pdf->PageGetObject(pdfPage, i);
            const int type = pdf->PageObjGetType(object);
            if (type != FPDF_PAGEOBJ_IMAGE && type != FPDF_PAGEOBJ_PATH
                && type != FPDF_PAGEOBJ_FORM) {
                continue;
            }
            float l = 0, b = 0, r = 0, t = 0;
            if (!pdf->PageObjGetBounds(object, &l, &b, &r, &t)) continue;
            const QRectF box = toQt(l, t, r, b);
            if (type == FPDF_PAGEOBJ_IMAGE) {
                if (box.width() >= 24 && box.height() >= 24) regions.append(box);
                continue;
            }
            if (type == FPDF_PAGEOBJ_FORM) {
                // Included graphics (LaTeX \includegraphics of a PDF) arrive
                // as form XObjects. A whole-page form is a wrapper, not art.
                if (box.width() >= 24 && box.height() >= 24
                    && box.width() * box.height() < pageArea * 0.6) {
                    regions.append(box);
                }
                continue;
            }
            // Rules and page-sized backgrounds are not artwork.
            if (box.height() <= 2.5 && box.width() > 60 && box.width() > box.height() * 20) {
                rules.append(box);
                continue;
            }
            // Shaded panels: a table's background, or a call-out box. Decided
            // later by what lies on them.
            if (box.width() * box.height() >= 3000 && box.width() * box.height() < pageArea * 0.5) {
                panels.append(box);
            }
            if (box.width() < 1.5 || box.height() < 1.5 || box.width() * box.height() > pageArea * 0.5) {
                continue;
            }
            bool merged = false;
            for (int c = 0; c < clusters.size() && !merged; ++c) {
                if (clusters.at(c).adjusted(-6, -6, 6, 6).intersects(box)) {
                    clusters[c] = clusters.at(c).united(box);
                    ++clusterPaths[c];
                    merged = true;
                }
            }
            if (!merged) {
                clusters.append(box);
                clusterPaths.append(1);
            }
        }
        for (int c = 0; c < clusters.size(); ++c) {
            const QRectF &box = clusters.at(c);
            if (clusterPaths.at(c) >= 6 && box.width() * box.height() >= 1500) regions.append(box);
        }
        // Ruled tables (booktabs-style top/mid/bottom rules): three or more
        // rules of the same extent, stacked closely, enclose a table. Its
        // cells become one visual block instead of scattered fragments.
        std::sort(rules.begin(), rules.end(), [](const QRectF &a, const QRectF &b) {
            return a.top() < b.top();
        });
        QVector<char> used(rules.size(), 0);
        const double pageHeightPoints = pageHeight;
        for (int i = 0; i < rules.size(); ++i) {
            if (used.at(i)) continue;
            QVector<int> run{i};
            for (int j = i + 1; j < rules.size(); ++j) {
                const QRectF &a = rules.at(run.last());
                const QRectF &b = rules.at(j);
                if (qAbs(b.left() - a.left()) < 8 && qAbs(b.right() - a.right()) < 8
                    && b.top() - a.top() < 250) {
                    run.append(j);
                }
            }
            const qreal top = rules.at(run.first()).top();
            const qreal bottom = rules.at(run.last()).bottom();
            if (run.size() >= 3 && bottom - top < pageHeightPoints * 0.6) {
                for (int k : run) used[k] = 1;
                regions.append(QRectF(rules.at(i).left(), top - 1,
                                      rules.at(i).width(), bottom - top + 2));
            }
        }
        // Tall candidates: three or more rules of one extent spanning most of
        // the page, however far apart (a full-page table may have only a top,
        // a mid and a bottom rule). Decided once its lines are known (see
        // tallTables below); the rules stay free for shorter tables.
        {
            QVector<char> seen(rules.size(), 0);
            for (int i = 0; i < rules.size(); ++i) {
                if (seen.at(i)) continue;
                qreal top = rules.at(i).top(), bottom = rules.at(i).bottom();
                int members = 0;
                for (int j = i; j < rules.size(); ++j) {
                    if (qAbs(rules.at(j).left() - rules.at(i).left()) < 8
                        && qAbs(rules.at(j).right() - rules.at(i).right()) < 8) {
                        seen[j] = 1;
                        ++members;
                        top = qMin(top, rules.at(j).top());
                        bottom = qMax(bottom, rules.at(j).bottom());
                    }
                }
                const qreal span = bottom - top;
                if (members >= 3 && span >= pageHeightPoints * 0.6 && span < pageHeightPoints * 0.95) {
                    tallTables.append(QRectF(rules.at(i).left(), top - 1, rules.at(i).width(), span + 2));
                }
            }
        }
        // Merge overlapping regions until stable (few regions per page).
        for (bool changed = true; changed;) {
            changed = false;
            for (int a = 0; a < regions.size() && !changed; ++a) {
                for (int b = a + 1; b < regions.size() && !changed; ++b) {
                    if (regions.at(a).adjusted(-4, -4, 4, 4).intersects(regions.at(b))) {
                        regions[a] = regions.at(a).united(regions.at(b));
                        regions.removeAt(b);
                        changed = true;
                    }
                }
            }
        }
    }

    FPDF_TEXTPAGE textPage = pdf->TextLoadPage(pdfPage);
    const int count = textPage ? pdf->TextCountChars(textPage) : 0;
    QString mine;
    if (count > 0) {
        mine = Pdfium::pageText(textPage);
    }
    QVector<int> gaps;
    const QVector<int> map = alignText(mine, qtText, &gaps);

    // Visual lines from character boxes, in reading (character) order.
    QVector<PLine> lines;
    enum FontKind { MonoFont = 1, MathFont = 2 };
    QHash<QByteArray, int> fontKinds; // a page has a handful of fonts and thousands of characters
    if (!map.isEmpty()) {
        QMap<int, int> sizes; // dominant size of the open line (ordered: ties resolve the same way every run)
        QRectF prev;
        bool wordBreak = false;
        auto closeLine = [&] {
            if (lines.isEmpty() || sizes.isEmpty()) return;
            int best = 0, bestCount = -1;
            for (auto it = sizes.cbegin(); it != sizes.cend(); ++it) {
                if (it.value() > bestCount) {
                    bestCount = it.value();
                    best = it.key();
                }
            }
            lines.last().size = best / 4.0;
            sizes.clear();
        };
        for (int i = 0; i < count; ++i) {
            const QChar ch = i < mine.size() ? mine.at(i) : QChar();
            if (pdf->TextIsGenerated(textPage, i) == 1 || ch.isSpace() || ch.isNull()) {
                wordBreak = true;
                continue;
            }
            const float angle = pdf->TextGetCharAngle(textPage, i);
            if (angle > 0.05f && angle < 6.23f) continue; // rotated stamps
            FS_RECTF r {};
            if (!pdf->TextGetLooseCharBox(textPage, i, &r)) continue;
            const QRectF box = toQt(r.left, r.top, r.right, r.bottom);
            if (box.height() <= 0) continue;
            bool same = false;
            if (!lines.isEmpty() && !prev.isNull()) {
                const PLine &line = lines.last();
                const qreal h = qMax<qreal>(1, qMin(box.height(), prev.height()));
                const qreal overlap = qMin(line.box.bottom(), box.bottom()) - qMax(line.box.top(), box.top());
                same = overlap > 0.3 * h && box.left() >= prev.left() - 0.5 * h
                    && box.left() - prev.right() < 2.5 * qMax(box.height(), prev.height());
            }
            if (!same) {
                closeLine();
                PLine line;
                line.c0 = i;
                line.box = box;
                lines.append(line);
            }
            PLine &line = lines.last();
            if (same && wordBreak) line.firstWordDone = true;
            if (!line.firstWordDone) line.firstWordRight = box.right();
            wordBreak = false;
            line.c1 = i + 1;
            line.box = line.box.united(box);
            ++line.visible;
            if (pdf->TextGetFontWeight(textPage, i) >= 600) ++line.bold;
            {
                char name[96] = {0};
                int flags = 0;
                pdf->TextGetFontInfo(textPage, i, name, sizeof(name) - 1, &flags);
                const QByteArray face(name);
                auto known = fontKinds.constFind(face);
                if (known == fontKinds.cend()) {
                    const QByteArray font = face.toLower();
                    int kind = 0;
                    for (const char *mono : {"mono", "courier", "typewriter", "consol", "menlo",
                                             "inconsolata", "cmtt", "lmtt", "code"}) {
                        if (font.contains(mono)) kind |= MonoFont;
                    }
                    // TeX's mathematics faces, and those named for it.
                    for (const char *math : {"cmmi", "cmsy", "cmex", "cmbsy", "msam", "msbm", "eufm", "eusm",
                                             "euex", "rsfs", "math", "mtmi", "mtsy", "mtex", "dsrom", "bbm",
                                             "stmary", "esint", "txsy", "txmi", "pxsy", "pxmi", "symbol"}) {
                        if (font.contains(math)) kind |= MathFont;
                    }
                    known = fontKinds.insert(face, kind);
                }
                // Fixed pitch (flag bit 1) or a typewriter face by name.
                if ((flags & 1) || (known.value() & MonoFont)) ++line.mono;
                if (known.value() & MathFont) ++line.math;
            }
            ++sizes[qRound(box.height() * 4)];
            prev = box;
        }
        closeLine();
    }
    if (textPage) pdf->TextClosePage(textPage);
    pdf->ClosePage(pdfPage);
    lock.unlock();

    if (map.isEmpty()) {
        // pdfium and QtPdf disagree on this page's characters; offsets must
        // follow QtPdf, so fall back to text-only paragraphs here.
        return textOnly();
    }

    // A tall rule run is a table only if the lines it encloses are table
    // rows: mostly numbers ("66.8 (2.0) 40.4 (0.6) ..."). Prose boxed by a
    // header and a footer rule stays text.
    const int tableRegionStart = int(regions.size());
    for (const QRectF &candidate : std::as_const(tallTables)) {
        static const QRegularExpression number(
            QStringLiteral("^[(\\[]?[-+\u2212]?(\\d[\\d.,%]*|\u2212|-)[)\\]]?[,;]?$"));
        int inside = 0, rows = 0, prose = 0;
        for (const PLine &line : std::as_const(lines)) {
            if (!candidate.contains(line.box.center())) continue;
            ++inside;
            const int s0 = map.at(line.c0);
            const int s1 = map.at(line.c1 - 1) + 1;
            const QStringList tokens = qtText.mid(s0, s1 - s0).split(QLatin1Char(' '), Qt::SkipEmptyParts);
            int numeric = 0;
            for (const QString &token : tokens) {
                if (number.match(token).hasMatch()) ++numeric;
            }
            if (tokens.size() >= 3 && numeric * 2 >= int(tokens.size())) ++rows;
            // A sentence-length line with hardly any numbers is running text:
            // two tables sharing rule widths must not swallow the prose
            // between them.
            if (tokens.size() >= 8 && numeric * 5 < int(tokens.size())) ++prose;
        }
        // Row labels sit on their own lines, so ~40% numeric lines is a full
        // table; prose almost never reaches 30%.
        if (inside >= 8 && rows * 10 >= inside * 3 && prose <= 3) regions.append(candidate);
    }

    // Displayed formulas the formula worker found on the page: their text is
    // a scramble of symbols, so the lines go with the formula.
    const QVector<QRectF> artwork = regions;
    for (const QRectF &display : displays) {
        regions.append(display.adjusted(-1, -1, 1, 1));
    }

    // Labels inside artwork belong to the artwork.
    QVector<int> regionOf(lines.size(), -1);
    QVector<QString> regionLabels(regions.size());
    for (int i = 0; i < lines.size(); ++i) {
        const QPointF centre = lines.at(i).box.center();
        for (int r = 0; r < regions.size(); ++r) {
            if (regions.at(r).adjusted(-2, -2, 2, 2).contains(centre)) {
                regionOf[i] = r;
                break;
            }
        }
    }
    {
        // A "figure" that swallows most of the page text is a frame or a
        // background, not artwork.
        QVector<int> inside(regions.size(), 0);
        int total = 0;
        for (int i = 0; i < lines.size(); ++i) {
            total += lines.at(i).visible;
            if (regionOf.at(i) >= 0) inside[regionOf.at(i)] += lines.at(i).visible;
        }
        for (int r = 0; r < regions.size(); ++r) {
            if (r >= tableRegionStart) continue; // validated tables hold most of their page by design
            if (inside.at(r) > total / 2 && inside.at(r) > 400) {
                for (int &owner : regionOf) {
                    if (owner == r) owner = -1;
                }
                regions[r] = QRectF();
            }
        }
    }
    for (int i = 0; i < lines.size(); ++i) {
        const int r = regionOf.at(i);
        if (r < 0) continue;
        regions[r] = regions.at(r).united(lines.at(i).box);
        const int s = map.at(lines.at(i).c0);
        const int e = map.at(lines.at(i).c1 - 1) + 1;
        if (!regionLabels[r].isEmpty()) regionLabels[r] += QLatin1Char('\n');
        regionLabels[r] += qtText.mid(s, e - s);
    }

    // Page statistics for paragraph segmentation.
    qreal bodySize = 10;
    {
        QMap<int, int> weight; // ordered (QHash order changes per process)
        for (int i = 0; i < lines.size(); ++i) {
            // Weighted by width: hundreds of one-glyph plot markers must not
            // outvote the running text.
            if (regionOf.at(i) < 0) weight[qRound(lines.at(i).size * 4)] += qRound(lines.at(i).box.width());
        }
        int bestWeight = -1;
        for (auto it = weight.cbegin(); it != weight.cend(); ++it) {
            if (it.value() > bestWeight) {
                bestWeight = it.value();
                bodySize = it.key() / 4.0;
            }
        }
        bodySize = qMax<qreal>(3, bodySize);
    }
    qreal lineGap = bodySize * 0.25;
    {
        QVector<qreal> gaps;
        for (int i = 1; i < lines.size(); ++i) {
            const PLine &a = lines.at(i - 1);
            const PLine &b = lines.at(i);
            if (qAbs(a.size - bodySize) > 0.01 || qAbs(b.size - bodySize) > 0.01) continue;
            const qreal gap = b.box.top() - a.box.bottom();
            if (gap > -bodySize * 0.5 && gap < bodySize * 1.5 && xOverlap(a.box, b.box, 0.5)) {
                gaps.append(gap);
            }
        }
        if (!gaps.isEmpty()) {
            std::sort(gaps.begin(), gaps.end());
            lineGap = gaps.at(gaps.size() / 2);
        }
    }
    // Right edge of the column each line sits in: the most common right edge
    // among same-size lines starting near it (justified lines share it; a
    // wider neighbour such as an e-mail line must not stretch the column).
    QVector<qreal> columnRight(lines.size());
    for (int i = 0; i < lines.size(); ++i) {
        QMap<int, int> bins;
        qreal widest = lines.at(i).box.right();
        for (const PLine &other : lines) {
            if (qAbs(other.size - lines.at(i).size) <= lines.at(i).size * 0.05
                && qAbs(other.box.left() - lines.at(i).box.left()) < bodySize * 1.5) {
                ++bins[qRound(other.box.right() / 2)];
                widest = qMax(widest, other.box.right());
            }
        }
        int bestBin = 0, bestCount = 0, total = 0;
        for (auto it = bins.cbegin(); it != bins.cend(); ++it) total += it.value();
        for (auto it = bins.cbegin(); it != bins.cend(); ++it) {
            if (it.value() > bestCount || (it.value() == bestCount && it.key() > bestBin)) {
                bestCount = it.value();
                bestBin = it.key();
            }
        }
        // Justified: most lines share an edge. Ragged: they don't, and the
        // column edge is the furthest any of them reaches.
        const qreal mode = bestCount >= 2 && bestCount * 4 >= total ? bestBin * 2.0 : widest;
        columnRight[i] = qMax(mode, lines.at(i).box.right());
    }

    // Ragged-right setting (many lines stop short of the column edge): a
    // short line no longer means a paragraph ended.
    bool ragged = false;
    {
        int body = 0, shortLines = 0;
        for (int i = 0; i < lines.size(); ++i) {
            if (regionOf.at(i) >= 0 || qAbs(lines.at(i).size - bodySize) > 0.01) continue;
            ++body;
            if (columnRight.at(i) - lines.at(i).box.right() > 1.5 * bodySize) ++shortLines;
        }
        ragged = body >= 8 && shortLines * 100 >= body * 35;
    }

    // Lines -> blocks.
    QVector<PBlock> blocks;
    int prevLine = -1;
    for (int i = 0; i < lines.size(); ++i) {
        if (regionOf.at(i) >= 0) continue;
        const PLine &cur = lines.at(i);
        bool startNew = blocks.isEmpty() || prevLine < 0 || prevLine != i - 1;
        if (!startNew) {
            const PLine &prev = lines.at(prevLine);
            const PBlock &block = blocks.last();
            const qreal size = qMax(prev.size, cur.size);
            const qreal gap = cur.box.top() - prev.box.bottom();
            const bool movedUp = cur.box.top() < prev.box.top() + 0.3 * qMin(prev.size, cur.size);
            const bool sideways = !xOverlap(block.box, cur.box, 0.2);
            const bool spaced = gap > lineGap + 0.45 * bodySize;
            const bool resized = qAbs(cur.size - prev.size) > 0.08 * size;
            const bool prevBold = prev.bold * 10 >= prev.visible * 9;
            const bool curBold = cur.bold * 10 >= cur.visible * 9;
            const qreal indent = cur.box.left() - prev.box.left();
            const bool indented = indent > 0.7 * bodySize && indent < 6 * bodySize
                && prev.box.right() > columnRight.at(prevLine) - 2 * bodySize;
            // The previous line ended a paragraph if this line's first word
            // would have fitted in the room it left (works for ragged-right
            // text too, where short lines are normal).
            const qreal room = columnRight.at(prevLine) - prev.box.right();
            const qreal firstWord = cur.firstWordRight - cur.box.left();
            const qreal width = columnRight.at(prevLine) - block.box.left();
            const bool prevShort = ragged ? room > width * 0.45
                                          : room > firstWord + 0.4 * bodySize && room > bodySize;
            const bool prevMono = prev.mono * 10 >= prev.visible * 9;
            const bool curMono = cur.mono * 10 >= cur.visible * 9;
            // The lower half of something stacked in the line ("p+1" over "2"):
            // it lies on the line before it, not under it.
            const bool halves = cur.size < 0.9 * bodySize && prev.size < 0.9 * bodySize && prev.visible <= 12
                && block.box.width() > 10 * bodySize; // both set small, inside a line of text
            const bool stacked = !sideways && cur.visible <= 3 && cur.size <= 1.05 * bodySize
                && cur.box.top() < prev.box.bottom() + (halves ? 0.3 : -0.3) * cur.box.height()
                && cur.box.bottom() < prev.box.bottom() + 0.8 * bodySize
                && cur.box.left() >= prev.box.left() && cur.box.left() < prev.box.right() + 0.5 * bodySize;
            const bool resumes = prev.math > 0 && prev.visible > 12 && cur.visible > 12
                && qAbs(cur.size - prev.size) < 0.1 * bodySize
                && lineGoesOnAfterFraction(prev.box, cur.box, bodySize);
            if (stacked || resumes) {
                startNew = false;
            } else if (prevMono && curMono) {
                // Code keeps its lines together; short lines are normal, and
                // a run continuing on the same baseline is the same line.
                const bool sameBaseline = qAbs(cur.box.top() - prev.box.top()) < 0.3 * size
                    && cur.box.left() >= prev.box.right() - 1;
                startNew = !sameBaseline && (movedUp || sideways || spaced);
            } else {
                startNew = movedUp || sideways || spaced || resized
                    || (prevBold != curBold && prev.visible < 80) || indented || prevShort
                    || prevMono != curMono;
            }
        }
        if (startNew) {
            PBlock block;
            block.l0 = i;
            block.box = cur.box;
            blocks.append(block);
        }
        PBlock &block = blocks.last();
        block.l1 = i + 1;
        block.box = block.box.united(cur.box);
        block.visible += cur.visible;
        block.bold += cur.bold;
        block.mono += cur.mono;
        block.size = qMax(block.size, cur.size);
        prevLine = i;
    }

    // Text slices, exactly as QtPdf reports the page.
    struct Placed { PBlock block; int start; int end; };
    QVector<Placed> placed;
    for (const PBlock &block : blocks) {
        int start = map.at(lines.at(block.l0).c0);
        int end = map.at(lines.at(block.l1 - 1).c1 - 1) + 1;
        while (start < end && qtText.at(start).isSpace()) ++start;
        while (end > start && qtText.at(end - 1).isSpace()) --end;
        if (start >= end) continue;
        Placed p {block, start, end};
        const QString text = qtText.mid(start, end - start);
        p.block.kind = classifyPdfBlock(block, text, bodySize);
        const bool edge = block.box.bottom() < pageSize.height() * 0.11
            || block.box.top() > pageSize.height() * 0.925;
        if (edge && block.l1 - block.l0 == 1 && text.size() < 80
            && block.size <= bodySize * 1.12) {
            p.block.kind = QStringLiteral("margin"); // running header, page number
        }
        // A paragraph that runs on into the next column is one block.
        if (!placed.isEmpty() && p.block.kind == QLatin1String("paragraph")
            && placed.last().block.kind == QLatin1String("paragraph")
            && placed.last().end <= start) {
            const Placed &prev = placed.last();
            QString tail = qtText.mid(prev.start, prev.end - prev.start).trimmed();
            while (!tail.isEmpty() && (tail.back() == QLatin1Char(')') || tail.back() == QLatin1Char('"')
                                       || tail.back() == QChar(0x201D))) {
                tail.chop(1);
            }
            const QChar last = tail.isEmpty() ? QChar() : tail.back();
            const bool open = !(last == QLatin1Char('.') || last == QLatin1Char('?')
                                || last == QLatin1Char('!') || last == QLatin1Char(':'));
            if (open && text.at(0).isLower() && block.box.top() < prev.block.box.top()) {
                Placed &merged = placed.last();
                merged.end = end;
                merged.block.box = merged.block.box.united(block.box);
                merged.block.l1 = block.l1;
                merged.block.visible += block.visible;
                continue;
            }
        }
        placed.append(p);
    }

    // Text that belongs to artwork: tick labels, plot markers drawn as
    // glyphs, cells of tables without rules. Clustered spatially (reading
    // order scatters them), then everything lying on a figure joins it.
    qreal textLeft = pageSize.width(), textRight = 0;
    for (const Placed &p : placed) {
        if (p.block.kind == QLatin1String("margin")) continue;
        textLeft = qMin(textLeft, p.block.box.left());
        textRight = qMax(textRight, p.block.box.right());
    }
    const qreal textWidth = qMax<qreal>(1, textRight - textLeft);
    auto shortText = [&](const Placed &p) { return p.end - p.start; };
    auto fragment = [&](const Placed &p) {
        if (p.block.kind == QLatin1String("caption")) return false;
        if (shortText(p) <= 3) return true; // plot markers, tick labels
        return p.block.kind != QLatin1String("heading") && p.block.kind != QLatin1String("margin")
            && p.block.kind != QLatin1String("code")
            && p.block.box.width() < textWidth * 0.42 && shortText(p) < 70;
    };
    QVector<char> dropped(placed.size(), 0);
    {
        QVector<int> frags;
        for (int b = 0; b < placed.size(); ++b) {
            if (fragment(placed.at(b))) frags.append(b);
        }
        QVector<int> parent(frags.size());
        for (int i = 0; i < frags.size(); ++i) parent[i] = i;
        std::function<int(int)> find = [&](int x) { return parent[x] == x ? x : parent[x] = find(parent[x]); };
        const qreal reach = 1.2 * bodySize;
        for (int i = 0; i < frags.size(); ++i) {
            const QRectF a = placed.at(frags.at(i)).block.box.adjusted(-reach, -reach, reach, reach);
            for (int j = i + 1; j < frags.size(); ++j) {
                if (a.intersects(placed.at(frags.at(j)).block.box)) parent[find(i)] = find(j);
            }
        }
        QMap<int, QVector<int>> groups; // ordered: region order must not vary per run
        for (int i = 0; i < frags.size(); ++i) groups[find(i)].append(frags.at(i));
        for (const QVector<int> &members : std::as_const(groups)) {
            int lines = 0;
            bool sideBySide = false;
            QRectF box;
            for (int k : members) {
                lines += placed.at(k).block.l1 - placed.at(k).block.l0;
                box = box.united(placed.at(k).block.box);
            }
            for (int x = 0; x < members.size() && !sideBySide; ++x) {
                for (int y = x + 1; y < members.size() && !sideBySide; ++y) {
                    const QRectF &p = placed.at(members.at(x)).block.box;
                    const QRectF &q = placed.at(members.at(y)).block.box;
                    const qreal overlap = qMin(p.bottom(), q.bottom()) - qMax(p.top(), q.top());
                    sideBySide = overlap > 0.5 * qMin(p.height(), q.height()) && !xOverlap(p, q, 0.1);
                }
            }
            // A stack of narrow text lines is a column, not a table.
            if ((members.size() >= 3 && lines >= 4 && sideBySide) || members.size() >= 8) {
                regions.append(box.adjusted(-3, -3, 3, 3));
                regionLabels.append(QString());
            }
        }
    }
    // Displayed formulas, told by their fonts: mathematics with hardly a word,
    // set in from the column's edge or in pieces (a fraction, a sum's limits).
    // The pieces lying together are one formula.
    {
        static const QRegularExpression wordLike(QStringLiteral("(?<![A-Za-z])[A-Za-z]?[a-z]{3,}(?![A-Za-z])"));
        QVector<int> pieces;
        for (int b = 0; b < placed.size(); ++b) {
            const Placed &p = placed.at(b);
            if (p.block.kind == QLatin1String("margin") || p.block.kind == QLatin1String("code")
                || p.block.kind == QLatin1String("caption")) {
                continue;
            }
            int math = 0, visible = 0;
            qreal columnLeft = p.block.box.left();
            for (int i = p.block.l0; i < p.block.l1; ++i) {
                math += lines.at(i).math;
                visible += lines.at(i).visible;
            }
            if (math == 0 || math * 5 < visible) continue;
            for (const PLine &line : std::as_const(lines)) {
                if (line.visible >= 40 && xOverlap(line.box, p.block.box, 0.5)) {
                    columnLeft = qMin(columnLeft, line.box.left());
                }
            }
            int words = 0;
            for (auto it = wordLike.globalMatch(qtText.mid(p.start, p.end - p.start)); it.hasNext(); it.next()) ++words;
            const bool setIn = p.block.box.left() - columnLeft > 1.2 * bodySize;
            if ((setIn && words <= 3) || (math * 2 >= visible && words == 0)) pieces.append(b);
        }
        QVector<QRectF> formulas;
        for (const int b : std::as_const(pieces)) formulas.append(placed.at(b).block.box);
        for (bool changed = true; changed;) {
            changed = false;
            for (int x = 0; x < formulas.size() && !changed; ++x) {
                for (int y = x + 1; y < formulas.size() && !changed; ++y) {
                    if (!formulas.at(x).adjusted(-2.5 * bodySize, -0.5 * bodySize, 2.5 * bodySize, 0.5 * bodySize)
                             .intersects(formulas.at(y))) {
                        continue;
                    }
                    formulas[x] = formulas.at(x).united(formulas.at(y));
                    formulas.removeAt(y);
                    changed = true;
                }
            }
        }
        for (const QRectF &formula : std::as_const(formulas)) {
            regions.append(formula);
            regionLabels.append(QString());
        }
    }
    // A shaded panel holding table cells (side by side, short) is a table;
    // one holding running text is a call-out and stays text.
    for (const QRectF &panel : std::as_const(panels)) {
        QVector<int> cells;
        for (int b = 0; b < placed.size(); ++b) {
            if (fragment(placed.at(b)) && panel.contains(placed.at(b).block.box.center())) cells.append(b);
        }
        bool sideBySide = false;
        for (int x = 0; x < cells.size() && !sideBySide; ++x) {
            for (int y = x + 1; y < cells.size() && !sideBySide; ++y) {
                const QRectF &p = placed.at(cells.at(x)).block.box;
                const QRectF &q = placed.at(cells.at(y)).block.box;
                const qreal overlap = qMin(p.bottom(), q.bottom()) - qMax(p.top(), q.top());
                sideBySide = overlap > 0.5 * qMin(p.height(), q.height()) && !xOverlap(p, q, 0.1);
            }
        }
        if (cells.size() >= 4 && sideBySide) {
            regions.append(panel);
            regionLabels.append(QString());
        }
    }

    // Merge overlapping regions, then let short text touching a region (or
    // anything centred on it) join it, until nothing changes.
    auto mergeRegions = [&] {
        for (bool changed = true; changed;) {
            changed = false;
            for (int x = 0; x < regions.size() && !changed; ++x) {
                for (int y = x + 1; y < regions.size() && !changed; ++y) {
                    if (regions.at(x).isEmpty() || regions.at(y).isEmpty()) continue;
                    if (regions.at(x).adjusted(-4, -4, 4, 4).intersects(regions.at(y))) {
                        regions[x] = regions.at(x).united(regions.at(y));
                        if (!regionLabels.at(y).isEmpty()) {
                            regionLabels[x] += (regionLabels.at(x).isEmpty() ? QString() : QStringLiteral("\n"))
                                + regionLabels.at(y);
                        }
                        regions[y] = QRectF();
                        regionLabels[y].clear();
                        changed = true;
                    }
                }
            }
        }
    };
    mergeRegions();
    for (bool changed = true; changed;) {
        changed = false;
        for (int b = 0; b < placed.size(); ++b) {
            if (dropped.at(b)) continue;
            const Placed &p = placed.at(b);
            if (p.block.kind == QLatin1String("caption")) continue;
            const bool small = fragment(p) || shortText(p) <= 40;
            const qreal near = small ? 1.5 * bodySize : 0;
            for (int r = 0; r < regions.size(); ++r) {
                if (regions.at(r).isEmpty()) continue;
                const bool inside = regions.at(r).contains(p.block.box.center());
                const bool touching = small
                    && regions.at(r).adjusted(-near, -near, near, near).intersects(p.block.box);
                if (!inside && !touching) continue;
                dropped[b] = 1;
                regions[r] = regions.at(r).united(p.block.box);
                regionLabels[r] += (regionLabels.at(r).isEmpty() ? QString() : QStringLiteral("\n"))
                    + qtText.mid(p.start, p.end - p.start);
                changed = true;
                break;
            }
        }
        if (changed) mergeRegions();
    }

    // The number of an equation, on its row at the column's edge.
    static const QRegularExpression equationNumber(QStringLiteral("^[(\\[][A-Z]?\\.?[0-9]{1,3}([.][0-9]{1,3})?[a-z]?[)\\]]$"));
    // A region of mathematics (not a table or a picture that has some).
    auto isFormula = [&](const QRectF &region) {
        int math = 0, visible = 0;
        for (const PLine &line : std::as_const(lines)) {
            if (!region.contains(line.box.center())) continue;
            math += line.math;
            visible += line.visible;
        }
        const bool drawn = std::any_of(artwork.cbegin(), artwork.cend(), [&](const QRectF &art) {
            return !art.isEmpty() && region.adjusted(1, 1, -1, -1).intersects(art);
        });
        const bool found = std::any_of(displays.cbegin(), displays.cend(),
                                       [&](const QRectF &display) { return region.contains(display.center()); });
        return !drawn && (found || (visible > 0 && math * 5 >= visible));
    };
    QVector<char> formulaRegion(regions.size(), 0);
    for (int r = 0; r < regions.size(); ++r) {
        if (regions.at(r).isEmpty() || !isFormula(regions.at(r))) continue;
        formulaRegion[r] = 1;
        for (int b = 0; b < placed.size(); ++b) {
            const Placed &p = placed.at(b);
            if (dropped.at(b) || p.block.box.center().y() < regions.at(r).top()
                || p.block.box.center().y() > regions.at(r).bottom()
                || !equationNumber.match(qtText.mid(p.start, p.end - p.start).trimmed()).hasMatch()) {
                continue;
            }
            // Of this column: nothing of the page's text in between.
            const qreal from = qMin(regions.at(r).right(), p.block.box.right());
            const qreal to = qMax(regions.at(r).left(), p.block.box.left());
            const bool apart = std::any_of(placed.cbegin(), placed.cend(), [&](const Placed &other) {
                return &other != &p && other.block.box.left() < to && other.block.box.right() > from
                    && other.block.box.top() < p.block.box.center().y()
                    && other.block.box.bottom() > p.block.box.center().y()
                    && !regions.at(r).contains(other.block.box.center());
            });
            if (apart) continue;
            dropped[b] = 1;
            regions[r] = regions.at(r).united(p.block.box);
            regionLabels[r] += QLatin1Char('\n') + qtText.mid(p.start, p.end - p.start);
        }
    }

    // Emit in reading order; artwork goes before the first text block below
    // it in its column (usually its caption).
    QVector<int> regionBefore(regions.size(), -1); // placed index, -1 = end
    for (int r = 0; r < regions.size(); ++r) {
        if (regions.at(r).isEmpty()) continue;
        for (int b = 0; b < placed.size(); ++b) {
            if (dropped.at(b)) continue;
            const QRectF &box = placed.at(b).block.box;
            if (box.top() >= regions.at(r).bottom() - 2 && xOverlap(regions.at(r), box, 0.25)) {
                regionBefore[r] = b;
                break;
            }
        }
    }
    auto emitRegions = [&](int before) {
        for (int r = 0; r < regions.size(); ++r) {
            if (regions.at(r).isEmpty() || regionBefore.at(r) != before) continue;
            SourceBlock visual = makeVisual(regions.at(r).adjusted(-2, -2, 2, 2), regionLabels.at(r));
            visual.order = int(out.size());
            if (formulaRegion.at(r)) visual.kind = QStringLiteral("formula");
            visual.id = SourceBlockRules::makeVisualId(docSha, page, visual.box,
                                                       visual.visualFingerprint,
                                                       visual.recipeVersion);
            out.append(visual);
        }
    };
    for (int b = 0; b < placed.size(); ++b) {
        emitRegions(b);
        if (dropped.at(b)) continue;
        const Placed &p = placed.at(b);
        SourceBlock source;
        source.docSha256 = docSha;
        source.recipe = QStringLiteral("text");
        source.recipeVersion = SourceBlockRules::kTextRecipeVersion;
        source.page = page;
        source.box = p.block.box;
        source.textStart = p.start;
        source.textEnd = p.end;
        source.text = qtText.mid(p.start, p.end - p.start);
        source.kind = p.block.kind;
        for (int gap : std::as_const(gaps)) {
            if (gap > p.start && gap < p.end) source.displaySpaces.append(gap - p.start);
        }
        source.order = int(out.size());
        source.id = SourceBlockRules::makeTextId(docSha, page, source.box, source.text,
                                                 source.recipeVersion);
        out.append(source);
    }
    emitRegions(-1);
    if (out.isEmpty() && !pageSize.isEmpty()) {
        // Scanned page or pure artwork: the whole page is one visual block.
        SourceBlock visual = makeVisual(QRectF(QPointF(0, 0), pageSize), QString());
        visual.order = 0;
        out.append(visual);
    }
    return out;
}
QVector<SourceBlock> blocksFromOcrPage(const OcrPage &page, const QByteArray &docSha,
                                       const QVector<int> &furniture = {},
                                       const QVector<QRectF> &displays = {})
{
    // Paragraphs keep the refined page's order: Tesseract's reading order,
    // which follows columns (and both pages of a two-up scan). Sorting by
    // position would interleave the columns.
    QVector<SourceBlock> out;
    const QRectF pageRect(QPointF(0, 0), page.pageSize);
    const QByteArray visualFingerprint = QCryptographicHash::hash(
        // An overlay page is the same whole-image figure as without its text.
        page.overlay ? QByteArrayLiteral("image") : QByteArrayLiteral("ocr-visual"),
        QCryptographicHash::Sha256);
    const qreal body = OcrLayout::bodyHeight(page);
    QVector<SourceBlock> text;
    text.reserve(page.paragraphs.size());
    for (int i = 0; i < page.paragraphs.size(); ++i) {
        const OcrParagraph &para = page.paragraphs.at(i);
        if (para.text.trimmed().isEmpty() || para.kind == QLatin1String("covered")) continue;
        if (para.kind == QLatin1String("table") || para.kind == QLatin1String("formula")
            || para.kind == QLatin1String("scan")) {
            // Shown as the scan itself, so rows and mathematics keep their
            // layout; the OCR text stays in the page for search and is the
            // crop's selectable text.
            SourceBlock crop;
            crop.docSha256 = docSha;
            crop.recipe = QStringLiteral("visual");
            crop.recipeVersion = SourceBlockRules::kVisualRecipeVersion;
            crop.page = page.page;
            // Room for ink beyond the word boxes (accents, fraction bars),
            // less above and below where the neighbouring lines are.
            crop.box = para.box.adjusted(-0.4 * body, -0.2 * body, 0.4 * body, 0.2 * body)
                           .intersected(pageRect);
            crop.textStart = -1;
            crop.textEnd = -1;
            crop.kind = para.kind;
            crop.visualFingerprint = visualFingerprint;
            crop.id = SourceBlockRules::makeVisualId(docSha, crop.page, crop.box,
                                                     crop.visualFingerprint, crop.recipeVersion);
            text.append(crop);
            continue;
        }
        SourceBlock block;
        block.docSha256 = docSha;
        block.recipe = QStringLiteral("ocr");
        block.recipeVersion = SourceBlockRules::kOcrRecipeVersion;
        block.page = page.page;
        block.box = para.box.intersected(pageRect);
        if (block.box.width() <= 0.01 || block.box.height() <= 0.01) {
            block.box = QRectF(0, 0, qMax<qreal>(1, page.pageSize.width()),
                               qMax<qreal>(1, page.pageSize.height()));
        }
        block.textStart = para.start;
        block.textEnd = para.end;
        block.text = para.text;
        // Running heads and page numbers stay searchable but out of the
        // reading column, like native margin blocks. So does lettering over a
        // picture: the picture already shows it.
        block.kind = page.overlay || furniture.contains(i) ? QStringLiteral("margin")
                   : para.kind.isEmpty() ? QStringLiteral("paragraph") : para.kind;
        block.id = SourceBlockRules::makeOcrId(docSha, block.page, block.box, block.text,
                                               block.recipeVersion);
        text.append(block);
    }

    QVector<SourceBlock> visuals;
    for (const QRectF &raw : page.visuals) {
        QRectF box = raw.intersected(pageRect);
        if (box.width() < 4 || box.height() < 1) continue;
        // Do not make a speech bubble out of a sliver.
        if (box.width() * box.height() < pageRect.width() * pageRect.height() * 0.002) continue;
        SourceBlock block;
        block.docSha256 = docSha;
        block.recipe = QStringLiteral("visual");
        block.recipeVersion = SourceBlockRules::kVisualRecipeVersion;
        block.page = page.page;
        block.box = box;
        block.textStart = -1;
        block.textEnd = -1;
        block.kind = QStringLiteral("figure");
        block.visualFingerprint = visualFingerprint;
        block.id = SourceBlockRules::makeVisualId(docSha, block.page, block.box,
                                                  block.visualFingerprint, block.recipeVersion);
        visuals.append(block);
    }
    // Displayed formulas Tesseract read nothing of: without a block of their
    // own the reading column would skip them.
    for (const QRectF &display : displays) {
        auto shows = [&](const SourceBlock &block) {
            return block.recipe == QLatin1String("visual") && block.box.contains(display.center());
        };
        if (std::any_of(text.cbegin(), text.cend(), shows)
            || std::any_of(visuals.cbegin(), visuals.cend(), shows)) {
            continue;
        }
        SourceBlock block;
        block.docSha256 = docSha;
        block.recipe = QStringLiteral("visual");
        block.recipeVersion = SourceBlockRules::kVisualRecipeVersion;
        block.page = page.page;
        block.box = display.adjusted(-0.4 * body, -0.2 * body, 0.4 * body, 0.2 * body)
                        .intersected(pageRect);
        block.textStart = -1;
        block.textEnd = -1;
        block.kind = QStringLiteral("formula");
        block.visualFingerprint = visualFingerprint;
        block.id = SourceBlockRules::makeVisualId(docSha, block.page, block.box,
                                                  block.visualFingerprint, block.recipeVersion);
        visuals.append(block);
    }
    std::stable_sort(visuals.begin(), visuals.end(), [](const SourceBlock &a, const SourceBlock &b) {
        return a.box.top() < b.box.top();
    });

    // A figure goes after the last paragraph of its column that ends above
    // it (so before its caption); with none, before the first paragraph of
    // its column below it; with no column, by height on the page.
    auto sameColumn = [](const QRectF &a, const QRectF &b) {
        const qreal shorter = qMin(a.width(), b.width());
        const qreal shared = qMin(a.right(), b.right()) - qMax(a.left(), b.left());
        return shorter > 0 && shared >= shorter * 0.3;
    };
    QVector<QVector<SourceBlock>> after(text.size() + 1);  // after[i+1]: after text i
    for (const SourceBlock &visual : std::as_const(visuals)) {
        const qreal slack = visual.box.height() * 0.1;
        int slot = -1;
        // A caption just under the figure (same column) takes it along,
        // whatever else (an epigraph beside it) comes between in reading.
        for (int i = 0; i < text.size() && slot < 0; ++i) {
            const SourceBlock &caption = text.at(i);
            if (caption.kind == QLatin1String("caption") && sameColumn(caption.box, visual.box)
                && caption.box.top() >= visual.box.bottom() - slack
                && caption.box.top() - visual.box.bottom() <= qMax<qreal>(slack, caption.box.height() * 4)) {
                slot = i;
            }
        }
        if (slot < 0) {
            for (int i = 0; i < text.size(); ++i) {
                if (text.at(i).kind == QLatin1String("margin")) continue;
                if (sameColumn(text.at(i).box, visual.box)
                    && text.at(i).box.bottom() <= visual.box.top() + slack) {
                    slot = i + 1;
                }
            }
        }
        if (slot < 0) {
            for (int i = 0; i < text.size() && slot < 0; ++i) {
                if (text.at(i).kind != QLatin1String("margin")
                    && sameColumn(text.at(i).box, visual.box)
                    && text.at(i).box.top() >= visual.box.top()) {
                    slot = i;
                }
            }
        }
        if (slot < 0) {
            slot = 0;
            for (int i = 0; i < text.size(); ++i) {
                if (text.at(i).box.top() < visual.box.top()) slot = i + 1;
            }
        }
        after[slot].append(visual);
    }
    out.reserve(text.size() + visuals.size());
    for (int i = 0; i <= text.size(); ++i) {
        out += after.at(i);
        if (i < text.size()) out.append(text.at(i));
    }
    for (int i = 0; i < out.size(); ++i) out[i].order = i;

    if (out.isEmpty() && pageRect.width() > 0 && pageRect.height() > 0) {
        SourceBlock visual;
        visual.docSha256 = docSha;
        visual.recipe = QStringLiteral("visual");
        visual.recipeVersion = SourceBlockRules::kVisualRecipeVersion;
        visual.page = page.page;
        visual.box = pageRect;
        visual.textStart = -1;
        visual.textEnd = -1;
        visual.kind = QStringLiteral("figure");
        visual.visualFingerprint = visualFingerprint;
        visual.id = SourceBlockRules::makeVisualId(docSha, visual.page, visual.box,
                                                   visual.visualFingerprint, visual.recipeVersion);
        out.append(visual);
    }
    return out;
}

QVector<SourceBlock> mergeMixedPageBlocks(const QVector<SourceBlock> &native,
                                            const QVector<SourceBlock> &ocr)
{
    // A mixed page has an exact native text layer (header/footer/body) and a
    // scanned/raster body. Keep native text blocks exactly as extracted, add
    // OCR text blocks for the scanned regions, and drop only duplicates.
    QVector<const SourceBlock *> nativeText;
    QVector<const SourceBlock *> nativeVisual;
    QVector<const SourceBlock *> ocrText;
    QVector<const SourceBlock *> ocrVisual;
    for (const SourceBlock &block : native) {
        if (block.recipe == QLatin1String("text")) nativeText.append(&block);
        else if (block.recipe == QLatin1String("visual")) nativeVisual.append(&block);
    }
    for (const SourceBlock &block : ocr) {
        if (block.recipe == QLatin1String("ocr")) ocrText.append(&block);
        else if (block.recipe == QLatin1String("visual")) ocrVisual.append(&block);
    }
    auto intersectionArea = [](const QRectF &a, const QRectF &b) {
        const QRectF i = a.intersected(b);
        return i.width() > 0 && i.height() > 0 ? i.width() * i.height() : 0.0;
    };
    QVector<const SourceBlock *> keptOcrText;
    for (const SourceBlock *block : std::as_const(ocrText)) {
        const qreal area = block->box.width() * block->box.height();
        bool duplicate = false;
        if (area > 0) {
            for (const SourceBlock *nativeBlock : std::as_const(nativeText)) {
                if (intersectionArea(block->box, nativeBlock->box) > area * 0.5) {
                    duplicate = true; // this OCR region is already exact native text
                    break;
                }
            }
        }
        if (!duplicate) keptOcrText.append(block);
    }
    QVector<const SourceBlock *> keptNativeVisual;
    for (const SourceBlock *visual : std::as_const(nativeVisual)) {
        bool covered = false;
        for (const SourceBlock *text : std::as_const(keptOcrText)) {
            if (visual->box.contains(text->box.center())) {
                covered = true; // raster scan now represented by OCR text blocks
                break;
            }
        }
        if (!covered) keptNativeVisual.append(visual);
    }
    QVector<SourceBlock> out;
    out.reserve(nativeText.size() + keptNativeVisual.size() + keptOcrText.size()
                + ocrVisual.size());
    for (const SourceBlock *block : std::as_const(nativeText)) out.append(*block);
    for (const SourceBlock *block : std::as_const(keptNativeVisual)) out.append(*block);
    for (const SourceBlock *block : std::as_const(keptOcrText)) out.append(*block);
    for (const SourceBlock *block : std::as_const(ocrVisual)) out.append(*block);
    std::stable_sort(out.begin(), out.end(), [](const SourceBlock &a, const SourceBlock &b) {
        if (a.page != b.page) return a.page < b.page;
        if (qAbs(a.box.top() - b.box.top()) > 1.0) return a.box.top() < b.box.top();
        if (qAbs(a.box.left() - b.box.left()) > 1.0) return a.box.left() < b.box.left();
        // Native exact text first when boxes coincide.
        const bool an = a.recipe == QLatin1String("text");
        const bool bn = b.recipe == QLatin1String("text");
        return an && !bn;
    });
    for (int i = 0; i < out.size(); ++i) out[i].order = i;
    return out;
}

} // namespace

bool lineGoesOnAfterFraction(const QRectF &before, const QRectF &after, qreal bodySize)
{
    const qreal shared = qMin(before.bottom(), after.bottom()) - qMax(before.top(), after.top());
    return shared > 0.7 * qMin(before.height(), after.height())
        && after.left() > before.right() - 2 * bodySize && after.left() < before.right();
}

QVector<int> alignPdfText(const QString &pdfiumText, const QString &qtPdfText)
{
    return alignText(pdfiumText, qtPdfText);
}

QVector<SourceBlock> SourceBlockExtractor::extract(const QString &path,
                                                    const QByteArray &docSha,
                                                    const std::function<void(int, int)> &progress,
                                                    QString *error, bool *ocrPending)
{
    if (ocrPending) *ocrPending = false;
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("pdf")) {
        // QtPdf is the authority for page text (anchors use its offsets);
        // pdfium supplies the geometry. Both read the same file.
        QPdfDocument document;
        if (document.load(path) != QPdfDocument::Error::None) {
            if (error) *error = QObject::tr("Could not open the PDF for liquid layout.");
            return {};
        }
        const Pdfium::Api *pdf = Pdfium::api();
        FPDF_DOCUMENT doc = nullptr;
        if (pdf) {
            QMutexLocker lock(&Pdfium::mutex());
            doc = pdf->LoadDocument(QFile::encodeName(path).constData(), nullptr);
        }
        const int pages = document.pageCount();
        const QString recipe = Ocr::recipe();
        const bool hasOcr = OcrCache::instance().hasOcrPages(docSha, recipe);
        // OCR pages are read once; running heads are told from headings by
        // repeating on the edges of other pages, so count edge keys first.
        QVector<OcrPage> ocrPages(hasOcr ? pages : 0);
        QVector<char> haveOcr(hasOcr ? pages : 0, 0);
        QHash<QString, int> edgeKeyPages;
        QHash<QString, int> wordCounts;
        for (int page = 0; hasOcr && page < pages; ++page) {
            if (QThread::currentThread()->isInterruptionRequested()) break;
            OcrPage &ocr = ocrPages[page];
            if (!OcrCache::instance().page(docSha, page, &ocr, recipe) || !ocr.valid()) continue;
            haveOcr[page] = 1;
            OcrLayout::learnWords(ocr, &wordCounts);
            QSet<QString> keys;
            for (const OcrLayout::EdgeLine &edge : OcrLayout::edgeLines(ocr)) {
                if (!edge.key.isEmpty()) keys.insert(edge.key);
            }
            for (const QString &key : std::as_const(keys)) ++edgeKeyPages[key];
        }
        QSet<QString> vocabulary; // words the source uses more than twice
        for (auto it = wordCounts.cbegin(); it != wordCounts.cend(); ++it) {
            if (it.value() >= 3) vocabulary.insert(it.key());
        }
        // Displayed formulas the formula worker has found so far: Tesseract
        // reads many of them as prose (about 220 of 1543 in Coxeter).
        std::unique_ptr<FormulaStore> formulas;
        QString formulaRecipe;
        if (QFileInfo::exists(FormulaStore::defaultPath())) {
            formulas = std::make_unique<FormulaStore>(FormulaStore::defaultPath());
            if (formulas->open()) formulaRecipe = FormulaModels::recipe();
            else formulas.reset();
        }
        auto displaysOf = [&](int page) {
            QVector<QRectF> boxes;
            if (!formulas) return boxes;
            for (const FormulaRecord &r : formulas->page(docSha, page, formulaRecipe)) {
                if (r.kind == QLatin1String("display")) boxes.append(r.box);
            }
            return boxes;
        };
        QVector<SourceBlock> all;
        for (int page = 0; page < pages; ++page) {
            if (QThread::currentThread()->isInterruptionRequested()) {
                all.clear();
                break;
            }
            if (progress) progress(page, pages);
            const QString text = document.getAllText(page).text();
            const QSizeF pageSize = document.pagePointSize(page);
            QVector<SourceBlock> blocks;
            if (hasOcr && haveOcr.at(page)) {
                const QVector<QRectF> displays = displaysOf(page);
                OcrPage &ocr = ocrPages[page];
                const QVector<int> furniture = OcrLayout::furniture(ocr, edgeKeyPages);
                // Cutting renumbers the paragraphs: mark the furniture first.
                for (const int i : furniture) ocr.paragraphs[i].kind = QStringLiteral("margin");
                const QVector<QRectF> tangled = OcrLayout::tangledPages(ocr);
                const QVector<SourceBlock> ocrBlocks = blocksFromOcrPage(
                    OcrLayout::withScans(OcrLayout::withDisplays(ocr, displays), tangled, vocabulary),
                    docSha, {}, displays);
                if (!text.trimmed().isEmpty()) {
                    // Mixed page: preserve exact native text blocks and add
                    // OCR blocks for the scanned body only.
                    const QVector<SourceBlock> nativeBlocks =
                        pdfPageBlocks(pdf, doc, page, text, pageSize, docSha);
                    blocks = mergeMixedPageBlocks(nativeBlocks, ocrBlocks);
                } else {
                    blocks = ocrBlocks;
                }
            } else if (Ocr::needsOcr(text)) {
                if (OcrCache::instance().checked(docSha, page, recipe)) {
                    // OCR finished and found no text (diagram/blank): keep the
                    // native fallback/visual scan.
                    blocks = pdfPageBlocks(pdf, doc, page, text, pageSize, docSha);
                } else {
                    if (ocrPending) *ocrPending = true;
                    continue;
                }
            } else {
                blocks = pdfPageBlocks(pdf, doc, page, text, pageSize, docSha, displaysOf(page));
            }
            all += blocks;
        }
        if (doc) {
            QMutexLocker lock(&Pdfium::mutex());
            pdf->CloseDocument(doc);
        }
        if (progress) progress(pages, pages);
        return all;
    }

    if (Ocr::isImagePath(path)) {
        if (progress) progress(0, 1);
        OcrPage ocr;
        const QString imageRecipe = Ocr::recipe();
        QVector<SourceBlock> blocks;
        if (OcrCache::instance().page(docSha, 0, &ocr, imageRecipe) && ocr.valid()) {
            blocks = blocksFromOcrPage(ocr, docSha);
        } else if (!OcrCache::instance().checked(docSha, 0, imageRecipe)) {
            if (ocrPending) *ocrPending = true;
            return {};
        } else {
            QString ocrError;
            QSize pixelSize;
            const QImage image = Ocr::loadImage(path, &pixelSize, &ocrError);
            if (!image.isNull()) {
                SourceBlock visual;
                visual.docSha256 = docSha;
                visual.recipe = QStringLiteral("visual");
                visual.recipeVersion = SourceBlockRules::kVisualRecipeVersion;
                visual.page = 0;
                visual.box = QRectF(QPointF(0, 0), QSizeF(image.width(), image.height()));
                visual.textStart = -1;
                visual.textEnd = -1;
                visual.kind = QStringLiteral("figure");
                visual.visualFingerprint = QCryptographicHash::hash(
                    QByteArrayLiteral("image"), QCryptographicHash::Sha256);
                visual.id = SourceBlockRules::makeVisualId(docSha, 0, visual.box,
                                                           visual.visualFingerprint,
                                                           visual.recipeVersion);
                blocks.append(visual);
            }
        }
        if (progress) progress(1, 1);
        return blocks;
    }

    bool plain = false;
    const QString content = sourceContent(path, &plain);
    if (content.isNull()) {
        if (error) *error = QObject::tr("Could not read the source.");
        return {};
    }
    QString text = content;
    if (!plain) {
        QTextDocument document;
        document.setHtml(content);
        text = document.toPlainText();
    }
    if (progress) progress(1, 1);
    return blocksFromPlainText(text, docSha, suffix == QLatin1String("md"));
}
