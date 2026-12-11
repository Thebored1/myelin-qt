#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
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
    // How a reader can reach the source: "local_file", "doi" or "arxiv",
    // plus the identifier (e.g. 10.1145/1234, 2301.01234v2). Filled from the
    // note's SourceInfo at export so the published anchor names the paper.
    QString sourceKind;
    QString sourceId;
    // Deterministic source-block identity plus character offsets inside that
    // block. Empty blockId means a legacy page-offset anchor; the page/start/
    // end fields above remain the fallback and the drawing locator.
    QByteArray blockId;       // 32 bytes
    quint32 blockStart = 0;
    quint32 blockEnd = 0;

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

// What a note knows about one attached source document.
struct SourceInfo
{
    QString kind = QStringLiteral("local_file"); // local_file | doi | arxiv
    QString id;                                  // DOI or arXiv ID (versioned)
    // Licence of *this file*: from the OpenAlex location it was downloaded
    // from, or picked by the user. Values: "cc-by", "cc-by-4.0", "cc-by-sa",
    // "cc-by-sa-4.0", "cc0", "public-domain", others (e.g. "cc-by-nc"), or
    // empty = unknown / not open.
    QString licence;
    QString licenceSource;  // "openalex" | "user"
    QString downloadedFrom; // URL the PDF was fetched from, if any
    // Which version this file is: publishedVersion | acceptedVersion |
    // submittedVersion (preprint). Empty if unknown (e.g. your own copy).
    QString copyVersion;
    static QString versionName(const QString &version);
    // For attribution on export (required by CC BY / BY-SA).
    QString title;
    QStringList authors;

    bool isPaper() const { return kind != QLatin1String("local_file") && !id.isEmpty(); }
    // Your own local file is always bundled; a paper only under a licence
    // that allows republishing it unchanged.
    bool bundleAllowed() const { return !isPaper() || licenceAllowsBundling(licence); }
    QString url() const;
    QJsonObject toJson() const;
    static SourceInfo fromJson(const QJsonObject &json);
    // Best-effort guess from the file name and the first page's text.
    static SourceInfo detect(const QString &fileName, const QString &firstPageText);

    // Licences that allow redistributing the file unchanged, commercially.
    static bool licenceAllowsBundling(const QString &licence);
    static QString licenceName(const QString &licence);
    // Link to the licence text; empty if the version isn't known.
    static QString licenceUrl(const QString &licence);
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
    // Same hash, but cached on disk keyed by size + mtime. Opening a note
    // must never read a whole PDF just to learn its hash; the first caller
    // in a session pays for the read, later sessions reuse the entry.
    static QByteArray cachedFileSha256(const QString &path);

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