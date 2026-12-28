#include "formulaengine.h"

#include "onnxlib.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <numeric>

#include <cstring>

namespace {

// Bump when detection post-processing, cropping or decoding changes.
constexpr int kPipelineVersion = 9; // 3: two-up scans searched page by page, disagreements settled by vote
                                 // 4: wider letter gap when cutting, lone scripts undone
                                 // 5: spreads on upright sheets are recognised as two pages
                                 // 6: displayed formulas outside formula blocks are read too
                                 // 7: a lone letter's case is told by its line
                                 // 8: closing punctuation is no disagreement
constexpr float kDetectThreshold = 0.3f;
// Half the cores, at most 4: inference threads sleep when idle (no spinning).
int threadCount()
{
    return std::clamp(QThread::idealThreadCount() / 2, 1, 4);
}

} // namespace

// Resources live in the static library (Q_INIT_RESOURCE must be at file scope).
static void ensureResources()
{
    Q_INIT_RESOURCE(publish);
}

// ---------------------------------------------------------------- records

bool FormulaRecord::agreed() const
{
    return FormulaLatex::agree(latexA, latexB);
}

QString FormulaRecord::best() const
{
    if (latexB.isEmpty() || latexA == latexB) return latexA;
    if (latexA.isEmpty()) return latexB;
    // One that is not even LaTeX loses, then the one fewer readings of the
    // altered views gave, then one with a symbol that is a known misreading,
    // then the less confident one. How closely a rendering matches
    // the scan is no guide: typefaces differ more than right and wrong do.
    if ((matchA < 0) != (matchB < 0)) return matchA < 0 ? latexB : latexA;
    if (votesA != votesB) return votesA > votesB ? latexA : latexB;
    const int doubtsA = FormulaLatex::doubts(latexA);
    const int doubtsB = FormulaLatex::doubts(latexB);
    if (doubtsA != doubtsB) return doubtsA > doubtsB ? latexB : latexA;
    return probB > probA ? latexB : latexA;
}

double FormulaRecord::bestMatch() const
{
    return best() == latexA ? matchA : matchB;
}

// ---------------------------------------------------------------- LaTeX

namespace FormulaLatex {

namespace {

QStringList tokenize(const QString &s)
{
    QStringList out;
    for (int i = 0; i < s.size();) {
        const QChar c = s.at(i);
        if (c.isSpace()) { ++i; continue; }
        if (c == QLatin1Char('\\') && i + 1 < s.size()) {
            int j = i + 1;
            if (s.at(j).isLetter()) {
                while (j < s.size() && s.at(j).isLetter()) ++j;
            } else {
                ++j;
            }
            out << s.mid(i, j - i);
            i = j;
            continue;
        }
        out << QString(c);
        ++i;
    }
    return out;
}

// Index just past the brace group starting at `i` (tokens[i] == "{").
int groupEnd(const QStringList &t, int i)
{
    int depth = 0;
    for (int k = i; k < t.size(); ++k) {
        if (t.at(k) == QLatin1String("{")) ++depth;
        else if (t.at(k) == QLatin1String("}") && --depth == 0) return k + 1;
    }
    return t.size();
}

const QHash<QString, QString> &synonyms()
{
    static const QHash<QString, QString> map = {
        {QStringLiteral("\\rightarrow"), QStringLiteral("\\to")},
        {QStringLiteral("\\longrightarrow"), QStringLiteral("\\to")},
        {QStringLiteral("\\leqslant"), QStringLiteral("\\leq")},
        {QStringLiteral("\\le"), QStringLiteral("\\leq")},
        {QStringLiteral("\\geqslant"), QStringLiteral("\\geq")},
        {QStringLiteral("\\ge"), QStringLiteral("\\geq")},
        {QStringLiteral("\\varepsilon"), QStringLiteral("\\epsilon")},
        {QStringLiteral("\\neq"), QStringLiteral("\\ne")},
        {QStringLiteral("\\cdotp"), QStringLiteral("\\cdot")},
        {QStringLiteral("\\ldots"), QStringLiteral("\\dots")},
        {QStringLiteral("\\cdots"), QStringLiteral("\\dots")},
        {QStringLiteral("\\vert"), QStringLiteral("|")},
        {QStringLiteral("\\mid"), QStringLiteral("|")},
        {QStringLiteral("\\lbrace"), QStringLiteral("\\{")},
        {QStringLiteral("\\rbrace"), QStringLiteral("\\}")},
        {QStringLiteral("\\lbrack"), QStringLiteral("[")},
        {QStringLiteral("\\rbrack"), QStringLiteral("]")},
        {QStringLiteral("\\textbf"), QStringLiteral("\\mathbf")},
        {QStringLiteral("\\boldsymbol"), QStringLiteral("\\mathbf")},
        {QStringLiteral("\\bm"), QStringLiteral("\\mathbf")},
        {QStringLiteral("\\pmb"), QStringLiteral("\\mathbf")},
        {QStringLiteral("\\dfrac"), QStringLiteral("\\frac")},
        {QStringLiteral("\\tfrac"), QStringLiteral("\\frac")},
        {QStringLiteral("\\prime"), QStringLiteral("'")},
        {QStringLiteral("\\sum"), QStringLiteral("\\Sigma")},
        {QStringLiteral("\\prod"), QStringLiteral("\\Pi")},
        {QStringLiteral("\\varphi"), QStringLiteral("\\phi")},
        {QStringLiteral("\\overrightarrow"), QStringLiteral("\\vec")},
        {QStringLiteral("\\overline"), QStringLiteral("\\bar")},
        {QStringLiteral("\\longleftrightarrow"), QStringLiteral("\\leftrightarrow")},
        {QStringLiteral("\\Vert"), QStringLiteral("\\|")},
    };
    return map;
}

bool dropped(const QString &t)
{
    static const QSet<QString> set = {
        QStringLiteral("\\,"), QStringLiteral("\\;"), QStringLiteral("\\:"), QStringLiteral("\\!"),
        QStringLiteral("\\ "), QStringLiteral("~"), QStringLiteral("\\quad"),
        QStringLiteral("\\qquad"), QStringLiteral("\\hfill"), QStringLiteral("\\enspace"),
        QStringLiteral("\\thinspace"), QStringLiteral("\\left"), QStringLiteral("\\right"),
        QStringLiteral("\\big"), QStringLiteral("\\Big"), QStringLiteral("\\bigg"),
        QStringLiteral("\\Bigg"), QStringLiteral("\\bigl"), QStringLiteral("\\bigr"),
        QStringLiteral("\\Bigl"), QStringLiteral("\\Bigr"), QStringLiteral("\\displaystyle"),
        QStringLiteral("\\textstyle"), QStringLiteral("\\scriptstyle"), QStringLiteral("&"),
        QStringLiteral("\\\\"), QStringLiteral("\\nonumber"), QStringLiteral("\\notag"),
        QStringLiteral("\\/"),
    };
    return set.contains(t);
}

// Family switches: upright/italic/typewriter/sans are style, not symbols.
bool familyCommand(const QString &t)
{
    static const QSet<QString> set = {
        QStringLiteral("\\mathrm"), QStringLiteral("\\operatorname"), QStringLiteral("\\textrm"),
        QStringLiteral("\\text"), QStringLiteral("\\mathit"), QStringLiteral("\\textit"),
        QStringLiteral("\\mathtt"), QStringLiteral("\\texttt"), QStringLiteral("\\mathsf"),
        QStringLiteral("\\textsf"), QStringLiteral("\\textsc"), QStringLiteral("\\mathnormal"),
        QStringLiteral("\\textup"), QStringLiteral("\\mbox"),
    };
    return set.contains(t);
}

bool familySwitch(const QString &t)
{
    return t == QLatin1String("\\rm") || t == QLatin1String("\\it") || t == QLatin1String("\\tt")
        || t == QLatin1String("\\sf") || t == QLatin1String("\\sc") || t == QLatin1String("\\up");
}

// \sin etc. read the same as the letters s i n set upright.
bool functionName(const QString &t)
{
    static const QSet<QString> set = {
        QStringLiteral("\\sin"), QStringLiteral("\\cos"), QStringLiteral("\\tan"),
        QStringLiteral("\\cot"), QStringLiteral("\\sec"), QStringLiteral("\\csc"),
        QStringLiteral("\\sinh"), QStringLiteral("\\cosh"), QStringLiteral("\\tanh"),
        QStringLiteral("\\arcsin"), QStringLiteral("\\arccos"), QStringLiteral("\\arctan"),
        QStringLiteral("\\log"), QStringLiteral("\\ln"), QStringLiteral("\\exp"),
        QStringLiteral("\\lim"), QStringLiteral("\\max"), QStringLiteral("\\min"),
        QStringLiteral("\\det"), QStringLiteral("\\deg"), QStringLiteral("\\coth"),
        QStringLiteral("\\sup"), QStringLiteral("\\inf"), QStringLiteral("\\gcd"),
        QStringLiteral("\\mod"), QStringLiteral("\\arg"), QStringLiteral("\\dim"),
    };
    return set.contains(t);
}

int argumentCount(const QString &t)
{
    static const QHash<QString, int> counts = {
        {QStringLiteral("^"), 1}, {QStringLiteral("_"), 1},
        {QStringLiteral("\\frac"), 2}, {QStringLiteral("\\binom"), 2},
        {QStringLiteral("\\overset"), 2}, {QStringLiteral("\\underset"), 2},
        {QStringLiteral("\\stackrel"), 2}, {QStringLiteral("\\sqrt"), 1},
        {QStringLiteral("\\mathbf"), 1}, {QStringLiteral("\\mathcal"), 1},
        {QStringLiteral("\\mathbb"), 1}, {QStringLiteral("\\mathfrak"), 1},
        {QStringLiteral("\\dot"), 1}, {QStringLiteral("\\ddot"), 1}, {QStringLiteral("\\hat"), 1},
        {QStringLiteral("\\bar"), 1}, {QStringLiteral("\\vec"), 1}, {QStringLiteral("\\tilde"), 1},
        {QStringLiteral("\\widehat"), 1}, {QStringLiteral("\\widetilde"), 1},
        {QStringLiteral("\\overline"), 1}, {QStringLiteral("\\underline"), 1},
        {QStringLiteral("\\overrightarrow"), 1},
    };
    return counts.value(t, 0);
}

// Normalised tokens of t[i..) up to the matching close brace (consumed).
QStringList stripRange(const QStringList &t, int &i, bool nested)
{
    QStringList out;
    while (i < t.size()) {
        const QString tok = t.at(i++);
        if (tok == QLatin1String("}")) {
            if (nested) return out;
            continue; // stray
        }
        if (tok == QLatin1String("{")) {
            out += stripRange(t, i, true); // bare group: content joins in
            continue;
        }
        out << tok;
        for (int args = argumentCount(tok); args > 0 && i < t.size(); --args) {
            QStringList arg;
            if (t.at(i) == QLatin1String("{")) {
                ++i;
                arg = stripRange(t, i, true);
            } else {
                arg << t.at(i++);
            }
            if (arg.size() == 1) {
                out << arg;
            } else {
                out << QStringLiteral("{") << arg << QStringLiteral("}");
            }
        }
    }
    return out;
}

QStringList stripGroups(const QStringList &tokens)
{
    int i = 0;
    return stripRange(tokens, i, false);
}

} // namespace

QString normalize(const QString &latex)
{
    QStringList t = tokenize(latex);
    QStringList out;
    out.reserve(t.size());
    for (int i = 0; i < t.size(); ++i) {
        QString tok = t.at(i);
        if (tok == QLatin1String("\\begin") || tok == QLatin1String("\\end")) {
            // \begin{env} and an array column spec {lcr} are layout; the
            // brackets a matrix environment draws are not.
            int k = i + 1;
            if (k < t.size() && t.at(k) == QLatin1String("{")) {
                const int end = groupEnd(t, k);
                const QString env = QStringList(t.mid(k + 1, end - k - 2)).join(QString());
                static const QHash<QString, QPair<QString, QString>> fences = {
                    {QStringLiteral("vmatrix"), {QStringLiteral("|"), QStringLiteral("|")}},
                    {QStringLiteral("Vmatrix"), {QStringLiteral("\\|"), QStringLiteral("\\|")}},
                    {QStringLiteral("pmatrix"), {QStringLiteral("("), QStringLiteral(")")}},
                    {QStringLiteral("bmatrix"), {QStringLiteral("["), QStringLiteral("]")}},
                };
                const auto fence = fences.constFind(env);
                if (fence != fences.constEnd()) {
                    out << (tok == QLatin1String("\\begin") ? fence->first : fence->second);
                }
                k = end;
            }
            if (tok == QLatin1String("\\begin") && k < t.size() && t.at(k) == QLatin1String("{")) {
                bool spec = true;
                const int end = groupEnd(t, k);
                for (int m = k + 1; m < end - 1; ++m) {
                    if (!QStringLiteral("lcr|").contains(t.at(m))) spec = false;
                }
                if (spec) k = end;
            }
            i = k - 1;
            continue;
        }
        if (tok == QLatin1String("\\hspace") || tok == QLatin1String("\\phantom")
            || tok == QLatin1String("\\vspace") || tok == QLatin1String("\\hphantom")
            || tok == QLatin1String("\\vphantom")) {
            int k = i + 1;
            if (k < t.size() && t.at(k) == QLatin1String("{")) k = groupEnd(t, k);
            i = k - 1;
            continue;
        }
        if (dropped(tok) || familyCommand(tok) || familySwitch(tok)) continue;
        if (tok == QLatin1String("\\bf")) tok = QStringLiteral("\\mathbf");
        tok = synonyms().value(tok, tok);
        if (functionName(tok)) {
            for (const QChar c : tok.mid(1)) out << QString(c);
            continue;
        }
        out << tok;
    }
    // A transpose is written \top or T; both print as a raised T.
    for (int i = 0; i < out.size(); ++i) {
        if (out.at(i) != QLatin1String("\\top")) continue;
        int k = i - 1;
        while (k >= 0 && out.at(k) == QLatin1String("{")) --k;
        if (k >= 0 && out.at(k) == QLatin1String("^")) out[i] = QStringLiteral("T");
    }
    // `{\mathbf x}` (from {\bf x}) is the same as \mathbf{x}.
    for (int i = 0; i + 1 < out.size(); ++i) {
        if (out.at(i) == QLatin1String("{") && out.at(i + 1) == QLatin1String("\\mathbf")) {
            out[i] = QStringLiteral("\\mathbf");
            out[i + 1] = QStringLiteral("{");
        }
    }
    // Braces only matter where they delimit an argument (of ^, _, \frac,
    // \mathbf, ...); bare grouping braces are dropped, and an argument
    // holding one token loses its braces ({ { x } } -> x, ^{\prime} -> ').
    out = stripGroups(out);
    for (int i = 0; i + 1 < out.size(); ++i) {
        if (out.at(i) == QLatin1String("^") && out.at(i + 1) == QLatin1String("'")) out.removeAt(i);
    }
    QString s;
    for (const QString &tok : out) {
        s += tok;
        if (tok.size() > 1 && tok.startsWith(QLatin1Char('\\')) && tok.at(1).isLetter()) {
            s += QLatin1Char(' ');
        }
    }
    return s.trimmed();
}

namespace {

// Greek commands and the letters they print.
QChar greek(const QString &command)
{
    static const QHash<QString, QChar> letters = [] {
        QHash<QString, QChar> map;
        const char *const small[] = {"alpha", "beta", "gamma", "delta", "epsilon", "zeta", "eta", "theta", "iota",
                                     "kappa", "lambda", "mu", "nu", "xi", "omicron", "pi", "rho", "", "sigma", "tau",
                                     "upsilon", "phi", "chi", "psi", "omega"};
        for (int i = 0; i < 25; ++i) {
            const QString name = QString::fromLatin1(small[i]);
            if (name.isEmpty()) continue;
            map.insert(QLatin1Char('\\') + name, QChar(0x03B1 + i));
            map.insert(QLatin1Char('\\') + name.at(0).toUpper() + name.mid(1), QChar(0x0391 + i));
        }
        map.insert(QStringLiteral("\\varepsilon"), QChar(0x03B5));
        map.insert(QStringLiteral("\\varphi"), QChar(0x03C6));
        map.insert(QStringLiteral("\\vartheta"), QChar(0x03B8));
        return map;
    }();
    return letters.value(command);
}

// One letter per shape: fonts and texts name the variants differently.
QChar plainLetter(QChar c)
{
    switch (c.unicode()) {
    case 0x03F5: return QChar(0x03B5);
    case 0x03D5: return QChar(0x03C6);
    case 0x03D1: return QChar(0x03B8);
    case 0x03C2: return QChar(0x03C3);
    case 0x2206: return QChar(0x0394);
    case 0x2126: return QChar(0x03A9);
    case 0x00B5: return QChar(0x03BC);
    default: return c;
    }
}

bool styleCommand(const QString &tok)
{
    static const QSet<QString> commands{
        QStringLiteral("\\mathbf"), QStringLiteral("\\boldsymbol"), QStringLiteral("\\bm"), QStringLiteral("\\pmb"),
        QStringLiteral("\\textbf"), QStringLiteral("\\mathcal"), QStringLiteral("\\mathscr")};
    return commands.contains(tok);
}

} // namespace

QString withPageStyles(const QString &latex, const QVector<SetLetter> &page, bool *confirmed)
{
    if (confirmed) *confirmed = false;
    // Styles off: "\\mathbf { Z }" becomes "{ Z }", which prints the same.
    QStringList tokens;
    for (const QString &tok : tokenize(latex)) {
        if (!styleCommand(tok)) tokens << tok;
    }
    int transposes = 0;
    QHash<QChar, int> wanted;
    QHash<QChar, SetLetter::Style> styles;
    for (const SetLetter &set : page) {
        if (set.letter.isNull()) continue;
        if (set.letter == QChar(0x22A4)) {
            ++transposes;
            continue;
        }
        const QChar c = plainLetter(set.letter);
        const auto known = styles.constFind(c);
        if (known != styles.cend() && known.value() != set.style) return latex; // both kinds: cannot tell which is which
        styles.insert(c, set.style);
        ++wanted[c];
    }
    // A raised T the page prints as the transpose sign.
    if (transposes > 0 && !wanted.contains(QLatin1Char('T'))) {
        for (int i = 1; i < tokens.size(); ++i) {
            if (tokens.at(i) != QLatin1String("T")) continue;
            int k = i - 1;
            while (k >= 0 && (tokens.at(k) == QLatin1String("{") || tokens.at(k) == QLatin1String("\\mathrm"))) --k;
            if (k >= 0 && tokens.at(k) == QLatin1String("^")) tokens[i] = QStringLiteral("\\top");
        }
    }
    QHash<QChar, int> found;
    auto letterOf = [](const QString &tok) {
        if (tok.size() == 1 && tok.at(0).isLetter()) return plainLetter(tok.at(0));
        return greek(tok);
    };
    for (int i = 0; i < tokens.size(); ++i) {
        const QString &tok = tokens.at(i);
        if (tok == QLatin1String("\\begin") || tok == QLatin1String("\\end")) {
            if (i + 1 < tokens.size() && tokens.at(i + 1) == QLatin1String("{")) i = groupEnd(tokens, i + 1) - 1;
            continue;
        }
        if (functionName(tok)) {
            for (const QChar c : tok.mid(1)) ++found[c];
        } else if (const QChar c = letterOf(tok); !c.isNull()) {
            ++found[c];
        }
    }
    if (found != wanted) return latex;
    if (confirmed) *confirmed = true;
    QStringList out;
    for (int i = 0; i < tokens.size(); ++i) {
        const QString &tok = tokens.at(i);
        if (tok == QLatin1String("\\begin") || tok == QLatin1String("\\end")) {
            const int end = i + 1 < tokens.size() && tokens.at(i + 1) == QLatin1String("{") ? groupEnd(tokens, i + 1) : i + 1;
            // In one piece: "\begin { matrix }" names no environment.
            out << QStringList(tokens.mid(i, end - i)).join(QString());
            i = end - 1;
            continue;
        }
        const QChar c = functionName(tok) ? QChar() : letterOf(tok);
        const SetLetter::Style style = c.isNull() ? SetLetter::Plain : styles.value(c, SetLetter::Plain);
        if (style == SetLetter::Plain) {
            out << tok;
            continue;
        }
        out << (style == SetLetter::Script ? QStringLiteral("\\mathcal")
                : style == SetLetter::Bold ? QStringLiteral("\\mathbf") : QStringLiteral("\\boldsymbol"))
            << QStringLiteral("{") << tok << QStringLiteral("}");
    }
    return out.join(QLatin1Char(' '));
}

QString tidy(const QString &latex)
{
    const QStringList tokens = tokenize(latex);
    QString out;
    out.reserve(latex.size());
    for (int i = 0; i < tokens.size(); ++i) {
        const QString &tok = tokens.at(i);
        out += tok;
        const bool controlWord = tok.size() > 1 && tok.at(0) == QLatin1Char('\\') && tok.at(1).isLetter();
        if (controlWord && i + 1 < tokens.size() && tokens.at(i + 1).at(0).isLetter()) {
            out += QLatin1Char(' ');
        }
    }
    return out;
}

QString unscripted(const QString &latex)
{
    const QString text = latex.trimmed();
    if (!text.startsWith(QLatin1Char('^')) && !text.startsWith(QLatin1Char('_'))) return latex;
    const QStringList t = tokenize(text);
    if (t.size() < 4 || t.at(1) != QLatin1String("{")) return latex;
    const int end = groupEnd(t, 1);
    // Only closing punctuation may follow the group.
    for (int i = end; i < t.size(); ++i) {
        if (!QStringLiteral(".,;:").contains(t.at(i))) return latex;
    }
    QStringList inner = t.mid(2, end - 3);
    if (inner.isEmpty() || inner.contains(QStringLiteral("\\prime"))) return latex;
    return (inner + t.mid(end)).join(QLatin1Char(' '));
}

bool misread(const QString &latex)
{
    // Cheap tests first: this runs for every formula on screen.
    // The infinite groups C and D: worn, their small infinity sign reads as x.
    static const QRegularExpression group(QStringLiteral("(?<![A-Za-z])[CD]\\s*_\\s*(\\{\\s*x\\s*\\}|x)"));
    if (latex.contains(QLatin1Char('x')) && latex.contains(group)) return true;
    static const QStringList signs = {QStringLiteral("\\dagger"), QStringLiteral("\\ddagger"),
                                      QStringLiteral("\\sharp"), QStringLiteral("\\bullet")};
    if (std::none_of(signs.cbegin(), signs.cend(), [&](const QString &s) { return latex.contains(s); })) {
        return false;
    }
    const QStringList t = stripGroups(tokenize(latex));
    static const QSet<QString> styles = {
        QStringLiteral("\\mathbf"), QStringLiteral("\\boldsymbol"), QStringLiteral("\\pmb"),
        QStringLiteral("\\bf"), QStringLiteral("\\mathrm"), QStringLiteral("\\textbf")};
    static const QSet<QString> closing = {
        QStringLiteral(")"), QStringLiteral("]"), QStringLiteral("|"), QStringLiteral("\\}"),
        QStringLiteral("\\vert"), QStringLiteral("\\rbrack"), QStringLiteral("\\rvert")};
    for (int i = 0; i < t.size(); ++i) {
        if (!signs.contains(t.at(i))) continue;
        int k = i - 1;
        while (k >= 0 && (t.at(k) == QLatin1String("{") || styles.contains(t.at(k)))) --k;
        const bool script = k >= 0 && (t.at(k) == QLatin1String("^") || t.at(k) == QLatin1String("_"));
        if (!script) return true; // on the line: a bold letter or a small fraction
        // A^\dagger is an adjoint; [...]^\dagger is a power of one half.
        if (k > 0 && t.at(k) == QLatin1String("^") && closing.contains(t.at(k - 1))) return true;
    }
    return false;
}

int doubts(const QString &latex)
{
    int count = misread(latex) ? 1 : 0;
    // Runs per formula on screen: only a reading that can have one of the
    // signs below is taken apart.
    bool lone = false; // an l or I that is not part of a command or a word
    for (qsizetype i = 0; i < latex.size() && !lone; ++i) {
        const QChar c = latex.at(i);
        lone = (c == QLatin1Char('l') || c == QLatin1Char('I'))
            && (i == 0 || (!latex.at(i - 1).isLetter() && latex.at(i - 1) != QLatin1Char('\\')))
            && (i + 1 == latex.size() || !latex.at(i + 1).isLetter());
    }
    qsizetype start = 0;
    while (start < latex.size() && (latex.at(start).isSpace() || latex.at(start) == QLatin1Char('{'))) ++start;
    const bool raised = start < latex.size() && latex.at(start) == QLatin1Char('^');
    if (!lone && !raised && !latex.contains(QLatin1String("\\lor"))
        && !latex.contains(QLatin1String("\\vee"))) {
        return count;
    }
    const QStringList t = stripGroups(tokenize(normalize(latex)));
    if (!t.isEmpty() && t.first() == QLatin1String("^")) ++count; // raised above nothing
    auto separator = [&t](int i) {
        return i < 0 || i >= t.size() || t.at(i) == QLatin1String(",");
    };
    auto digit = [&t](int i) { return i >= 0 && i < t.size() && t.at(i).at(0).isDigit(); };
    for (int i = 0; i < t.size(); ++i) {
        // "or" with nothing on its left is a root sign without its bar.
        if (t.at(i) == QLatin1String("\\lor") || t.at(i) == QLatin1String("\\vee")) {
            static const QSet<QString> before = {QStringLiteral("="), QStringLiteral("{"), QStringLiteral("("),
                                                 QStringLiteral(","), QStringLiteral("+"), QStringLiteral("-")};
            if (i == 0 || before.contains(t.at(i - 1))) {
                ++count;
                break;
            }
        }
        // "0, l, 3": the letter where the list has numbers.
        if ((t.at(i) == QLatin1String("l") || t.at(i) == QLatin1String("I"))
            && separator(i - 1) && separator(i + 1) && (digit(i - 2) || digit(i + 2))) {
            ++count;
            break;
        }
    }
    return count;
}

QString comparable(const QString &latex)
{
    QString n = normalize(latex);
    while (true) {
        if (n.endsWith(QLatin1String("\\cdot"))) n.chop(5);
        else if (!n.isEmpty() && QStringLiteral(".,;:").contains(n.back()) && !n.endsWith(QLatin1String("\\,"))) n.chop(1);
        else return n;
        n = n.trimmed();
    }
}

bool agree(const QString &a, const QString &b)
{
    const QString na = comparable(a);
    return !na.isEmpty() && na == comparable(b);
}

} // namespace FormulaLatex

// ---------------------------------------------------------------- images

namespace FormulaImage {

namespace {

constexpr int kPrecisionBits = 32 - 8 - 2;

double bicubic(double x)
{
    const double a = -0.5;
    x = std::fabs(x);
    if (x < 1.0) return ((a + 2.0) * x - (a + 3.0)) * x * x + 1.0;
    if (x < 2.0) return (((x - 5.0) * x + 8.0) * x - 4.0) * a;
    return 0.0;
}

struct Coeffs
{
    int ksize = 0;
    QVector<int> bounds;   // per output: xmin, xsize
    QVector<qint32> kk;    // ksize per output, fixed point
};

// Pillow's precompute_coeffs + normalize_coeffs_8bpc.
Coeffs precompute(int inSize, int outSize)
{
    Coeffs c;
    const double scale = double(inSize) / outSize;
    const double filterscale = std::max(scale, 1.0);
    const double support = 2.0 * filterscale;
    c.ksize = int(std::ceil(support)) * 2 + 1;
    c.bounds.resize(outSize * 2);
    c.kk.resize(outSize * c.ksize);
    QVector<double> k(c.ksize);
    for (int xx = 0; xx < outSize; ++xx) {
        const double center = (xx + 0.5) * scale;
        const double ss = 1.0 / filterscale;
        int xmin = int(center - support + 0.5);
        if (xmin < 0) xmin = 0;
        int xmax = int(center + support + 0.5);
        if (xmax > inSize) xmax = inSize;
        xmax -= xmin;
        double ww = 0.0;
        for (int x = 0; x < xmax; ++x) {
            const double w = bicubic((x + xmin - center + 0.5) * ss);
            k[x] = w;
            ww += w;
        }
        for (int x = 0; x < xmax; ++x) {
            if (ww != 0.0) k[x] /= ww;
        }
        for (int x = xmax; x < c.ksize; ++x) k[x] = 0;
        for (int x = 0; x < c.ksize; ++x) {
            const double v = k[x] * (1 << kPrecisionBits);
            c.kk[xx * c.ksize + x] = qint32(v < 0 ? -0.5 + v : 0.5 + v);
        }
        c.bounds[xx * 2] = xmin;
        c.bounds[xx * 2 + 1] = xmax;
    }
    return c;
}

inline uchar clip8(qint64 in)
{
    const qint64 v = in >> kPrecisionBits;
    return uchar(v < 0 ? 0 : (v > 255 ? 255 : v));
}

} // namespace

QImage resizeBicubic(const QImage &input, int width, int height)
{
    QImage gray = input.format() == QImage::Format_Grayscale8
        ? input : input.convertToFormat(QImage::Format_Grayscale8);
    if (gray.isNull() || width <= 0 || height <= 0) return {};
    const int inW = gray.width();
    const int inH = gray.height();
    QImage horizontal = gray;
    if (width != inW) {
        const Coeffs c = precompute(inW, width);
        horizontal = QImage(width, inH, QImage::Format_Grayscale8);
        for (int y = 0; y < inH; ++y) {
            const uchar *src = gray.constScanLine(y);
            uchar *dst = horizontal.scanLine(y);
            for (int xx = 0; xx < width; ++xx) {
                const int xmin = c.bounds[xx * 2];
                const int xmax = c.bounds[xx * 2 + 1];
                const qint32 *k = &c.kk[xx * c.ksize];
                qint64 ss = 1LL << (kPrecisionBits - 1);
                for (int x = 0; x < xmax; ++x) ss += qint64(src[x + xmin]) * k[x];
                dst[xx] = clip8(ss);
            }
        }
    }
    if (height == inH) return horizontal;
    const Coeffs c = precompute(inH, height);
    QImage out(width, height, QImage::Format_Grayscale8);
    for (int yy = 0; yy < height; ++yy) {
        const int ymin = c.bounds[yy * 2];
        const int ymax = c.bounds[yy * 2 + 1];
        const qint32 *k = &c.kk[yy * c.ksize];
        uchar *dst = out.scanLine(yy);
        for (int xx = 0; xx < width; ++xx) {
            qint64 ss = 1LL << (kPrecisionBits - 1);
            for (int y = 0; y < ymax; ++y) {
                ss += qint64(horizontal.constScanLine(y + ymin)[xx]) * k[y];
            }
            dst[xx] = clip8(ss);
        }
    }
    return out;
}

QImage cutFormula(const QImage &input, qreal scale, const QRectF &box, qreal lineCap)
{
    const QImage page = input.format() == QImage::Format_Grayscale8
        ? input : input.convertToFormat(QImage::Format_Grayscale8);
    if (page.isNull() || box.isEmpty()) return {};
    const int W = page.width();
    const int H = page.height();
    // A line of text is about 12 pt; tall boxes are multi-line displays.
    const double line = std::min<double>(box.height(), lineCap) * scale;
    const int pad = int(std::lround(0.3 * line)) + 2;
    const int hp = int(line) + 2;
    const int cx0 = int(box.left() * scale), cy0 = int(box.top() * scale);
    const int cx1 = int(box.right() * scale), cy1 = int(box.bottom() * scale);
    const int X0 = std::max(0, cx0 - hp), Y0 = std::max(0, cy0 - pad);
    const int X1 = std::min(W, cx1 + hp), Y1 = std::min(H, cy1 + pad);
    const int w = X1 - X0, h = Y1 - Y0;
    if (w <= 0 || h <= 0) return {};

    // 8-connected components of ink (< 160) by union-find.
    QVector<int> parent;
    QVector<int> label(w * h, 0);
    auto find = [&parent](int x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };
    parent.append(0);
    for (int y = 0; y < h; ++y) {
        const uchar *row = page.constScanLine(Y0 + y) + X0;
        for (int x = 0; x < w; ++x) {
            if (row[x] >= 160) continue;
            int best = 0;
            const int neighbours[4][2] = {{-1, 0}, {-1, -1}, {0, -1}, {1, -1}};
            for (const auto &n : neighbours) {
                const int nx = x + n[0], ny = y + n[1];
                if (nx < 0 || ny < 0 || nx >= w) continue;
                const int l = label[ny * w + nx];
                if (!l) continue;
                if (!best) {
                    best = find(l);
                } else {
                    const int a = find(l), b = best;
                    if (a != b) {
                        parent[std::max(a, b)] = std::min(a, b);
                        best = std::min(a, b);
                    }
                }
            }
            if (!best) {
                best = int(parent.size());
                parent.append(best);
            }
            label[y * w + x] = best;
        }
    }
    const int n = int(parent.size());
    QVector<int> root(n);
    for (int i = 0; i < n; ++i) root[i] = find(i);
    struct Comp
    {
        int total = 0, inside = 0;
        int x0 = INT_MAX, y0 = INT_MAX, x1 = -1, y1 = -1;
        bool keep = false;
    };
    QVector<Comp> comps(n);
    const int ix0 = cx0 - X0, iy0 = cy0 - Y0, ix1 = cx1 - X0, iy1 = cy1 - Y0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int l = label[y * w + x];
            if (!l) continue;
            l = root[l];
            label[y * w + x] = l;
            Comp &c = comps[l];
            ++c.total;
            if (x >= ix0 && x < ix1 && y >= iy0 && y < iy1) ++c.inside;
            c.x0 = std::min(c.x0, x);
            c.y0 = std::min(c.y0, y);
            c.x1 = std::max(c.x1, x + 1);
            c.y1 = std::max(c.y1, y + 1);
        }
    }
    for (Comp &c : comps) c.keep = c.total > 0 && c.inside >= 0.4 * c.total;
    // Glyphs on the same rows within letter spacing of kept ink belong to
    // the formula even when the detector box clipped them.
    const double gapMax = 0.17 * line;
    for (bool changed = true; changed;) {
        changed = false;
        for (int i = 1; i < n; ++i) {
            Comp &c = comps[i];
            if (c.keep || c.total == 0) continue;
            const int ov = std::min(c.y1, iy1) - std::max(c.y0, iy0);
            if (ov < 0.5 * (c.y1 - c.y0)) continue;
            if (c.y1 - c.y0 > 1.5 * line) continue;
            for (int j = 1; j < n; ++j) {
                const Comp &k = comps[j];
                if (!k.keep) continue;
                if (c.x0 - k.x1 <= gapMax && k.x0 - c.x1 <= gapMax) {
                    c.keep = true;
                    changed = true;
                    break;
                }
            }
        }
    }
    int bx0 = INT_MAX, by0 = INT_MAX, bx1 = -1, by1 = -1;
    for (const Comp &c : comps) {
        if (!c.keep) continue;
        bx0 = std::min(bx0, c.x0);
        by0 = std::min(by0, c.y0);
        bx1 = std::max(bx1, c.x1);
        by1 = std::max(by1, c.y1);
    }
    if (bx1 < 0) return {};
    const int margin = 8;
    QImage out(bx1 - bx0 + 2 * margin, by1 - by0 + 2 * margin, QImage::Format_Grayscale8);
    out.fill(255);
    for (int y = by0; y < by1; ++y) {
        const uchar *src = page.constScanLine(Y0 + y) + X0;
        uchar *dst = out.scanLine(y - by0 + margin) + margin;
        for (int x = bx0; x < bx1; ++x) {
            const int l = label[y * w + x];
            dst[x - bx0] = (l && !comps[l].keep) ? 255 : src[x];
        }
    }
    return out;
}

QString withLetterCase(const QImage &gray, qreal scale, const QRectF &box, const QString &latex)
{
    static const QRegularExpression lone(QStringLiteral("^\\s*([cosuvwxzCOSUVWXZ])\\s*(?:\\^\\s*\\{(?:\\s*\\\\prime)+\\s*\\}\\s*)?[.,;:]*\\s*$"));
    const QRegularExpressionMatch match = lone.match(latex);
    if (!match.hasMatch() || gray.format() != QImage::Format_Grayscale8) return latex;
    // The line around the letter: a strip a dozen letters wide.
    const double size = box.height() * scale;
    const QRect strip = QRect(QPoint(int(box.left() * scale - 14 * size), int(box.top() * scale - 0.7 * size)),
                              QPoint(int(box.right() * scale + 14 * size), int(box.bottom() * scale + 0.7 * size)))
                            .intersected(gray.rect());
    if (strip.width() < 8 || strip.height() < 8) return latex;
    const int w = strip.width(), h = strip.height();
    QVector<char> seen(w * h, 0);
    auto ink = [&](int x, int y) { return gray.constScanLine(strip.y() + y)[strip.x() + x] < 140; };
    QVector<QRect> glyphs;
    QVector<QPoint> stack;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (seen.at(y * w + x) || !ink(x, y)) continue;
            QRect r(x, y, 1, 1);
            stack = {QPoint(x, y)};
            seen[y * w + x] = 1;
            while (!stack.isEmpty()) {
                const QPoint p = stack.takeLast();
                r |= QRect(p, QSize(1, 1));
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = p.x() + dx, ny = p.y() + dy;
                        if (nx < 0 || ny < 0 || nx >= w || ny >= h || seen.at(ny * w + nx) || !ink(nx, ny)) continue;
                        seen[ny * w + nx] = 1;
                        stack.append(QPoint(nx, ny));
                    }
                }
            }
            glyphs.append(r);
        }
    }
    // The letter itself: the tallest glyph centred in the box.
    const QRectF own((box.left() * scale) - strip.x(), (box.top() * scale) - strip.y(),
                     box.width() * scale, box.height() * scale);
    QRect letter;
    for (const QRect &r : std::as_const(glyphs)) {
        if (own.contains(QRectF(r).center()) && r.height() > letter.height()) letter = r;
    }
    if (letter.height() < 5) return latex;
    // Letters standing on the same baseline, not cut by the strip.
    QVector<int> heights;
    for (const QRect &r : std::as_const(glyphs)) {
        if (r == letter || r.top() <= 0 || r.bottom() >= h - 1) continue;
        if (std::abs(r.bottom() - letter.bottom()) > 0.14 * letter.height()) continue;
        if (r.height() < 0.5 * letter.height() || r.height() > 2.2 * letter.height()) continue;
        heights.append(r.height());
    }
    if (heights.size() < 4) return latex;
    std::sort(heights.begin(), heights.end());
    // Over half the letters of any line are small ones without a stem, so a
    // third of the way up the sorted heights is the height of an x. Capitals
    // stand about half as tall again.
    const double small = heights.at(heights.size() * 35 / 100);
    const double ratio = letter.height() / small;
    if (ratio > 1.8 || ratio < 0.75) return latex;
    const bool capital = ratio > 1.25;
    // A prime gives the reader a scale of its own: only a small reading of a
    // clearly tall letter is corrected then.
    if (!capital && latex.contains(QStringLiteral("\\prime"))) return latex;
    const QString read = match.captured(1);
    QString out = latex;
    out.replace(match.capturedStart(1), 1, capital ? read.toUpper() : read.toLower());
    return out;
}

QVector<QImage> alternativeViews(const QImage &crop)
{
    if (crop.isNull()) return {};
    const QImage gray = crop.convertToFormat(QImage::Format_Grayscale8);
    const int w = gray.width(), h = gray.height();
    auto padded = [](const QImage &image, int left, int top, int right, int bottom) {
        QImage out(image.width() + left + right, image.height() + top + bottom, QImage::Format_Grayscale8);
        out.fill(255);
        for (int y = 0; y < image.height(); ++y) {
            std::memcpy(out.scanLine(y + top) + left, image.constScanLine(y), size_t(image.width()));
        }
        return out;
    };
    // Every pixel from its 3 x 3 neighbourhood (clamped at the edges).
    auto filtered = [&](auto &&combine) {
        QImage out(w, h, QImage::Format_Grayscale8);
        for (int y = 0; y < h; ++y) {
            const uchar *rows[3] = {gray.constScanLine(std::max(0, y - 1)), gray.constScanLine(y),
                                    gray.constScanLine(std::min(h - 1, y + 1))};
            uchar *line = out.scanLine(y);
            for (int x = 0; x < w; ++x) {
                const int xs[3] = {std::max(0, x - 1), x, std::min(w - 1, x + 1)};
                line[x] = uchar(std::clamp(combine(rows, xs), 0, 255));
            }
        }
        return out;
    };
    const QImage thick = filtered([](const uchar *const *r, const int *x) {
        int low = 255;
        for (int j = 0; j < 3; ++j) for (int i = 0; i < 3; ++i) low = std::min(low, int(r[j][x[i]]));
        return (r[1][x[1]] + low) / 2;
    });
    const QImage thin = filtered([](const uchar *const *r, const int *x) {
        int high = 0;
        for (int j = 0; j < 3; ++j) for (int i = 0; i < 3; ++i) high = std::max(high, int(r[j][x[i]]));
        return (r[1][x[1]] * 6 + high * 4) / 10;
    });
    const QImage soft = filtered([](const uchar *const *r, const int *x) {
        static constexpr double k[3] = {0.21, 0.58, 0.21}; // Gaussian, sigma 0.7
        double sum = 0;
        for (int j = 0; j < 3; ++j) for (int i = 0; i < 3; ++i) sum += k[j] * k[i] * r[j][x[i]];
        return int(std::lround(sum));
    });
    return {padded(gray, w * 4 / 100 + 4, h * 8 / 100 + 3, w * 4 / 100 + 4, h * 8 / 100 + 3),
            padded(thick, 2, h * 5 / 100, w * 6 / 100, 2),
            padded(thin, w * 5 / 100, 2, 2, h * 6 / 100),
            padded(soft, w * 2 / 100, h * 12 / 100, w * 2 / 100, h * 3 / 100)};
}

} // namespace FormulaImage

// ---------------------------------------------------------------- models

namespace FormulaModels {

QJsonObject manifest()
{
    static const QJsonObject object = [] {
        ensureResources();
        QFile file(QStringLiteral(":/publish/formula-models.json"));
        if (!file.open(QIODevice::ReadOnly)) return QJsonObject();
        return QJsonDocument::fromJson(file.readAll()).object();
    }();
    return object;
}

QVector<File> files()
{
    QVector<File> out;
    for (const QJsonValue &v : manifest().value(QStringLiteral("files")).toArray()) {
        const QJsonObject o = v.toObject();
        File f;
        f.role = o.value(QStringLiteral("role")).toString();
        f.filename = o.value(QStringLiteral("filename")).toString();
        f.sizeBytes = qint64(o.value(QStringLiteral("sizeBytes")).toDouble());
        f.sha256 = o.value(QStringLiteral("sha256")).toString().toLower();
        out.append(f);
    }
    return out;
}

QStringList directories()
{
    const QString env = qEnvironmentVariable("MYELIN_FORMULA_MODELS");
    if (!env.isEmpty()) return {env};
    QStringList dirs;
    if (QCoreApplication::instance()) {
        dirs << QDir::cleanPath(QCoreApplication::applicationDirPath()
                                + QStringLiteral("/../share/myelin-notes/models/formula"));
    }
#ifdef MYELIN_FORMULA_MODELS_SOURCE_PATH
    dirs << QStringLiteral(MYELIN_FORMULA_MODELS_SOURCE_PATH);
#endif
    dirs << QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                .filePath(QStringLiteral("models/formula"));
    return dirs;
}

bool locate(QHash<QString, QString> *paths, QString *error)
{
    const QVector<File> list = files();
    if (list.isEmpty()) {
        if (error) *error = QStringLiteral("formula model manifest missing");
        return false;
    }
    // The first folder that holds the whole set; sets are never mixed.
    QString why;
    for (const QString &folder : directories()) {
        const QDir dir(folder);
        QHash<QString, QString> found;
        for (const File &f : list) {
            const QString path = dir.filePath(f.filename);
            const QFileInfo info(path);
            if (!info.exists() || info.size() != f.sizeBytes) {
                if (why.isEmpty()) {
                    why = QStringLiteral("%1 missing or wrong size in %2").arg(f.filename, folder);
                }
                break;
            }
            found.insert(f.role, path);
        }
        if (found.size() != list.size()) continue;
        if (paths) *paths = found;
        return true;
    }
    if (error) *error = why;
    return false;
}

QString recipe()
{
    QStringList parts;
    parts << QStringLiteral("formula:%1").arg(kPipelineVersion);
    for (const File &f : files()) parts << f.role + QLatin1Char('=') + f.sha256.left(16);
    return parts.join(QLatin1Char(';'));
}

} // namespace FormulaModels

// ---------------------------------------------------------------- tokenizer

bool FormulaTokenizer::load(const QString &path, bool cleanUpSpaces, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("cannot read %1").arg(path);
        return false;
    }
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    const QJsonObject vocab = root.value(QStringLiteral("model")).toObject()
                                  .value(QStringLiteral("vocab")).toObject();
    int size = 0;
    for (auto it = vocab.begin(); it != vocab.end(); ++it) size = std::max(size, it.value().toInt() + 1);
    const QJsonArray added = root.value(QStringLiteral("added_tokens")).toArray();
    for (const QJsonValue &v : added) size = std::max(size, v.toObject().value(QStringLiteral("id")).toInt() + 1);
    m_tokens = QVector<QString>(size);
    m_special = QVector<bool>(size, false);
    for (auto it = vocab.begin(); it != vocab.end(); ++it) m_tokens[it.value().toInt()] = it.key();
    for (const QJsonValue &v : added) {
        const QJsonObject o = v.toObject();
        const int id = o.value(QStringLiteral("id")).toInt();
        m_tokens[id] = o.value(QStringLiteral("content")).toString();
        m_special[id] = o.value(QStringLiteral("special")).toBool();
    }
    m_cleanUp = cleanUpSpaces;
    if (size == 0 && error) *error = QStringLiteral("empty tokenizer %1").arg(path);
    return size > 0;
}

QString FormulaTokenizer::decode(const QVector<qint64> &ids) const
{
    // GPT-2 byte-level mapping, inverted: printable bytes map to themselves,
    // the rest to U+0100 upwards in byte order.
    static const QHash<char32_t, uchar> byteOf = [] {
        QHash<char32_t, uchar> map;
        QVector<int> bs;
        for (int b = '!'; b <= '~'; ++b) bs << b;
        for (int b = 0xA1; b <= 0xAC; ++b) bs << b;
        for (int b = 0xAE; b <= 0xFF; ++b) bs << b;
        QVector<int> cs = bs;
        int n = 0;
        for (int b = 0; b < 256; ++b) {
            if (!bs.contains(b)) {
                bs << b;
                cs << 256 + n++;
            }
        }
        for (int i = 0; i < bs.size(); ++i) map.insert(char32_t(cs.at(i)), uchar(bs.at(i)));
        return map;
    }();
    QByteArray bytes;
    for (const qint64 id : ids) {
        if (id < 0 || id >= m_tokens.size() || m_special.at(int(id))) continue;
        for (const char32_t c : m_tokens.at(int(id)).toUcs4()) {
            const auto it = byteOf.constFind(c);
            if (it != byteOf.constEnd()) bytes.append(char(it.value()));
        }
    }
    QString text = QString::fromUtf8(bytes);
    if (m_cleanUp) {
        static const QPair<const char *, const char *> rules[] = {
            {" .", "."}, {" ?", "?"}, {" !", "!"}, {" ,", ","}, {" ' ", "'"},
            {" n't", "n't"}, {" 'm", "'m"}, {" 's", "'s"}, {" 've", "'ve"}, {" 're", "'re"},
        };
        for (const auto &r : rules) text.replace(QLatin1String(r.first), QLatin1String(r.second));
    }
    return text.trimmed();
}

// ---------------------------------------------------------------- engine

struct FormulaEngine::Private
{
    QVector<QRectF> excluded;
    bool ready = false;
    QString error;
    Onnx::Session layout;
    Onnx::Session encoder[2];
    Onnx::Session decoder[2];
    FormulaTokenizer tokenizer[2];
    qint64 startToken[2] = {1, 2};
    qint64 eosToken[2] = {2, 2};
    int imageSize = 384;
    int maxTokens = 512;
    int layoutSize = 800;
    QStringList labels;
};

FormulaEngine::FormulaEngine() : d(std::make_unique<Private>()) {}
FormulaEngine::~FormulaEngine() = default;

void FormulaEngine::setExcluded(const QVector<QRectF> &boxes) { d->excluded = boxes; }

bool FormulaEngine::ready() const { return d->ready; }

bool FormulaEngine::init(QString *error, const std::atomic<bool> *cancel)
{
    if (d->ready) return true;
    auto fail = [&](const QString &message) {
        d->error = message;
        if (error) *error = message;
        return false;
    };
    QString why;
    if (!Onnx::available(&why)) return fail(QStringLiteral("ONNX Runtime unavailable: ") + why);
    QHash<QString, QString> paths;
    if (!FormulaModels::locate(&paths, &why)) return fail(why);
    // Pinned bytes: hash every file before it is loaded.
    for (const FormulaModels::File &f : FormulaModels::files()) {
        QFile file(paths.value(f.role));
        if (!file.open(QIODevice::ReadOnly)) return fail(QStringLiteral("cannot read ") + f.filename);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        while (!file.atEnd()) {
            if (cancel && cancel->load()) return fail(QStringLiteral("cancelled"));
            hash.addData(file.read(1 << 20));
        }
        if (QString::fromLatin1(hash.result().toHex()) != f.sha256) {
            return fail(QStringLiteral("%1 does not match its pinned SHA-256").arg(f.filename));
        }
    }
    const QJsonObject m = FormulaModels::manifest();
    const QJsonObject mfr = m.value(QStringLiteral("mfr")).toObject();
    d->imageSize = mfr.value(QStringLiteral("imageSize")).toInt(384);
    d->maxTokens = mfr.value(QStringLiteral("maxTokens")).toInt(512);
    const QJsonObject layout = m.value(QStringLiteral("layout")).toObject();
    d->layoutSize = layout.value(QStringLiteral("imageSize")).toInt(800);
    for (const QJsonValue &v : layout.value(QStringLiteral("labels")).toArray()) d->labels << v.toString();
    if (!d->layout.load(paths.value(QStringLiteral("layout")), threadCount(), &why)) return fail(why);
    const char *keys[2] = {"a", "b"};
    for (int k = 0; k < 2; ++k) {
        const QString prefix = QStringLiteral("mfr-%1-").arg(QLatin1String(keys[k]));
        const QJsonObject o = mfr.value(QLatin1String(keys[k])).toObject();
        d->startToken[k] = o.value(QStringLiteral("decoderStartTokenId")).toInt(1);
        d->eosToken[k] = o.value(QStringLiteral("eosTokenId")).toInt(2);
        if (!d->encoder[k].load(paths.value(prefix + QStringLiteral("encoder")), threadCount(), &why)
            || !d->decoder[k].load(paths.value(prefix + QStringLiteral("decoder")), threadCount(), &why)
            || !d->tokenizer[k].load(paths.value(prefix + QStringLiteral("tokenizer")),
                                     o.value(QStringLiteral("cleanUpSpaces")).toBool(), &why)) {
            return fail(why);
        }
    }
    d->ready = true;
    return true;
}

QVector<QRect> FormulaEngine::printedPages(const QImage &gray)
{
    const int w = gray.width(), h = gray.height();
    if (w < 64 || h < 64) return {};
    // Printed rows of the columns [left, right); the sheet around them may be
    // blank (a spread is often scanned onto an upright page).
    auto band = [&](int left, int right) {
        int top = -1, bottom = -1;
        for (int y = 0; y < h; ++y) {
            const uchar *row = gray.constScanLine(y);
            int ink = 0;
            for (int x = left; x < right; ++x) ink += row[x] < 128;
            if (ink <= 8) continue; // blank, or a speck of dust
            if (top < 0) top = y;
            bottom = y;
        }
        return QPair<int, int>(top, bottom);
    };
    const auto [top, bottom] = band(0, w);
    if (top < 0) return {};
    const int height = bottom - top + 1;
    if (w * 10 < height * 11) return {}; // print taller than wide: one page
    // Two pages have an empty gap between them near the middle, which a single
    // page's lines run across.
    const int from = w * 2 / 5, to = w * 3 / 5;
    QVector<int> ink(to - from, 0);
    for (int y = top; y <= bottom; ++y) {
        const uchar *row = gray.constScanLine(y);
        for (int x = from; x < to; ++x) ink[x - from] += row[x] < 128;
    }
    int gapStart = 0, gapWidth = 0;
    for (int x = 0, start = 0; x <= int(ink.size()); ++x) {
        if (x < int(ink.size()) && ink[x] * 100 <= height) continue;
        if (x - start > gapWidth) {
            gapWidth = x - start;
            gapStart = start;
        }
        start = x + 1;
    }
    if (gapWidth * 100 < w) return {};
    const int middle = from + gapStart + gapWidth / 2;
    QVector<QRect> pages;
    const int margin = h / 45;
    for (const auto &[left, right] : {QPair<int, int>(0, middle), QPair<int, int>(middle, w)}) {
        auto [first, last] = band(left, right);
        if (first < 0) continue;
        first = std::max(0, first - margin);
        last = std::min(h - 1, last + margin);
        pages.append(QRect(left, first, right - left, last - first + 1));
    }
    return pages;
}

QVector<FormulaDetection> FormulaEngine::mergeDetections(QVector<FormulaDetection> pages,
                                                         const QVector<FormulaDetection> &whole)
{
    auto formula = [](const FormulaDetection &fd) {
        return fd.label == QLatin1String("display_formula") || fd.label == QLatin1String("inline_formula");
    };
    const qsizetype own = pages.size();
    for (const FormulaDetection &w : whole) {
        const qreal area = w.box.width() * w.box.height();
        if (area <= 0 || !formula(w)) continue;
        qreal covered = 0;
        for (qsizetype i = 0; i < own; ++i) {
            if (!formula(pages.at(i))) continue;
            const QRectF common = pages.at(i).box.intersected(w.box);
            if (!common.isEmpty()) covered += common.width() * common.height();
        }
        if (covered < 0.5 * area) pages.append(w);
    }
    return pages;
}

QVector<FormulaDetection> FormulaEngine::detect(const QImage &gray, qreal scale,
                                                const std::atomic<bool> *cancel, QString *error)
{
    // The detector sees 800 x 800 pixels whatever it is given. A scan with two
    // book pages side by side leaves too few for each line, and lines go
    // missing, so each book page is also looked at on its own.
    const QVector<FormulaDetection> whole = detectRegion(gray, scale, cancel, error);
    const QVector<QRect> pages = printedPages(gray);
    if (pages.isEmpty()) return whole;
    QVector<FormulaDetection> found;
    for (const QRect &page : pages) {
        if ((cancel && cancel->load()) || (error && !error->isEmpty())) return {};
        for (FormulaDetection fd : detectRegion(gray.copy(page), scale, cancel, error)) {
            fd.box.translate(page.x() / scale, page.y() / scale);
            found.append(fd);
        }
    }
    return mergeDetections(found, whole);
}

QVector<FormulaDetection> FormulaEngine::detectRegion(const QImage &gray, qreal scale,
                                                      const std::atomic<bool> *cancel, QString *error)
{
    QVector<FormulaDetection> out;
    if (!d->ready || gray.isNull()) return out;
    const int S = d->layoutSize;
    const QImage small = FormulaImage::resizeBicubic(gray, S, S);
    QVector<float> pixels(3 * S * S);
    for (int y = 0; y < S; ++y) {
        const uchar *row = small.constScanLine(y);
        for (int x = 0; x < S; ++x) {
            const float v = row[x] / 255.0f;
            pixels[y * S + x] = v;
            pixels[S * S + y * S + x] = v;
            pixels[2 * S * S + y * S + x] = v;
        }
    }
    QVector<Onnx::Tensor> inputs;
    for (const QString &name : d->layout.inputNames()) {
        if (name == QLatin1String("image")) {
            inputs << Onnx::Tensor::floats({1, 3, S, S}, pixels);
        } else if (name == QLatin1String("im_shape")) {
            inputs << Onnx::Tensor::floats({1, 2}, {float(S), float(S)});
        } else {
            inputs << Onnx::Tensor::floats({1, 2}, {float(S) / gray.height(), float(S) / gray.width()});
        }
    }
    QVector<Onnx::Tensor> outputs;
    if (!d->layout.run(inputs, &outputs, error, cancel) || outputs.isEmpty()) return out;
    const Onnx::Tensor &det = outputs.at(0);
    const int rows = det.shape.size() == 2 ? int(det.shape.at(0)) : 0;
    const int cols = det.shape.size() == 2 ? int(det.shape.at(1)) : 0;
    for (int r = 0; r < rows && cols >= 6; ++r) {
        const float *p = det.f.constData() + r * cols;
        const int cls = int(p[0]);
        if (p[1] < kDetectThreshold || cls < 0 || cls >= d->labels.size()) continue;
        FormulaDetection fd;
        fd.label = d->labels.at(cls);
        fd.score = p[1];
        fd.box = QRectF(QPointF(p[2] / scale, p[3] / scale), QPointF(p[4] / scale, p[5] / scale));
        out.append(fd);
    }
    return out;
}

FormulaReading FormulaEngine::read(int model, const QImage &crop, const std::atomic<bool> *cancel,
                                   QString *error)
{
    FormulaReading reading;
    if (!d->ready || crop.isNull() || model < 0 || model > 1) return reading;
    const int S = d->imageSize;
    const QImage small = FormulaImage::resizeBicubic(crop, S, S);
    QVector<float> pixels(3 * S * S);
    for (int y = 0; y < S; ++y) {
        const uchar *row = small.constScanLine(y);
        for (int x = 0; x < S; ++x) {
            const float v = (row[x] / 255.0f - 0.5f) / 0.5f;
            pixels[y * S + x] = v;
            pixels[S * S + y * S + x] = v;
            pixels[2 * S * S + y * S + x] = v;
        }
    }
    QVector<Onnx::Tensor> outputs;
    if (!d->encoder[model].run({Onnx::Tensor::floats({1, 3, S, S}, pixels)}, &outputs, error, cancel)
        || outputs.isEmpty()) {
        return reading;
    }
    const Onnx::Tensor encoded = outputs.at(0);
    QVector<qint64> ids{d->startToken[model]};
    double logSum = 0;
    double minProb = 1;
    for (int step = 0; step < d->maxTokens; ++step) {
        QVector<int64_t> input(ids.begin(), ids.end());
        QVector<Onnx::Tensor> inputs;
        for (const QString &name : d->decoder[model].inputNames()) {
            if (name == QLatin1String("input_ids")) {
                inputs << Onnx::Tensor::ints({1, int64_t(ids.size())}, input);
            } else {
                inputs << encoded;
            }
        }
        if (!d->decoder[model].run(inputs, &outputs, error, cancel) || outputs.isEmpty()) {
            return FormulaReading();
        }
        const Onnx::Tensor &logits = outputs.at(0);
        const int vocab = int(logits.shape.last());
        const float *last = logits.f.constData() + (logits.f.size() - vocab);
        int best = 0;
        for (int v = 1; v < vocab; ++v) {
            if (last[v] > last[best]) best = v;
        }
        double sum = 0;
        for (int v = 0; v < vocab; ++v) sum += std::exp(double(last[v] - last[best]));
        const double prob = 1.0 / sum;
        ids.append(best);
        if (best == d->eosToken[model]) break;
        logSum += std::log(prob);
        minProb = std::min(minProb, prob);
        ++reading.tokens;
    }
    reading.latex = FormulaLatex::unscripted(d->tokenizer[model].decode(ids));
    // Text-mode boxes do not take mathematics; \\boxed draws the same frame.
    static const QRegularExpression box(QStringLiteral("\\\\(?:fbox|framebox)(?![A-Za-z])"));
    reading.latex.replace(box, QStringLiteral("\\boxed"));
    reading.meanProb = reading.tokens > 0 ? std::exp(logSum / reading.tokens) : 0;
    reading.minProb = reading.tokens > 0 ? minProb : 0;
    return reading;
}

void FormulaEngine::settle(FormulaRecord *record, const QVector<QPair<int, FormulaReading>> &readings)
{
    struct Tally { QString key; double weight = 0; int count = 0; int model = 0; FormulaReading best; };
    QVector<Tally> tallies;
    for (const auto &[model, reading] : readings) {
        if (reading.latex.isEmpty()) continue;
        const QString key = FormulaLatex::comparable(reading.latex);
        auto it = std::find_if(tallies.begin(), tallies.end(), [&](const Tally &t) { return t.key == key; });
        if (it == tallies.end()) {
            tallies.append({key, 0, 0, model, reading});
            it = tallies.end() - 1;
        }
        it->weight += 1 + 0.5 * reading.meanProb; // confidence only breaks ties
        ++it->count;
    }
    if (tallies.isEmpty()) return;
    const auto winner = std::max_element(tallies.cbegin(), tallies.cend(), [](const Tally &a, const Tally &b) {
        return a.weight < b.weight;
    });
    auto votes = [&](const QString &latex) {
        const QString key = FormulaLatex::comparable(latex);
        for (const Tally &t : tallies) if (t.key == key) return t.count;
        return 0;
    };
    record->votesA = votes(record->latexA);
    record->votesB = votes(record->latexB);
    if (winner->key == FormulaLatex::comparable(record->latexA)
        || winner->key == FormulaLatex::comparable(record->latexB)) {
        return;
    }
    // Neither first reading won: the winner replaces its own reader's.
    if (winner->model == 0) {
        record->latexA = winner->best.latex;
        record->probA = winner->best.meanProb;
        record->minA = winner->best.minProb;
        record->votesA = winner->count;
    } else {
        record->latexB = winner->best.latex;
        record->probB = winner->best.meanProb;
        record->minB = winner->best.minProb;
        record->votesB = winner->count;
    }
}

QVector<FormulaRecord> FormulaEngine::assign(const QVector<FormulaDetection> &detections,
                                             const QVector<QRectF> &formulaBlocks, int page,
                                             bool everyDisplay, bool everyInline)
{
    auto area = [](const QRectF &r) { return std::max<qreal>(0, r.width()) * std::max<qreal>(0, r.height()); };
    auto inter = [&](const QRectF &a, const QRectF &b) { return area(a.intersected(b)); };
    struct Cand { QRectF box; bool display; float score; bool keep = true; };
    QVector<Cand> cands;
    for (const FormulaDetection &fd : detections) {
        if (fd.label == QLatin1String("display_formula")) cands.append({fd.box, true, fd.score});
        else if (fd.label == QLatin1String("inline_formula")) cands.append({fd.box, false, fd.score});
    }
    // Nested in a larger display formula: part of it.
    for (int i = 0; i < cands.size(); ++i) {
        for (int j = 0; j < cands.size(); ++j) {
            if (i == j || !cands[j].display || !cands[j].keep) continue;
            if (area(cands[j].box) > area(cands[i].box)
                && inter(cands[i].box, cands[j].box) >= 0.8 * area(cands[i].box)) {
                cands[i].keep = false;
                break;
            }
        }
    }
    // Duplicates (a box straddling two lines of one display): best score wins.
    for (int i = 0; i < cands.size(); ++i) {
        if (!cands[i].keep) continue;
        for (int j = 0; j < cands.size(); ++j) {
            if (i == j || !cands[j].keep || cands[j].score < cands[i].score
                || (cands[j].score == cands[i].score && j > i)) {
                continue;
            }
            const qreal smaller = std::min(area(cands[i].box), area(cands[j].box));
            if (smaller > 0 && inter(cands[i].box, cands[j].box) >= 0.5 * smaller) {
                cands[i].keep = false;
                break;
            }
        }
    }
    QVector<FormulaRecord> out;
    for (const QRectF &block : formulaBlocks) {
        const QRectF grown = block.adjusted(-2, -2, 2, 2);
        bool found = false;
        for (const Cand &c : cands) {
            if (!c.keep) continue;
            const qreal i = inter(c.box, grown);
            if (i >= 0.5 * area(c.box) || i >= 0.5 * area(block)) {
                bool duplicate = false;
                for (const FormulaRecord &r : out) {
                    if (r.box == c.box) duplicate = true;
                }
                found = true;
                if (duplicate) continue;
                FormulaRecord r;
                r.page = page;
                r.kind = c.display ? QStringLiteral("display") : QStringLiteral("inline");
                r.box = c.box;
                out.append(r);
            }
        }
        if (!found) {
            FormulaRecord r;
            r.page = page;
            r.kind = QStringLiteral("block");
            r.box = block;
            out.append(r);
        }
    }
    if (everyDisplay || everyInline) {
        for (const Cand &c : cands) {
            if (!c.keep || !(c.display ? everyDisplay : everyInline)) continue;
            const bool known = std::any_of(out.cbegin(), out.cend(), [&](const FormulaRecord &r) {
                return inter(r.box, c.box) >= 0.5 * area(c.box);
            });
            if (known) continue;
            FormulaRecord r;
            r.page = page;
            r.kind = c.display ? QStringLiteral("display") : QStringLiteral("inline");
            r.box = c.box;
            out.append(r);
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const FormulaRecord &a, const FormulaRecord &b) {
        if (a.box.top() != b.box.top()) return a.box.top() < b.box.top();
        return a.box.left() < b.box.left();
    });
    for (int i = 0; i < out.size(); ++i) out[i].index = i;
    return out;
}

bool FormulaEngine::processPage(const QImage &gray, qreal scale, qreal lineCap, int page,
                                const QVector<QRectF> &formulaBlocks, QVector<FormulaRecord> *out,
                                const std::atomic<bool> *cancel, QString *error,
                                const std::function<void(const QVector<FormulaRecord> &, bool)> &partial)
{
    out->clear();
    if (!d->ready) return false;
    QString why;
    QVector<FormulaDetection> detections = detect(gray, scale, cancel, &why);
    detections.removeIf([&](const FormulaDetection &found) {
        return std::any_of(d->excluded.cbegin(), d->excluded.cend(),
                           [&](const QRectF &box) { return box.contains(found.box.center()); });
    });
    if (!why.isEmpty() || (cancel && cancel->load())) {
        if (error) *error = why;
        return false;
    }
    QVector<FormulaRecord> records = assign(detections, formulaBlocks, page, true, true);
    // Crops and displays first: they are what a page shows largest. The many
    // short formulas inside its sentences follow.
    QVector<int> crops, prose;
    for (int i = 0; i < records.size(); ++i) {
        const QPointF center = records.at(i).box.center();
        const bool inSentence = records.at(i).kind == QLatin1String("inline")
            && std::none_of(formulaBlocks.cbegin(), formulaBlocks.cend(), [&](const QRectF &block) {
                   return block.adjusted(-2, -2, 2, 2).contains(center);
               });
        (inSentence ? prose : crops).append(i);
        records[i].partial = true;
    }
    QHash<int, QImage> images;
    // Pass 1: the first reader. Pass 2: the second reads independently.
    auto first = [&](int i) {
        FormulaRecord &r = records[i];
        const QImage image = FormulaImage::cutFormula(gray, scale, r.box, lineCap);
        if (image.isNull()) return true;
        images.insert(i, image);
        const FormulaReading a = read(0, image, cancel, &why);
        if ((cancel && cancel->load()) || !why.isEmpty()) return false;
        r.latexA = FormulaImage::withLetterCase(gray, scale, r.box, a.latex);
        r.probA = a.meanProb;
        r.minA = a.minProb;
        return true;
    };
    auto second = [&](int i) {
        const auto image = images.constFind(i);
        if (image == images.cend()) return true;
        FormulaRecord &r = records[i];
        const QImage crop = image.value();
        const FormulaReading b = read(1, crop, cancel, &why);
        if ((cancel && cancel->load()) || !why.isEmpty()) return false;
        r.latexB = FormulaImage::withLetterCase(gray, scale, r.box, b.latex);
        r.probB = b.meanProb;
        r.minB = b.minProb;
        r.partial = false;
        if (!FormulaLatex::agree(r.latexA, r.latexB)) {
            QVector<QPair<int, FormulaReading>> readings{
                {0, {r.latexA, r.probA, r.minA, 0}}, {1, b}};
            for (const QImage &view : FormulaImage::alternativeViews(crop)) {
                for (int model = 0; model < 2; ++model) {
                    readings.append({model, read(model, view, cancel, &why)});
                    if ((cancel && cancel->load()) || !why.isEmpty()) return false;
                }
            }
            settle(&r, readings);
        }
        const bool display = r.kind != QLatin1String("inline");
        r.matchA = renderMatch(r.latexA, crop, display);
        r.matchB = FormulaLatex::agree(r.latexA, r.latexB) ? r.matchA
                                                            : renderMatch(r.latexB, crop, display);
        return true;
    };
    auto fail = [&] {
        if (error) *error = why;
        return false;
    };
    for (const int i : std::as_const(crops)) {
        if ((cancel && cancel->load()) || !first(i)) return fail();
        if (partial) partial(records, false); // each first reading shows as soon as it exists
    }
    for (const int i : std::as_const(crops)) {
        if ((cancel && cancel->load()) || !second(i)) return fail();
    }
    if (partial && !prose.isEmpty()) partial(records, true);
    for (const int i : std::as_const(prose)) {
        if ((cancel && cancel->load()) || !first(i) || !second(i)) return fail();
    }
    for (int i = 0; i < records.size(); ++i) {
        if (images.contains(i)) out->append(records.at(i));
    }
    for (int i = 0; i < out->size(); ++i) (*out)[i].index = i;
    return true;
}
