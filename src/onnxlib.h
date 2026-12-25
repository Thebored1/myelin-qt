#pragma once

#include <QString>
#include <QVector>

#include <atomic>
#include <cstdint>
#include <memory>

// ONNX Runtime (third_party/onnxruntime, MIT), loaded at runtime like pdfium:
// only its C API header is used at build time and the library is dlopen'd
// (RTLD_LOCAL) on first use. Formula recognition is optional: when the
// library or the pinned models are missing, formulas stay scan crops.
//
// Sessions are used from the formula worker thread only.
namespace Onnx {

bool available(QString *error = nullptr);
QString runtimeVersion();

// A float or int64 tensor in row-major order.
struct Tensor
{
    QVector<int64_t> shape;
    QVector<float> f;
    QVector<int64_t> i;
    bool isInt = false;

    static Tensor floats(QVector<int64_t> shape, QVector<float> data)
    {
        Tensor t;
        t.shape = std::move(shape);
        t.f = std::move(data);
        return t;
    }
    static Tensor ints(QVector<int64_t> shape, QVector<int64_t> data)
    {
        Tensor t;
        t.shape = std::move(shape);
        t.i = std::move(data);
        t.isInt = true;
        return t;
    }
};

class Session
{
public:
    Session();
    ~Session();
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    // `threads` intra-op threads; inter-op is sequential.
    bool load(const QString &path, int threads, QString *error = nullptr);
    bool loaded() const;
    QStringList inputNames() const;
    QStringList outputNames() const;
    // Runs the graph; outputs in outputNames() order (float or int32/int64
    // converted to int64). Returns false on error or when `cancel` is set
    // before or during the run.
    bool run(const QVector<Tensor> &inputs, QVector<Tensor> *outputs, QString *error = nullptr,
             const std::atomic<bool> *cancel = nullptr);

private:
    struct Private;
    std::unique_ptr<Private> d;
};

} // namespace Onnx
