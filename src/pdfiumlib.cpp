#include "pdfiumlib.h"

#include <QFile>
#include <QMutexLocker>

#include <cstring>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QVector>
#include <QStringList>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <mutex>

namespace Pdfium {
namespace {

Api g_api;
bool g_ok = false;
QString g_error;
std::once_flag g_once;

QString libraryName()
{
#if defined(Q_OS_WIN)
    return QStringLiteral("pdfium.dll");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("libpdfium.dylib");
#else
    return QStringLiteral("libpdfium.so");
#endif
}

QStringList candidates()
{
    const QString name = libraryName();
    QStringList paths;
    const QString env = qEnvironmentVariable("MYELIN_PDFIUM");
    if (!env.isEmpty()) paths << env;
    if (QCoreApplication::instance()) {
        const QString dir = QCoreApplication::applicationDirPath();
        paths << dir + QLatin1Char('/') + name
              << dir + QStringLiteral("/../lib/myelin-notes/") + name
              << dir + QStringLiteral("/../lib/") + name
              << dir + QStringLiteral("/lib/") + name;
    }
#ifdef MYELIN_PDFIUM_SOURCE_PATH
    paths << QStringLiteral(MYELIN_PDFIUM_SOURCE_PATH);
#endif
    return paths;
}

#ifdef Q_OS_WIN
using LibraryHandle = HMODULE;

LibraryHandle openLibrary(const QString &path, QString *error)
{
    const QString native = QDir::toNativeSeparators(path);
    HMODULE handle = LoadLibraryW(reinterpret_cast<const wchar_t *>(native.utf16()));
    if (!handle) {
        *error = QStringLiteral("Could not load %1").arg(path);
    }
    return handle;
}

void *symbol(LibraryHandle handle, const char *name)
{
    return reinterpret_cast<void *>(GetProcAddress(handle, name));
}

void closeLibrary(LibraryHandle handle)
{
    if (handle) FreeLibrary(handle);
}
#else
using LibraryHandle = void *;

LibraryHandle openLibrary(const QString &path, QString *error)
{
    int flags = RTLD_NOW | RTLD_LOCAL;
#if defined(RTLD_DEEPBIND) && !defined(MYELIN_SANITIZE)
    // RTLD_DEEPBIND keeps pdfium's bundled FreeType isolated, but the
    // sanitizer runtime rejects combining it with ASan.
    flags |= RTLD_DEEPBIND;
#endif
    void *handle = dlopen(QFile::encodeName(path).constData(), flags);
    if (!handle) {
        const char *message = dlerror();
        *error = message ? QString::fromLocal8Bit(message)
                         : QStringLiteral("Could not load %1").arg(path);
    }
    return handle;
}

void *symbol(LibraryHandle handle, const char *name)
{
    return dlsym(handle, name);
}

void closeLibrary(LibraryHandle handle)
{
    if (handle) dlclose(handle);
}
#endif

template <typename T>
bool resolve(LibraryHandle handle, T &slot, const char *name)
{
    slot = reinterpret_cast<T>(symbol(handle, name));
    if (!slot) {
        g_error = QStringLiteral("%1 lacks %2").arg(libraryName(), QLatin1String(name));
    }
    return slot != nullptr;
}

void load()
{
    LibraryHandle handle = nullptr;
    const QString name = libraryName();
    for (const QString &path : candidates()) {
        if (!QFileInfo::exists(path)) continue;
        QString openError;
        handle = openLibrary(path, &openError);
        if (handle) break;
        g_error = openError;
    }
    if (!handle) {
        if (g_error.isEmpty()) g_error = name + QStringLiteral(" not found");
        return;
    }
    Api a;
    const bool ok = resolve(handle, a.InitLibrary, "FPDF_InitLibrary")
        && resolve(handle, a.LoadDocument, "FPDF_LoadDocument")
        && resolve(handle, a.CloseDocument, "FPDF_CloseDocument")
        && resolve(handle, a.GetPageCount, "FPDF_GetPageCount")
        && resolve(handle, a.LoadPage, "FPDF_LoadPage")
        && resolve(handle, a.ClosePage, "FPDF_ClosePage")
        && resolve(handle, a.GetPageWidthF, "FPDF_GetPageWidthF")
        && resolve(handle, a.GetPageHeightF, "FPDF_GetPageHeightF")
        && resolve(handle, a.TextLoadPage, "FPDFText_LoadPage")
        && resolve(handle, a.TextClosePage, "FPDFText_ClosePage")
        && resolve(handle, a.TextCountChars, "FPDFText_CountChars")
        && resolve(handle, a.TextGetText, "FPDFText_GetText")
        && resolve(handle, a.TextGetUnicode, "FPDFText_GetUnicode")
        && resolve(handle, a.TextIsGenerated, "FPDFText_IsGenerated")
        && resolve(handle, a.TextGetLooseCharBox, "FPDFText_GetLooseCharBox")
        && resolve(handle, a.TextGetFontWeight, "FPDFText_GetFontWeight")
        && resolve(handle, a.TextGetCharAngle, "FPDFText_GetCharAngle")
        && resolve(handle, a.TextGetFontInfo, "FPDFText_GetFontInfo")
        && resolve(handle, a.PageCountObjects, "FPDFPage_CountObjects")
        && resolve(handle, a.PageGetObject, "FPDFPage_GetObject")
        && resolve(handle, a.PageObjGetType, "FPDFPageObj_GetType")
        && resolve(handle, a.PageObjGetBounds, "FPDFPageObj_GetBounds")
        && resolve(handle, a.BitmapCreate, "FPDFBitmap_Create")
        && resolve(handle, a.BitmapFillRect, "FPDFBitmap_FillRect")
        && resolve(handle, a.BitmapGetBuffer, "FPDFBitmap_GetBuffer")
        && resolve(handle, a.BitmapGetStride, "FPDFBitmap_GetStride")
        && resolve(handle, a.BitmapDestroy, "FPDFBitmap_Destroy")
        && resolve(handle, a.RenderPageBitmap, "FPDF_RenderPageBitmap");
    if (!ok) {
        closeLibrary(handle);
        return;
    }
    a.InitLibrary();
    g_api = a;
    g_ok = true;
}

} // namespace

const Api *api()
{
    std::call_once(g_once, load);
    return g_ok ? &g_api : nullptr;
}

QString loadError()
{
    api();
    return g_error;
}

QMutex &mutex()
{
    static QMutex m;
    return m;
}

QImage renderRegion(FPDF_DOCUMENT document, int pageIndex, const QRectF &box, qreal scale)
{
    const Api *pdf = api();
    if (!pdf || !document || box.isEmpty() || scale <= 0) return {};
    FPDF_PAGE page = pdf->LoadPage(document, pageIndex);
    if (!page) return {};
    const int pageWidth = qMax(1, qRound(pdf->GetPageWidthF(page) * scale));
    const int pageHeight = qMax(1, qRound(pdf->GetPageHeightF(page) * scale));
    const QRect clip = QRectF(box.topLeft() * scale, box.size() * scale).toAlignedRect()
                           .intersected(QRect(0, 0, pageWidth, pageHeight));
    QImage out;
    if (!clip.isEmpty()) {
        FPDF_BITMAP bitmap = pdf->BitmapCreate(clip.width(), clip.height(), 0);
        if (bitmap) {
            pdf->BitmapFillRect(bitmap, 0, 0, clip.width(), clip.height(), 0xFFFFFFFFu);
            pdf->RenderPageBitmap(bitmap, page, -clip.x(), -clip.y(), pageWidth, pageHeight, 0,
                                  FPDF_ANNOT);
            const uchar *src = static_cast<const uchar *>(pdf->BitmapGetBuffer(bitmap));
            const int stride = pdf->BitmapGetStride(bitmap);
            if (src && stride >= clip.width() * 4) {
                out = QImage(clip.width(), clip.height(), QImage::Format_RGB32);
                for (int y = 0; y < clip.height(); ++y) {
                    std::memcpy(out.scanLine(y), src + qsizetype(y) * stride, size_t(clip.width()) * 4);
                }
            }
            pdf->BitmapDestroy(bitmap);
        }
    }
    pdf->ClosePage(page);
    return out;
}

QString pageText(FPDF_TEXTPAGE page)
{
    const Api *pdf = api();
    const int count = pdf && page ? pdf->TextCountChars(page) : 0;
    if (count <= 0) return {};
    QVector<unsigned short> buffer(count + 1, 0);
    const int written = pdf->TextGetText(page, 0, count, buffer.data()) - 1;
    const auto *units = reinterpret_cast<const char16_t *>(buffer.constData());
    if (written == count) return QString::fromUtf16(units, count); // nearly every page
    QString text(count, QChar(0xFFFE));
    for (int i = 0; i < count; ++i) {
        const unsigned int code = pdf->TextGetUnicode(page, i);
        if (code == 0) continue;
        text[i] = code > 0xFFFF ? QChar(QChar::highSurrogate(code)) : QChar(char16_t(code));
    }
    return text;
}

QImage renderRegion(const QString &path, int page, const QRectF &box, qreal scale)
{
    const Api *pdf = api();
    if (!pdf) return {};
    QMutexLocker lock(&mutex());
    FPDF_DOCUMENT document = pdf->LoadDocument(QFile::encodeName(path).constData(), nullptr);
    if (!document) return {};
    QImage out = renderRegion(document, page, box, scale);
    pdf->CloseDocument(document);
    return out;
}

} // namespace Pdfium
