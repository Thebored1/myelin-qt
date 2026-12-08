#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QVector>

class QPdfDocument;

enum class AnchorStatus
{
    Exact,
    Relocated,
    Ambiguous,
    Broken,
};

struct Anchor
{
    // The exact characters, sliced from the stored source bytes by offsets.
    // Never generated.
    QString text;
    quint32 start = 0;
    quint32 end = 0;
    quint16 page = 0;
    QString prefix;
    QString suffix;
    QByteArray sourceSha256;   // 32 bytes: identity of the source bytes
    quint32 sourceVersion = 0; // monotonic per document, bumped when its hash changes
    // Where to look for the source. A locator hint only, never identity:
    // the hash decides whether the anchor still verifies.
    QString sourceUri;

    QJsonObject toJson() const;
    static Anchor fromJson(const QJsonObject &json);
};

// Image variant: coordinates are the only locator an image has. This is
// deliberately weak - a re-export or crop will break it. We do not pretend
// crop_phash rescues that case; an immutable copy (new version on re-export)
// is the only reliable story.
struct RegionAnchor
{
    QByteArray sourceSha256;
    quint32 sourceVersion = 0;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    quint64 cropPhash = 0;
};

struct ResolveResult
{
    AnchorStatus status = AnchorStatus::Broken;
    Anchor anchor;             // possibly relocated
    int matchCount = 0;
};

QString anchorStatusName(AnchorStatus status);

class AnchorResolver
{
public:
    static QByteArray fileSha256(const QString &path);

    // Resolve against page-local text. currentSha is the hash of the file as
    // it exists now; anchor.sourceSha256 is the hash it was authored against.
    static ResolveResult resolve(const Anchor &anchor,
                                 const QString &pageText,
                                 const QByteArray &currentSha);

    // Resolve against every page of a document. The anchor's own page is
    // tried first; other pages are searched only when the hash differs, so
    // an inserted page still relocates while ambiguity across pages is
    // reported, not guessed.
    static ResolveResult resolvePages(const Anchor &anchor,
                                      const QVector<QString> &pages,
                                      const QByteArray &currentSha);

    // Build a fresh anchor from page-local offsets. Text is sliced from the
    // page text, never supplied by the caller.
    static Anchor make(const QString &pageText, int page, int start, int end,
                       const QByteArray &sha, quint32 version, const QString &uri);

    // Convenience for PDF pages: text comes straight from QPdfDocument.
    static ResolveResult resolvePdf(const Anchor &anchor,
                                    QPdfDocument *document,
                                    const QByteArray &currentSha);
};