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
    bool save(Note note);
    bool remove(const QString &id);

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