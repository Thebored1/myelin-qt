#include "paperfetch.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QSettings>
#include <QTimer>
#include <QUrlQuery>

namespace {
constexpr int kMaxAttempts = 4;
constexpr int kMaxRetryAfterSeconds = 30;
const char *kKeySetting = "openalex/api_key";
} // namespace

PaperFetcher::PaperFetcher(QObject *parent)
    : QObject(parent)
    , m_network(new QNetworkAccessManager(this))
{
}

QString PaperFetcher::apiKey()
{
    return QSettings().value(QLatin1String(kKeySetting)).toString().trimmed();
}

void PaperFetcher::setApiKey(const QString &key)
{
    QSettings().setValue(QLatin1String(kKeySetting), key.trimmed());
}

void PaperFetcher::get(const QUrl &url, int attempt, std::function<void(QNetworkReply *)> done)
{
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setHeader(QNetworkRequest::UserAgentHeader, QByteArrayLiteral("MyelinNotes/0.1"));
    // Inactivity timeout only (no total limit): arXiv throttles to a crawl
    // at times, and 30 s of silence was too strict for it.
    request.setTransferTimeout(120000);
    QNetworkReply *reply = m_network->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, url, attempt, done] {
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 429 && attempt + 1 < kMaxAttempts) {
            // Shared university IPs hit rate limits; wait as told, with backoff.
            bool ok = false;
            int wait = reply->rawHeader("Retry-After").trimmed().toInt(&ok);
            if (!ok || wait <= 0) wait = 1 << attempt;
            reply->deleteLater();
            QTimer::singleShot(qMin(wait, kMaxRetryAfterSeconds) * 1000, this,
                               [this, url, attempt, done] { get(url, attempt + 1, done); });
            return;
        }
        // Run the callback after this signal has returned, and delete the
        // reply only once the callback is done. Callbacks open dialogs (nested
        // event loops); deleting the reply inside one crashed the app.
        QMetaObject::invokeMethod(this, [reply, done] {
            done(reply);
            reply->deleteLater();
        }, Qt::QueuedConnection);
    });
}

void PaperFetcher::lookupDoi(const QString &doi,
                             std::function<void(const Work &, const QString &)> done)
{
    QUrl url(QStringLiteral("https://api.openalex.org/works/https://doi.org/") + doi);
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("select"),
                       QStringLiteral("doi,title,authorships,open_access,locations"));
    if (const QString key = apiKey(); !key.isEmpty()) {
        query.addQueryItem(QStringLiteral("api_key"), key);
    }
    url.setQuery(query);
    get(url, 0, [done](QNetworkReply *reply) {
        Work work;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError) {
            done(work, status == 404 ? QObject::tr("OpenAlex doesn't know this DOI")
                       : status == 429 ? QObject::tr("OpenAlex rate limit; try again later or add an API key in Settings")
                       : reply->errorString());
            return;
        }
        const QJsonObject json = QJsonDocument::fromJson(reply->readAll()).object();
        work.isOa = json.value(QStringLiteral("open_access")).toObject()
                        .value(QStringLiteral("is_oa")).toBool();
        work.title = json.value(QStringLiteral("title")).toString();
        for (const QJsonValue &a : json.value(QStringLiteral("authorships")).toArray()) {
            const QString name = a.toObject().value(QStringLiteral("author")).toObject()
                                     .value(QStringLiteral("display_name")).toString();
            if (!name.isEmpty()) work.authors.append(name);
        }
        for (const QJsonValue &v : json.value(QStringLiteral("locations")).toArray()) {
            const QJsonObject loc = v.toObject();
            work.locations.append({loc.value(QStringLiteral("pdf_url")).toString(),
                                   loc.value(QStringLiteral("landing_page_url")).toString(),
                                   loc.value(QStringLiteral("license")).toString(),
                                   loc.value(QStringLiteral("version")).toString()});
        }
        done(work, {});
    });
}

void PaperFetcher::downloadPdf(const QUrl &url, const QString &target,
                               std::function<void(bool, const QString &)> done)
{
    get(url, 0, [target, done](QNetworkReply *reply) {
        if (reply->error() != QNetworkReply::NoError) {
            done(false, reply->errorString());
            return;
        }
        const QString type = reply->header(QNetworkRequest::ContentTypeHeader).toString().toLower();
        // Some publisher servers send junk types for real PDFs (jstatsoft.org
        // sends "pb"), so the type can only veto: anything declaring itself a
        // web page, text or JSON is a challenge/interstitial, not the paper.
        const bool typeOk = !(type.startsWith(QLatin1String("text/"))
                              || type.contains(QLatin1String("html"))
                              || type.contains(QLatin1String("json"))
                              || type.contains(QLatin1String("xml")));
        const QByteArray data = reply->readAll();
        if (!typeOk || !data.startsWith("%PDF-")) {
            done(false, typeOk ? QObject::tr("response is not a PDF")
                               : QObject::tr("server sent %1, not a PDF").arg(type));
            return;
        }
        QSaveFile file(target);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
            done(false, QObject::tr("could not save the file"));
            return;
        }
        QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::ReadUser
                                      | QFileDevice::ReadGroup | QFileDevice::ReadOther);
        done(true, {});
    });
}
