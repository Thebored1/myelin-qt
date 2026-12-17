#include "modelmanifest.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include <algorithm>
#include <functional>

static void ensurePublishResources()
{
    // Resources live in the static library; force their registration even
    // when the linker would otherwise drop the generated qrc object.
    Q_INIT_RESOURCE(publish);
}

namespace {

QString resourceText()
{
    ensurePublishResources();
    QFile file(QStringLiteral(":/publish/harrier-model.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QString::fromUtf8(file.readAll());
}

QString homePath(const QString &relative)
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::HomeLocation))
        .filePath(relative);
}

// Machine-specific development fallbacks and LM Studio discovery are opt-in:
// shipped builds only search the documented locations and PATH.
bool devPathsEnabled()
{
    const QByteArray value = qgetenv("MYELIN_DEV_PATHS");
    return !value.isEmpty() && value != "0"
        && value.compare("false", Qt::CaseInsensitive) != 0;
}

QStringList backendServers()
{
    // LM Studio keeps one llama-server per backend build. Prefer a CUDA
    // build, then Vulkan, then anything, newest path first within a kind.
    const QDir backends(homePath(QStringLiteral(".lmstudio/extensions/backends")));
    const QStringList names = backends.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    QStringList cuda, vulkan, other;
    for (const QString &name : names) {
        const QString path = backends.filePath(name + QStringLiteral("/llama-server"));
        if (!QFileInfo(path).isExecutable()) {
            continue;
        }
        if (name.contains(QLatin1String("cuda"))) {
            cuda.append(path);
        } else if (name.contains(QLatin1String("vulkan"))) {
            vulkan.append(path);
        } else {
            other.append(path);
        }
    }
    // Newest build first within each kind.
    std::sort(cuda.begin(), cuda.end(), std::greater<QString>());
    std::sort(vulkan.begin(), vulkan.end(), std::greater<QString>());
    std::sort(other.begin(), other.end(), std::greater<QString>());
    return cuda + vulkan + other;
}

} // namespace

bool ModelManifest::valid() const
{
    return !filename.isEmpty() && sha256.size() == 64 && sizeBytes > 0
        && embeddingDim > 0 && !queryPrefix.isEmpty();
}

const ModelManifest &ModelManifest::load()
{
    static const ModelManifest manifest = [] {
        ModelManifest parsed;
        const QJsonObject object = QJsonDocument::fromJson(resourceText().toUtf8()).object();
        parsed.id = object.value(QStringLiteral("id")).toString();
        parsed.name = object.value(QStringLiteral("name")).toString();
        parsed.filename = object.value(QStringLiteral("filename")).toString();
        parsed.sha256 = object.value(QStringLiteral("sha256")).toString().toLower();
        parsed.queryPrefix = object.value(QStringLiteral("queryPrefix")).toString();
        parsed.documentPrefix = object.value(QStringLiteral("documentPrefix")).toString();
        parsed.sizeBytes = static_cast<qint64>(object.value(QStringLiteral("sizeBytes")).toDouble());
        parsed.embeddingDim = object.value(QStringLiteral("embeddingDim")).toInt();
        parsed.maxSequenceTokens = object.value(QStringLiteral("maxSequenceTokens")).toInt();
        for (const QJsonValue &value : object.value(QStringLiteral("serveFlags")).toArray()) {
            parsed.serveFlags.append(value.toString());
        }
        return parsed;
    }();
    return manifest;
}

namespace ModelFiles {

QString defaultModelPath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
        .filePath(QStringLiteral("models/") + ModelManifest::load().filename);
}

QString defaultServerPath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
        .filePath(QStringLiteral("bin/llama-server"));
}

QStringList modelCandidates()
{
    const ModelManifest &manifest = ModelManifest::load();
    QStringList candidates;
    const QString fromEnv = qEnvironmentVariable("MYELIN_HARRIER_MODEL");
    if (!fromEnv.isEmpty()) {
        candidates.append(fromEnv);
    }
    candidates.append(defaultModelPath());
    candidates.append(QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                          .filePath(manifest.filename));
    // Development fallback, only with MYELIN_DEV_PATHS=1; the pinned hash
    // still has to match before anything is loaded.
    if (devPathsEnabled()) {
        candidates.append(homePath(QStringLiteral("work/scifact-bench/quants/") + manifest.filename));
    }
    return candidates;
}

QStringList serverCandidates()
{
    QStringList candidates;
    const QString fromEnv = qEnvironmentVariable("MYELIN_LLAMA_SERVER");
    if (!fromEnv.isEmpty()) {
        candidates.append(fromEnv);
    }
    candidates.append(defaultServerPath());
    const QString onPath = QStandardPaths::findExecutable(QStringLiteral("llama-server"));
    if (!onPath.isEmpty()) {
        candidates.append(onPath);
    }
    if (devPathsEnabled()) {
        candidates.append(homePath(QStringLiteral("work/llama.cpp/build/bin/llama-server")));
        candidates.append(backendServers());
    }
    return candidates;
}

QString findModel()
{
    const QStringList candidates = modelCandidates();
    for (const QString &path : candidates) {
        if (QFileInfo(path).isFile()) {
            return path;
        }
    }
    return candidates.isEmpty() ? QString() : candidates.first();
}

QString findLlamaServer()
{
    const QStringList candidates = serverCandidates();
    for (const QString &path : candidates) {
        if (QFileInfo(path).isExecutable()) {
            return path;
        }
    }
    return {};
}

} // namespace ModelFiles