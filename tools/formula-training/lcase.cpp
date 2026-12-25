#include "formulaengine.h"
#include "pdfiumlib.h"
#include <QApplication>
#include <QFile>
#include <QRegularExpression>
#include <cstring>
int main(int c, char **v)
{
    QApplication app(c, v); const Pdfium::Api *pdf = Pdfium::api(); FPDF_DOCUMENT doc = pdf->LoadDocument(v[1], nullptr); const qreal s = 4.0; QHash<QString, QString> R; { QFile r(v[3]); r.open(QIODevice::ReadOnly); for (const auto &l : r.readAll().split('\n')) { const auto q = l.split('\t'); if (q.size() > 1) R[q[0]] = q[1]; } }
    QFile t(v[2]); t.open(QIODevice::ReadOnly); int last = -1; QImage gray; const QRegularExpression lone("^\\s*([cosuvwxzCOSUVWXZ])\\s*(?:\\^\\s*\\{(?:\\s*\\\\prime)+\\s*\\}\\s*)?\\s*[.,;:]*\\s*$");
    for (const QByteArray &l : t.readAll().split('\n')) { const auto q = l.split('\t'); if (q.size() < 5 || !lone.match(R.value(q[0])).hasMatch()) continue; const int p = q[0].left(3).toInt();
        if (p != last) { last = p; FPDF_PAGE page = pdf->LoadPage(doc, p - 1); const int w = qRound(pdf->GetPageWidthF(page) * s), h = qRound(pdf->GetPageHeightF(page) * s); FPDF_BITMAP bm = pdf->BitmapCreate(w, h, 0); pdf->BitmapFillRect(bm, 0, 0, w, h, 0xFFFFFFFFu); pdf->RenderPageBitmap(bm, page, 0, 0, w, h, 0, 0); QImage rgb(w, h, QImage::Format_RGB32); const int st = pdf->BitmapGetStride(bm); const uchar *src = static_cast<const uchar *>(pdf->BitmapGetBuffer(bm)); for (int y = 0; y < h; ++y) std::memcpy(rgb.scanLine(y), src + qsizetype(y) * st, size_t(w) * 4); pdf->BitmapDestroy(bm); pdf->ClosePage(page); gray = rgb.convertToFormat(QImage::Format_Grayscale8); }
        printf("%s\t%s\t%s\n", q[0].constData(), qPrintable(R[q[0]]), qPrintable(FormulaImage::withLetterCase(gray, s, QRectF(QPointF(q[1].toDouble(), q[2].toDouble()), QPointF(q[3].toDouble(), q[4].toDouble())), R[q[0]]))); }
}
