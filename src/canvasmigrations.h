#pragma once

#include <QJsonObject>
#include <QString>

// Pure, file-free schema migrations and structural validation for persisted
// Canvas Works and curated snapshots. New persistent fields bump
// kCurrentSchemaVersion and add one pure N -> N+1 step; old Works migrate
// deterministically on load and are validated again at save/import/export.
namespace CanvasMigrations {

constexpr int kCurrentSchemaVersion = 4;

// Mutates `json` in place to the current schema. Fails on unsupported future
// versions. No file system, registry or UI access.
bool migrate(QJsonObject &json, QString *error = nullptr);

// Structural validation of a migrated Work at persistence boundaries.
bool validate(const QJsonObject &json, QString *error = nullptr);

bool migrateAndValidate(QJsonObject &json, QString *error = nullptr);

} // namespace CanvasMigrations
