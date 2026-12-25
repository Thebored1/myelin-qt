#include "latexrender.h"

#include <QPainter>
#include <QRegularExpression>
#include <QResource>

#include <exception>
#include <memory>
#include <mutex>
#include <string>

// MicroTeX (third_party/microtex). Only this file sees its types. The
// internal headers (Formula/Parser/RenderBuilder) are used instead of
// MicroTeX::parse so the top-level parse is strict: an unknown command is
// an error here, not red "\foo" text in the picture.
#include "core/formula.h"
#include "core/parser.h"
#include "graphic_qt.h"
#include "microtex.h"
#include "render/builder.h"

// The font resource lives in the myelin-microtex static library; Qt's CMake
// links its initialiser into every executable automatically. This explicit
// registration is only a fallback for builds where that did not happen.
static void registerFontResource()
{
    Q_INIT_RESOURCE(microtex_fonts);
}

namespace {

constexpr auto kFontResource = ":/microtex/XITSMath-Regular.clm2";
constexpr int kMaxLatexChars = 8000;

// MicroTeX keeps global state (macro tables, font context, environment), so
// every call into it is serialised. A typical formula renders in well under
// a millisecond, so contention is negligible.
std::mutex g_mutex;
std::once_flag g_once;
bool g_ok = false;
std::string g_mathFont;
QByteArray g_fontCopy; // only used if the resource were ever stored compressed

void initOnce()
{
    std::call_once(g_once, [] {
        try {
            QResource res(QString::fromLatin1(kFontResource));
            if (!res.isValid()) {
                registerFontResource();
                res.setFileName(QString::fromLatin1(kFontResource));
            }
            if (!res.isValid() || res.size() <= 0) return;
            const uchar *data = res.data();
            size_t len = size_t(res.size());
            if (res.compressionAlgorithm() != QResource::NoCompression) {
                g_fontCopy = res.uncompressedData();
                data = reinterpret_cast<const uchar *>(g_fontCopy.constData());
                len = size_t(g_fontCopy.size());
            }
            // The clm reader copies what it needs (~5 ms for XITS Math).
            // Note: MicroTeX::init sets LC_NUMERIC to "C" (its decimal
            // parsing uses strtod).
            const microtex::FontSrcData src(len, data);
            const microtex::FontMeta meta = microtex::MicroTeX::init(src);
            g_mathFont = meta.name;
            // The Qt factory is only used for characters the math font does
            // not cover (drawn with a system serif face as a fallback).
            microtex::PlatformFactory::registerFactory(
                "qt", std::make_unique<microtex::PlatformFactory_qt>());
            microtex::PlatformFactory::activate("qt");
            g_ok = microtex::MicroTeX::isInited() && !g_mathFont.empty();
        } catch (...) {
            g_ok = false;
        }
    });
}

// Graphics context that notices MicroTeX's error colour: whatever it could
// not render but did not report (lenient corners of the parser, glyphs
// missing from the font) is drawn in pure red. The formula itself is drawn
// in black and recoloured afterwards, and colour commands are stripped, so
// red can only mean "could not render".
class CheckedGraphics : public microtex::Graphics2D_qt {
public:
    using Graphics2D_qt::Graphics2D_qt;
    bool sawError = false;
    void setColor(microtex::color c) override
    {
        if (c == microtex::red) sawError = true;
        Graphics2D_qt::setColor(c);
    }
};

// ---- Compatibility rewrites (formula-OCR output -> MicroTeX) --------------
//
// MicroTeX already understands the spaced token style (`\frac { 1 } { 2 }`,
// `\mathrm { T h u s }`), \operatorname, \mathtt, \binom, ^\circ,
// aligned/array/cases/matrix environments, \bf/\rm/\it switches. Rewrites:
//   * `$..$`, `$$..$$`, `\(..\)`, `\[..\]` wrappers are removed (`$$`/`\[`
//     select display style);
//   * renamed commands (see kRenames): \textsc -> \mathrm (no small caps in
//     the math font), \boldsymbol/\bm/\pmb -> \mathbfit (MicroTeX's
//     \boldsymbol is upright \mathbf; LaTeX's is bold italic), \cal ->
//     \mathcal (MicroTeX's \cal drops its argument), \hbox -> \mbox, \textup/\textnormal ->
//     \textrm, \Box -> \square, \hbar/\S/\P/\textdegree/
//     \textperiodcentered -> the character, \mathstrut -> \vphantom{(},
//     \mkern -> \kern, \space/\enspace -> spaces, \ensuremath dropped;
//   * dcases -> cases, subarray -> array;
//   * \operatorname*{x} -> \mathop{\mathrm{x}}\limits;
//   * starred environments (align*, gather*, equation*, ...) -> unstarred;
//     alignat/alignedat{n} -> aligned (MicroTeX insists on exact column
//     counts, OCR output rarely has them);
//   * \tag{..}, \tag*{..}, \label{..}, \nonumber, \notag are dropped;
//   * \color{c}, \textcolor{c}{..}, \colorbox{c}{..} lose the colour (ink
//     is the caller's);
//   * macro definitions (\def, \newcommand, ...) are refused: MicroTeX
//     would keep them globally, making output depend on earlier inputs;
//   * unbalanced braces are refused (MicroTeX would silently drop the
//     incomplete argument).

// Index just past the balanced {...} group starting at `pos` (after
// whitespace), or -1.
int groupEnd(const QString &s, int pos)
{
    while (pos < s.size() && s.at(pos).isSpace()) ++pos;
    if (pos >= s.size() || s.at(pos) != QLatin1Char('{')) return -1;
    int depth = 0;
    for (int i = pos; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c == QLatin1Char('\\')) {
            ++i;
            continue;
        }
        if (c == QLatin1Char('{')) ++depth;
        else if (c == QLatin1Char('}') && --depth == 0) return i + 1;
    }
    return -1;
}

// Removes every match of `re` together with the {...} group that follows it.
void dropCommandWithGroup(QString &s, const QRegularExpression &re)
{
    int from = 0;
    while (true) {
        const QRegularExpressionMatch m = re.match(s, from);
        if (!m.hasMatch()) return;
        const int end = groupEnd(s, m.capturedEnd());
        if (end < 0) {
            from = m.capturedEnd();
            continue;
        }
        s.remove(m.capturedStart(), end - m.capturedStart());
        from = m.capturedStart();
    }
}

// Replaces every match of `re` with fn(match), left to right.
template <typename Fn>
void replaceEach(QString &s, const QRegularExpression &re, Fn fn)
{
    QRegularExpressionMatchIterator it = re.globalMatch(s);
    if (!it.hasNext()) return;
    QString out;
    out.reserve(s.size());
    int last = 0;
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        out += QStringView(s).mid(last, m.capturedStart() - last);
        out += fn(m);
        last = m.capturedEnd();
    }
    out += QStringView(s).mid(last);
    s = out;
}

struct Rename { const char *from, *to; };
// Simple command renames, applied in one pass.
constexpr Rename kRenames[] = {
    {"textsc", "\\mathrm"},         {"boldsymbol", "\\mathbfit"},
    {"bm", "\\mathbfit"},           {"pmb", "\\mathbfit"},
    {"cal", "\\mathcal"},
    {"hbox", "\\mbox"},             {"textup", "\\textrm"},
    {"textnormal", "\\textrm"},     {"Box", "\\square"},
    {"hbar", "\u210F"},             {"S", "\u00A7"},
    {"P", "\u00B6"},                {"textdegree", "{}^{\\circ}"},
    {"textperiodcentered", "\\cdot"}, {"mathstrut", "\\vphantom{(}"},
    {"mkern", "\\kern"},            {"space", "\\ "},
    {"enspace", "\\hspace{0.5em}"}, {"ensuremath", ""},
};

void renameCommands(QString &s)
{
    static const QRegularExpression re([] {
        QStringList names;
        for (const Rename &r : kRenames) names.append(QLatin1String(r.from));
        return QStringLiteral("\\\\(%1)(?![A-Za-z])").arg(names.join(QLatin1Char('|')));
    }());
    if (!s.contains(QLatin1Char('\\'))) return;
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(s);
    if (!it.hasNext()) return;
    out.reserve(s.size() + 16);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        // Skip an escaped backslash ("\\S" is a line break followed by S).
        int bs = 0;
        for (int i = m.capturedStart() - 1; i >= 0 && s.at(i) == QLatin1Char('\\'); --i) ++bs;
        if (bs % 2) continue;
        out += QStringView(s).mid(last, m.capturedStart() - last);
        const QString name = m.captured(1);
        for (const Rename &r : kRenames) {
            if (name == QLatin1String(r.from)) {
                out += QString::fromUtf8(r.to);
                break;
            }
        }
        last = m.capturedEnd();
    }
    out += QStringView(s).mid(last);
    s = out;
}

QString rewrite(QString s, bool *display)
{
    s = s.trimmed();
    struct Wrap { const char *open, *close; bool display; };
    for (const Wrap &w : {Wrap{"$$", "$$", true}, Wrap{"\\[", "\\]", true},
                          Wrap{"\\(", "\\)", false}, Wrap{"$", "$", false}}) {
        const QLatin1String o(w.open), c(w.close);
        if (s.size() >= o.size() + c.size() && s.startsWith(o) && s.endsWith(c)) {
            s = s.mid(o.size(), s.size() - o.size() - c.size()).trimmed();
            if (w.display) *display = true;
            break;
        }
    }

    static const QRegularExpression envRename(QStringLiteral(
        "\\\\(begin|end)\\s*\\{\\s*(?:d(cases)|sub(array))\\s*\\}"));
    static const QRegularExpression opStar(QStringLiteral("\\\\operatorname\\s*\\*"));
    static const QRegularExpression starEnv(QStringLiteral(
        "\\\\(begin|end)\\s*\\{\\s*(align|gather|equation|multline|flalign|eqnarray|alignat)"
        "\\s*\\*\\s*\\}"));
    static const QRegularExpression alignat(QStringLiteral(
        "\\\\begin\\s*\\{\\s*(?:alignat|alignedat)\\s*\\}\\s*\\{[^{}]*\\}"));
    static const QRegularExpression alignatEnd(QStringLiteral(
        "\\\\end\\s*\\{\\s*(?:alignat|alignedat)\\s*\\}"));
    static const QRegularExpression tagLabel(
        QStringLiteral("\\\\(?:tag\\s*\\*?|label)(?![A-Za-z])"));
    static const QRegularExpression noNumber(
        QStringLiteral("\\\\(?:nonumber|notag)(?![A-Za-z])"));
    static const QRegularExpression colorCmd(
        QStringLiteral("\\\\(?:color|textcolor|colorbox)(?![A-Za-z])"));

    renameCommands(s);
    replaceEach(s, envRename, [](const QRegularExpressionMatch &m) {
        return QLatin1Char('\\') + m.captured(1) + QLatin1Char('{') + m.captured(2)
            + m.captured(3) + QLatin1Char('}');
    });
    replaceEach(s, starEnv, [](const QRegularExpressionMatch &m) {
        return QLatin1Char('\\') + m.captured(1) + QLatin1Char('{') + m.captured(2)
            + QLatin1Char('}');
    });
    s.replace(alignat, QStringLiteral("\\begin{aligned}"));
    s.replace(alignatEnd, QStringLiteral("\\end{aligned}"));
    s.replace(noNumber, QString());
    dropCommandWithGroup(s, tagLabel);
    // \textcolor{c}{x}: dropping "\textcolor{c}" leaves the group {x}.
    dropCommandWithGroup(s, colorCmd);
    // \operatorname*{x} -> \mathop{\mathrm{x}}\limits
    for (int from = 0;;) {
        const QRegularExpressionMatch m = opStar.match(s, from);
        if (!m.hasMatch()) break;
        const int end = groupEnd(s, m.capturedEnd());
        if (end < 0) {
            s.replace(m.capturedStart(), m.capturedLength(), QStringLiteral("\\operatorname"));
            from = m.capturedStart() + 1;
            continue;
        }
        const QString arg = s.mid(m.capturedEnd(), end - m.capturedEnd()).trimmed();
        const QString repl = QStringLiteral("\\mathop{\\mathrm") + arg + QStringLiteral("}\\limits ");
        s.replace(m.capturedStart(), end - m.capturedStart(), repl);
        from = m.capturedStart() + repl.size();
    }
    return s.trimmed();
}

// Unbalanced braces make MicroTeX silently drop arguments (`\frac{1}{`
// renders as "1"); report them instead.
bool bracesBalanced(const QString &s)
{
    int depth = 0;
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (c == QLatin1Char('\\')) {
            ++i;
            continue;
        }
        if (c == QLatin1Char('{')) ++depth;
        else if (c == QLatin1Char('}') && --depth < 0) return false;
    }
    return depth == 0;
}

bool definesMacros(const QString &s)
{
    static const QRegularExpression re(QStringLiteral(
        "\\\\(?:def|edef|gdef|xdef|let|newcommand|renewcommand|providecommand|"
        "newenvironment|renewenvironment|DeclareMathOperator|addfont|usepackage|"
        "makeatletter|catcode)(?![A-Za-z])"));
    return re.match(s).hasMatch();
}

// Bounding box of all pixels with any alpha.
QRect inkBounds(const QImage &img)
{
    const int w = img.width(), h = img.height();
    int top = -1, bottom = -1, left = w, right = -1;
    for (int y = 0; y < h; ++y) {
        const QRgb *row = reinterpret_cast<const QRgb *>(img.constScanLine(y));
        int x0 = -1, x1 = -1;
        for (int x = 0; x < w; ++x) {
            if (row[x] >> 24) {
                x0 = x;
                break;
            }
        }
        if (x0 < 0) continue;
        for (int x = w - 1; x >= x0; --x) {
            if (row[x] >> 24) {
                x1 = x;
                break;
            }
        }
        if (top < 0) top = y;
        bottom = y;
        left = qMin(left, x0);
        right = qMax(right, x1);
    }
    if (top < 0) return {};
    return QRect(QPoint(left, top), QPoint(right, bottom));
}

} // namespace

namespace LatexRender {

bool available()
{
    initOnce();
    return g_ok;
}

QString normalize(const QString &latex)
{
    bool display = false;
    return rewrite(latex, &display);
}

Result render(const QString &latex, qreal pixelSize, const QColor &ink, const QColor &paper,
              bool display)
{
    Result out;
    if (!available()) {
        out.error = QStringLiteral("LaTeX renderer unavailable (math font failed to load)");
        return out;
    }
    if (!(pixelSize >= 1) || pixelSize > 1000) {
        out.error = QStringLiteral("invalid text size");
        return out;
    }
    if (latex.size() > kMaxLatexChars) {
        out.error = QStringLiteral("formula too long");
        return out;
    }
    const QString tex = rewrite(latex, &display);
    if (tex.isEmpty()) {
        out.error = QStringLiteral("empty formula");
        return out;
    }
    if (!bracesBalanced(tex)) {
        out.error = QStringLiteral("unbalanced braces");
        return out;
    }
    if (definesMacros(tex)) {
        out.error = QStringLiteral("macro definitions are not supported");
        return out;
    }
    const std::string utf8 = tex.toStdString();

    QImage canvas;
    int margin = 0;
    float baselineInCanvas = 0;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        try {
            // Strict top-level parse (lenient MicroTeX::parse would draw
            // unknown commands as red text instead of failing).
            microtex::Formula strictHolder;
            const microtex::Parser strict(false, std::string(), &strictHolder);
            microtex::Formula formula(strict, utf8);
            std::unique_ptr<microtex::Render> r(
                microtex::RenderBuilder()
                    .setStyle(display ? microtex::TexStyle::display : microtex::TexStyle::text)
                    .setTextSize(float(pixelSize))
                    .setMathFontName(g_mathFont)
                    .setMainFontName(std::string())
                    .setForeground(microtex::black)
                    .build(formula));
            if (!r) {
                out.error = QStringLiteral("LaTeX layout failed");
                return out;
            }
            const int w = r->getWidth();
            const int h = r->getHeight();
            // Ink may leave the layout box (italic overhang, \smash, \rlap,
            // big operators): draw with a generous margin, crop to the ink.
            margin = int(pixelSize) + 2;
            const int cw = qMax(w, 1) + 2 * margin;
            const int ch = qMax(h, 1) + 2 * margin;
            if (qint64(cw) * ch > 64ll * 1024 * 1024) {
                out.error = QStringLiteral("formula too large");
                return out;
            }
            canvas = QImage(cw, ch, QImage::Format_ARGB32_Premultiplied);
            canvas.fill(Qt::transparent);
            QPainter p(&canvas);
            p.setRenderHint(QPainter::Antialiasing, true);
            CheckedGraphics g2(&p);
            r->draw(g2, margin, margin);
            p.end();
            if (g2.sawError) {
                out.error = QStringLiteral("unsupported command or symbol");
                return out;
            }
            baselineInCanvas = float(margin) + r->getBaseline() * float(h);
        } catch (const std::exception &e) {
            out.error = QString::fromUtf8(e.what()).trimmed();
            if (out.error.isEmpty()) out.error = QStringLiteral("LaTeX error");
            return out;
        } catch (...) {
            out.error = QStringLiteral("LaTeX error");
            return out;
        }
    }

    const QRect ink0 = inkBounds(canvas);
    if (ink0.isEmpty()) {
        out.error = QStringLiteral("formula has no visible content");
        return out;
    }
    const QRect crop = ink0.adjusted(-1, -1, 1, 1).intersected(canvas.rect());
    QImage img = canvas.copy(crop);
    // Drawn in opaque black; give it the caller's ink, then the paper.
    if (ink != QColor(Qt::black)) {
        QPainter p(&img);
        p.setCompositionMode(QPainter::CompositionMode_SourceIn);
        p.fillRect(img.rect(), ink);
    }
    if (paper.alpha() > 0) {
        QImage bg(img.size(), QImage::Format_ARGB32_Premultiplied);
        bg.fill(paper);
        QPainter p(&bg);
        p.drawImage(0, 0, img);
        p.end();
        img = std::move(bg);
    }
    img.setDevicePixelRatio(1);
    out.image = std::move(img);
    out.baseline = qreal(baselineInCanvas) - crop.top();
    return out;
}

} // namespace LatexRender
