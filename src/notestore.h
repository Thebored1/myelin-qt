#pragma once

#include "note.h"

#include <QObject>
#include <QVector>

class NoteStore : public QObject
{
    Q_OBJECT

public:
    explicit NoteStore(QObject *parent = nullptr);

    QString notesDirectory() const;
    const QVector<Note> &notes() const;
    const Note *note(const QString &id) const;

    Note createNote();
    // touch=false keeps `modified` (bookkeeping, not an edit by the user).
    bool save(Note note, bool touch = true);
    bool remove(const QString &id);

    // Each note owns private copies of its sources in <notes>/<id>/sources.
    // The app never writes to the user's original file, and highlights are
    // drawn from anchors, so the copy's bytes (and its hash) stay intact.
    QString sourcesDirectory(const QString &id) const;
    bool ownsSource(const QString &id, const QString &path) const;
    // Copy a file into the note's folder; returns the copy's path or empty.
    QString importSource(const QString &id, const QString &path) const;

signals:
    void notesChanged();
    void noteSaved(const QString &id);

private:
    void load();
    QString filePath(const QString &id) const;
    int indexOf(const QString &id) const;

    QString m_directory;
    QVector<Note> m_notes;
};