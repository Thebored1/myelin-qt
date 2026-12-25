#include "onnxlib.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QStringList>

#include <onnxruntime_c_api.h>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <mutex>

namespace {

// The C API struct is append-only: asking for an older version gives a
// table whose leading entries match this header. 16 covers everything used
// here and works with any runtime from 1.16 on (system or bundled).
constexpr uint32_t kApiVersion = 16;

const OrtApi *g_api = nullptr;
OrtEnv *g_env = nullptr;
QString g_error;
QString g_version;
std::once_flag g_once;

QString libraryName()
{
#if defined(Q_OS_WIN)
    return QStringLiteral("onnxruntime.dll");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("libonnxruntime.dylib");
#else
    return QStringLiteral("libonnxruntime.so");
#endif
}

QStringList candidates()
{
    const QString name = libraryName();
    QStringList paths;
    const QString env = qEnvironmentVariable("MYELIN_ONNXRUNTIME");
    if (!env.isEmpty()) paths << env;
    if (QCoreApplication::instance()) {
        const QString dir = QCoreApplication::applicationDirPath();
        paths << dir + QLatin1Char('/') + name
              << dir + QStringLiteral("/../lib/myelin-notes/") + name
              << dir + QStringLiteral("/../lib/") + name
              << dir + QStringLiteral("/lib/") + name;
    }
#ifdef MYELIN_ONNXRUNTIME_SOURCE_PATH
    paths << QStringLiteral(MYELIN_ONNXRUNTIME_SOURCE_PATH);
#endif
#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
    paths << QStringLiteral("/usr/lib/x86_64-linux-gnu/libonnxruntime.so.1")
          << QStringLiteral("/usr/lib/libonnxruntime.so.1");
#endif
    return paths;
}

void load()
{
    using GetApiBase = const OrtApiBase *(*)();
    GetApiBase getBase = nullptr;
    for (const QString &path : candidates()) {
        if (!QFileInfo::exists(path)) continue;
#ifdef Q_OS_WIN
        HMODULE handle = LoadLibraryW(reinterpret_cast<const wchar_t *>(path.utf16()));
        if (!handle) continue;
        getBase = reinterpret_cast<GetApiBase>(GetProcAddress(handle, "OrtGetApiBase"));
#else
        void *handle = dlopen(QFile::encodeName(path).constData(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            const char *message = dlerror();
            g_error = message ? QString::fromLocal8Bit(message) : path;
            continue;
        }
        getBase = reinterpret_cast<GetApiBase>(dlsym(handle, "OrtGetApiBase"));
#endif
        if (getBase) break;
    }
    if (!getBase) {
        if (g_error.isEmpty()) g_error = libraryName() + QStringLiteral(" not found");
        return;
    }
    const OrtApiBase *base = getBase();
    const OrtApi *api = base ? base->GetApi(kApiVersion) : nullptr;
    if (!api) {
        g_error = QStringLiteral("ONNX Runtime is too old (needs API %1)").arg(kApiVersion);
        return;
    }
    g_version = QString::fromLatin1(base->GetVersionString());
    OrtStatus *status = api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "myelin", &g_env);
    if (status) {
        g_error = QString::fromUtf8(api->GetErrorMessage(status));
        api->ReleaseStatus(status);
        return;
    }
    g_api = api;
}

bool check(OrtStatus *status, QString *error)
{
    if (!status) return true;
    if (error) *error = QString::fromUtf8(g_api->GetErrorMessage(status));
    g_api->ReleaseStatus(status);
    return false;
}

void ignore(OrtStatus *status)
{
    if (status) g_api->ReleaseStatus(status);
}

} // namespace

namespace Onnx {

bool available(QString *error)
{
    std::call_once(g_once, load);
    if (!g_api && error) *error = g_error;
    return g_api != nullptr;
}

QString runtimeVersion()
{
    available();
    return g_version;
}

struct Session::Private
{
    OrtSession *session = nullptr;
    OrtMemoryInfo *memory = nullptr;
    QStringList inputs;
    QStringList outputs;
    QVector<QByteArray> inputBytes;
    QVector<QByteArray> outputBytes;
};

Session::Session() : d(std::make_unique<Private>()) {}

Session::~Session()
{
    if (g_api) {
        if (d->session) g_api->ReleaseSession(d->session);
        if (d->memory) g_api->ReleaseMemoryInfo(d->memory);
    }
}

bool Session::loaded() const { return d->session != nullptr; }
QStringList Session::inputNames() const { return d->inputs; }
QStringList Session::outputNames() const { return d->outputs; }

bool Session::load(const QString &path, int threads, QString *error)
{
    if (!available(error)) return false;
    OrtSessionOptions *options = nullptr;
    if (!check(g_api->CreateSessionOptions(&options), error)) return false;
    bool ok = check(g_api->SetIntraOpNumThreads(options, qMax(1, threads)), error)
        && check(g_api->SetInterOpNumThreads(options, 1), error)
        && check(g_api->SetSessionExecutionMode(options, ORT_SEQUENTIAL), error)
        && check(g_api->SetSessionGraphOptimizationLevel(options, ORT_ENABLE_ALL), error)
        // Idle intra-op threads sleep instead of spinning: background
        // recognition must not keep cores busy between operators.
        && check(g_api->AddSessionConfigEntry(options, "session.intra_op.allow_spinning", "0"), error)
        && check(g_api->AddSessionConfigEntry(options, "session.inter_op.allow_spinning", "0"), error);
    if (ok) {
#ifdef Q_OS_WIN
        const std::wstring wide = path.toStdWString();
        ok = check(g_api->CreateSession(g_env, wide.c_str(), options, &d->session), error);
#else
        const QByteArray local = QFile::encodeName(path);
        ok = check(g_api->CreateSession(g_env, local.constData(), options, &d->session), error);
#endif
    }
    g_api->ReleaseSessionOptions(options);
    if (!ok) return false;
    if (!check(g_api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &d->memory), error)) {
        return false;
    }
    OrtAllocator *allocator = nullptr;
    if (!check(g_api->GetAllocatorWithDefaultOptions(&allocator), error)) return false;
    size_t count = 0;
    ignore(g_api->SessionGetInputCount(d->session, &count));
    for (size_t i = 0; i < count; ++i) {
        char *name = nullptr;
        if (!check(g_api->SessionGetInputName(d->session, i, allocator, &name), error)) return false;
        d->inputs << QString::fromUtf8(name);
        d->inputBytes << QByteArray(name);
        ignore(g_api->AllocatorFree(allocator, name));
    }
    ignore(g_api->SessionGetOutputCount(d->session, &count));
    for (size_t i = 0; i < count; ++i) {
        char *name = nullptr;
        if (!check(g_api->SessionGetOutputName(d->session, i, allocator, &name), error)) return false;
        d->outputs << QString::fromUtf8(name);
        d->outputBytes << QByteArray(name);
        ignore(g_api->AllocatorFree(allocator, name));
    }
    return true;
}

bool Session::run(const QVector<Tensor> &inputs, QVector<Tensor> *outputs, QString *error,
                  const std::atomic<bool> *cancel)
{
    if (!d->session) {
        if (error) *error = QStringLiteral("model not loaded");
        return false;
    }
    if (cancel && cancel->load()) return false;
    if (inputs.size() != d->inputs.size()) {
        if (error) *error = QStringLiteral("expected %1 inputs").arg(d->inputs.size());
        return false;
    }
    QVector<OrtValue *> values(inputs.size(), nullptr);
    QVector<const char *> inNames, outNames;
    bool ok = true;
    for (int k = 0; k < inputs.size() && ok; ++k) {
        const Tensor &t = inputs.at(k);
        void *data = t.isInt ? (void *)t.i.constData() : (void *)t.f.constData();
        const size_t bytes = t.isInt ? size_t(t.i.size()) * sizeof(int64_t)
                                     : size_t(t.f.size()) * sizeof(float);
        ok = check(g_api->CreateTensorWithDataAsOrtValue(
                       d->memory, data, bytes, t.shape.constData(), size_t(t.shape.size()),
                       t.isInt ? ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64
                               : ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
                       &values[k]),
                   error);
        inNames << d->inputBytes.at(k).constData();
    }
    for (const QByteArray &name : d->outputBytes) outNames << name.constData();
    QVector<OrtValue *> results(outNames.size(), nullptr);
    if (ok) {
        ok = check(g_api->Run(d->session, nullptr, inNames.constData(), values.constData(),
                              size_t(values.size()), outNames.constData(),
                              size_t(outNames.size()), results.data()),
                   error);
    }
    for (OrtValue *v : values) {
        if (v) g_api->ReleaseValue(v);
    }
    if (ok && outputs) {
        outputs->clear();
        for (OrtValue *value : results) {
            Tensor t;
            OrtTensorTypeAndShapeInfo *info = nullptr;
            if (!check(g_api->GetTensorTypeAndShape(value, &info), error)) { ok = false; break; }
            size_t dims = 0;
            ignore(g_api->GetDimensionsCount(info, &dims));
            t.shape.resize(int(dims));
            ignore(g_api->GetDimensions(info, t.shape.data(), dims));
            size_t elements = 0;
            ignore(g_api->GetTensorShapeElementCount(info, &elements));
            ONNXTensorElementDataType type = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
            ignore(g_api->GetTensorElementType(info, &type));
            g_api->ReleaseTensorTypeAndShapeInfo(info);
            void *raw = nullptr;
            if (!check(g_api->GetTensorMutableData(value, &raw), error)) { ok = false; break; }
            if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
                const float *p = static_cast<const float *>(raw);
                t.f = QVector<float>(p, p + elements);
            } else if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64) {
                const int64_t *p = static_cast<const int64_t *>(raw);
                t.i = QVector<int64_t>(p, p + elements);
                t.isInt = true;
            } else if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32) {
                const int32_t *p = static_cast<const int32_t *>(raw);
                t.i.resize(qsizetype(elements));
                for (size_t e = 0; e < elements; ++e) t.i[qsizetype(e)] = p[e];
                t.isInt = true;
            }
            outputs->append(std::move(t));
        }
    }
    for (OrtValue *v : results) {
        if (v) g_api->ReleaseValue(v);
    }
    return ok;
}

} // namespace Onnx
