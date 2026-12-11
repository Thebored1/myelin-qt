#include "note.h"

#include <QJsonArray>
#include <QRegularExpression>

QString Note::displayTitle() const
{
    const QString trimmed = title.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("Untitled") : trimmed;
}

namespace {
// Parses the digits at body[i...] followed by `close`; returns the number or 0.
qsizetype numberThen(const QString &body, qsizetype i, QLatin1String close)
{
    qsizetype number = 0;
    const qsizetype start = i;
    while (i < body.size() && body.at(i).isDigit() && i - start < 9) {
        number = number * 10 + body.at(i).digitValue();
        ++i;
    }
    return (i > start && QStringView(body).mid(i, close.size()) == close) ? number : 0;
}
} // namespace

QVector<bool> Note::referencedAnchors(const QString &body, qsizetype anchorCount)
{
    // Plain indexOf scans, no regex: this runs on every keystroke.
    QVector<bool> referenced(anchorCount, false);
    auto scan = [&](const QString &token, QLatin1String close) {
        for (qsizetype at = body.indexOf(token); at >= 0; at = body.indexOf(token, at + 1)) {
            const qsizetype number = numberThen(body, at + token.size(), close);
            if (number >= 1 && number <= anchorCount) {
                referenced[number - 1] = true;
            }
        }
    };
    static const QString link = QStringLiteral("](anchor:");
    static const QString legacy = QStringLiteral("[[anchor:");
    scan(link, QLatin1String(")"));
    scan(legacy, QLatin1String("]]"));
    return referenced;
}

QString Note::anchorLink(int number, const QString &quote)
{
    // Display only: pdfium marks a line-break hyphen as U+FFFE (soft hyphen
    // U+00AD elsewhere). Drop it so "re\uFFFEsearch" reads "research". The
    // anchor's stored text keeps the exact characters.
    QString text = quote;
    text.remove(QChar(0xFFFE));
    text.remove(QChar(0x00AD));
    text = text.simplified();
    text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('['), QStringLiteral("\\["));
    text.replace(QLatin1Char(']'), QStringLiteral("\\]"));
    return QStringLiteral("[“%1”](anchor:%2)").arg(text).arg(number);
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
            ? anchorLink(number, anchors.at(number - 1).text)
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