#include "anchor.h"

#include <QCryptographicHash>
#include <QFile>
#include <QPdfDocument>
#include <QPdfSelection>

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
    json.insert(QStringLiteral("text"), text);
    json.insert(QStringLiteral("start"), static_cast<qint64>(start));
    json.insert(QStringLiteral("end"), static_cast<qint64>(end));
    json.insert(QStringLiteral("page"), static_cast<qint64>(page));
    json.insert(QStringLiteral("prefix"), prefix);
    json.insert(QStringLiteral("suffix"), suffix);
    json.insert(QStringLiteral("source_sha256"), QString::fromLatin1(sourceSha256.toHex()));
    json.insert(QStringLiteral("source_version"), static_cast<qint64>(sourceVersion));
    if (!sourceUri.isEmpty()) {
        json.insert(QStringLiteral("source_uri"), sourceUri);
    }
    return json;
}

Anchor Anchor::fromJson(const QJsonObject &json)
{
    Anchor anchor;
    anchor.text = json.value(QStringLiteral("text")).toString();
    anchor.start = static_cast<quint32>(json.value(QStringLiteral("start")).toInteger(0));
    anchor.end = static_cast<quint32>(json.value(QStringLiteral("end")).toInteger(0));
    anchor.page = static_cast<quint16>(json.value(QStringLiteral("page")).toInt(0));
    anchor.prefix = json.value(QStringLiteral("prefix")).toString();
    anchor.suffix = json.value(QStringLiteral("suffix")).toString();
    anchor.sourceSha256 = QByteArray::fromHex(
        json.value(QStringLiteral("source_sha256")).toString().toLatin1());
    anchor.sourceVersion = static_cast<quint32>(
        json.value(QStringLiteral("source_version")).toInteger(0));
    anchor.sourceUri = json.value(QStringLiteral("source_uri")).toString();
    if (anchor.sourceSha256.size() != kShaLength) {
        anchor.sourceSha256.clear();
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

Anchor AnchorResolver::make(const QString &pageText, int page, int start, int end,
                            const QByteArray &sha, quint32 version, const QString &uri)
{
    Anchor anchor;
    start = qBound(0, start, static_cast<int>(pageText.size()));
    end = qBound(start, end, static_cast<int>(pageText.size()));
    anchor.text = pageText.mid(start, end - start);
    place(anchor, pageText, page, start);
    anchor.sourceSha256 = sha;
    anchor.sourceVersion = version;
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
