#pragma once

#include "formulaengine.h"

#include <QByteArray>
#include <QHash>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QVector>

struct sqlite3;

// Derived formula readings (formula.sqlite), keyed by source SHA-256 + page
// + formula recipe (pipeline version and every pinned model hash). Like the
// OCR cache it is rebuildable: a page is stored once with all its formulas
// (possibly none) and read back instead of recomputed. Status (trusted or
// needs review) is computed from the stored measurements, never stored.
class FormulaStore
{
public:
    static constexpr int kSchemaVersion = 3; // 2: votes that settled a disagreement; 3: stray ink

    explicit FormulaStore(const QString &path);
    ~FormulaStore();
    FormulaStore(const FormulaStore &) = delete;
    FormulaStore &operator=(const FormulaStore &) = delete;

    static QString defaultPath();
    bool open(QString *error = nullptr);
    int schemaVersion() const;

    bool hasPage(const QByteArray &docSha, int page, const QString &recipe) const;
    QVector<FormulaRecord> page(const QByteArray &docSha, int page, const QString &recipe) const;
    // Pages already processed under `recipe`.
    QSet<int> donePages(const QByteArray &docSha, const QString &recipe) const;
    bool storePage(const QByteArray &docSha, int page, const QString &recipe,
                   const QVector<FormulaRecord> &records, const QVector<QRectF> &strays = {},
                   QString *error = nullptr);
    // Ink of the page that nothing read (FormulaPlace::strayInk).
    QVector<QRectF> strays(const QByteArray &docSha, int page, const QString &recipe) const;
    // Drops pages of other recipes for this document (a model or pipeline
    // update supersedes them).
    bool pruneRecipes(const QByteArray &docSha, const QString &keepRecipe);
    bool pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed = nullptr,
                              QString *error = nullptr);

private:
    bool migrate(QString *error);
    QString m_path;
    sqlite3 *m_db = nullptr;
};

// The user's corrections of formula readings: user data, not derived.
// One correction pins the LaTeX of the formula at a page region of a source
// (matched to fresh readings by overlap, so it survives model updates). An
// accepted machine reading is stored the same way (confirmed = true).
struct FormulaCorrection
{
    int page = 0;
    QRectF box;
    QString latex;
    bool confirmed = false;   // the user accepted the machine reading as is
    qint64 modifiedMs = 0;

    bool isValid() const;
    QJsonObject toJson() const;
    static FormulaCorrection fromJson(const QJsonObject &json);
};

// formulacorrections.sqlite (WAL, transactions). Every change is recorded in
// local history (kind "formulas", scope = source SHA-256 hex) as a snapshot
// of the source's corrections: {"schema_version": 1, "corrections": [...]}.
class FormulaCorrectionStore
{
public:
    static constexpr int kSchemaVersion = 1;          // database
    static constexpr int kSnapshotSchemaVersion = 1;  // history / export JSON

    explicit FormulaCorrectionStore(const QString &path);
    ~FormulaCorrectionStore();
    FormulaCorrectionStore(const FormulaCorrectionStore &) = delete;
    FormulaCorrectionStore &operator=(const FormulaCorrectionStore &) = delete;

    static QString defaultPath();
    bool open(QString *error = nullptr);
    int schemaVersion() const;

    QVector<FormulaCorrection> corrections(const QByteArray &docSha) const;
    // Replaces every correction of the source in one transaction.
    bool replaceAll(const QByteArray &docSha, const QVector<FormulaCorrection> &corrections,
                    QString *error = nullptr);
    bool pruneDocumentsExcept(const QSet<QByteArray> &keep, int *removed = nullptr,
                              QString *error = nullptr);

    // Canonical snapshot (sorted, compact) for history.
    static QByteArray snapshot(const QVector<FormulaCorrection> &corrections);
    // Validates and upgrades a snapshot; refuses unknown future versions.
    static bool fromSnapshot(const QByteArray &bytes, QVector<FormulaCorrection> *out,
                             QString *error = nullptr);
    // The correction for a formula at `box` on `page`: the best overlap
    // (intersection over union >= 0.5).
    static int match(const QVector<FormulaCorrection> &corrections, int page, const QRectF &box);

private:
    bool migrate(QString *error);
    QString m_path;
    sqlite3 *m_db = nullptr;
};

namespace FormulaStatus {
enum Status { Corrected, Trusted, NeedsReview, Pending };
// Trusted: both recognisers agree (normalised LaTeX) and the reading renders.
// Pending: only the first recogniser has read it so far.
Status of(const FormulaRecord &record, const FormulaCorrection *correction);
QString text(const FormulaRecord &record, const FormulaCorrection *correction);
} // namespace FormulaStatus
