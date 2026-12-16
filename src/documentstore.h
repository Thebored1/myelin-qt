#pragma once

#include <QDateTime>
#include <QObject>
#include <QString>
#include <QVector>

// A source document that exists on its own, the way a note does. It is not
// attached to any note: "Open document" creates one of these, with its own
// private read-only copy of the file, and it can be opened from Home at any
// time. A note that cites it later still stores its own copy, so the two
// never share mutable bytes.
struct SourceDocument
{
    QString id;
    QString title;
    QString path; // private copy inside documents/<id>/
    QDateTime created;
    QDateTime modified;

    QString displayTitle() const;
};

class DocumentStore : public QObject
{
    Q_OBJECT

public:
    explicit DocumentStore(QObject *parent = nullptr);

    QString documentsDirectory() const;
    const QVector<SourceDocument> &documents() const;
    const SourceDocument *document(const QString &id) const;

    // Copy sourcePath into the document's own folder and record it.
    // Returns an empty id and sets error when the copy cannot be made.
    SourceDocument createFromFile(const QString &sourcePath, QString *error = nullptr);
    bool remove(const QString &id);

signals:
    void documentsChanged();

private:
    void load();
    QString metaPath(const QString &id) const;
    QString copyDirectory(const QString &id) const;
    bool save(const SourceDocument &document);

    QString m_directory;
    QVector<SourceDocument> m_documents;
};
