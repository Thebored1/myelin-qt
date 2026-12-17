#include "documentstore.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

QString SourceDocument::displayTitle() const
{
    const QString trimmed = title.trimmed();
    if (!trimmed.isEmpty()) {
        return trimmed;
    }
    return path.isEmpty() ? QStringLiteral("Untitled document")
                          : QFileInfo(path).fileName();
}

DocumentStore::DocumentStore(QObject *parent)
    : QObject(parent)
    , m_directory(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                  + QStringLiteral("/documents"))
{
    QDir().mkpath(m_directory);
    load();
}

QString DocumentStore::documentsDirectory() const
{
    return m_directory;
}

const QVector<SourceDocument> &DocumentStore::documents() const
{
    return m_documents;
}

const SourceDocument *DocumentStore::document(const QString &id) const
{
    for (const SourceDocument &document : m_documents) {
        if (document.id == id) {
            return &document;
        }
    }
    return nullptr;
}

SourceDocument DocumentStore::createFromFile(const QString &sourcePath, QString *error)
{
    const QFileInfo info(sourcePath);
    if (!info.isFile()) {
        if (error) *error = tr("The file could not be read.");
        return {};
    }

    SourceDocument document;
    document.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    document.title = info.completeBaseName();
    if (document.title.trimmed().isEmpty()) {
        document.title = info.fileName();
    }
    document.created = QDateTime::currentDateTime();
    document.modified = document.created;

    QDir dir(copyDirectory(document.id));
    if (!dir.mkpath(QStringLiteral("."))) {
        if (error) *error = tr("Could not create the document's folder.");
        return {};
    }
    const QString copy = dir.filePath(info.fileName());
    if (!QFile::copy(sourcePath, copy)) {
        QDir(copyDirectory(document.id)).removeRecursively();
        if (error) *error = tr("Could not copy the file into the app.");
        return {};
    }
    // Read-only: this copy is what the reader sees, and nothing edits it.
    QFile::setPermissions(copy, QFileDevice::ReadOwner | QFileDevice::ReadUser
                                   | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    document.path = copy;

    m_documents.append(document);
    if (!save(document)) {
        m_documents.removeLast();
        QDir(copyDirectory(document.id)).removeRecursively();
        if (error) *error = tr("Could not write the document's record.");
        return {};
    }
    emit documentsChanged();
    return document;
}

bool DocumentStore::remove(const QString &id)
{
    int found = -1;
    for (int i = 0; i < m_documents.size(); ++i) {
        if (m_documents.at(i).id == id) {
            found = i;
            break;
        }
    }
    if (found < 0) {
        return false;
    }
    const QString meta = metaPath(id);
    if (QFile::exists(meta) && !QFile::remove(meta)) {
        return false;
    }
    QDir(copyDirectory(id)).removeRecursively();
    m_documents.removeAt(found);
    emit documentsChanged();
    return true;
}

void DocumentStore::load()
{
    m_documents.clear();

    const QDir dir(m_directory);
    const QFileInfoList files = dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files);
    for (const QFileInfo &info : files) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning().noquote() << "document store: cannot read" << info.filePath() << ":"
                                 << file.errorString() << "(skipped)";
            continue;
        }
        QJsonParseError error;
        const QJsonDocument json = QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error != QJsonParseError::NoError || !json.isObject()) {
            qWarning().noquote() << "document store: skipping corrupt record"
                                 << info.filePath() << ":" << error.errorString();
            continue;
        }
        const QJsonObject object = json.object();
        SourceDocument document;
        document.id = object.value(QStringLiteral("id")).toString();
        document.title = object.value(QStringLiteral("title")).toString();
        document.path = object.value(QStringLiteral("path")).toString();
        document.created = QDateTime::fromString(
            object.value(QStringLiteral("created")).toString(), Qt::ISODateWithMs);
        document.modified = QDateTime::fromString(
            object.value(QStringLiteral("modified")).toString(), Qt::ISODateWithMs);
        if (document.id.isEmpty() || document.id != info.completeBaseName()) {
            qWarning().noquote() << "document store: skipping record with mismatched id"
                                 << info.filePath();
            continue;
        }
        if (document.path.isEmpty()) {
            const QDir copy(copyDirectory(document.id));
            const QFileInfoList entries = copy.entryInfoList(QDir::Files);
            if (!entries.isEmpty()) {
                document.path = entries.first().filePath();
            }
        }
        m_documents.append(document);
    }
}

QString DocumentStore::metaPath(const QString &id) const
{
    return m_directory + QLatin1Char('/') + id + QStringLiteral(".json");
}

QString DocumentStore::copyDirectory(const QString &id) const
{
    return m_directory + QLatin1Char('/') + id;
}

bool DocumentStore::save(const SourceDocument &document)
{
    QSaveFile file(metaPath(document.id));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const QJsonObject object{
        {QStringLiteral("id"), document.id},
        {QStringLiteral("title"), document.title},
        {QStringLiteral("path"), document.path},
        {QStringLiteral("created"), document.created.toString(Qt::ISODateWithMs)},
        {QStringLiteral("modified"), document.modified.toString(Qt::ISODateWithMs)},
    };
    file.write(QJsonDocument(object).toJson(QJsonDocument::Indented));
    return file.commit();
}
