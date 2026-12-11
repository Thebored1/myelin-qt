#include "exporter.h"

#include <QResource>

#include "markdownrenderer.h"
#include "note.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrl>

static void ensurePublishResources()
{
    Q_INIT_RESOURCE(publish);
}

namespace {
QByteArray resource(const QString &name)
{
    ensurePublishResources();
    QFile file(QStringLiteral(":/publish/") + name);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QString jsonForScript(const QJsonDocument &doc)
{
    // Safe inside <script type="application/json">.
    return QString::fromUtf8(doc.toJson(QJsonDocument::Compact))
        .replace(QStringLiteral("</"), QStringLiteral("<\\/"));
}
} // namespace

bool exportNote(const Note &note, const QString &directory, QString *error)
{
    QDir dir(directory);

    // Sources: bundle what may be redistributed, link the rest.
    QHash<QString, QString> bundled; // app path -> relative path in export
    QJsonArray sources;
    for (const QString &path : note.documents) {
        const SourceInfo info = note.sourceInfo.value(path);
        QJsonObject source = info.toJson();
        source.insert(QStringLiteral("name"), QFileInfo(path).fileName());
        source.insert(QStringLiteral("url"), info.url());
        if (info.bundleAllowed()) {
            dir.mkpath(QStringLiteral("sources"));
            const QString relative = QStringLiteral("sources/") + QFileInfo(path).fileName();
            QFile::remove(dir.filePath(relative));
            if (!QFile::copy(path, dir.filePath(relative))) {
                if (error) *error = QStringLiteral("Could not copy %1").arg(path);
                return false;
            }
            QFile::setPermissions(dir.filePath(relative),
                                  QFile::permissions(dir.filePath(relative)) | QFileDevice::WriteOwner);
            bundled.insert(path, relative);
            source.insert(QStringLiteral("bundled"), relative);
        } else {
            source.insert(QStringLiteral("bundled"), QJsonValue::Null);
        }
        sources.append(source);
    }

    // Attribution, printed as plain HTML (visible without JavaScript). CC BY
    // and BY-SA require title, creators, source link and licence link next
    // to any republished copy.
    QString attribution = QStringLiteral("<section class=\"sources\"><h2>Sources</h2><ol>");
    for (const QString &path : note.documents) {
        const SourceInfo info = note.sourceInfo.value(path);
        const QString name = QFileInfo(path).fileName();
        QString item = QStringLiteral("<li>");
        const QString title = info.title.isEmpty() ? name : info.title;
        item += QStringLiteral("“%1”").arg(title.toHtmlEscaped());
        if (!info.authors.isEmpty()) {
            item += QStringLiteral(" by ") + info.authors.join(QStringLiteral(", ")).toHtmlEscaped();
        }
        item += QStringLiteral(".");
        if (!info.url().isEmpty()) {
            item += QStringLiteral(" <a href=\"%1\">%1</a>.").arg(info.url().toHtmlEscaped());
        }
        if (!info.isPaper()) {
            item += QStringLiteral(" The author's own file, included as <a href=\"%1\">%1</a>.")
                        .arg(bundled.value(path).toHtmlEscaped());
        } else if (info.bundleAllowed()) {
            const QString url = SourceInfo::licenceUrl(info.licence);
            const QString licence = SourceInfo::licenceName(info.licence).toHtmlEscaped();
            item += QStringLiteral(" Licence: %1.")
                        .arg(url.isEmpty() ? licence
                                           : QStringLiteral("<a href=\"%1\">%2</a>").arg(url, licence));
            if (url.endsWith(QLatin1String("/licenses/"))) {
                item += QStringLiteral(" See the source for the licence version.");
            }
            const QString version = SourceInfo::versionName(info.copyVersion);
            if (!version.isEmpty() && info.copyVersion != QLatin1String("publishedVersion")) {
                item += QStringLiteral(" <strong>The included file is the %1, not the published "
                                       "article;</strong> quotes are anchored to this version.")
                            .arg(version.toHtmlEscaped());
            }
            item += QStringLiteral(" Included unmodified, as a separate file: <a href=\"%1\">%1</a>.")
                        .arg(bundled.value(path).toHtmlEscaped());
            if (!info.downloadedFrom.isEmpty()) {
                item += QStringLiteral(" Retrieved from %1.").arg(QUrl(info.downloadedFrom).host().toHtmlEscaped());
            }
        } else {
            item += QStringLiteral(" Not included here; follow the link to read it.");
        }
        attribution += item + QStringLiteral("</li>");
    }
    attribution += QStringLiteral("</ol></section>");

    // Anchors: identical struct, plus how to reach the source.
    QJsonArray anchors;
    const QVector<bool> referenced = Note::referencedAnchors(note.body, note.anchors.size());
    for (qsizetype i = 0; i < note.anchors.size(); ++i) {
        if (!referenced.at(i)) {
            anchors.append(QJsonValue::Null); // removed from the note: not published
            continue;
        }
        Anchor anchor = note.anchors.at(i);
        const SourceInfo info = note.sourceInfo.value(anchor.sourceUri);
        anchor.sourceKind = info.kind;
        anchor.sourceId = info.id;
        // Locator: the bundled copy if there is one, otherwise nothing local.
        anchor.sourceUri = bundled.value(anchor.sourceUri);
        anchors.append(anchor.toJson());
    }
    const QJsonDocument anchorsDoc(anchors);

    QString body = MarkdownRenderer::toHtml(note.body);
    static const QRegularExpression link(QStringLiteral("<a href=\"anchor:(\\d+)\">(.*?)</a>"));
    QString out;
    qsizetype last = 0;
    for (auto it = link.globalMatch(body); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        out += QStringView(body).mid(last, m.capturedStart() - last);
        out += QStringLiteral("<span class=\"anchor\" tabindex=\"0\" data-index=\"%1\">%2</span>")
                   .arg(m.captured(1).toInt() - 1).arg(m.captured(2));
        last = m.capturedEnd();
    }
    out += QStringView(body).mid(last);

    QString html = QString::fromUtf8(resource(QStringLiteral("reader.html")));
    html.replace(QStringLiteral("{{TITLE}}"), note.displayTitle().toHtmlEscaped());
    html.replace(QStringLiteral("{{BODY}}"), out);
    html.replace(QStringLiteral("{{ATTRIBUTION}}"), attribution);
    html.replace(QStringLiteral("{{ANCHORS}}"), jsonForScript(anchorsDoc));
    html.replace(QStringLiteral("{{SOURCES}}"), jsonForScript(QJsonDocument(sources)));
    html.replace(QStringLiteral("{{SCRIPT}}"), QString::fromUtf8(resource(QStringLiteral("reader.js"))));

    const QList<QPair<QString, QByteArray>> files = {
        {QStringLiteral("note.html"), html.toUtf8()},
        {QStringLiteral("anchors.json"), anchorsDoc.toJson(QJsonDocument::Indented)},
        {QStringLiteral("verify.py"), resource(QStringLiteral("verify.py"))},
    };
    for (const auto &[name, data] : files) {
        QFile file(dir.filePath(name));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(data) != data.size()) {
            if (error) *error = QStringLiteral("Could not write %1").arg(name);
            return false;
        }
    }
    return true;
}
