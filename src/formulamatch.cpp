#include "formulaengine.h"

#include "latexrender.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

// Render-and-compare: the reading is rendered (MicroTeX, Times-like XITS
// Math) and laid over the scan crop. Both inks are cut to their bounding
// boxes and stretched into the same frame, then compared with a chamfer
// F-measure: the share of rendered ink lying near scan ink (precision) and of
// scan ink lying near rendered ink (recall). A wrong or missing symbol leaves
// ink on one side with nothing near it on the other. Typeface and spacing
// differences stay within the tolerance.

namespace {

constexpr int kFrameHeight = 64;
constexpr int kTolerance = 3;      // pixels at kFrameHeight
constexpr int kInk = 160;

// Ink bounding box of a grayscale image (dark < kInk); null if none.
QRect inkBox(const QImage &gray)
{
    int x0 = gray.width(), y0 = gray.height(), x1 = -1, y1 = -1;
    for (int y = 0; y < gray.height(); ++y) {
        const uchar *row = gray.constScanLine(y);
        for (int x = 0; x < gray.width(); ++x) {
            if (row[x] >= kInk) continue;
            x0 = std::min(x0, x);
            x1 = std::max(x1, x);
            y0 = std::min(y0, y);
            y1 = std::max(y1, y);
        }
    }
    return x1 < 0 ? QRect() : QRect(QPoint(x0, y0), QPoint(x1, y1));
}

// Binary ink mask of `gray` scaled into w x h.
QVector<uchar> mask(const QImage &gray, int w, int h)
{
    const QImage small = gray.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                             .convertToFormat(QImage::Format_Grayscale8);
    QVector<uchar> m(w * h);
    for (int y = 0; y < h; ++y) {
        const uchar *row = small.constScanLine(y);
        for (int x = 0; x < w; ++x) m[y * w + x] = row[x] < 200 ? 1 : 0;
    }
    return m;
}

// Chessboard distance to the nearest ink, capped (two-pass transform).
QVector<int> distance(const QVector<uchar> &m, int w, int h)
{
    const int far = 1 << 20;
    QVector<int> d(w * h);
    for (int i = 0; i < w * h; ++i) d[i] = m[i] ? 0 : far;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int &v = d[y * w + x];
            if (x > 0) v = std::min(v, d[y * w + x - 1] + 1);
            if (y > 0) {
                v = std::min(v, d[(y - 1) * w + x] + 1);
                if (x > 0) v = std::min(v, d[(y - 1) * w + x - 1] + 1);
                if (x + 1 < w) v = std::min(v, d[(y - 1) * w + x + 1] + 1);
            }
        }
    }
    for (int y = h - 1; y >= 0; --y) {
        for (int x = w - 1; x >= 0; --x) {
            int &v = d[y * w + x];
            if (x + 1 < w) v = std::min(v, d[y * w + x + 1] + 1);
            if (y + 1 < h) {
                v = std::min(v, d[(y + 1) * w + x] + 1);
                if (x + 1 < w) v = std::min(v, d[(y + 1) * w + x + 1] + 1);
                if (x > 0) v = std::min(v, d[(y + 1) * w + x - 1] + 1);
            }
        }
    }
    return d;
}

} // namespace

double FormulaEngine::renderMatch(const QString &latex, const QImage &crop, bool display)
{
    if (latex.trimmed().isEmpty() || crop.isNull()) return -1;
    const QImage scan = crop.format() == QImage::Format_Grayscale8
        ? crop : crop.convertToFormat(QImage::Format_Grayscale8);
    const QRect scanBox = inkBox(scan);
    if (scanBox.isEmpty()) return -1;
    // Body text in the crop is ~40 px (10 pt at 288 dpi); size is only a
    // starting point since both inks are stretched into one frame.
    const LatexRender::Result r = LatexRender::render(latex, 40.0, Qt::black, Qt::white, display);
    if (!r.error.isEmpty() || r.image.isNull()) return -1;
    const QImage rendered = r.image.convertToFormat(QImage::Format_Grayscale8);
    const QRect renderBox = inkBox(rendered);
    if (renderBox.isEmpty()) return -1;

    const double scanAspect = double(scanBox.width()) / scanBox.height();
    const double renderAspect = double(renderBox.width()) / renderBox.height();
    // Shape check: a reading with a missing line or term has another aspect.
    const double aspect = std::min(scanAspect, renderAspect) / std::max(scanAspect, renderAspect);

    const int h = kFrameHeight;
    const int w = std::clamp(int(std::lround(h * scanAspect)), 8, 2000);
    const QVector<uchar> a = mask(scan.copy(scanBox), w, h);
    const QVector<uchar> b = mask(rendered.copy(renderBox), w, h);
    const QVector<int> da = distance(a, w, h);
    const QVector<int> db = distance(b, w, h);
    qint64 inkA = 0, inkB = 0, nearA = 0, nearB = 0;
    for (int i = 0; i < w * h; ++i) {
        if (a[i]) {
            ++inkA;
            if (db[i] <= kTolerance) ++nearA;
        }
        if (b[i]) {
            ++inkB;
            if (da[i] <= kTolerance) ++nearB;
        }
    }
    if (inkA == 0 || inkB == 0) return 0;
    const double recall = double(nearA) / inkA;
    const double precision = double(nearB) / inkB;
    const double f = precision + recall > 0 ? 2 * precision * recall / (precision + recall) : 0;
    // Aspect mismatch beyond typeface spacing (~25%) lowers the score.
    const double shape = std::clamp((aspect - 0.5) / 0.25, 0.0, 1.0);
    return f * shape;
}
