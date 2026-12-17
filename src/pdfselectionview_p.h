#pragma once

#include <QChar>
#include <QSizeF>

class QPdfView;

namespace PdfSelectionDetail {
bool wordChar(QChar c);
QSizeF scaledPageSize(const QPdfView *view, int page);
} // namespace PdfSelectionDetail
