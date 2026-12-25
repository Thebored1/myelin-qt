// cut <outdir> <pdf> <tsv: name|page x0 y0 x1 y1 ...>: the app's crop of every listed box
#include "formulaengine.h"
#include "pdfiumlib.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <cstring>
int main(int c, char **v)
{
    QApplication app(c, v); QDir().mkpath(v[1]); const Pdfium::Api *pdf = Pdfium::api(); FPDF_DOCUMENT doc = pdf->LoadDocument(v[2], nullptr); const qreal s = 4.0;
    QFile t(v[3]); t.open(QIODevice::ReadOnly); int last = -1; QImage gray;
    for (const QByteArray &l : t.readAll().split('\n')) { const auto q = l.split('\t'); if (q.size() < 5) continue; const int p = q[0].left(3).toInt();
        if (p != last) { last = p; FPDF_PAGE page = pdf->LoadPage(doc, p - 1); const int w = qRound(pdf->GetPageWidthF(page) * s), h = qRound(pdf->GetPageHeightF(page) * s);
            FPDF_BITMAP bm = pdf->BitmapCreate(w, h, 0); pdf->BitmapFillRect(bm, 0, 0, w, h, 0xFFFFFFFFu); pdf->RenderPageBitmap(bm, page, 0, 0, w, h, 0, 0); QImage rgb(w, h, QImage::Format_RGB32); const int st = pdf->BitmapGetStride(bm); const uchar *src = static_cast<const uchar *>(pdf->BitmapGetBuffer(bm));
            for (int y = 0; y < h; ++y) std::memcpy(rgb.scanLine(y), src + qsizetype(y) * st, size_t(w) * 4); pdf->BitmapDestroy(bm); pdf->ClosePage(page); gray = rgb.convertToFormat(QImage::Format_Grayscale8); }
        const QImage crop = FormulaImage::cutFormula(gray, s, QRectF(QPointF(q[1].toDouble(), q[2].toDouble()), QPointF(q[3].toDouble(), q[4].toDouble())), 12); if (!crop.isNull()) crop.save(QString(v[1]) + "/" + q[0] + ".png"); }
}
