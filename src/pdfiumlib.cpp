#include "pdfiumlib.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStringList>

#include <dlfcn.h>

#include <mutex>

namespace Pdfium {
namespace {

Api g_api;
bool g_ok = false;
QString g_error;
std::once_flag g_once;

QStringList candidates()
{
    QStringList paths;
    const QString env = qEnvironmentVariable("MYELIN_PDFIUM");
    if (!env.isEmpty()) paths << env;
    if (QCoreApplication::instance()) {
        const QString dir = QCoreApplication::applicationDirPath();
        paths << dir + QStringLiteral("/libpdfium.so")
              << dir + QStringLiteral("/../lib/libpdfium.so")
              << dir + QStringLiteral("/lib/libpdfium.so");
    }
#ifdef MYELIN_PDFIUM_SOURCE_PATH
    paths << QStringLiteral(MYELIN_PDFIUM_SOURCE_PATH);
#endif
    return paths;
}

template <typename T>
bool resolve(void *handle, T &slot, const char *name)
{
    slot = reinterpret_cast<T>(dlsym(handle, name));
    if (!slot) {
        g_error = QStringLiteral("libpdfium.so lacks %1").arg(QLatin1String(name));
    }
    return slot != nullptr;
}

void load()
{
    void *handle = nullptr;
    for (const QString &path : candidates()) {
        if (!QFileInfo::exists(path)) continue;
        handle = dlopen(QFile::encodeName(path).constData(), RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);
        if (handle) break;
        g_error = QString::fromLocal8Bit(dlerror());
    }
    if (!handle) {
        if (g_error.isEmpty()) g_error = QStringLiteral("libpdfium.so not found");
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
        && resolve(handle, a.PageObjGetBounds, "FPDFPageObj_GetBounds");
    if (!ok) {
        dlclose(handle);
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

} // namespace Pdfium
