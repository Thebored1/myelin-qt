#pragma once

#include <QImage>
#include <QMutex>
#include <QRectF>
#include <QString>

#include "fpdf_edit.h"
#include "fpdf_text.h"
#include "fpdfview.h"

// Direct access to pdfium (third_party/pdfium, BSD/Apache) for geometry that
// QtPdf does not expose: per-character boxes, font sizes and weights, and
// image/path object bounds. QtPdf keeps rendering and selection.
//
// The library is loaded at runtime (LoadLibrary on Windows, dlopen with
// RTLD_LOCAL | RTLD_DEEPBIND on ELF): it carries its own FreeType, and its
// symbols must never replace the FreeType Qt uses for fonts (or the other way
// round). pdfium is not thread-safe, so every use holds Pdfium::mutex().
namespace Pdfium {

struct Api
{
    decltype(&::FPDF_InitLibrary) InitLibrary = nullptr;
    decltype(&::FPDF_LoadDocument) LoadDocument = nullptr;
    decltype(&::FPDF_CloseDocument) CloseDocument = nullptr;
    decltype(&::FPDF_GetPageCount) GetPageCount = nullptr;
    decltype(&::FPDF_LoadPage) LoadPage = nullptr;
    decltype(&::FPDF_ClosePage) ClosePage = nullptr;
    decltype(&::FPDF_GetPageWidthF) GetPageWidthF = nullptr;
    decltype(&::FPDF_GetPageHeightF) GetPageHeightF = nullptr;
    decltype(&::FPDFText_LoadPage) TextLoadPage = nullptr;
    decltype(&::FPDFText_ClosePage) TextClosePage = nullptr;
    decltype(&::FPDFText_CountChars) TextCountChars = nullptr;
    decltype(&::FPDFText_GetText) TextGetText = nullptr;
    decltype(&::FPDFText_GetUnicode) TextGetUnicode = nullptr;
    decltype(&::FPDFText_IsGenerated) TextIsGenerated = nullptr;
    decltype(&::FPDFText_GetLooseCharBox) TextGetLooseCharBox = nullptr;
    decltype(&::FPDFText_GetFontWeight) TextGetFontWeight = nullptr;
    decltype(&::FPDFText_GetCharAngle) TextGetCharAngle = nullptr;
    decltype(&::FPDFText_GetFontInfo) TextGetFontInfo = nullptr;
    decltype(&::FPDFPage_CountObjects) PageCountObjects = nullptr;
    decltype(&::FPDFPage_GetObject) PageGetObject = nullptr;
    decltype(&::FPDFPageObj_GetType) PageObjGetType = nullptr;
    decltype(&::FPDFPageObj_GetBounds) PageObjGetBounds = nullptr;
    decltype(&::FPDFBitmap_Create) BitmapCreate = nullptr;
    decltype(&::FPDFBitmap_FillRect) BitmapFillRect = nullptr;
    decltype(&::FPDFBitmap_GetBuffer) BitmapGetBuffer = nullptr;
    decltype(&::FPDFBitmap_GetStride) BitmapGetStride = nullptr;
    decltype(&::FPDFBitmap_Destroy) BitmapDestroy = nullptr;
    decltype(&::FPDF_RenderPageBitmap) RenderPageBitmap = nullptr;
};

// nullptr when the library is missing or incomplete; loaded once.
const Api *api();
QString loadError();
QMutex &mutex();

// The page's text with exactly one entry per character index, so that entry i
// belongs to box i. FPDFText_GetText leaves out characters without a code (a
// tall bracket built from pieces), which shifts everything after them; here
// they are U+FFFE, as in QtPdf's text. The caller holds mutex().
QString pageText(FPDF_TEXTPAGE page);

// `box` (page points, top-left origin) of `page`, rendered at `scale` pixels
// per point by pdfium's own offset render. QtPdf's clipped render
// (QPdfDocumentRenderOptions::setScaledClipRect) shows the wrong region of
// scanned pages at small scales; this does not. The caller holds mutex().
QImage renderRegion(FPDF_DOCUMENT document, int page, const QRectF &box, qreal scale);
// Same, opening and closing the file (takes mutex()).
QImage renderRegion(const QString &path, int page, const QRectF &box, qreal scale);

} // namespace Pdfium
