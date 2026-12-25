#include "mainwindow.h"

#include "markdowneditor.h"
#include "activitybar.h"
#include "documentstore.h"
#include "canvasstore.h"
#include "canvaswidget.h"
#include "sourceexcursion.h"
#include "exporter.h"
#include "findbar.h"
#include "homewidgets.h"
#include "paperfetch.h"
#include "paragraphindex.h"
#include "searchindex.h"
#include "searchpalette.h"
#include "markdownrenderer.h"
#include "note.h"
#include "notestore.h"
#include "sourcepane.h"
#include "theme.h"
#include "windowchrome.h"

#include <QAction>
#include <QResizeEvent>
#include <functional>
#include <QMouseEvent>
#include <QPainter>
#include <QLocale>
#include <QGridLayout>
#include <QScrollArea>
#include <QStackedWidget>
#include <QFrame>
#include <QFontDatabase>
#include <QApplication>
#include <QInputDialog>
#include <QMenu>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QUrlQuery>
#include <QJsonObject>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QImageReader>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QPdfDocument>
#include <QPixmap>
#include <QScreen>
#include <QCloseEvent>
#include <QDir>
#include <QSettings>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QFont>
#include <QKeyEvent>
#include <QKeySequence>
#include <QShowEvent>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>
#include <QVector>

#include <algorithm>

#include "mainwindow_p.h"

using namespace MainWindowDetail;

void MainWindow::onDocumentsChanged(const QVector<QString> &paths)
{
    if (m_currentId.isEmpty()) {
        return;
    }
    flushPendingSave();
    const Note *current = m_store->note(m_currentId);
    if (!current) {
        return;
    }
    Note note = *current;
    bool removedAny = false;
    for (const QString &old : std::as_const(note.documents)) {
        if (paths.contains(old)) continue;
        removedAny = true;
        if (!m_store->ownsSource(m_currentId, old)) continue;
        const bool referenced = std::any_of(note.anchors.cbegin(), note.anchors.cend(),
            [&old](const Anchor &a) { return a.sourceUri == old; });
        if (!referenced) {
            QFile::setPermissions(old, QFile::permissions(old) | QFileDevice::WriteOwner);
            QFile::remove(old); // the note's own copy, nothing else uses it
        }
    }
    // Newly attached: guess the paper's identity once (file name + first page
    // text). Not on any hot path: runs only when a file is attached.
    for (const QString &path : paths) {
        if (note.sourceInfo.contains(path)) {
            continue;
        }
        QString firstPage;
        if (path.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
            QPdfDocument doc;
            if (doc.load(path) == QPdfDocument::Error::None && doc.pageCount() > 0) {
                firstPage = doc.getAllText(0).text();
            }
        }
        note.sourceInfo.insert(path, SourceInfo::detect(QFileInfo(path).fileName(), firstPage));
    }
    for (auto it = note.sourceInfo.begin(); it != note.sourceInfo.end();) {
        it = paths.contains(it.key()) ? std::next(it) : note.sourceInfo.erase(it);
    }
    for (const QString &old : std::as_const(current->documents)) {
        if (!paths.contains(old)) {
            m_index->removeSource(m_currentId, old);
            if (m_paragraphs) {
                m_paragraphs->removeSource(m_currentId, old);
            }
        }
    }
    for (const QString &path : paths) {
        if (!current->documents.contains(path)) {
            m_index->indexSource(m_currentId, path);
            if (m_paragraphs) {
                m_paragraphs->indexSource(m_currentId, path);
            }
            requestOcrForPath(path);
        }
    }
    note.documents = paths;
    m_store->save(note);
    pushSourceLabels(note);
    if (removedAny) pruneOrphanedContent();
}

void MainWindow::pushSourceLabels(const Note &note)
{
    QHash<QString, QString> labels;
    for (auto it = note.sourceInfo.cbegin(); it != note.sourceInfo.cend(); ++it) {
        const SourceInfo &info = it.value();
        QString label = info.kind == QLatin1String("doi") ? tr("DOI %1").arg(info.id)
                      : info.kind == QLatin1String("arxiv") ? tr("arXiv %1").arg(info.id)
                      : tr("Local file");
        if (!info.title.isEmpty()) {
            label += QStringLiteral("\n") + info.title;
        }
        if (info.isPaper()) {
            label += QStringLiteral("\n") + SourceInfo::licenceName(info.licence);
            if (!info.licence.isEmpty()) {
                label += info.licenceSource == QLatin1String("user") ? tr(" (set by you)")
                                                                     : tr(" (per OpenAlex, for this copy)");
            }
            label += info.bundleAllowed() ? tr(" — bundled on export with attribution")
                                          : tr(" — linked on export, not bundled");
        }
        if (!info.copyVersion.isEmpty()) {
            label += tr("\nThis file is the %1").arg(SourceInfo::versionName(info.copyVersion));
        }
        if (!info.downloadedFrom.isEmpty()) {
            label += tr("\nDownloaded from %1").arg(QUrl(info.downloadedFrom).host());
        }
        labels.insert(it.key(), label);
    }
    m_sources->setSourceLabels(labels);
    QHash<QString, QString> titles;
    for (auto it = note.sourceInfo.cbegin(); it != note.sourceInfo.cend(); ++it) {
        if (!it.value().title.isEmpty()) titles.insert(it.key(), it.value().title);
    }
    m_sources->setSourceTitles(titles);
}

void MainWindow::attachIdentified(const QString &noteId, const QString &path,
                                  const SourceInfo &info)
{
    const Note *current = m_store->note(noteId);
    if (!current) {
        return;
    }
    Note note = *current;
    note.sourceInfo.insert(path, info); // set first: attaching won't re-guess it
    m_store->save(note);
    if (noteId == m_currentId) {
        m_sources->addDocumentPath(path);
        pushSourceLabels(*m_store->note(noteId));
    } else {
        // User switched notes during a download: attach to the right note.
        Note again = *m_store->note(noteId);
        if (!again.documents.contains(path)) {
            again.documents.append(path);
            m_store->save(again);
            m_index->indexSource(noteId, path);
            if (m_paragraphs) {
                m_paragraphs->indexSource(noteId, path);
            }
            requestOcrForPath(path);
        }
    }
}

void MainWindow::updateSourceInfo(const QString &noteId, const QString &path,
                                  const std::function<void(SourceInfo &)> &change)
{
    const Note *current = m_store->note(noteId);
    if (!current || !current->sourceInfo.contains(path)) {
        return;
    }
    Note note = *current;
    change(note.sourceInfo[path]);
    m_store->save(note);
    if (noteId == m_currentId) {
        pushSourceLabels(note);
    }
}

QString MainWindow::sourcePathFor(const QString &noteId, const QString &name) const
{
    QDir dir(m_store->sourcesDirectory(noteId));
    dir.mkpath(QStringLiteral("."));
    QString safe = name;
    safe.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_"));
    return dir.filePath(safe + QStringLiteral(".pdf"));
}


namespace {
// Accepts "2301.01234v2", "arXiv:2301.01234", "https://arxiv.org/abs/…",
// and old-style "hep-th/9901001". Returns empty if it isn't an arXiv ID.
QString normaliseArxiv(QString input)
{
    static const QRegularExpression id(QStringLiteral(
        "(?:arxiv\\.org/(?:abs|pdf)/|arXiv:)?(\\d{4}\\.\\d{4,5}(?:v\\d+)?|[a-z\\-]+(?:\\.[A-Z]{2})?/\\d{7}(?:v\\d+)?)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = id.match(input.trimmed());
    return m.hasMatch() ? m.captured(1) : QString();
}

QString normaliseDoi(QString input)
{
    static const QRegularExpression doi(QStringLiteral("(10\\.\\d{4,9}/\\S+)"));
    const QRegularExpressionMatch m = doi.match(input.trimmed());
    return m.hasMatch() ? m.captured(1) : QString();
}

int versionRank(const QString &version)
{
    return version == QLatin1String("publishedVersion") ? 0
         : version == QLatin1String("acceptedVersion") ? 1 : 2;
}
} // namespace

void MainWindow::addSourceByArxiv()
{
    if (m_currentId.isEmpty()) {
        return;
    }
    bool ok = false;
    const QString input = QInputDialog::getText(this, tr("Add arXiv paper"),
        tr("arXiv ID or URL (include the version, e.g. 2301.01234v2, to pin an exact file):"),
        QLineEdit::Normal, QString(), &ok);
    if (!ok) {
        return;
    }
    const QString id = normaliseArxiv(input);
    if (id.isEmpty()) {
        QMessageBox::warning(this, tr("Add arXiv paper"), tr("That doesn't look like an arXiv ID."));
        return;
    }
    if (!m_fetcher) m_fetcher = new PaperFetcher(this);
    m_status->setText(tr("Downloading arXiv %1…").arg(id));
    const QString noteId = m_currentId;
    const QString url = QStringLiteral("https://arxiv.org/pdf/") + id;
    const QString path = sourcePathFor(noteId, id);
    m_fetcher->downloadPdf(QUrl(url), path, [this, id, noteId, url, path](bool ok, const QString &error) {
        if (!ok) {
            m_status->setText(tr("arXiv download failed"));
            QMessageBox::warning(this, tr("Add arXiv paper"),
                                 tr("Could not download arXiv %1: %2").arg(id, error));
            return;
        }
        SourceInfo info;
        info.kind = QStringLiteral("arxiv");
        info.id = id;
        info.downloadedFrom = url;
        attachIdentified(noteId, path, info);
        m_status->setText(tr("Added arXiv %1").arg(id));

        // Title/authors for attribution, and the licence of the arXiv copy
        // (the arXiv location only; a journal version's licence doesn't apply).
        QString base = id;
        base.remove(QRegularExpression(QStringLiteral("v\\d+$")));
        m_fetcher->lookupDoi(QStringLiteral("10.48550/arXiv.") + base,
                             [this, noteId, path](const PaperFetcher::Work &work, const QString &) {
            updateSourceInfo(noteId, path, [&work](SourceInfo &info) {
                info.title = work.title;
                info.authors = work.authors;
                for (const auto &loc : work.locations) {
                    const bool arxivCopy = loc.pdfUrl.contains(QLatin1String("arxiv.org"))
                        || loc.landingUrl.contains(QLatin1String("arxiv.org"));
                    if (arxivCopy && !loc.licence.isEmpty() && info.licenceSource != QLatin1String("user")) {
                        info.licence = loc.licence;
                        info.licenceSource = QStringLiteral("openalex");
                        break;
                    }
                }
            });
        });
    });
}

void MainWindow::addSourceByDoi()
{
    if (m_currentId.isEmpty()) {
        return;
    }
    bool ok = false;
    const QString input = QInputDialog::getText(this, tr("Add paper by DOI"),
        tr("DOI or doi.org link (e.g. 10.1371/journal.pone.0000308):"),
        QLineEdit::Normal, QString(), &ok);
    if (!ok) {
        return;
    }
    const QString doi = normaliseDoi(input);
    if (doi.isEmpty()) {
        QMessageBox::warning(this, tr("Add paper by DOI"), tr("That doesn't look like a DOI."));
        return;
    }
    if (!m_fetcher) m_fetcher = new PaperFetcher(this);
    m_status->setText(tr("Looking up %1 on OpenAlex…").arg(doi));
    const QString noteId = m_currentId;
    m_fetcher->lookupDoi(doi, [this, doi, noteId](const PaperFetcher::Work &work, const QString &error) {
        SourceInfo fallback;
        fallback.kind = QStringLiteral("doi");
        fallback.id = doi;
        fallback.title = work.title;
        fallback.authors = work.authors;
        if (!error.isEmpty()) {
            attachOwnCopy(noteId, fallback, tr("OpenAlex lookup failed: %1.").arg(error));
            return;
        }
        // Licence is checked per location, against the very copy that would be
        // downloaded: a CC BY preprint does not make a publisher PDF open.
        QVector<SourceInfo> candidates;
        for (const auto &loc : work.locations) {
            if (loc.pdfUrl.isEmpty() || !SourceInfo::licenceAllowsBundling(loc.licence)) {
                continue;
            }
            SourceInfo info = fallback;
            info.licence = loc.licence;
            info.licenceSource = QStringLiteral("openalex");
            info.downloadedFrom = loc.pdfUrl;
            info.copyVersion = loc.version;
            candidates.append(info);
        }
        std::stable_sort(candidates.begin(), candidates.end(), [&work](const SourceInfo &a, const SourceInfo &b) {
            auto rankOf = [&work](const SourceInfo &i) {
                for (const auto &loc : work.locations) {
                    if (loc.pdfUrl == i.downloadedFrom) return versionRank(loc.version);
                }
                return 3;
            };
            return rankOf(a) < rankOf(b);
        });
        if (candidates.isEmpty()) {
            attachOwnCopy(noteId, fallback,
                          work.isOa ? tr("OpenAlex lists it as open access, but has no openly "
                                         "licensed PDF it can download.")
                                    : tr("OpenAlex lists it as closed access."));
            return;
        }
        tryOpenCopies(noteId, candidates, fallback);
    });
}

void MainWindow::tryOpenCopies(const QString &noteId, QVector<SourceInfo> candidates,
                               const SourceInfo &fallback)
{
    if (candidates.isEmpty()) {
        attachOwnCopy(noteId, fallback,
                      tr("Openly licensed copies are listed, but none of their hosts returned a "
                         "PDF (some block automated downloads)."));
        return;
    }
    const SourceInfo next = candidates.takeFirst();
    m_status->setText(tr("Downloading open copy from %1…").arg(QUrl(next.downloadedFrom).host()));
    const QString path = sourcePathFor(noteId, next.id);
    m_fetcher->downloadPdf(QUrl(next.downloadedFrom), path,
                           [this, noteId, next, candidates, fallback, path](bool ok, const QString &) {
        if (!ok) {
            tryOpenCopies(noteId, candidates, fallback); // next location
            return;
        }
        attachIdentified(noteId, path, next);
        m_status->setText(tr("Added %1 (%2, %3, from %4)")
                              .arg(next.id, SourceInfo::versionName(next.copyVersion),
                                   SourceInfo::licenceName(next.licence),
                                   QUrl(next.downloadedFrom).host()));
    });
}

void MainWindow::attachOwnCopy(const QString &noteId, const SourceInfo &info, const QString &why)
{
    m_status->setText(tr("No downloadable open copy"));
    if (noteId != m_currentId) {
        return; // user moved on; don't pop a file dialog for another note
    }
    QMessageBox::information(this, tr("Add paper by DOI"),
                             tr("%1\n\nChoose your own copy of %2. It stays private to this note; "
                                "on export the paper is linked by DOI, not bundled.")
                                 .arg(why, info.id));
    const QString file = QFileDialog::getOpenFileName(
        this, tr("Choose your copy of %1").arg(info.id), QString(), tr("PDF (*.pdf);;All files (*)"));
    if (file.isEmpty()) {
        return;
    }
    const QString copy = m_store->importSource(noteId, file);
    if (copy.isEmpty()) {
        QMessageBox::warning(this, tr("Add paper by DOI"), tr("Could not copy the file into the note."));
        return;
    }
    // Your copy may be any version, so no licence is assumed for it.
    SourceInfo own = info;
    own.licence.clear();
    own.licenceSource.clear();
    own.downloadedFrom.clear();
    own.copyVersion.clear();
    attachIdentified(noteId, copy, own);
}

void MainWindow::editSourceInfo(const QString &path)
{
    if (!m_currentId.isEmpty()) flushPendingSave();
    const bool fromWorkspace = !m_currentWorkspacePath.isEmpty() && path == m_currentWorkspacePath;
    const Note *current = m_currentId.isEmpty() ? nullptr : m_store->note(m_currentId);
    if (!current && !fromWorkspace) {
        return;
    }
    const SourceInfo info = current ? current->sourceInfo.value(path) : SourceInfo{};

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Source identity and licence"));
    auto *form = new QFormLayout(&dialog);
    auto *kind = new QComboBox(&dialog);
    kind->addItem(tr("Local file (your own; bundled)"), QStringLiteral("local_file"));
    kind->addItem(tr("DOI"), QStringLiteral("doi"));
    kind->addItem(tr("arXiv"), QStringLiteral("arxiv"));
    kind->setCurrentIndex(qMax(0, kind->findData(info.kind)));
    auto *id = new QLineEdit(info.id, &dialog);
    id->setPlaceholderText(tr("10.1145/3313831.3376231  or  2301.01234v2"));
    auto *title = new QLineEdit(info.title, &dialog);
    auto *authors = new QLineEdit(info.authors.join(QStringLiteral("; ")), &dialog);
    authors->setPlaceholderText(tr("Separate authors with ;"));

    // A specific licence, not a yes/no: the export prints a legal notice.
    auto *licence = new QComboBox(&dialog);
    licence->addItem(tr("Unknown / not open (link only)"), QString());
    for (const char *l : {"cc-by-4.0", "cc-by-sa-4.0", "cc-by-3.0", "cc-by-sa-3.0", "cc0",
                          "public-domain", "cc-by-nc-4.0", "cc-by-nd-4.0", "cc-by-nc-nd-4.0"}) {
        licence->addItem(SourceInfo::licenceName(QLatin1String(l)), QLatin1String(l));
    }
    if (!info.licence.isEmpty() && licence->findData(info.licence) < 0) {
        licence->addItem(SourceInfo::licenceName(info.licence), info.licence);
    }
    licence->setCurrentIndex(qMax(0, licence->findData(info.licence)));
    auto *hint = new QLabel(&dialog);
    hint->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(tr("Kind"), kind);
    form->addRow(tr("Identifier"), id);
    form->addRow(tr("Title"), title);
    form->addRow(tr("Authors"), authors);
    form->addRow(tr("Licence of this file"), licence);
    form->addRow(hint);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto sync = [kind, id, licence, hint] {
        const bool paper = kind->currentData().toString() != QLatin1String("local_file");
        id->setEnabled(paper);
        licence->setEnabled(paper);
        const QString l = licence->currentData().toString();
        hint->setText(!paper ? tr("Your own file: bundled with the export.")
            : SourceInfo::licenceAllowsBundling(l)
                ? tr("Bundled unmodified as a separate file, with attribution (title, authors, "
                     "link, licence) printed on the published page.")
                : tr("Linked by identifier only; the file is never published. The hash describes "
                     "your copy, not the publisher's."));
    };
    connect(kind, &QComboBox::currentIndexChanged, &dialog, sync);
    connect(licence, &QComboBox::currentIndexChanged, &dialog, sync);
    sync();
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    QString targetPath = path;
    if (!current && fromWorkspace) {
        if (!promoteWorkspaceItemToWork()) return;
        current = m_store->note(m_currentId);
        if (!current) return;
        if (!current->documents.isEmpty()) targetPath = current->documents.first();
    }
    Note updated = *current;
    SourceInfo next = info; // keeps download origin
    next.kind = kind->currentData().toString();
    const bool paper = next.kind != QLatin1String("local_file");
    next.id = paper ? id->text().trimmed() : QString();
    next.title = title->text().trimmed();
    next.authors.clear();
    for (const QString &a : authors->text().split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        next.authors.append(a.trimmed());
    }
    const QString picked = paper ? licence->currentData().toString() : QString();
    if (picked != info.licence) {
        next.licence = picked;
        next.licenceSource = picked.isEmpty() ? QString() : QStringLiteral("user");
    }
    updated.sourceInfo.insert(targetPath, next);
    m_store->save(updated);
    pushSourceLabels(updated);
}

