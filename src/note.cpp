#include "note.h"

#include <QJsonArray>
#include <QRandomGenerator>
#include <QSet>
#include <QRegularExpression>

#include <algorithm>

QString Note::displayTitle() const
{
    const QString trimmed = title.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("Untitled") : trimmed;
}


QVector<bool> Note::referencedAnchors(const QString &body, const QVector<Anchor> &anchors)
{
    // Plain indexOf scans, no regex: this runs on every keystroke.
    QVector<bool> referenced(anchors.size(), false);
    if (anchors.isEmpty()) return referenced;
    static const QString link = QStringLiteral("](anchor:");
    QSet<QStringView> ids; // views into body: no copies per keystroke
    for (qsizetype at = body.indexOf(link); at >= 0; at = body.indexOf(link, at + 1)) {
        qsizetype i = at + link.size();
        const qsizetype from = i;
        while (i < body.size() && isAnchorIdChar(body.at(i)) && i - from < 32) ++i;
        if (i > from && i < body.size() && body.at(i) == QLatin1Char(')')) {
            ids.insert(QStringView(body).mid(from, i - from));
        }
    }
    for (qsizetype k = 0; k < anchors.size(); ++k) {
        const QString &id = anchors.at(k).id;
        if (!id.isEmpty() && ids.contains(QStringView(id))) referenced[k] = true;
    }
    return referenced;
}

namespace {
// The quote as shown in a link. Display only: pdfium marks a line-break
// hyphen as U+FFFE (soft hyphen U+00AD elsewhere); drop it so
// "re\uFFFEsearch" reads "research". The anchor's stored text keeps the
// exact characters.
QString linkQuote(const QString &quote)
{
    QString text = quote;
    text.remove(QChar(0xFFFE));
    text.remove(QChar(0x00AD));
    text = text.simplified();
    text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('['), QStringLiteral("\\["));
    text.replace(QLatin1Char(']'), QStringLiteral("\\]"));
    return text;
}
} // namespace

QString Note::anchorLink(const QString &id, const QString &quote)
{
    return QStringLiteral("[“%1”](anchor:%2)").arg(linkQuote(quote), id);
}

QString Note::newAnchorId(const QVector<Anchor> &anchors)
{
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    for (;;) {
        QString id;
        id.reserve(6);
        id.append(QLatin1Char(alphabet[QRandomGenerator::global()->bounded(26)])); // starts with a letter
        for (int k = 1; k < 6; ++k) {
            id.append(QLatin1Char(alphabet[QRandomGenerator::global()->bounded(36)]));
        }
        const bool used = std::any_of(anchors.cbegin(), anchors.cend(),
                                      [&id](const Anchor &a) { return a.id == id; });
        if (!used) return id;
    }
}

QVector<int> Note::anchorIndices(const QVector<Anchor> &anchors, const QString &id)
{
    QVector<int> out;
    if (id.isEmpty()) return out;
    for (int k = 0; k < anchors.size(); ++k) {
        if (anchors.at(k).id == id) out.append(k);
    }
    return out;
}

bool Note::migrateToAnchorIds(Note &note)
{
    bool changed = migrateAnchorTokens(note.body, note.anchors); // [[anchor:N]] -> (anchor:N)
    for (Anchor &anchor : note.anchors) {
        if (anchor.id.isEmpty()) {
            anchor.id = newAnchorId(note.anchors);
            changed = true;
        }
    }
    static const QRegularExpression numbered(QStringLiteral("\\]\\(anchor:(\\d+)\\)"));
    if (!note.body.contains(QStringLiteral("](anchor:"))) return changed;
    QString out;
    qsizetype last = 0;
    for (auto it = numbered.globalMatch(note.body); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        const int number = m.captured(1).toInt();
        if (number < 1 || number > note.anchors.size()) continue;
        out += QStringView(note.body).mid(last, m.capturedStart() - last);
        out += QStringLiteral("](anchor:") + note.anchors.at(number - 1).id + QLatin1Char(')');
        last = m.capturedEnd();
        changed = true;
    }
    out += QStringView(note.body).mid(last);
    note.body = out;
    return changed;
}

bool Note::migrateAnchorTokens(QString &body, const QVector<Anchor> &anchors)
{
    static const QString legacy = QStringLiteral("[[anchor:");
    if (!body.contains(legacy)) {
        return false;
    }
    static const QRegularExpression token(
        QStringLiteral("\\[\\[anchor:(\\d+)\\]\\][ \\t]*(?:“[^”\\n]*”)?"));
    QString out;
    qsizetype last = 0;
    for (auto it = token.globalMatch(body); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        const int number = m.captured(1).toInt();
        out += QStringView(body).mid(last, m.capturedStart() - last);
        out += (number >= 1 && number <= anchors.size())
            ? QStringLiteral("[“%1”](anchor:%2)")
                  .arg(linkQuote(anchors.at(number - 1).text), QString::number(number))
            : m.captured(0);
        last = m.capturedEnd();
    }
    out += QStringView(body).mid(last);
    const bool changed = out != body;
    body = out;
    return changed;
}

QJsonObject Note::toJson() const
{
    QJsonObject object {
        {QStringLiteral("id"), id},
        {QStringLiteral("title"), title},
        {QStringLiteral("body"), body},
        {QStringLiteral("created"), created.toString(Qt::ISODateWithMs)},
        {QStringLiteral("modified"), modified.toString(Qt::ISODateWithMs)},
    };

    QJsonArray files;
    for (const QString &path : documents) {
        files.append(path);
    }
    object.insert(QStringLiteral("documents"), files);

    QJsonArray anchorArray;
    for (const Anchor &anchor : anchors) {
        anchorArray.append(anchor.toJson());
    }
    object.insert(QStringLiteral("anchors"), anchorArray);

    QJsonObject infos;
    for (auto it = sourceInfo.cbegin(); it != sourceInfo.cend(); ++it) {
        infos.insert(it.key(), it.value().toJson());
    }
    object.insert(QStringLiteral("source_info"), infos);
    return object;
}

Note Note::fromJson(const QJsonObject &json)
{
    Note note;
    note.id = json.value(QStringLiteral("id")).toString();
    note.title = json.value(QStringLiteral("title")).toString();
    note.body = json.value(QStringLiteral("body")).toString();
    note.created = QDateTime::fromString(json.value(QStringLiteral("created")).toString(), Qt::ISODateWithMs);
    note.modified = QDateTime::fromString(json.value(QStringLiteral("modified")).toString(), Qt::ISODateWithMs);

    const QJsonArray files = json.value(QStringLiteral("documents")).toArray();
    for (const QJsonValue &value : files) {
        const QString path = value.toString();
        if (!path.isEmpty()) {
            note.documents.append(path);
        }
    }

    const QJsonArray anchorArray = json.value(QStringLiteral("anchors")).toArray();
    for (const QJsonValue &value : anchorArray) {
        if (value.isObject()) {
            note.anchors.append(Anchor::fromJson(value.toObject()));
        }
    }
    const QJsonObject infos = json.value(QStringLiteral("source_info")).toObject();
    for (auto it = infos.constBegin(); it != infos.constEnd(); ++it) {
        note.sourceInfo.insert(it.key(), SourceInfo::fromJson(it.value().toObject()));
    }
    return note;
}