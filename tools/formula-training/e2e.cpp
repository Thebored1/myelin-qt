// e2e <pdf> <u.tsv> <first> <last|0> pages...: the app's own page pipeline on the display formulas of chosen scans
#include "formulaengine.h"
#include "formulastore.h"
#include "pdfiumlib.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <cstring>
int main(int c, char **v)
{
    QApplication app(c, v); app.setApplicationName("Myelin Notes"); app.setOrganizationName("Myelin");
    FormulaEngine e; QString error; if (!e.init(&error)) { puts(qPrintable(error)); return 1; }
    QHash<int, QVector<QRectF>> blocks; QFile t(v[2]); t.open(QIODevice::ReadOnly);
    for (const QByteArray &l : t.readAll().split('\n')) { const auto p = l.split('\t'); if (p.size() < 5 || !p[0].endsWith("_d")) continue; blocks[p[0].left(3).toInt()].append(QRectF(QPointF(p[1].toDouble(), p[2].toDouble()), QPointF(p[3].toDouble(), p[4].toDouble()))); }
    const Pdfium::Api *pdf = Pdfium::api(); FPDF_DOCUMENT doc = pdf->LoadDocument(v[1], nullptr); const qreal s = 4.0;
    for (int k = 3; k < c; ++k) {
        const int p = atoi(v[k]); FPDF_PAGE page = pdf->LoadPage(doc, p - 1); const int w = qRound(pdf->GetPageWidthF(page) * s), h = qRound(pdf->GetPageHeightF(page) * s);
        FPDF_BITMAP bm = pdf->BitmapCreate(w, h, 0); pdf->BitmapFillRect(bm, 0, 0, w, h, 0xFFFFFFFFu); pdf->RenderPageBitmap(bm, page, 0, 0, w, h, 0, 0);
        QImage rgb(w, h, QImage::Format_RGB32); const int st = pdf->BitmapGetStride(bm); const uchar *src = static_cast<const uchar *>(pdf->BitmapGetBuffer(bm));
        for (int y = 0; y < h; ++y) std::memcpy(rgb.scanLine(y), src + qsizetype(y) * st, size_t(w) * 4);
        pdf->BitmapDestroy(bm); pdf->ClosePage(page);
        QElapsedTimer clock; clock.start(); QVector<FormulaRecord> out; if (!e.processPage(rgb.convertToFormat(QImage::Format_Grayscale8), s, 12, p, blocks.value(p), &out, nullptr, &error)) { fprintf(stderr, "%s\n", qPrintable(error)); return 3; }
        for (const FormulaRecord &r : out) printf("%d\t%.1f\t%.1f\t%.1f\t%.1f\t%s\t%d\t%d\t%d\t%s\n", p, r.box.left(), r.box.top(), r.box.right(), r.box.bottom(), qPrintable(r.kind), int(FormulaStatus::of(r, nullptr)), r.votesA, r.votesB, qPrintable(r.best().replace('\n', ' ')));
        fprintf(stderr, "page %d: %d formulas %.1f s\n", p, int(out.size()), clock.elapsed() / 1000.0); fflush(stdout);
    }
}
