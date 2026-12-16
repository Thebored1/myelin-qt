#include "anchor.h"

#include <QMutex>
#include <QMutexLocker>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QJsonArray>
#include <QRegularExpression>

namespace {
constexpr qsizetype kContextLength = 40;
constexpr int kShaLength = 32;

struct Candidate
{
    int page;
    int at;
};

bool contextMatches(const Anchor &anchor, const QString &text, int at)
{
    const qsizetype end = at + anchor.text.size();
    const bool prefixOk = anchor.prefix.isEmpty()
        || text.left(at).endsWith(anchor.prefix);
    const bool suffixOk = anchor.suffix.isEmpty()
        || text.mid(end).startsWith(anchor.suffix);
    return prefixOk && suffixOk;
}

void place(Anchor &anchor, const QString &text, int page, int at)
{
    anchor.page = static_cast<quint16>(page);
    anchor.start = static_cast<quint32>(at);
    anchor.end = static_cast<quint32>(at + anchor.text.size());
    anchor.prefix = text.mid(qMax<qsizetype>(0, at - kContextLength),
                             qMin<qsizetype>(kContextLength, at));
    anchor.suffix = text.mid(anchor.end, kContextLength);
}
} // namespace

QString SourceInfo::url() const
{
    if (kind == QLatin1String("doi") && !id.isEmpty()) {
        return QStringLiteral("https://doi.org/") + id;
    }
    if (kind == QLatin1String("arxiv") && !id.isEmpty()) {
        return QStringLiteral("https://arxiv.org/abs/") + id;
    }
    return {};
}

bool SourceInfo::licenceAllowsBundling(const QString &licence)
{
    // BY, BY-SA, CC0 and public domain allow republishing unchanged, also on
    // a commercial page. NC and ND variants are excluded on purpose.
    const QString l = licence.toLower();
    if (l.contains(QLatin1String("-nc")) || l.contains(QLatin1String("-nd"))) {
        return false;
    }
    return l == QLatin1String("cc-by") || l.startsWith(QLatin1String("cc-by-sa"))
        || QRegularExpression(QStringLiteral("^cc-by-\\d")).match(l).hasMatch()
        || l.startsWith(QLatin1String("cc0")) || l == QLatin1String("public-domain");
}

QString SourceInfo::licenceName(const QString &licence)
{
    const QString l = licence.toLower();
    static const QRegularExpression versioned(QStringLiteral("^cc-(by(?:-sa|-nc|-nd|-nc-sa|-nc-nd)?)-(\\d\\.\\d)$"));
    if (const auto m = versioned.match(l); m.hasMatch()) {
        return QStringLiteral("CC %1 %2").arg(m.captured(1).toUpper().replace(QLatin1Char('-'), QLatin1Char(' ')).replace(QStringLiteral("BY "), QStringLiteral("BY-")), m.captured(2));
    }
    if (l.startsWith(QLatin1String("cc-"))) {
        return QStringLiteral("CC ") + l.mid(3).toUpper() + QStringLiteral(" (version not stated)");
    }
    if (l == QLatin1String("cc0")) return QStringLiteral("CC0 1.0");
    if (l == QLatin1String("public-domain")) return QStringLiteral("Public domain");
    return licence.isEmpty() ? QStringLiteral("Unknown / not open") : licence;
}

QString SourceInfo::licenceUrl(const QString &licence)
{
    const QString l = licence.toLower();
    static const QRegularExpression versioned(QStringLiteral("^cc-((?:by)(?:-sa|-nc|-nd|-nc-sa|-nc-nd)?)-(\\d\\.\\d)$"));
    if (const auto m = versioned.match(l); m.hasMatch()) {
        return QStringLiteral("https://creativecommons.org/licenses/%1/%2/").arg(m.captured(1), m.captured(2));
    }
    if (l == QLatin1String("cc0")) return QStringLiteral("https://creativecommons.org/publicdomain/zero/1.0/");
    if (l.startsWith(QLatin1String("cc-"))) {
        // Version unknown: point at the family list rather than guess a version.
        return QStringLiteral("https://creativecommons.org/licenses/");
    }
    return {};
}

QString SourceInfo::versionName(const QString &version)
{
    if (version == QLatin1String("publishedVersion")) return QStringLiteral("published version");
    if (version == QLatin1String("acceptedVersion")) return QStringLiteral("accepted manuscript");
    if (version == QLatin1String("submittedVersion")) return QStringLiteral("preprint (submitted version)");
    return {};
}

QJsonObject SourceInfo::toJson() const
{
    QJsonObject json{{QStringLiteral("kind"), kind},
                     {QStringLiteral("id"), id},
                     {QStringLiteral("open_licence"), bundleAllowed() && isPaper()}};
    if (!licence.isEmpty()) json.insert(QStringLiteral("licence"), licence);
    if (!licenceSource.isEmpty()) json.insert(QStringLiteral("licence_source"), licenceSource);
    if (!downloadedFrom.isEmpty()) json.insert(QStringLiteral("downloaded_from"), downloadedFrom);
    if (!copyVersion.isEmpty()) json.insert(QStringLiteral("copy_version"), copyVersion);
    if (!title.isEmpty()) json.insert(QStringLiteral("title"), title);
    if (!authors.isEmpty()) json.insert(QStringLiteral("authors"), QJsonArray::fromStringList(authors));
    return json;
}

SourceInfo SourceInfo::fromJson(const QJsonObject &json)
{
    SourceInfo info;
    info.kind = json.value(QStringLiteral("kind")).toString(QStringLiteral("local_file"));
    info.id = json.value(QStringLiteral("id")).toString();
    info.licence = json.value(QStringLiteral("licence")).toString();
    info.licenceSource = json.value(QStringLiteral("licence_source")).toString();
    info.downloadedFrom = json.value(QStringLiteral("downloaded_from")).toString();
    info.copyVersion = json.value(QStringLiteral("copy_version")).toString();
    info.title = json.value(QStringLiteral("title")).toString();
    for (const QJsonValue &v : json.value(QStringLiteral("authors")).toArray()) {
        info.authors.append(v.toString());
    }
    // A bare "open" tick from older versions, without a licence, no longer
    // counts: the user must pick the specific licence.
    return info;
}

SourceInfo SourceInfo::detect(const QString &fileName, const QString &firstPageText)
{
    SourceInfo info;
    // arXiv: new-style IDs (2301.01234v2) in the file name or the page's
    // "arXiv:2301.01234v2" stamp.
    static const QRegularExpression arxiv(
        QStringLiteral("(?:arXiv:)?\\b(\\d{4}\\.\\d{4,5}(?:v\\d+)?)\\b"));
    static const QRegularExpression doi(
        QStringLiteral("\\b(10\\.\\d{4,9}/[^\\s\"<>]+[^\\s\"<>.,;)])"));
    const QRegularExpressionMatch stamp = arxiv.match(firstPageText);
    const QRegularExpressionMatch name = arxiv.match(fileName);
    if (firstPageText.contains(QLatin1String("arXiv:")) && stamp.hasMatch()) {
        info.kind = QStringLiteral("arxiv");
        info.id = stamp.captured(1);
    } else if (name.hasMatch()) {
        info.kind = QStringLiteral("arxiv");
        info.id = name.captured(1);
    } else if (const QRegularExpressionMatch d = doi.match(firstPageText); d.hasMatch()) {
        info.kind = QStringLiteral("doi");
        info.id = d.captured(1);
    }
    return info;
}

QString anchorStatusName(AnchorStatus status)
{
    switch (status) {
    case AnchorStatus::Exact: return QStringLiteral("verified");
    case AnchorStatus::Relocated: return QStringLiteral("relocated");
    case AnchorStatus::Ambiguous: return QStringLiteral("ambiguous");
    case AnchorStatus::Broken: return QStringLiteral("broken");
    }
    return QStringLiteral("broken");
}

QJsonObject Anchor::toJson() const
{
    QJsonObject json;
    if (!id.isEmpty()) {
        json.insert(QStringLiteral("id"), id);
    }
    json.insert(QStringLiteral("text"), text);
    json.insert(QStringLiteral("start"), static_cast<qint64>(start));
    json.insert(QStringLiteral("end"), static_cast<qint64>(end));
    json.insert(QStringLiteral("page"), static_cast<qint64>(page));
    json.insert(QStringLiteral("prefix"), prefix);
    json.insert(QStringLiteral("suffix"), suffix);
    json.insert(QStringLiteral("source_sha256"), QString::fromLatin1(sourceSha256.toHex()));
    if (!sourceUri.isEmpty()) {
        json.insert(QStringLiteral("source_uri"), sourceUri);
    }
    if (!sourceKind.isEmpty()) {
        json.insert(QStringLiteral("source_kind"), sourceKind);
    }
    if (!sourceId.isEmpty()) {
        json.insert(QStringLiteral("source_id"), sourceId);
    }
    if (blockId.size() == kShaLength) {
        json.insert(QStringLiteral("block_id"), QString::fromLatin1(blockId.toHex()));
        json.insert(QStringLiteral("block_start"), static_cast<qint64>(blockStart));
        json.insert(QStringLiteral("block_end"), static_cast<qint64>(blockEnd));
    }
    return json;
}

Anchor Anchor::fromJson(const QJsonObject &json)
{
    Anchor anchor;
    anchor.id = json.value(QStringLiteral("id")).toString();
    anchor.text = json.value(QStringLiteral("text")).toString();
    anchor.start = static_cast<quint32>(json.value(QStringLiteral("start")).toInteger(0));
    anchor.end = static_cast<quint32>(json.value(QStringLiteral("end")).toInteger(0));
    anchor.page = static_cast<quint16>(json.value(QStringLiteral("page")).toInt(0));
    anchor.prefix = json.value(QStringLiteral("prefix")).toString();
    anchor.suffix = json.value(QStringLiteral("suffix")).toString();
    anchor.sourceSha256 = QByteArray::fromHex(
        json.value(QStringLiteral("source_sha256")).toString().toLatin1());
    anchor.sourceUri = json.value(QStringLiteral("source_uri")).toString();
    anchor.sourceKind = json.value(QStringLiteral("source_kind")).toString();
    anchor.sourceId = json.value(QStringLiteral("source_id")).toString();
    anchor.blockId = QByteArray::fromHex(
        json.value(QStringLiteral("block_id")).toString().toLatin1());
    anchor.blockStart = static_cast<quint32>(
        json.value(QStringLiteral("block_start")).toInteger(0));
    anchor.blockEnd = static_cast<quint32>(
        json.value(QStringLiteral("block_end")).toInteger(0));
    if (anchor.sourceSha256.size() != kShaLength) {
        anchor.sourceSha256.clear();
    }
    if (anchor.blockId.size() != kShaLength) {
        anchor.blockId.clear();
        anchor.blockStart = 0;
        anchor.blockEnd = 0;
    }
    return anchor;
}

QByteArray AnchorResolver::fileSha256(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) {
        return {};
    }
    return hash.result();
}

QByteArray AnchorResolver::cachedFileSha256(const QString &path)
{
    struct Entry { qint64 size = 0; qint64 mtime = 0; QByteArray sha; };

    static QMutex cacheMutex;
    static QHash<QString, Entry> entries;
    static bool loaded = false;
    static const QString cacheFile = QStandardPaths::writableLocation(
                                         QStandardPaths::CacheLocation)
        + QStringLiteral("/sha256.json");

    const QFileInfo info(path);
    if (!info.exists()) {
        return {};
    }
    const qint64 size = info.size();
    const qint64 mtime = info.lastModified().toMSecsSinceEpoch();

    {
        QMutexLocker lock(&cacheMutex);
        if (!loaded) {
            loaded = true;
            QFile file(cacheFile);
            if (file.open(QIODevice::ReadOnly)) {
                const QJsonObject object = QJsonDocument::fromJson(file.readAll()).object();
                for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
                    const QJsonArray values = it.value().toArray();
                    if (values.size() == 3) {
                        entries.insert(it.key(),
                                       {values.at(0).toInteger(), values.at(1).toInteger(),
                                        QByteArray::fromHex(values.at(2).toString().toLatin1())});
                    }
                }
            }
        }
        const auto found = entries.constFind(path);
        if (found != entries.constEnd() && found->size == size
            && found->mtime == mtime && !found->sha.isEmpty()) {
            return found->sha;
        }
    }

    // Hash outside the lock: a 15 MB PDF (or the 379 MB model) must not block
    // other threads asking for their own cached hashes.
    const QByteArray sha = fileSha256(path);
    if (sha.isEmpty()) {
        return {};
    }

    QMutexLocker lock(&cacheMutex);
    entries.insert(path, {size, mtime, sha});
    QDir().mkpath(QFileInfo(cacheFile).absolutePath());
    QSaveFile out(cacheFile);
    if (out.open(QIODevice::WriteOnly)) {
        QJsonObject object;
        for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
            object.insert(it.key(), QJsonArray{it->size, it->mtime,
                                               QString::fromLatin1(it->sha.toHex())});
        }
        out.write(QJsonDocument(object).toJson(QJsonDocument::Compact));
        out.commit();
    }
    return sha;
}

Anchor AnchorResolver::make(const QString &pageText, int page, int start, int end,
                            const QByteArray &sha, const QString &uri)
{
    Anchor anchor;
    start = qBound(0, start, static_cast<int>(pageText.size()));
    end = qBound(start, end, static_cast<int>(pageText.size()));
    anchor.text = pageText.mid(start, end - start);
    place(anchor, pageText, page, start);
    anchor.sourceSha256 = sha;
    anchor.sourceUri = uri;
    return anchor;
}

ResolveResult AnchorResolver::resolve(const Anchor &anchor,
                                      const QString &pageText,
                                      const QByteArray &currentSha)
{
    QVector<QString> pages(static_cast<int>(anchor.page) + 1);
    pages[anchor.page] = pageText;
    return resolvePages(anchor, pages, currentSha);
}

ResolveResult AnchorResolver::resolvePages(const Anchor &anchor,
                                           const QVector<QString> &pages,
                                           const QByteArray &currentSha)
{
    ResolveResult result;
    result.anchor = anchor;
    result.status = AnchorStatus::Broken;
    if (anchor.text.isEmpty()) {
        return result;
    }

    const bool hashMatches = currentSha.size() == kShaLength
        && currentSha == anchor.sourceSha256;
    const int ownPage = anchor.page;

    // 1. Hash matches: offsets are valid. Still check the characters, so a
    //    "verified" claim is character-by-character, not just a hash.
    if (hashMatches && ownPage < pages.size()) {
        const QString slice = pages.at(ownPage).mid(anchor.start, anchor.end - anchor.start);
        if (slice == anchor.text) {
            result.status = AnchorStatus::Exact;
            result.matchCount = 1;
            return result;
        }
        // Same bytes, different extraction (e.g. another PDF engine). Fall
        // through to the text search, which reports it as relocated.
    }

    // 2-4. Locate the exact text. Never fuzzy: a lookalike is not a match.
    auto collect = [&anchor, &pages](int page, QVector<Candidate> &out) {
        const QString &text = pages.at(page);
        for (qsizetype at = text.indexOf(anchor.text); at >= 0;
             at = text.indexOf(anchor.text, at + 1)) {
            out.append({page, static_cast<int>(at)});
        }
    };

    QVector<Candidate> candidates;
    if (ownPage < pages.size()) {
        collect(ownPage, candidates);
    }
    if (candidates.isEmpty()) {
        for (int page = 0; page < pages.size(); ++page) {
            if (page != ownPage) {
                collect(page, candidates);
            }
        }
    }
    result.matchCount = candidates.size();

    if (candidates.isEmpty()) {
        return result; // broken
    }

    Candidate chosen {-1, -1};
    if (candidates.size() == 1) {
        chosen = candidates.first();
    } else {
        QVector<Candidate> inContext;
        for (const Candidate &c : candidates) {
            if (contextMatches(anchor, pages.at(c.page), c.at)) {
                inContext.append(c);
            }
        }
        if (inContext.size() != 1) {
            result.status = AnchorStatus::Ambiguous;
            return result;
        }
        chosen = inContext.first();
    }

    place(result.anchor, pages.at(chosen.page), chosen.page, chosen.at);
    const bool unmoved = hashMatches && chosen.page == ownPage
        && static_cast<quint32>(chosen.at) == anchor.start;
    result.status = unmoved ? AnchorStatus::Exact : AnchorStatus::Relocated;
    return result;
}

ResolveResult AnchorResolver::resolvePdf(const Anchor &anchor,
                                        QPdfDocument *document,
                                        const QByteArray &currentSha)
{
    if (!document || document->status() != QPdfDocument::Status::Ready) {
        ResolveResult result;
        result.anchor = anchor;
        result.status = AnchorStatus::Broken;
        return result;
    }
    QVector<QString> pages;
    pages.reserve(document->pageCount());
    for (int page = 0; page < document->pageCount(); ++page) {
        pages.append(document->getAllText(page).text());
    }
    return resolvePages(anchor, pages, currentSha);
}
