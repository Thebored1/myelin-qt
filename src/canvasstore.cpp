#include "canvasstore.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>

namespace {
QJsonArray rectArray(const QRectF &r)
{
    return QJsonArray{r.x(), r.y(), r.width(), r.height()};
}

QRectF rectFromArray(const QJsonArray &a)
{
    if (a.size() != 4) return {};
    return QRectF(a.at(0).toDouble(), a.at(1).toDouble(), a.at(2).toDouble(), a.at(3).toDouble());
}
} // namespace

QJsonObject CanvasObject::toJson() const
{
    QJsonObject o{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("x"), x},
        {QStringLiteral("y"), y},
        {QStringLiteral("w"), w},
        {QStringLiteral("h"), h},
        {QStringLiteral("text"), text},
        {QStringLiteral("font_size"), fontSize},
        {QStringLiteral("bold"), bold},
        {QStringLiteral("italic"), italic},
        {QStringLiteral("align"), align},
        {QStringLiteral("page"), page},
    };
    if (!sourcePath.isEmpty()) o.insert(QStringLiteral("source_path"), sourcePath);
    if (!sourceRect.isNull() && sourceRect.width() > 0 && sourceRect.height() > 0) {
        o.insert(QStringLiteral("source_rect"), rectArray(sourceRect));
    }
    return o;
}

CanvasObject CanvasObject::fromJson(const QJsonObject &json)
{
    CanvasObject o;
    o.id = json.value(QStringLiteral("id")).toString();
    o.kind = json.value(QStringLiteral("kind")).toString();
    o.x = json.value(QStringLiteral("x")).toDouble();
    o.y = json.value(QStringLiteral("y")).toDouble();
    o.w = qMax<qreal>(20, json.value(QStringLiteral("w")).toDouble(360));
    o.h = qMax<qreal>(20, json.value(QStringLiteral("h")).toDouble(240));
    o.text = json.value(QStringLiteral("text")).toString();
    o.fontSize = qBound<qreal>(8, json.value(QStringLiteral("font_size")).toDouble(28), 240);
    o.bold = json.value(QStringLiteral("bold")).toBool();
    o.italic = json.value(QStringLiteral("italic")).toBool();
    o.align = qBound(0, json.value(QStringLiteral("align")).toInt(), 2);
    o.sourcePath = json.value(QStringLiteral("source_path")).toString();
    o.page = qMax(0, json.value(QStringLiteral("page")).toInt());
    o.sourceRect = rectFromArray(json.value(QStringLiteral("source_rect")).toArray());
    if (o.sourceRect.width() <= 0 || o.sourceRect.height() <= 0) o.sourceRect = QRectF();
    return o;
}

QJsonObject CanvasView::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("center_x"), centerX},
        {QStringLiteral("center_y"), centerY},
        {QStringLiteral("zoom"), zoom},
    };
}

CanvasView CanvasView::fromJson(const QJsonObject &json)
{
    CanvasView v;
    v.id = json.value(QStringLiteral("id")).toString();
    v.centerX = json.value(QStringLiteral("center_x")).toDouble(540);
    v.centerY = json.value(QStringLiteral("center_y")).toDouble(360);
    v.zoom = qBound<qreal>(0.2, json.value(QStringLiteral("zoom")).toDouble(1.0), 8.0);
    return v;
}

QJsonObject CanvasLink::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("from"), fromId},
        {QStringLiteral("to"), toId},
        {QStringLiteral("label"), label},
    };
}

CanvasLink CanvasLink::fromJson(const QJsonObject &json)
{
    CanvasLink link;
    link.id = json.value(QStringLiteral("id")).toString();
    link.fromId = json.value(QStringLiteral("from")).toString();
    link.toId = json.value(QStringLiteral("to")).toString();
    link.label = json.value(QStringLiteral("label")).toString();
    if (link.label.trimmed().isEmpty()) link.label = QStringLiteral("supports");
    return link;
}

QString CanvasWork::displayTitle() const
{
    const QString trimmed = title.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("Untitled canvas") : trimmed;
}

qreal CanvasWork::contentHeight() const
{
    qreal bottom = 1440.0;
    for (const CanvasObject &object : objects) {
        bottom = qMax(bottom, object.y + object.h + 160.0);
    }
    for (const CanvasView &view : views) {
        bottom = qMax(bottom, view.centerY + 300.0);
    }
    return bottom;
}

QJsonObject CanvasWork::toJson() const
{
    QJsonArray objectArray;
    for (const CanvasObject &object : objects) objectArray.append(object.toJson());
    QJsonArray viewArray;
    for (const CanvasView &view : views) viewArray.append(view.toJson());
    QJsonArray linkArray;
    for (const CanvasLink &link : links) linkArray.append(link.toJson());
    QJsonArray sourceArray;
    for (const QString &source : sources) sourceArray.append(source);
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("title"), title},
        {QStringLiteral("created"), created.toString(Qt::ISODateWithMs)},
        {QStringLiteral("modified"), modified.toString(Qt::ISODateWithMs)},
        {QStringLiteral("objects"), objectArray},
        {QStringLiteral("views"), viewArray},
        {QStringLiteral("links"), linkArray},
        {QStringLiteral("sources"), sourceArray},
    };
}

CanvasWork CanvasWork::fromJson(const QJsonObject &json)
{
    CanvasWork canvas;
    canvas.id = json.value(QStringLiteral("id")).toString();
    canvas.title = json.value(QStringLiteral("title")).toString();
    canvas.created = QDateTime::fromString(json.value(QStringLiteral("created")).toString(),
                                           Qt::ISODateWithMs);
    canvas.modified = QDateTime::fromString(json.value(QStringLiteral("modified")).toString(),
                                            Qt::ISODateWithMs);
    for (const QJsonValue &value : json.value(QStringLiteral("objects")).toArray()) {
        const CanvasObject object = CanvasObject::fromJson(value.toObject());
        if (object.id.isEmpty()) continue;
        if (object.kind != QLatin1String("text") && object.kind != QLatin1String("source")) continue;
        if (object.kind == QLatin1String("source") && object.sourcePath.isEmpty()) continue;
        canvas.objects.append(object);
    }
    for (const QJsonValue &value : json.value(QStringLiteral("views")).toArray()) {
        CanvasView view = CanvasView::fromJson(value.toObject());
        if (view.id.isEmpty()) view.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        canvas.views.append(view);
    }
    for (const QJsonValue &value : json.value(QStringLiteral("links")).toArray()) {
        CanvasLink link = CanvasLink::fromJson(value.toObject());
        if (link.id.isEmpty()) link.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (!link.fromId.isEmpty() && !link.toId.isEmpty() && link.fromId != link.toId) {
            canvas.links.append(link);
        }
    }
    for (const QJsonValue &value : json.value(QStringLiteral("sources")).toArray()) {
        const QString path = value.toString();
        if (!path.isEmpty()) canvas.sources.append(path);
    }
    if (!canvas.created.isValid()) canvas.created = canvas.modified;
    if (!canvas.modified.isValid()) canvas.modified = canvas.created;
    if (!canvas.created.isValid()) canvas.created = canvas.modified = QDateTime::currentDateTime();
    return canvas;
}

CanvasStore::CanvasStore(QObject *parent)
    : QObject(parent)
    , m_directory(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                  + QStringLiteral("/canvases"))
{
    QDir().mkpath(m_directory);
    load();
}

QString CanvasStore::canvasesDirectory() const
{
    return m_directory;
}

const QVector<CanvasWork> &CanvasStore::canvases() const
{
    return m_canvases;
}

const CanvasWork *CanvasStore::canvas(const QString &id) const
{
    const int index = indexOf(id);
    return index >= 0 ? &m_canvases.at(index) : nullptr;
}

CanvasWork CanvasStore::createCanvas()
{
    CanvasWork canvas;
    canvas.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    canvas.title = QStringLiteral("Untitled canvas");
    canvas.created = canvas.modified = QDateTime::currentDateTime();
    m_canvases.append(canvas);
    save(canvas, false);
    emit canvasesChanged();
    return canvas;
}

bool CanvasStore::save(CanvasWork canvas, bool touch)
{
    const int index = indexOf(canvas.id);
    if (index < 0) return false;
    if (touch) canvas.modified = QDateTime::currentDateTime();
    QSaveFile file(filePath(canvas.id));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    file.write(QJsonDocument(canvas.toJson()).toJson(QJsonDocument::Indented));
    if (!file.commit()) return false;
    m_canvases[index] = canvas;
    emit canvasSaved(canvas.id);
    return true;
}

bool CanvasStore::remove(const QString &id)
{
    const int index = indexOf(id);
    if (index < 0) return false;
    if (!QFile::remove(filePath(id))) return false;
    QDir(m_directory + QLatin1Char('/') + id).removeRecursively();
    m_canvases.removeAt(index);
    emit canvasesChanged();
    return true;
}

QString CanvasStore::sourcesDirectory(const QString &id) const
{
    return m_directory + QLatin1Char('/') + id + QStringLiteral("/sources");
}

bool CanvasStore::ownsSource(const QString &id, const QString &path) const
{
    const QString dir = QDir(sourcesDirectory(id)).absolutePath() + QLatin1Char('/');
    return QFileInfo(path).absoluteFilePath().startsWith(dir);
}

QString CanvasStore::importSource(const QString &id, const QString &path) const
{
    if (ownsSource(id, path)) return path;
    const QFileInfo info(path);
    if (!info.isFile()) return {};
    QDir dir(sourcesDirectory(id));
    if (!dir.mkpath(QStringLiteral("."))) return {};
    QString name = info.fileName();
    for (int n = 2; dir.exists(name); ++n) {
        name = QStringLiteral("%1-%2%3").arg(info.completeBaseName()).arg(n)
                   .arg(info.suffix().isEmpty() ? QString() : QStringLiteral(".") + info.suffix());
    }
    const QString target = dir.filePath(name);
    if (!QFile::copy(path, target)) return {};
    QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::ReadUser
                                  | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    return target;
}

void CanvasStore::load()
{
    m_canvases.clear();
    const QDir dir(m_directory);
    for (const QFileInfo &info : dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning().noquote() << "canvas store: cannot read" << info.filePath() << ":"
                                 << file.errorString() << "(skipped)";
            continue;
        }
        QJsonParseError error;
        const QJsonDocument json = QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error != QJsonParseError::NoError || !json.isObject()) {
            qWarning().noquote() << "canvas store: skipping corrupt record"
                                 << info.filePath() << ":" << error.errorString();
            continue;
        }
        CanvasWork canvas = CanvasWork::fromJson(json.object());
        if (canvas.id.isEmpty() || canvas.id != info.completeBaseName()) {
            qWarning().noquote() << "canvas store: skipping record with mismatched id"
                                 << info.filePath();
            continue;
        }
        m_canvases.append(canvas);
    }
}

QString CanvasStore::filePath(const QString &id) const
{
    return m_directory + QLatin1Char('/') + id + QStringLiteral(".json");
}

int CanvasStore::indexOf(const QString &id) const
{
    for (int i = 0; i < m_canvases.size(); ++i) {
        if (m_canvases.at(i).id == id) return i;
    }
    return -1;
}
