#include "sourceidentitybinder.h"

#include <QFileInfo>
#include <QPdfDocument>

namespace SourceIdentityBinder {

Binding bindSource(const QString &privateCopy, const QVector<KnownSource> &knownSources,
                   const QString &originalPathHint)
{
    Binding binding;
    binding.sha256 = AnchorResolver::fileSha256(privateCopy);
    if (binding.sha256.size() == 32) {
        binding.revision = QString::fromLatin1(binding.sha256.toHex());
    }
    const QFileInfo copyInfo(privateCopy);
    for (const KnownSource &known : knownSources) {
        if (known.info.id.isEmpty()) continue;
        const bool pathMatch = known.path == privateCopy
            || (!originalPathHint.isEmpty() && known.path == originalPathHint);
        bool bytesMatch = false;
        if (!pathMatch && binding.sha256.size() == 32 && QFileInfo::exists(known.path)) {
            const QFileInfo knownInfo(known.path);
            if (knownInfo.size() == copyInfo.size()) {
                bytesMatch = AnchorResolver::fileSha256(known.path) == binding.sha256;
            }
        }
        if (pathMatch || bytesMatch) {
            binding.info = known.info;
            return binding;
        }
    }

    // No existing SourceInfo matched: detect an external identity from the
    // original file name / first page. Local files keep an empty id and are
    // bound by their deterministic content-addressed Source-library identity.
    const QString name = QFileInfo(originalPathHint.isEmpty() ? privateCopy : originalPathHint)
                             .fileName();
    QString firstPage;
    if (copyInfo.suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0) {
        QPdfDocument probe;
        if (probe.load(privateCopy) == QPdfDocument::Error::None && probe.pageCount() > 0) {
            firstPage = probe.getAllText(0).text();
        }
    }
    binding.info = SourceInfo::detect(name, firstPage);
    return binding;
}

} // namespace SourceIdentityBinder
