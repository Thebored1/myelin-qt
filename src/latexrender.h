#pragma once

#include <QColor>
#include <QImage>
#include <QString>

// LaTeX math -> QImage, rendered by the vendored MicroTeX (third_party/microtex,
// MIT) with the XITS Math font (OFL 1.1, Times-like) compiled in as a Qt
// resource. Offline, deterministic (glyphs are drawn from font outlines, no
// system fonts or hinting involved for anything the math font covers).
//
// Thread safety: callable from any thread. MicroTeX keeps global state, so
// parse + paint are serialised by one mutex inside latexrender.cpp; the font
// is loaded once per process on first use.
namespace LatexRender {

// True when the bundled math font loaded (the first call loads it).
bool available();

struct Result {
    QImage image;   // ARGB32_Premultiplied, devicePixelRatio 1; null on error
    QString error;  // empty on success
    qreal baseline = 0; // y of the formula baseline, in image pixels from the top
};

// Renders `latex` (math mode, no surrounding $...$ needed; OCR-model spacing
// such as `\frac { 1 } { 2 }` is fine) with a text size of `pixelSize`
// pixels. The image is cropped to the ink with a 1 px margin. `display`
// selects display style (big operators with limits above/below, full-size
// fractions); otherwise inline text style. Parse errors and unknown commands
// return an error string, never throw or abort.
Result render(const QString &latex, qreal pixelSize, const QColor &ink = Qt::black,
              const QColor &paper = Qt::transparent, bool display = false);

// The string actually handed to MicroTeX after the compatibility rewrites
// (exposed for tests and diagnostics).
QString normalize(const QString &latex);

} // namespace LatexRender
