#include "notestore.h"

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

NoteStore::NoteStore(QObject *parent)
    : QObject(parent)
    , m_directory(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                  + QStringLiteral("/notes"))
{
    QDir().mkpath(m_directory);
    load();
}

QString NoteStore::notesDirectory() const
{
    return m_directory;
}

const QVector<Note> &NoteStore::notes() const
{
    return m_notes;
}

const Note *NoteStore::note(const QString &id) const
{
    const int index = indexOf(id);
    return index >= 0 ? &m_notes.at(index) : nullptr;
}

Note NoteStore::createNote()
{
    Note note;
    note.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    note.title = QStringLiteral("Untitled");
    note.created = QDateTime::currentDateTime();
    note.modified = note.created;

    m_notes.append(note);
    save(note);
    emit notesChanged();
    return note;
}

bool NoteStore::save(Note note, bool touch)
{
    const int index = indexOf(note.id);
    if (index < 0) {
        return false;
    }

    if (touch) {
        note.modified = QDateTime::currentDateTime();
    }

    QSaveFile file(filePath(note.id));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    file.write(QJsonDocument(note.toJson()).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        return false;
    }

    m_notes[index] = note;
    emit noteSaved(note.id);
    return true;
}

QString NoteStore::sourcesDirectory(const QString &id) const
{
    return m_directory + QLatin1Char('/') + id + QStringLiteral("/sources");
}

bool NoteStore::ownsSource(const QString &id, const QString &path) const
{
    const QString dir = QDir(sourcesDirectory(id)).absolutePath() + QLatin1Char('/');
    return QFileInfo(path).absoluteFilePath().startsWith(dir);
}

QString NoteStore::importSource(const QString &id, const QString &path) const
{
    if (ownsSource(id, path)) {
        return path;
    }
    const QFileInfo info(path);
    if (!info.isFile()) {
        return {};
    }
    QDir dir(sourcesDirectory(id));
    dir.mkpath(QStringLiteral("."));
    QString name = info.fileName();
    for (int n = 2; dir.exists(name); ++n) {
        name = QStringLiteral("%1-%2%3").arg(info.completeBaseName()).arg(n)
                   .arg(info.suffix().isEmpty() ? QString() : QStringLiteral(".") + info.suffix());
    }
    const QString target = dir.filePath(name);
    if (!QFile::copy(path, target)) {
        return {};
    }
    // Read-only: the copy is the bytes anchors are hashed against.
    QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::ReadUser
                                  | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    return target;
}

bool NoteStore::remove(const QString &id)
{
    const int index = indexOf(id);
    if (index < 0) {
        return false;
    }
    if (!QFile::remove(filePath(id))) {
        return false;
    }
    QDir(m_directory + QLatin1Char('/') + id).removeRecursively();
    m_notes.removeAt(index);
    emit notesChanged();
    return true;
}

QString NoteStore::filePath(const QString &id) const
{
    return m_directory + QLatin1Char('/') + id + QStringLiteral(".json");
}

int NoteStore::indexOf(const QString &id) const
{
    for (int i = 0; i < m_notes.size(); ++i) {
        if (m_notes.at(i).id == id) {
            return i;
        }
    }
    return -1;
}

void NoteStore::load()
{
    m_notes.clear();

    const QDir dir(m_directory);
    const QFileInfoList files = dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files);
    for (const QFileInfo &info : files) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning().noquote() << "note store: cannot read" << info.filePath() << ":"
                                 << file.errorString() << "(skipped)";
            continue;
        }

        QJsonParseError error;
        const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error != QJsonParseError::NoError || !document.isObject()) {
            qWarning().noquote() << "note store: skipping corrupt record" << info.filePath()
                                 << ":" << error.errorString();
            continue;
        }

        Note note = Note::fromJson(document.object());
        if (note.id.isEmpty() || note.id != info.completeBaseName()) {
            qWarning().noquote() << "note store: skipping record with mismatched id"
                                 << info.filePath();
            continue;
        }
        if (!note.modified.isValid()) {
            note.modified = note.created;
        }
        if (!note.created.isValid()) {
            note.created = note.modified;
        }
        m_notes.append(note);
    }
}