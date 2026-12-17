#pragma once

#include <QString>
#include <QStringList>

// The offline paragraph model, pinned in resources/harrier-model.json.
// The manifest is the package contract: filename, byte size, SHA-256,
// embedding dimension, query prefix and the exact serve flags. The app
// refuses to load a model whose bytes do not match the pinned hash.
struct ModelManifest
{
    QString id;
    QString name;
    QString filename;
    QString sha256;
    QString queryPrefix;
    QString documentPrefix;
    qint64 sizeBytes = 0;
    int embeddingDim = 0;
    int maxSequenceTokens = 0;
    QStringList serveFlags;

    bool valid() const;
    static const ModelManifest &load(); // embedded resource, parsed once
};

namespace ModelFiles {

// Default installation locations, relative to the app's data directory:
//   models/<filename>     the GGUF
//   bin/llama-server      the runtime (user supplied; not bundled)
QString defaultModelPath();
QString defaultServerPath();

// First existing candidate, in priority order:
//   MYELIN_HARRIER_MODEL / MYELIN_LLAMA_SERVER
//   app-data models/ and bin/
//   llama-server on PATH (runtime only)
//   development fallbacks for this machine's built trees, only when
//   MYELIN_DEV_PATHS=1 (also enables LM Studio backend discovery)
QString findModel();
QString findLlamaServer();
QStringList modelCandidates();
QStringList serverCandidates();

} // namespace ModelFiles