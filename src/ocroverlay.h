#pragma once

#include "ocr.h"

#include <QImage>
#include <QVector>

// Lettering laid over a picture (a white title on a painting, a caption on a
// photo) that page OCR finds nothing in. The near-white and near-black pixels
// are cut out at a few thresholds, each cut-out is read on its own, and the
// best reading is kept if the others or a high score back it up. Pure: the
// recognizer itself is called by Ocr::recognizePicture.
namespace OcrOverlay {

inline constexpr int kThresholds[] = {170, 190, 210};

// Black lettering on white: the pixels at least `threshold` bright in every
// channel (light), or as dark (dark). Null when they are too few or too many
// to be lettering, so blank pictures cost no recognition. `image` is RGB32;
// the mask is scaled by `scale` around a margin of kMargin image pixels.
inline constexpr int kMargin = 15;
QImage mask(const QImage &image, bool light, int threshold, qreal scale);

// The words to trust, from one reading per threshold (boxes in image pixels).
QVector<OcrWord> choose(const QVector<QVector<OcrWord>> &light,
                        const QVector<QVector<OcrWord>> &dark);

// Fills text, paragraphs and words of `page` in reading order.
void compose(const QVector<OcrWord> &words, OcrPage *page);

} // namespace OcrOverlay
