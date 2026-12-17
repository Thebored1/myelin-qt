#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QObject>
#include <QRectF>
#include <QString>
#include <QVector>

// A placed object on a Canvas Work. Coordinates are logical canvas units on
// a 1080-wide sheet; height is unlimited. Text and source objects share the
// same frame so the canvas never stores a frozen crop: a source object is a
// live window onto a region of its original source bytes.
struct CanvasObject
{
    QString id;
    QString kind;            // "text" | "source"
    qreal x = 0;
    qreal y = 0;
    qreal w = 360;
    qreal h = 240;
    QString text;
    qreal fontSize = 28;
    bool bold = false;
    bool italic = false;
    int align = 0;           // 0 left, 1 center, 2 right
    QString sourcePath;      // imported private copy inside the canvas folder
    int page = 0;            // PDF page (0-based); images have one surface
    QRectF sourceRect;       // PDF points / image pixels; empty = whole source

    QRectF bounds() const { return QRectF(x, y, w, h); }
    QJsonObject toJson() const;
    static CanvasObject fromJson(const QJsonObject &json);
};

// A directed camera position over the same canvas. Scroll in Read mode moves
// the canvas physically between these positions; nothing is duplicated or
// cropped out of the canvas.
struct CanvasView
{
    QString id;
    qreal centerX = 540;
    qreal centerY = 360;
    qreal zoom = 1.0;        // 1.0 = the full 1080 logical width fits the viewport
    QJsonObject toJson() const;
    static CanvasView fromJson(const QJsonObject &json);
};

// A directed observation -> decision relation: the source object is the
// observation, the text object is the design decision it supports. Links
// are explicit so a reader can see the support relation without guessing
// from proximity on the canvas.
struct CanvasLink
{
    QString id;
    QString fromId; // text object (decision)
    QString toId;   // source object (observation)
    QString label;  // short relation label, default "supports"
    QJsonObject toJson() const;
    static CanvasLink fromJson(const QJsonObject &json);
};

struct CanvasWork
{
    static constexpr qreal kWidth = 1080.0;
    QString id;
    QString title;
    QDateTime created;
    QDateTime modified;
    QVector<CanvasObject> objects; // vector order is explicit reading / z order
    QVector<CanvasView> views;     // ordered camera path
    QVector<CanvasLink> links;     // explicit observation -> decision support
    QVector<QString> sources;      // private source copies owned by this canvas

    QString displayTitle() const;
    qreal contentHeight() const;
    QJsonObject toJson() const;
    static CanvasWork fromJson(const QJsonObject &json);
};

// One JSON file per canvas, saved atomically, with its own private source
// copies (the original files are never modified or referenced in place).
class CanvasStore : public QObject
{
    Q_OBJECT
public:
    explicit CanvasStore(QObject *parent = nullptr);

    QString canvasesDirectory() const;
    const QVector<CanvasWork> &canvases() const;
    const CanvasWork *canvas(const QString &id) const;

    CanvasWork createCanvas();
    bool save(CanvasWork canvas, bool touch = true);
    bool remove(const QString &id);
    QString sourcesDirectory(const QString &id) const;
    bool ownsSource(const QString &id, const QString &path) const;
    QString importSource(const QString &id, const QString &path) const;

signals:
    void canvasesChanged();
    void canvasSaved(const QString &id);

private:
    void load();
    QString filePath(const QString &id) const;
    int indexOf(const QString &id) const;

    QString m_directory;
    QVector<CanvasWork> m_canvases;
};
