#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

#include <functional>

class QNetworkAccessManager;
class QNetworkReply;

// Network side of adding papers: OpenAlex lookups and PDF downloads.
// Everything is asynchronous; callbacks run on the GUI thread.
//
// Requests carry a generic client name only: no account, email or user
// identifier. (The servers still see the machine's IP address, as with any
// request.) An optional free OpenAlex API key can be set in Settings.
class PaperFetcher : public QObject
{
    Q_OBJECT
public:
    struct Location
    {
        QString pdfUrl;
        QString landingUrl;
        QString licence; // licence of *this* location's copy
        QString version; // publishedVersion | acceptedVersion | submittedVersion
    };
    struct Work
    {
        bool isOa = false;
        QString title;
        QStringList authors;
        QVector<Location> locations;
    };

    explicit PaperFetcher(QObject *parent = nullptr);

    static QString apiKey();
    static void setApiKey(const QString &key);

    // Singleton DOI lookup (/works/https://doi.org/<doi>), the cheapest
    // OpenAlex call. Retries on 429 honouring Retry-After.
    void lookupDoi(const QString &doi, std::function<void(const Work &, const QString &error)> done);

    // Saves to `target` only if the response really is a PDF: the body starts
    // with "%PDF-" and the Content-Type doesn't declare HTML/text/JSON/XML.
    // Challenge pages and HTML interstitials count as failures.
    void downloadPdf(const QUrl &url, const QString &target,
                     std::function<void(bool ok, const QString &error)> done);

private:
    void get(const QUrl &url, int attempt,
             std::function<void(QNetworkReply *reply)> done);
    QNetworkAccessManager *m_network;
};
