// dump <out dir> <pdf> <first> <last>: the app's own render, detection and crops, page by page
#include "formulaengine.h"
#include "pdfiumlib.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QMutexLocker>
#include <cstring>
int main(int c, char **v)
{
    QApplication app(c, v); app.setApplicationName("Myelin Notes"); app.setOrganizationName("Myelin");
    FormulaEngine e; QString error; if (!e.init(&error)) { puts(qPrintable(error)); return 1; }
    const Pdfium::Api *pdf = Pdfium::api(); if (!pdf) return 2;
    const QString out = v[1]; QDir().mkpath(out);
    FPDF_DOCUMENT doc = pdf->LoadDocument(v[2], nullptr);
    const bool halves = c > 5; // also detect on each half of a two-up scan
    for (int p = atoi(v[3]); p <= atoi(v[4]); ++p) {
        FPDF_PAGE page = pdf->LoadPage(doc, p - 1); const qreal W = pdf->GetPageWidthF(page), H = pdf->GetPageHeightF(page);
        const qreal s = 4.0; const int w = qRound(W * s), h = qRound(H * s);
        FPDF_BITMAP bm = pdf->BitmapCreate(w, h, 0); pdf->BitmapFillRect(bm, 0, 0, w, h, 0xFFFFFFFFu); pdf->RenderPageBitmap(bm, page, 0, 0, w, h, 0, 0);
        QImage rgb(w, h, QImage::Format_RGB32); const int st = pdf->BitmapGetStride(bm); const uchar *src = static_cast<const uchar *>(pdf->BitmapGetBuffer(bm));
        for (int y = 0; y < h; ++y) std::memcpy(rgb.scanLine(y), src + qsizetype(y) * st, size_t(w) * 4);
        pdf->BitmapDestroy(bm); pdf->ClosePage(page); const QImage gray = rgb.convertToFormat(QImage::Format_Grayscale8);
        QVector<FormulaDetection> d;
        if (!halves) d = e.detect(gray, s, nullptr, &error);
        else for (int side = 0; side < 2; ++side) {
            const int x0 = side ? w / 2 : 0; const QImage part = gray.copy(x0, 0, w / 2, h);
            // only the printed band: a spread is far wider than tall
            int top = h, bottom = 0; for (int y = 0; y < h; ++y) { const uchar *l = part.constScanLine(y); int ink = 0; for (int x = 0; x < part.width(); ++x) ink += l[x] < 128; if (ink > 8) { top = qMin(top, y); bottom = qMax(bottom, y); } }
            if (bottom <= top) continue; top = qMax(0, top - 40); bottom = qMin(h, bottom + 40);
            for (FormulaDetection f : e.detect(part.copy(0, top, part.width(), bottom - top), s, nullptr, &error)) { f.box.translate(x0 / s, top / s); d.append(f); }
        }
        const auto r = FormulaEngine::assign(d, {QRectF(0, 0, W, H)}, p);
        for (const auto &f : r) { if (f.kind == "block") continue;
            const QImage crop = FormulaImage::cutFormula(gray, s, f.box, 12); if (crop.isNull()) continue;
            const QString name = QString("%1_%2_%3_%4").arg(p, 3, 10, QChar('0')).arg(int(f.box.top()), 3, 10, QChar('0')).arg(int(f.box.left()), 3, 10, QChar('0')).arg(f.kind == "inline" ? "i" : "d");
            crop.save(out + "/" + name + ".png"); printf("%s\t%.1f\t%.1f\t%.1f\t%.1f\n", qPrintable(name), f.box.left(), f.box.top(), f.box.right(), f.box.bottom());
        } fflush(stdout);
    }
}
