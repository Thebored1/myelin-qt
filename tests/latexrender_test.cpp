// LatexRender (MicroTeX + bundled XITS Math): formula-OCR style LaTeX renders
// to tight ARGB32 images, errors never crash, output is deterministic across
// threads, and a typical formula renders well under the 20 ms budget.
//
// Set MYELIN_LATEX_SHEET=/path/sheet.png to write a contact sheet of the
// samples for visual inspection.

#include "latexrender.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QPainter>
#include <QtTest>

#include <atomic>
#include <thread>
#include <vector>

namespace {

const QStringList &samples()
{
    static const QStringList s{
        QStringLiteral("\\frac { 1 } { 2 } ( a + b + c )"),
        QStringLiteral("\\begin{array} { l } { x + y = 5 } \\\\ { 2 x - y = 1 } \\end{array}"),
        QStringLiteral("\\begin{aligned} ( a + b ) ^ { 2 } & = a ^ { 2 } + 2 a b + b ^ { 2 } \\\\ "
                       "& \\geq 4 a b \\end{aligned}"),
        QStringLiteral("\\binom{m}{2} = \\frac { m ( m - 1 ) } { 2 }"),
        QStringLiteral("\\sum_{r=0}^{m-1} \\binom { m } { r } x ^ { r }"),
        QStringLiteral("\\mathbf{r} = x \\mathbf { i } + y \\mathbf { j }"),
        QStringLiteral("\\angle A B C = 9 0 ^ \\circ"),
        QStringLiteral("x \\rightarrow \\infty"),
        QStringLiteral("\\sqrt{x^2+y^2} \\leq \\sqrt [ 3 ] { z }"),
        QStringLiteral("\\operatorname{sin} ^ { 2 } \\theta + \\operatorname { c o s } ^ { 2 } \\theta = 1"),
        QStringLiteral("\\mathrm{(ii)} \\quad \\mathrm { T h u s } \\; x = 2"),
        QStringLiteral("\\textsc{t} ( \\boldsymbol{k} ) = \\mathtt{T}"),
        QStringLiteral("\\lim _ { n \\to \\infty } \\left( 1 + \\frac { 1 } { n } \\right) ^ { n } = e"),
        QStringLiteral("\\int _ { 0 } ^ { \\pi } \\sin x \\, d x = 2"),
        QStringLiteral("f ( x ) = \\begin{cases} x ^ { 2 } & x \\geq 0 \\\\ - x & x < 0 \\end{cases}"),
        QStringLiteral("\\begin{pmatrix} a & b \\\\ c & d \\end{pmatrix} ^ { - 1 }"),
        QStringLiteral("\\triangle A B C \\cong \\triangle D E F , \\quad \\overline { A B } \\parallel \\overline { D E }"),
        QStringLiteral("\\alpha + \\beta + \\gamma = 1 8 0 ^ { \\circ }"),
        QStringLiteral("\\operatorname*{lim\\,sup} _ { n } a _ { n } \\tag{3}"),
        QStringLiteral("\\begin{align*} x & = 1 \\\\ y & = 2 \\end{align*}"),
    };
    return s;
}

constexpr qreal kSize = 32;

QImage contactSheet(const QList<QImage> &images)
{
    int w = 0, h = 8;
    for (const QImage &img : images) {
        w = qMax(w, img.width());
        h += img.height() + 12;
    }
    QImage sheet(w + 16, h, QImage::Format_ARGB32_Premultiplied);
    sheet.fill(Qt::white);
    QPainter p(&sheet);
    int y = 8;
    for (const QImage &img : images) {
        p.drawImage(8, y, img);
        p.setPen(QColor(220, 220, 220));
        p.drawLine(0, y + img.height() + 6, sheet.width(), y + img.height() + 6);
        y += img.height() + 12;
    }
    return sheet;
}

} // namespace

class LatexRenderTest : public QObject {
    Q_OBJECT

private slots:
    void fontLoads() { QVERIFY(LatexRender::available()); }

    void rendersSamples()
    {
        QList<QImage> images;
        for (const QString &tex : samples()) {
            const LatexRender::Result r = LatexRender::render(tex, kSize);
            QVERIFY2(r.error.isEmpty(), qPrintable(tex + QStringLiteral(" -> ") + r.error));
            QVERIFY2(!r.image.isNull(), qPrintable(tex));
            QCOMPARE(r.image.format(), QImage::Format_ARGB32_Premultiplied);
            QCOMPARE(r.image.devicePixelRatio(), 1.0);
            // Plausible: at least a glyph tall, no taller than a few lines,
            // wider than one glyph and shorter than a page.
            QVERIFY2(r.image.height() >= kSize * 0.5 && r.image.height() <= kSize * 8,
                     qPrintable(tex + QStringLiteral(" h=%1").arg(r.image.height())));
            QVERIFY2(r.image.width() >= kSize && r.image.width() <= kSize * 40,
                     qPrintable(tex + QStringLiteral(" w=%1").arg(r.image.width())));
            QVERIFY2(r.baseline > 0 && r.baseline <= r.image.height(),
                     qPrintable(tex + QStringLiteral(" baseline=%1").arg(r.baseline)));
            images.append(r.image);
        }
        // Multi-row constructs are taller than single-line formulas.
        QVERIFY(images.at(1).height() > images.at(7).height() * 1.5);  // array
        QVERIFY(images.at(2).height() > images.at(7).height() * 1.5);  // aligned
        QVERIFY(images.at(0).height() > images.at(7).height() * 1.3);  // fraction
        const QString sheet = qEnvironmentVariable("MYELIN_LATEX_SHEET");
        if (!sheet.isEmpty()) QVERIFY(contactSheet(images).save(sheet));
    }

    void tightAndScaled()
    {
        const LatexRender::Result small = LatexRender::render(QStringLiteral("x + y"), 16);
        const LatexRender::Result big = LatexRender::render(QStringLiteral("x + y"), 64);
        QVERIFY(small.error.isEmpty() && big.error.isEmpty());
        const qreal ratio = qreal(big.image.width()) / small.image.width();
        QVERIFY2(ratio > 3.3 && ratio < 4.7, qPrintable(QString::number(ratio)));
        // Cropped to the ink (1 px margin): "x + y" at 64 px is roughly
        // 2.4 em wide and well under 1 em tall.
        QVERIFY(big.image.width() < 64 * 3.2);
        QVERIFY(big.image.height() < 64);
        // Edge rows/columns are the margin: transparent.
        const QImage &img = big.image;
        for (int x = 0; x < img.width(); ++x) {
            QCOMPARE(qAlpha(img.pixel(x, 0)), 0);
            QCOMPARE(qAlpha(img.pixel(x, img.height() - 1)), 0);
        }
    }

    void displayStyle()
    {
        const QString sum = QStringLiteral("\\sum_{r=0}^{m-1} r");
        const LatexRender::Result inl = LatexRender::render(sum, kSize);
        const LatexRender::Result disp = LatexRender::render(sum, kSize, Qt::black,
                                                             Qt::transparent, true);
        const LatexRender::Result wrapped = LatexRender::render(
            QStringLiteral("\\[") + sum + QStringLiteral("\\]"), kSize);
        QVERIFY(inl.error.isEmpty() && disp.error.isEmpty() && wrapped.error.isEmpty());
        // Limits above/below in display style: taller and narrower.
        QVERIFY(disp.image.height() > inl.image.height() * 1.4);
        QVERIFY(disp.image.width() < inl.image.width());
        QCOMPARE(wrapped.image, disp.image);
    }

    void inkAndPaper()
    {
        const LatexRender::Result r = LatexRender::render(
            QStringLiteral("\\blacksquare"), 40, QColor(200, 30, 40), QColor(Qt::white));
        QVERIFY(r.error.isEmpty());
        QCOMPARE(r.image.pixelColor(0, 0), QColor(Qt::white));
        const QColor mid = r.image.pixelColor(r.image.width() / 2, r.image.height() / 2);
        QCOMPARE(mid, QColor(200, 30, 40));
        const LatexRender::Result clear = LatexRender::render(QStringLiteral("\\blacksquare"), 40);
        QCOMPARE(clear.image.pixelColor(0, 0).alpha(), 0);
        QCOMPARE(clear.image.pixelColor(clear.image.width() / 2, clear.image.height() / 2),
                 QColor(Qt::black));
    }

    void rewrites()
    {
        using LatexRender::normalize;
        QCOMPARE(normalize(QStringLiteral("\\textsc{t}")), QStringLiteral("\\mathrm{t}"));
        QCOMPARE(normalize(QStringLiteral("\\boldsymbol{k}+\\bm{x}+\\pmb y")),
                 QStringLiteral("\\mathbfit{k}+\\mathbfit{x}+\\mathbfit y"));
        QCOMPARE(normalize(QStringLiteral("x \\tag{1}")), QStringLiteral("x"));
        QCOMPARE(normalize(QStringLiteral("x \\label{eq:1} \\nonumber")), QStringLiteral("x"));
        QCOMPARE(normalize(QStringLiteral("$$x$$")), QStringLiteral("x"));
        QCOMPARE(normalize(QStringLiteral("\\begin{align*}a\\end{align*}")),
                 QStringLiteral("\\begin{align}a\\end{align}"));
        QCOMPARE(normalize(QStringLiteral("\\begin{alignat*}{2}a\\end{alignat*}")),
                 QStringLiteral("\\begin{aligned}a\\end{aligned}"));
        QCOMPARE(normalize(QStringLiteral("\\operatorname*{arg\\,max}_x")),
                 QStringLiteral("\\mathop{\\mathrm{arg\\,max}}\\limits _x"));
        QCOMPARE(normalize(QStringLiteral("\\textcolor{red}{x}")), QStringLiteral("{x}"));
        // Escaped backslash before a renamed name is a line break, not \S.
        QCOMPARE(normalize(QStringLiteral("a \\\\S")), QStringLiteral("a \\\\S"));
        QCOMPARE(normalize(QStringLiteral("\\Phi \\S")), QStringLiteral("\\Phi §"));
    }

    void errorsNeverCrash()
    {
        const QStringList bad{
            QString(),
            QStringLiteral("   "),
            QStringLiteral("\\frac{1}{"),
            QStringLiteral("}}}{{{"),
            QStringLiteral("\\foo{x}"),
            QStringLiteral("\\mathrm{\\foo}"),
            QStringLiteral("\\begin{nonsense} x \\end{nonsense}"),
            QStringLiteral("\\end{array}"),
            QStringLiteral("\\def\\a{\\a}\\a"),
            QStringLiteral("\\newcommand{\\x}{y} \\x"),
            QStringLiteral("x & y"),
            QStringLiteral("\\left( x"),
            QStringLiteral("\\sqrt"),
            QStringLiteral("^^^^"),
            QString(9000, QLatin1Char('x')),
        };
        for (const QString &tex : bad) {
            const LatexRender::Result r = LatexRender::render(tex, kSize);
            QVERIFY2(!r.error.isEmpty() || !r.image.isNull(), qPrintable(tex.left(40)));
            if (!r.error.isEmpty()) QVERIFY(r.image.isNull());
        }
        // These must be reported as errors, not drawn.
        for (const char *tex : {"", "\\frac{1}{", "}}}{{{", "\\foo{x}", "\\mathrm{\\foo}",
                                "\\begin{nonsense} x \\end{nonsense}", "\\def\\a{\\a}\\a"}) {
            const LatexRender::Result r = LatexRender::render(QString::fromLatin1(tex), kSize);
            QVERIFY2(!r.error.isEmpty(), tex);
        }
        QVERIFY(!LatexRender::render(QStringLiteral("x"), 0).error.isEmpty());
        QVERIFY(!LatexRender::render(QStringLiteral("x"), -5).error.isEmpty());
        // Still healthy afterwards.
        QVERIFY(LatexRender::render(samples().first(), kSize).error.isEmpty());
    }

    void threadsAreSerialisedAndDeterministic()
    {
        QList<QImage> reference;
        for (const QString &tex : samples()) reference.append(LatexRender::render(tex, 24).image);
        std::atomic<int> mismatches{0};
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&] {
                for (int round = 0; round < 3; ++round) {
                    for (int i = 0; i < samples().size(); ++i) {
                        const LatexRender::Result r = LatexRender::render(samples().at(i), 24);
                        if (r.image != reference.at(i)) ++mismatches;
                    }
                }
            });
        }
        for (std::thread &t : threads) t.join();
        QCOMPARE(mismatches.load(), 0);
    }

    void speed()
    {
        // Warm-up (font already loaded by the earlier tests).
        for (const QString &tex : samples()) LatexRender::render(tex, kSize);
        constexpr int rounds = 10;
        QElapsedTimer t;
        qint64 worst = 0;
        t.start();
        for (int round = 0; round < rounds; ++round) {
            for (const QString &tex : samples()) {
                QElapsedTimer one;
                one.start();
                LatexRender::render(tex, kSize);
                worst = qMax(worst, one.nsecsElapsed());
            }
        }
        const double avgMs = t.nsecsElapsed() / 1e6 / (rounds * samples().size());
        qInfo("latex render: %.3f ms average, %.3f ms worst (%lld formulas at %g px)", avgMs,
              worst / 1e6, qint64(rounds * samples().size()), kSize);
        QVERIFY2(avgMs < 20, qPrintable(QString::number(avgMs)));
    }
};

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    // Font load cost is measured before anything else touches MicroTeX.
    QGuiApplication app(argc, argv);
    QElapsedTimer t;
    t.start();
    const bool ok = LatexRender::available();
    qInfo("latex font load: %.2f ms (ok=%d)", t.nsecsElapsed() / 1e6, int(ok));
    LatexRenderTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "latexrender_test.moc"
