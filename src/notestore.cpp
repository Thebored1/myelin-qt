#include "notestore.h"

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

bool NoteStore::save(Note note)
{
    const int index = indexOf(note.id);
    if (index < 0) {
        return false;
    }

    note.modified = QDateTime::currentDateTime();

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

bool NoteStore::remove(const QString &id)
{
    const int index = indexOf(id);
    if (index < 0) {
        return false;
    }
    if (!QFile::remove(filePath(id))) {
        return false;
    }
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
            continue;
        }

        QJsonParseError error;
        const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error != QJsonParseError::NoError || !document.isObject()) {
            continue;
        }

        Note note = Note::fromJson(document.object());
        if (note.id.isEmpty() || note.id != info.completeBaseName()) {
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