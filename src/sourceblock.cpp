#include "sourceblock.h"

#include "anchor.h"
#include "paragraphsplit.h"
#include "pdfiumlib.h"
#include "sourcemark.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QFileInfo>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QQueue>
#include <QStandardPaths>
#include <QTextDocument>
#include <QThread>

#include <sqlite3.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cmath>

namespace {

const char *kSchema = R"SQL(
PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
CREATE TABLE IF NOT EXISTS documents(
    doc_sha TEXT PRIMARY KEY,
    page_count INTEGER NOT NULL,
    text_recipe_version INTEGER NOT NULL DEFAULT 1,
    visual_recipe_version INTEGER NOT NULL DEFAULT 1);
CREATE TABLE IF NOT EXISTS blocks(
    block_id BLOB PRIMARY KEY,
    doc_sha TEXT NOT NULL,
    recipe TEXT NOT NULL,
    recipe_version INTEGER NOT NULL,
    page INTEGER NOT NULL,
    x REAL NOT NULL, y REAL NOT NULL, w REAL NOT NULL, h REAL NOT NULL,
    text_start INTEGER NOT NULL, text_end INTEGER NOT NULL,
    text TEXT NOT NULL,
    order_index INTEGER NOT NULL,
    kind TEXT NOT NULL,
    visual_fingerprint BLOB);
CREATE INDEX IF NOT EXISTS blocks_doc_page
    ON blocks(doc_sha, recipe, recipe_version, page);
)SQL";

void appendU32(QByteArray &out, quint32 value)
{
    out.append(char(value >> 24));
    out.append(char(value >> 16));
    out.append(char(value >> 8));
    out.append(char(value));
}

void appendI32(QByteArray &out, qint32 value)
{
    appendU32(out, static_cast<quint32>(value));
}

QString columnText(sqlite3_stmt *stmt, int index)
{
    return QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(stmt, index)),
                             sqlite3_column_bytes(stmt, index));
}

void bindText(sqlite3_stmt *stmt, int index, const QString &text)
{
    const QByteArray utf8 = text.toUtf8();
    sqlite3_bind_text(stmt, index, utf8.constData(), int(utf8.size()), SQLITE_TRANSIENT);
}

void bindSha(sqlite3_stmt *stmt, int index, const QByteArray &sha)
{
    sqlite3_bind_blob(stmt, index, sha.constData(), int(sha.size()), SQLITE_TRANSIENT);
}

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
// hyphen-marker differences. Empty result: the texts disagree on visible
// characters, so geometry cannot be trusted for this page.
QVector<int> alignText(const QString &mine, const QString &qt, QVector<int> *gaps = nullptr)
{
    QVector<int> map(mine.size() + 1);
    if (mine == qt) {
        for (int i = 0; i <= mine.size(); ++i) map[i] = i;
        return map;
    }
    int j = 0;
    for (int i = 0; i < mine.size(); ++i) {
        if (j < qt.size() && mine.at(i) == qt.at(j)) {
            map[i] = j++;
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
        if (found < 0) return {};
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
                                   const QByteArray &docSha)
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
        QVector<unsigned short> buffer(count + 1, 0);
        const int written = pdf->TextGetText(textPage, 0, count, buffer.data());
        mine = QString::fromUtf16(reinterpret_cast<const char16_t *>(buffer.constData()),
                                  qBound(0, written - 1, count));
    }
    QVector<int> gaps;
    const QVector<int> map = alignText(mine, qtText, &gaps);

    // Visual lines from character boxes, in reading (character) order.
    QVector<PLine> lines;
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
                const QByteArray font = QByteArray(name).toLower();
                // Fixed pitch (flag bit 1) or a typewriter face by name.
                if ((flags & 1) || font.contains("mono") || font.contains("courier")
                    || font.contains("typewriter") || font.contains("consol") || font.contains("menlo")
                    || font.contains("inconsolata") || font.contains("cmtt") || font.contains("lmtt")
                    || font.contains("code")) {
                    ++line.mono;
                }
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
            if (prevMono && curMono) {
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




QStringList epubEntries(const QByteArray &data)
{
    if (data.size() < 22) return {};
    int eocd = -1;
    for (int i = data.size() - 22; i >= 0; --i) {
        if (static_cast<unsigned char>(data.at(i)) == 0x50
            && static_cast<unsigned char>(data.at(i + 1)) == 0x4b
            && static_cast<unsigned char>(data.at(i + 2)) == 0x05
            && static_cast<unsigned char>(data.at(i + 3)) == 0x06) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) return {};
    auto u16 = [&data](int at) {
        return quint16(static_cast<unsigned char>(data.at(at)))
             | (quint16(static_cast<unsigned char>(data.at(at + 1))) << 8);
    };
    auto u32 = [&data](int at) {
        return quint32(static_cast<unsigned char>(data.at(at)))
             | (quint32(static_cast<unsigned char>(data.at(at + 1))) << 8)
             | (quint32(static_cast<unsigned char>(data.at(at + 2))) << 16)
             | (quint32(static_cast<unsigned char>(data.at(at + 3))) << 24);
    };
    const int count = u16(eocd + 10);
    int offset = int(u32(eocd + 16));
    QStringList names;
    for (int i = 0; i < count && offset >= 0 && offset + 46 <= data.size(); ++i) {
        if (u32(offset) != 0x02014b50u) break;
        const quint16 method = u16(offset + 10);
        const quint32 compressedSize = u32(offset + 20);
        const quint16 nameLength = u16(offset + 28);
        const quint16 extraLength = u16(offset + 30);
        const quint16 commentLength = u16(offset + 32);
        const quint32 localOffset = u32(offset + 42);
        const QString name = QString::fromUtf8(data.constData() + offset + 46, nameLength);
        const QString lower = name.toLower();
        if ((lower.endsWith(QStringLiteral(".xhtml")) || lower.endsWith(QStringLiteral(".html")))
            && !lower.startsWith(QStringLiteral("meta-inf/"))) {
            names.append(QStringLiteral("%1|%2|%3|%4").arg(localOffset, 10, 10, QLatin1Char('0'))
                             .arg(method).arg(compressedSize).arg(name));
        }
        offset += 46 + nameLength + extraLength + commentLength;
    }
    std::sort(names.begin(), names.end());
    return names;
}

QString readEpubEntry(const QByteArray &data, const QString &spec)
{
    const QStringList parts = spec.split(QLatin1Char('|'));
    if (parts.size() != 4) return {};
    const int local = parts.at(0).toInt();
    if (local < 0 || local + 30 > data.size()) return {};
    auto u16 = [&data](int at) {
        return quint16(static_cast<unsigned char>(data.at(at)))
             | (quint16(static_cast<unsigned char>(data.at(at + 1))) << 8);
    };
    auto u32 = [&data](int at) {
        return quint32(static_cast<unsigned char>(data.at(at)))
             | (quint32(static_cast<unsigned char>(data.at(at + 1))) << 8)
             | (quint32(static_cast<unsigned char>(data.at(at + 2))) << 16)
             | (quint32(static_cast<unsigned char>(data.at(at + 3))) << 24);
    };
    if (u32(local) != 0x04034b50u) return {};
    const quint16 method = u16(local + 8);
    const quint32 compressedSize = u32(local + 18);
    const quint16 nameLength = u16(local + 26);
    const quint16 extraLength = u16(local + 28);
    const int start = local + 30 + nameLength + extraLength;
    const QByteArray compressed = data.mid(start, qsizetype(compressedSize));
    QByteArray html;
    if (method == 0) {
        html = compressed;
    } else if (method == 8) {
        html.resize(qsizetype(u32(local + 22) ? u32(local + 22) : compressedSize * 4));
        z_stream stream {};
        if (inflateInit2(&stream, -MAX_WBITS) == Z_OK) {
            stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(compressed.constData()));
            stream.avail_in = uInt(compressed.size());
            stream.next_out = reinterpret_cast<Bytef *>(html.data());
            stream.avail_out = uInt(html.size());
            if (inflate(&stream, Z_FINISH) == Z_STREAM_END) {
                html.resize(qsizetype(stream.total_out));
            } else {
                html.clear();
            }
            inflateEnd(&stream);
        }
    }
    return QString::fromUtf8(html);
}

} // namespace

QVector<int> alignPdfText(const QString &pdfiumText, const QString &qtPdfText)
{
    return alignText(pdfiumText, qtPdfText);
}

QString SourceBlockRules::normalizeForId(const QString &text)
{
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.remove(QChar(0xFFFE));
    normalized.remove(QChar(0x00AD));
    normalized = normalized.normalized(QString::NormalizationForm_C);
    return normalized.simplified();
}

QByteArray SourceBlockRules::makeTextId(const QByteArray &docSha, int page,
                                        const QRectF &box, const QString &text,
                                        quint32 version)
{
    QByteArray canonical = QByteArrayLiteral("myelin.block.text");
    appendU32(canonical, version);
    canonical.append(docSha);
    appendU32(canonical, quint32(page));
    appendI32(canonical, qRound(box.x() * 100.0));
    appendI32(canonical, qRound(box.y() * 100.0));
    appendI32(canonical, qRound(box.width() * 100.0));
    appendI32(canonical, qRound(box.height() * 100.0));
    const QByteArray normalized = normalizeForId(text).toUtf8();
    appendU32(canonical, quint32(normalized.size()));
    canonical.append(normalized);
    return QCryptographicHash::hash(canonical, QCryptographicHash::Sha256);
}

QByteArray SourceBlockRules::makeVisualId(const QByteArray &docSha, int page,
                                          const QRectF &box, const QByteArray &fingerprint,
                                          quint32 version)
{
    QByteArray canonical = QByteArrayLiteral("myelin.block.visual");
    appendU32(canonical, version);
    canonical.append(docSha);
    appendU32(canonical, quint32(page));
    appendI32(canonical, qRound(box.x() * 100.0));
    appendI32(canonical, qRound(box.y() * 100.0));
    appendI32(canonical, qRound(box.width() * 100.0));
    appendI32(canonical, qRound(box.height() * 100.0));
    appendU32(canonical, quint32(fingerprint.size()));
    canonical.append(fingerprint);
    return QCryptographicHash::hash(canonical, QCryptographicHash::Sha256);
}

namespace SourceBlockRules {

AnchorMigration migrateAnchorToBlocks(const Anchor &anchor, const QVector<SourceBlock> &activeBlocks)
{
    // Same bytes (the caller checks the hash), so the page offsets are exact
    // coordinates. Nothing is searched: the span is cut at block boundaries,
    // and every piece must equal the quote's characters at the same place
    // (block coordinates and page coordinates agree on the text, or there is
    // no migration). The gaps between blocks may only be whitespace.
    AnchorMigration result;
    const int start = int(anchor.start);
    const int end = int(anchor.end);
    if (anchor.text.isEmpty() || end - start != anchor.text.size()) {
        return result;
    }
    QVector<const SourceBlock *> blocks;
    for (const SourceBlock &block : activeBlocks) {
        if (block.recipe == QLatin1String("text") && block.page == anchor.page
            && block.textStart < end && block.textEnd > start) {
            blocks.append(&block);
        }
    }
    std::sort(blocks.begin(), blocks.end(), [](const SourceBlock *a, const SourceBlock *b) {
        return a->textStart < b->textStart;
    });
    QVector<bool> covered(anchor.text.size(), false);
    QVector<Anchor> children;
    for (const SourceBlock *block : std::as_const(blocks)) {
        int s = qMax(start, block->textStart);
        int e = qMin(end, block->textEnd);
        // Whitespace at a cut belongs to no quote fragment.
        while (s < e && anchor.text.at(s - start).isSpace()) ++s;
        while (e > s && anchor.text.at(e - 1 - start).isSpace()) --e;
        if (e <= s) continue;
        const QStringView piece = QStringView(anchor.text).mid(s - start, e - s);
        if (QStringView(block->text).mid(s - block->textStart, e - s) != piece) {
            return result; // the block's text there is not the quote
        }
        for (int k = s; k < e; ++k) covered[k - start] = true;
        Anchor child = anchor;
        child.blockId = block->id;
        child.blockStart = quint32(s - block->textStart);
        child.blockEnd = quint32(e - block->textStart);
        child.text = piece.toString();
        child.start = quint32(s);
        child.end = quint32(e);
        children.append(child);
    }
    for (int k = 0; k < covered.size(); ++k) {
        if (!covered.at(k) && !anchor.text.at(k).isSpace()) {
            return result; // part of the quote lies in no active text block
        }
    }
    if (children.isEmpty()) {
        return result;
    }
    result.children = children;
    result.ok = true;
    return result;
}

} // namespace SourceBlockRules

SourceBlockStore::SourceBlockStore(const QString &databasePath)
    : m_path(databasePath)
{
}

SourceBlockStore::~SourceBlockStore()
{
    if (m_db) {
        sqlite3_close(m_db);
    }
}

bool SourceBlockStore::open(QString *error)
{
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    if (sqlite3_open_v2(m_path.toUtf8().constData(), &m_db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                        nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    sqlite3_busy_timeout(m_db, 2000);
    if (sqlite3_exec(m_db, kSchema, nullptr, nullptr, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }
    // Added after the first release of the store; fails harmlessly if present.
    sqlite3_exec(m_db, "ALTER TABLE blocks ADD COLUMN display_spaces BLOB", nullptr, nullptr, nullptr);
    return true;
}

bool SourceBlockStore::ensureDocument(const QByteArray &docSha, int pageCount)
{
    if (!m_db) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "INSERT OR IGNORE INTO documents(doc_sha, page_count) VALUES (?1, ?2)", -1,
        &stmt, nullptr);
    if (!stmt) return false;
    bindSha(stmt, 1, docSha);
    sqlite3_bind_int(stmt, 2, pageCount);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return true;
}

namespace {

bool insertBlocks(sqlite3 *db, const QByteArray &docSha, const QString &recipe, quint32 version,
                  const QVector<SourceBlock> &blocks)
{
    sqlite3_stmt *insert = nullptr;
    sqlite3_prepare_v2(db,
        "INSERT OR IGNORE INTO blocks(block_id, doc_sha, recipe, recipe_version, page, "
        "x, y, w, h, text_start, text_end, text, order_index, kind, visual_fingerprint, "
        "display_spaces) VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16)", -1,
        &insert, nullptr);
    if (!insert) return false;
    bool ok = true;
    for (const SourceBlock &block : blocks) {
        if (block.recipe != recipe) continue;
        bindSha(insert, 1, block.id);
        bindSha(insert, 2, docSha);
        bindText(insert, 3, recipe);
        sqlite3_bind_int(insert, 4, int(version));
        sqlite3_bind_int(insert, 5, block.page);
        sqlite3_bind_double(insert, 6, block.box.x());
        sqlite3_bind_double(insert, 7, block.box.y());
        sqlite3_bind_double(insert, 8, block.box.width());
        sqlite3_bind_double(insert, 9, block.box.height());
        sqlite3_bind_int(insert, 10, block.textStart);
        sqlite3_bind_int(insert, 11, block.textEnd);
        bindText(insert, 12, block.text);
        sqlite3_bind_int(insert, 13, block.order);
        bindText(insert, 14, block.kind);
        sqlite3_bind_blob(insert, 15, block.visualFingerprint.constData(),
                          int(block.visualFingerprint.size()), SQLITE_TRANSIENT);
        if (!block.displaySpaces.isEmpty()) {
            sqlite3_bind_blob(insert, 16, block.displaySpaces.constData(),
                              int(block.displaySpaces.size() * sizeof(int)), SQLITE_TRANSIENT);
        }
        if (sqlite3_step(insert) != SQLITE_DONE) ok = false;
        sqlite3_reset(insert);
        sqlite3_clear_bindings(insert);
    }
    sqlite3_finalize(insert);
    return ok;
}

bool setVersion(sqlite3 *db, const QByteArray &docSha, const QString &recipe, quint32 version)
{
    const char *column = recipe == QLatin1String("visual") ? "visual_recipe_version"
                                                           : "text_recipe_version";
    const QByteArray update = QByteArrayLiteral("UPDATE documents SET ") + column
        + QByteArrayLiteral(" = ?1 WHERE doc_sha = ?2");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(db, update.constData(), -1, &stmt, nullptr);
    if (!stmt) return false;
    sqlite3_bind_int(stmt, 1, int(version));
    bindSha(stmt, 2, docSha);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

} // namespace

bool SourceBlockStore::ingest(const QByteArray &docSha, const QString &recipe,
                              quint32 version, const QVector<SourceBlock> &blocks,
                              QString *error)
{
    QVector<SourceBlock> tagged = blocks;
    for (SourceBlock &block : tagged) block.recipe = recipe;
    return ingestAll(docSha, tagged, {{recipe, version}}, error);
}

bool SourceBlockStore::ingestAll(const QByteArray &docSha, const QVector<SourceBlock> &blocks,
                                 const QVector<QPair<QString, quint32>> &versions,
                                 QString *error)
{
    if (!m_db) return false;
    // One transaction: the new blocks and the version flip that makes them
    // active become visible together; readers never see two active sets.
    // Same bytes + same versions = INSERT OR IGNORE: no ID churn.
    if (sqlite3_exec(m_db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        return false;
    }
    bool ok = ensureDocument(docSha, 0);
    for (const auto &[recipe, version] : versions) {
        ok = ok && insertBlocks(m_db, docSha, recipe, version, blocks)
            && setVersion(m_db, docSha, recipe, version);
    }
    if (!ok || sqlite3_exec(m_db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    }
    return true;
}

namespace {

quint32 documentVersion(sqlite3 *db, const QByteArray &docSha, const QString &recipe)
{
    if (!db) return 0;
    const char *column = recipe == QLatin1String("visual") ? "visual_recipe_version"
                                                           : "text_recipe_version";
    const QByteArray sql = QByteArrayLiteral("SELECT ") + column
        + QByteArrayLiteral(" FROM documents WHERE doc_sha = ?1");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(db, sql.constData(), -1, &stmt, nullptr);
    quint32 version = 0;
    if (stmt) {
        bindSha(stmt, 1, docSha);
        if (sqlite3_step(stmt) == SQLITE_ROW) version = quint32(sqlite3_column_int(stmt, 0));
        sqlite3_finalize(stmt);
    }
    return version;
}

SourceBlock readBlock(sqlite3_stmt *stmt)
{
    SourceBlock block;
    const void *id = sqlite3_column_blob(stmt, 0);
    const int idSize = sqlite3_column_bytes(stmt, 0);
    if (id && idSize == 32) block.id = QByteArray(static_cast<const char *>(id), idSize);
    block.docSha256 = QByteArray(
        static_cast<const char *>(sqlite3_column_blob(stmt, 1)),
        sqlite3_column_bytes(stmt, 1));
    block.recipe = columnText(stmt, 2);
    block.recipeVersion = quint32(sqlite3_column_int(stmt, 3));
    block.page = sqlite3_column_int(stmt, 4);
    block.box = QRectF(sqlite3_column_double(stmt, 5), sqlite3_column_double(stmt, 6),
                       sqlite3_column_double(stmt, 7), sqlite3_column_double(stmt, 8));
    block.textStart = sqlite3_column_int(stmt, 9);
    block.textEnd = sqlite3_column_int(stmt, 10);
    block.text = columnText(stmt, 11);
    block.order = sqlite3_column_int(stmt, 12);
    block.kind = columnText(stmt, 13);
    block.visualFingerprint = QByteArray(
        static_cast<const char *>(sqlite3_column_blob(stmt, 14)),
        sqlite3_column_bytes(stmt, 14));
    const int spaces = sqlite3_column_bytes(stmt, 15) / int(sizeof(int));
    if (spaces > 0) {
        const int *data = static_cast<const int *>(sqlite3_column_blob(stmt, 15));
        block.displaySpaces = QVector<int>(data, data + spaces);
    }
    return block;
}

const char *kSelectColumns =
    "block_id, doc_sha, recipe, recipe_version, page, x, y, w, h, text_start, text_end, "
    "text, order_index, kind, visual_fingerprint, display_spaces";

} // namespace

bool SourceBlockStore::hasActive(const QByteArray &docSha, const QString &recipe) const
{
    if (!m_db) return false;
    const quint32 version = documentVersion(m_db, docSha, recipe);
    if (version == 0) return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "SELECT 1 FROM blocks WHERE doc_sha=?1 AND recipe=?2 AND recipe_version=?3 LIMIT 1",
        -1, &stmt, nullptr);
    if (!stmt) return false;
    bindSha(stmt, 1, docSha);
    bindText(stmt, 2, recipe);
    sqlite3_bind_int(stmt, 3, int(version));
    const bool found = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return found;
}

bool SourceBlockStore::isCurrent(const QByteArray &docSha) const
{
    if (!m_db) return false;
    if (documentVersion(m_db, docSha, QStringLiteral("text")) != SourceBlockRules::kTextRecipeVersion
        || documentVersion(m_db, docSha, QStringLiteral("visual"))
               != SourceBlockRules::kVisualRecipeVersion) {
        return false;
    }
    return hasActive(docSha, QStringLiteral("text")) || hasActive(docSha, QStringLiteral("visual"));
}

QVector<SourceBlock> SourceBlockStore::activeAll(const QByteArray &docSha) const
{
    QVector<SourceBlock> blocks;
    if (!m_db) return blocks;
    const quint32 text = documentVersion(m_db, docSha, QStringLiteral("text"));
    const quint32 visual = documentVersion(m_db, docSha, QStringLiteral("visual"));
    const QByteArray sql = QByteArrayLiteral("SELECT ") + kSelectColumns
        + QByteArrayLiteral(" FROM blocks WHERE doc_sha=?1 AND ((recipe='text' AND recipe_version=?2)"
                            " OR (recipe='visual' AND recipe_version=?3)) ORDER BY page, order_index");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
    if (!stmt) return blocks;
    bindSha(stmt, 1, docSha);
    sqlite3_bind_int(stmt, 2, int(text));
    sqlite3_bind_int(stmt, 3, int(visual));
    while (sqlite3_step(stmt) == SQLITE_ROW) blocks.append(readBlock(stmt));
    sqlite3_finalize(stmt);
    return blocks;
}

QVector<SourceBlock> SourceBlockStore::activeBlocks(const QByteArray &docSha,
                                                     const QString &recipe) const
{
    QVector<SourceBlock> blocks;
    if (!m_db) return blocks;
    const quint32 version = documentVersion(m_db, docSha, recipe);
    if (version == 0) return blocks;
    const QByteArray sql = QByteArrayLiteral("SELECT ") + kSelectColumns
        + QByteArrayLiteral(" FROM blocks WHERE doc_sha=?1 AND recipe=?2 AND recipe_version=?3 "
                            "ORDER BY page, order_index");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
    if (!stmt) return blocks;
    bindSha(stmt, 1, docSha);
    bindText(stmt, 2, recipe);
    sqlite3_bind_int(stmt, 3, int(version));
    while (sqlite3_step(stmt) == SQLITE_ROW) blocks.append(readBlock(stmt));
    sqlite3_finalize(stmt);
    return blocks;
}

QVector<SourceBlock> SourceBlockStore::blocksForPage(const QByteArray &docSha,
                                                      const QString &recipe,
                                                      int page) const
{
    QVector<SourceBlock> blocks;
    if (!m_db) return blocks;
    const quint32 version = documentVersion(m_db, docSha, recipe);
    if (version == 0) return blocks;
    const QByteArray sql = QByteArrayLiteral("SELECT ") + kSelectColumns
        + QByteArrayLiteral(" FROM blocks WHERE doc_sha=?1 AND recipe=?2 AND recipe_version=?3 "
                            "AND page=?4 ORDER BY order_index");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
    if (!stmt) return blocks;
    bindSha(stmt, 1, docSha);
    bindText(stmt, 2, recipe);
    sqlite3_bind_int(stmt, 3, int(version));
    sqlite3_bind_int(stmt, 4, page);
    while (sqlite3_step(stmt) == SQLITE_ROW) blocks.append(readBlock(stmt));
    sqlite3_finalize(stmt);
    return blocks;
}

QVector<QByteArray> SourceBlockStore::activeIds(const QByteArray &docSha) const
{
    QVector<QByteArray> ids;
    if (!m_db) return ids;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db,
        "SELECT b.block_id FROM blocks b JOIN documents d ON d.doc_sha = b.doc_sha "
        "WHERE b.doc_sha = ?1 AND ((b.recipe = 'text' AND b.recipe_version = d.text_recipe_version)"
        " OR (b.recipe = 'visual' AND b.recipe_version = d.visual_recipe_version))",
        -1, &stmt, nullptr);
    if (!stmt) return ids;
    bindSha(stmt, 1, docSha);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        ids.append(QByteArray(static_cast<const char *>(sqlite3_column_blob(stmt, 0)),
                              sqlite3_column_bytes(stmt, 0)));
    }
    sqlite3_finalize(stmt);
    return ids;
}

bool SourceBlockStore::assign(BlockAssignment &a) const
{
    if (!m_db || a.text.isEmpty() || a.end <= a.start) return false;
    for (const SourceBlock &block : blocksForPage(a.docSha, QStringLiteral("text"), a.page)) {
        if (a.start < block.textStart || a.end > block.textEnd) continue;
        const int s = a.start - block.textStart;
        const int e = a.end - block.textStart;
        if (QStringView(block.text).mid(s, e - s) != a.text) return false;
        a.blockId = block.id;
        a.blockStart = s;
        a.blockEnd = e;
        return true;
    }
    return false;
}

bool SourceBlockStore::pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed,
                                            QString *error)
{
    if (!m_db) {
        if (error) *error = QStringLiteral("Block store is not open.");
        return false;
    }
    const auto fail = [&] {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    };
    if (sqlite3_exec(m_db,
            "CREATE TEMP TABLE IF NOT EXISTS keep_block_docs(sha BLOB PRIMARY KEY);"
            "BEGIN IMMEDIATE;"
            "DELETE FROM keep_block_docs;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        return false;
    }
    sqlite3_stmt *insert = nullptr;
    if (sqlite3_prepare_v2(m_db, "INSERT OR IGNORE INTO keep_block_docs(sha) VALUES (?1)",
                           -1, &insert, nullptr) != SQLITE_OK) {
        return fail();
    }
    for (const QByteArray &sha : keep) {
        sqlite3_bind_blob(insert, 1, sha.constData(), int(sha.size()), SQLITE_TRANSIENT);
        if (sqlite3_step(insert) != SQLITE_DONE) {
            sqlite3_finalize(insert);
            return fail();
        }
        sqlite3_reset(insert);
        sqlite3_clear_bindings(insert);
    }
    sqlite3_finalize(insert);
    const int beforeChanges = sqlite3_total_changes(m_db);
    if (sqlite3_exec(m_db,
            "DELETE FROM blocks WHERE doc_sha NOT IN (SELECT sha FROM keep_block_docs);",
            nullptr, nullptr, nullptr) != SQLITE_OK) {
        return fail();
    }
    const int deleted = sqlite3_total_changes(m_db) - beforeChanges;
    if (sqlite3_exec(m_db,
            "DELETE FROM documents WHERE doc_sha NOT IN (SELECT sha FROM keep_block_docs);",
            nullptr, nullptr, nullptr) != SQLITE_OK) {
        return fail();
    }
    if (sqlite3_exec(m_db, "COMMIT; DELETE FROM keep_block_docs;", nullptr, nullptr, nullptr)
        != SQLITE_OK) {
        return fail();
    }
    if (removed) *removed = deleted;
    return true;
}

int SourceBlockStore::pruneSuperseded(const QSet<QByteArray> &referenced, QString *error)
{
    if (!m_db) return -1;
    const auto fail = [&] {
        if (error) *error = QString::fromUtf8(sqlite3_errmsg(m_db));
        sqlite3_exec(m_db, "ROLLBACK", nullptr, nullptr, nullptr);
        return -1;
    };
    // One transaction: the keep-set and the delete see the same versions.
    if (sqlite3_exec(m_db,
            "CREATE TEMP TABLE IF NOT EXISTS keep_blocks(id BLOB PRIMARY KEY);"
            "BEGIN IMMEDIATE; DELETE FROM keep_blocks;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return fail();
    }
    sqlite3_stmt *insert = nullptr;
    sqlite3_prepare_v2(m_db, "INSERT OR IGNORE INTO keep_blocks(id) VALUES (?1)", -1, &insert, nullptr);
    if (!insert) return fail();
    for (const QByteArray &id : referenced) {
        sqlite3_bind_blob(insert, 1, id.constData(), int(id.size()), SQLITE_STATIC);
        sqlite3_step(insert);
        sqlite3_reset(insert);
    }
    sqlite3_finalize(insert);
    if (sqlite3_exec(m_db,
            "DELETE FROM blocks WHERE block_id NOT IN (SELECT id FROM keep_blocks)"
            " AND NOT EXISTS (SELECT 1 FROM documents d WHERE d.doc_sha = blocks.doc_sha"
            " AND ((blocks.recipe = 'text' AND blocks.recipe_version = d.text_recipe_version)"
            " OR (blocks.recipe = 'visual' AND blocks.recipe_version = d.visual_recipe_version)))",
            nullptr, nullptr, nullptr) != SQLITE_OK) {
        return fail();
    }
    const int deleted = sqlite3_changes(m_db);
    if (sqlite3_exec(m_db, "COMMIT; DELETE FROM keep_blocks;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return fail();
    }
    return deleted;
}

void SourceBlockStore::compact(sqlite3 *db)
{
    if (!db) return;
    const auto pragmaInt = [db](const char *sql) {
        sqlite3_stmt *stmt = nullptr;
        sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
        qint64 value = 0;
        if (stmt && sqlite3_step(stmt) == SQLITE_ROW) value = sqlite3_column_int64(stmt, 0);
        if (stmt) sqlite3_finalize(stmt);
        return value;
    };
    const qint64 pages = pragmaInt("PRAGMA page_count");
    const qint64 free = pragmaInt("PRAGMA freelist_count");
    if (pages > 0 && free * 4 > pages) {
        sqlite3_exec(db, "VACUUM", nullptr, nullptr, nullptr);
    }
    sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE)", nullptr, nullptr, nullptr);
}

bool SourceBlockStore::blockById(const QByteArray &blockId, SourceBlock *block) const
{
    if (!m_db || !block) return false;
    const QByteArray sql = QByteArrayLiteral("SELECT ") + kSelectColumns
        + QByteArrayLiteral(" FROM blocks WHERE block_id=?1");
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(m_db, sql.constData(), -1, &stmt, nullptr);
    if (!stmt) return false;
    bindSha(stmt, 1, blockId);
    bool found = false;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        *block = readBlock(stmt);
        found = true;
    }
    sqlite3_finalize(stmt);
    return found;
}

QVector<SourceBlock> SourceBlockExtractor::extract(const QString &path,
                                                    const QByteArray &docSha,
                                                    const std::function<void(int, int)> &progress,
                                                    QString *error)
{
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
        QVector<SourceBlock> all;
        for (int page = 0; page < pages; ++page) {
            if (QThread::currentThread()->isInterruptionRequested()) {
                all.clear();
                break;
            }
            if (progress) progress(page, pages);
            const QString text = document.getAllText(page).text();
            QVector<SourceBlock> blocks = pdfPageBlocks(pdf, doc, page, text,
                                                        document.pagePointSize(page), docSha);
            all += blocks;
        }
        if (doc) {
            QMutexLocker lock(&Pdfium::mutex());
            pdf->CloseDocument(doc);
        }
        if (progress) progress(pages, pages);
        return all;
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

QString SourceBlockExtractor::sourceContent(const QString &path, bool *plain)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (plain) *plain = false;
    if (suffix == QLatin1String("epub")) {
        // Read the archive once; per-chapter reads used to re-open and
        // re-read the whole file for every entry (O(entries x size)).
        QFile archive(path);
        if (!archive.open(QIODevice::ReadOnly)) return QString();
        const QByteArray data = archive.readAll();
        QString html;
        for (const QString &entry : epubEntries(data)) {
            html += readEpubEntry(data, entry);
        }
        return html;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QString();
    }
    QString text = QString::fromUtf8(file.readAll());
    if (suffix == QLatin1String("html") || suffix == QLatin1String("htm")) {
        return text;
    }
    // Plain text (txt, md, anything else): CRLF normalised so offsets are
    // the same in the view, the blocks and every anchor.
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    if (plain) *plain = true;
    return text;
}

class SourceBlockIndex::Worker : public QObject
{
public:
    Worker(SourceBlockIndex *owner, const QString &dbPath)
        : m_owner(owner), m_store(dbPath)
    {
    }

    void open()
    {
        QString error;
        if (!m_store.open(&error)) {
            m_openError = error;
        }
    }

    void request(const QString &path, const QByteArray &docSha)
    {
        if (m_stop) return;
        if (!m_openError.isEmpty()) {
            fail(path, m_openError);
            return;
        }
        if (m_store.isCurrent(docSha)) {
            emitReady(path, docSha, m_store.activeAll(docSha));
            return;
        }
        // New document or a recipe bump: parse once, keep old blocks.
        QString error;
        const auto progress = [this, path](int page, int pages) {
            QMetaObject::invokeMethod(m_owner, [owner = m_owner, path, page, pages] {
                emit owner->progress(path, page, pages);
            }, Qt::QueuedConnection);
        };
        const QVector<SourceBlock> blocks = SourceBlockExtractor::extract(path, docSha, progress, &error);
        if (blocks.isEmpty()) {
            fail(path, error.isEmpty() ? QObject::tr("No reflowable text found.") : error);
            return;
        }
        if (!m_store.ingestAll(docSha, blocks,
                               {{QStringLiteral("text"), SourceBlockRules::kTextRecipeVersion},
                                {QStringLiteral("visual"), SourceBlockRules::kVisualRecipeVersion}},
                               &error)) {
            fail(path, error);
            return;
        }
        emitReady(path, docSha, m_store.activeAll(docSha));
    }

    void prune(const QSet<QByteArray> &referenced)
    {
        if (m_stop || !m_openError.isEmpty()) return;
        QElapsedTimer timer;
        timer.start();
        QString error;
        const int deleted = m_store.pruneSuperseded(referenced, &error);
        if (deleted > 0) SourceBlockStore::compact(m_store.handle());
        if (deleted < 0) {
            qWarning("source blocks: prune failed: %s", qPrintable(error));
        } else if (deleted > 0) {
            qInfo("source blocks: pruned %d superseded blocks in %lld ms", deleted,
                  static_cast<long long>(timer.elapsed()));
        }
    }

    void pruneOrphanedContent(const QVector<QString> &liveSourcePaths,
                              const QVector<QByteArray> &keepDocs,
                              const QString &markDatabasePath)
    {
        if (m_stop || !m_openError.isEmpty()) return;
        QSet<QByteArray> keep;
        keep.reserve(liveSourcePaths.size() + keepDocs.size());
        for (const QByteArray &sha : keepDocs) {
            if (sha.size() == 32) keep.insert(sha);
        }
        for (const QString &path : liveSourcePaths) {
            if (m_stop) return;
            if (path.isEmpty() || !QFileInfo::exists(path)) continue;
            const QByteArray sha = AnchorResolver::cachedFileSha256(path);
            if (sha.size() == 32) keep.insert(sha);
        }
        QString error;
        int removedBlocks = 0;
        if (!m_store.pruneDocumentsExcept(keep, &removedBlocks, &error)) {
            qWarning("source blocks: orphan prune failed: %s", qPrintable(error));
        } else if (removedBlocks > 0) {
            SourceBlockStore::compact(m_store.handle());
            qInfo("source blocks: pruned %d orphan blocks", removedBlocks);
        }
        SourceMarkStore marks(markDatabasePath);
        if (!markDatabasePath.isEmpty() && marks.open(&error)) {
            int removedMarks = 0;
            if (!marks.pruneDocumentsExcept(keep, &removedMarks, &error)) {
                qWarning("source marks: orphan prune failed: %s", qPrintable(error));
            } else if (removedMarks > 0) {
                qInfo("source marks: pruned %d orphan marks", removedMarks);
            }
        }
    }

    void assignBlocks(QVector<BlockAssignment> assignments)
    {
        if (m_stop || !m_openError.isEmpty()) return;
        QVector<BlockAssignment> assigned;
        for (BlockAssignment &a : assignments) {
            if (m_store.assign(a)) assigned.append(a);
        }
        if (assigned.isEmpty()) return;
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, assigned] {
            emit owner->blocksAssigned(assigned);
        }, Qt::QueuedConnection);
    }

    std::atomic<bool> m_stop{false};

private:
    void emitReady(const QString &path, const QByteArray &docSha,
                   const QVector<SourceBlock> &blocks)
    {
        QMetaObject::invokeMethod(m_owner,
            [owner = m_owner, path, docSha, blocks] {
                emit owner->blocksReady(path, docSha, blocks);
            }, Qt::QueuedConnection);
    }

    void fail(const QString &path, const QString &error)
    {
        QMetaObject::invokeMethod(m_owner, [owner = m_owner, path, error] {
            emit owner->failed(path, error);
        }, Qt::QueuedConnection);
    }

    SourceBlockIndex *m_owner = nullptr;
    SourceBlockStore m_store;
    QString m_openError;
};

SourceBlockIndex::SourceBlockIndex(const QString &databasePath, QObject *parent)
    : QObject(parent)
    , m_thread(new QThread(this))
    , m_worker(new Worker(this, databasePath))
{
    m_worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread->setObjectName(QStringLiteral("source-blocks"));
    m_thread->start(QThread::LowPriority);
    QMetaObject::invokeMethod(m_worker, [worker = m_worker] { worker->open(); },
                              Qt::BlockingQueuedConnection);
}

SourceBlockIndex::~SourceBlockIndex()
{
    m_worker->m_stop = true;
    m_thread->requestInterruption();
    m_thread->quit();
    if (!m_thread->wait(10000)) {
        m_thread->terminate();
        m_thread->wait(2000);
    }
}

void SourceBlockIndex::request(const QString &path, const QByteArray &docSha)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, path, docSha] {
        worker->request(path, docSha);
    }, Qt::QueuedConnection);
}

void SourceBlockIndex::prune(const QSet<QByteArray> &referencedBlockIds)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, referencedBlockIds] {
        worker->prune(referencedBlockIds);
    }, Qt::QueuedConnection);
}

void SourceBlockIndex::pruneOrphanedContent(const QVector<QString> &liveSourcePaths,
                                            const QVector<QByteArray> &keepDocs,
                                            const QString &markDatabasePath)
{
    QMetaObject::invokeMethod(m_worker,
        [worker = m_worker, liveSourcePaths, keepDocs, markDatabasePath] {
            worker->pruneOrphanedContent(liveSourcePaths, keepDocs, markDatabasePath);
        }, Qt::QueuedConnection);
}

void SourceBlockIndex::assignBlocks(const QVector<BlockAssignment> &assignments)
{
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, assignments] {
        worker->assignBlocks(assignments);
    }, Qt::QueuedConnection);
}

void SourceBlockIndex::flush()
{
    QMetaObject::invokeMethod(m_worker, [] {}, Qt::BlockingQueuedConnection);
}