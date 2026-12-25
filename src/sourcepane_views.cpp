#include "sourcepane.h"
#include "sourcedock.h"

#include <QApplication>
#include <QClipboard>
#include <QPdfBookmarkModel>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfPageNavigator>
#include <QPdfPageRenderer>
#include <QPdfView>
#include <QPdfWriter>
#include <QPageSize>

#include "anchor.h"
#include "imageview.h"
#include "liquidview.h"
#include "pdfselectionview.h"
#include "sourceblock.h"
#include "theme.h"

#include <QButtonGroup>
#include <QColorDialog>
#include <QCryptographicHash>
#include <QFileDialog>
#include <QDateTime>
#include <QFileInfo>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPdfSelection>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QStackedWidget>
#include <QPlainTextEdit>

#include <atomic>
#include <cstdio>
#include <memory>
#include <QThread>
#include <QTimer>
#include <QElapsedTimer>
#include <QEvent>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTreeView>
#include <QUuid>

#include <limits>
#include <QVBoxLayout>

#include <zlib.h>

#include <algorithm>

#include "sourcepane_p.h"

using namespace SourcePaneDetail;

void SourcePane::persistCurrentView()
{
    if (m_viewSaveTimer) m_viewSaveTimer->stop();
    saveSourceView();
}

void SourcePane::updatePageLabel()
{
    if (!m_pageLabel) return;
    const int pages = m_pdfDocument ? m_pdfDocument->pageCount() : 0;
    const int page = m_pdfView->pageNavigator() ? m_pdfView->pageNavigator()->currentPage() : 0;
    m_pageLabel->setText(pages > 0 ? QStringLiteral("%1 / %2").arg(page + 1).arg(pages)
                                   : QStringLiteral("– / –"));
    if (m_thumbnails && m_thumbnails->count() > 0
        && m_thumbnails->currentRow() != page && page < m_thumbnails->count()) {
        QSignalBlocker blocker(m_thumbnails);
        m_thumbnails->setCurrentRow(page);
    }
}

void SourcePane::updateNavigator()
{
    if (!m_navigator || !m_thumbnails || !m_outline) return;
    const bool pdf = m_index >= 0 && m_index < m_paths.size()
        && QFileInfo(m_paths.at(m_index)).suffix().compare(QStringLiteral("pdf"),
                                                          Qt::CaseInsensitive) == 0;
    const bool visible = m_navigatorButton && m_navigatorButton->isChecked();
    if (!pdf || !m_pdfDocument || !visible) {
        m_navigator->hide();
        m_thumbnails->clear();
        m_thumbRenderer->setDocument(nullptr);
        m_bookmarkModel->setDocument(nullptr);
        return;
    }
    m_thumbRenderer->setDocument(m_pdfDocument);
    m_bookmarkModel->setDocument(m_pdfDocument);
    m_outline->expandAll();
    m_thumbnails->clear();
    for (int page = 0; page < m_pdfDocument->pageCount(); ++page) {
        auto *item = new QListWidgetItem(QString::number(page + 1));
        item->setTextAlignment(Qt::AlignHCenter);
        item->setSizeHint(QSize(128, 148));
        m_thumbnails->addItem(item);
        const QSizeF size = m_pdfDocument->pagePointSize(page);
        if (size.width() <= 0) continue;
        const QSize target(96, qMax(24, qRound(96 * size.height() / size.width())));
        QPdfDocumentRenderOptions options;
        options.setScaledSize(target);
        m_thumbRenderer->requestPage(page, target, options);
    }
    m_navigator->setVisible(m_navigatorButton && m_navigatorButton->isChecked());
    updatePageLabel();
}


void SourcePane::saveSourceView()
{
    if (m_markSha.isEmpty() || m_index < 0 || m_index >= m_paths.size()) return;
    const QString &path = m_paths.at(m_index);
    if (QFileInfo(path).suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) != 0) {
        return;
    }
    QSettings settings;
    settings.beginGroup(sourceViewGroupFor(path));
    settings.setValue(QStringLiteral("page"),
                      m_pdfView->pageNavigator() ? m_pdfView->pageNavigator()->currentPage() : 0);
    settings.setValue(QStringLiteral("zoomMode"), int(m_pdfView->zoomMode()));
    settings.setValue(QStringLiteral("zoomFactor"), m_pdfView->zoomFactor());
    settings.setValue(QStringLiteral("markup"), m_pdfView->markupVisible());
    settings.endGroup();
}

void SourcePane::restoreSourceView()
{
    if (m_markSha.isEmpty() || !m_pdfDocument || m_index < 0 || m_index >= m_paths.size()) return;
    const QString &path = m_paths.at(m_index);
    QSettings settings;
    settings.beginGroup(sourceViewGroupFor(path));
    if (!settings.contains(QStringLiteral("page")) && !m_markSha.isEmpty()) {
        // Older builds stored page/zoom under the document hash (shared by
        // identical copies). Read that once and migrate it to this source's
        // path-keyed group.
        QSettings legacy;
        legacy.beginGroup(QStringLiteral("sourceview/")
                          + QString::fromLatin1(m_markSha.toHex()));
        if (legacy.contains(QStringLiteral("page"))) {
            for (const char *key : {"page", "zoomMode", "zoomFactor", "markup"}) {
                const QString k = QLatin1String(key);
                if (legacy.contains(k)) settings.setValue(k, legacy.value(k));
            }
        }
        legacy.endGroup();
    }
    m_restoringView = true;
    if (!settings.contains(QStringLiteral("page"))) {
        // A source opened for the first time gets its own default view. It
        // must not inherit the page and zoom of the source shown before it.
        if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
            navigator->jump(0, QPointF());
        }
        m_pdfView->setZoomMode(QPdfView::ZoomMode::FitToWidth);
        m_pdfView->setMarkupVisible(true);
        if (m_markupButton) {
            const QSignalBlocker blocker(m_markupButton);
            m_markupButton->setChecked(true);
        }
        m_restoringView = false;
        settings.endGroup();
        updatePageLabel();
        return;
    }
    const int page = qBound(0, settings.value(QStringLiteral("page"), 0).toInt(),
                            qMax(0, m_pdfDocument->pageCount() - 1));
    if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
        navigator->jump(page, QPointF());
    }
    const int mode = settings.value(QStringLiteral("zoomMode"),
                                    int(QPdfView::ZoomMode::FitToWidth)).toInt();
    m_pdfView->setZoomMode(QPdfView::ZoomMode(qBound(0, mode, 2)));
    if (m_pdfView->zoomMode() == QPdfView::ZoomMode::Custom) {
        m_pdfView->setZoomFactor(qBound<qreal>(0.25,
            settings.value(QStringLiteral("zoomFactor"), 1.0).toReal(), 5.0));
    }
    const bool markup = settings.value(QStringLiteral("markup"), true).toBool();
    m_pdfView->setMarkupVisible(markup);
    if (m_markupButton) {
        QSignalBlocker blocker(m_markupButton);
        m_markupButton->setChecked(markup);
    }
    settings.endGroup();
    m_restoringView = false;
    updatePageLabel();
}

QTextDocument *SourcePane::textDocument() const
{
    return m_plainShown ? m_plainView->document() : mTextView->document();
}

QString SourcePane::loadedText()
{
    if (m_imageShown && m_index >= 0 && m_index < m_paths.size()) {
        return m_imageView && !m_imageView->image().isNull()
            ? imageOcrText(m_paths.at(m_index))
            : QString();
    }
    if (!m_textSourceValid) {
        m_textSource = m_plainShown ? m_textSource : mTextView->toPlainText();
        m_textSourceValid = true;
        if (m_plainShown) {
            m_plainTextCache = m_textSource;
            m_plainTextCacheValid = true;
        } else {
            m_htmlTextCache = m_textSource;
            m_htmlTextCacheValid = true;
        }
    }
    return m_textSource;
}

void SourcePane::clearView()
{
    if (m_viewSaveTimer) m_viewSaveTimer->stop();
    m_pageTexts.clear();
    // Keep parsed documents in m_pdfCache, including the one the (now
    // hidden) view holds: detaching would drop QPdfView's page cache.
    mTextView->clear();
    m_plainView->clear();
    m_plainShown = false;
    m_imageShown = false;
    if (m_imageView) {
        m_imageView->clear();
        m_imageView->clearHighlights();
    }
    if (m_liquidView) m_liquidView->setImage(QImage());
    m_imageLoadedPath.clear();
    m_imageLoadedStamp.clear();
    m_textSource.clear();
    m_textSourceValid = false;
    m_plainTextCache.clear();
    m_plainTextCacheValid = false;
    m_htmlTextCache.clear();
    m_htmlTextCacheValid = false;
    m_plainLoadedPath.clear();
    m_plainLoadedStamp.clear();
    m_htmlLoadedPath.clear();
    m_htmlLoadedStamp.clear();
    m_loadedPath.clear();
    m_loadedStamp.clear();
    m_pageTextsPath.clear();
    m_pageTextsStamp.clear();
    m_blockPath.clear();
    m_blockDocSha.clear();
    m_currentBlocks.clear();
    m_blockIndexById.clear();
    m_blocksByPage.clear();
    m_ocrBlocksByPage.clear();
    m_liquidTarget = {};
    m_pendingLiquidPage = m_pendingLiquidOffset = -1;
    m_liquidView->setPdfDocument(nullptr);
    m_liquidView->setSourcePath(QString());
    m_liquidView->setBlocks({});
    m_pdfDocument = nullptr;
    m_markSha.clear();
    m_pdfView->setDocumentSha({});
    m_pdfView->setAnnotations({});
    if (m_pdfTools) m_pdfTools->hide();
    m_pdfQuote.clear();
    m_statusLabel->clear();
    m_statusLabel->hide();
    {
        QPalette pal = m_statusLabel->palette();
        pal.setColor(QPalette::WindowText, Theme::TextDim);
        m_statusLabel->setPalette(pal);
    }
}

void SourcePane::setExcursionMode(bool excursion)
{
    m_excursionMode = excursion;
    if (m_backButton) m_backButton->setVisible(!excursion && !m_hasNote && !m_paths.isEmpty());
    if (m_dock) m_dock->setVisible(!excursion);
    if (m_addButton) m_addButton->setVisible(!excursion);
    if (m_removeButton) m_removeButton->setVisible(!excursion && m_hasNote
                                                   && m_index >= 0 && m_index < m_paths.size());
    m_statusLabel->setVisible(!excursion && m_statusLabel->isVisible());
}

void SourcePane::setWorkspaceViewing(bool workspaceViewing)
{
    m_workspaceViewing = workspaceViewing;
}

void SourcePane::rebindCurrentPath(const QString &newPath, bool hasNote)
{
    if (m_index < 0 || m_index >= m_paths.size() || newPath.isEmpty()) return;
    const QString oldPath = m_paths.at(m_index);
    m_hasNote = hasNote;
    m_workspaceViewing = false;
    if (oldPath != newPath) {
        m_paths[m_index] = newPath;
        if (m_pdfCache.contains(oldPath)) {
            m_pdfCache.insert(newPath, m_pdfCache.take(oldPath));
        }
        if (m_loadedPath == oldPath) m_loadedPath = newPath;
        if (m_pageTextsPath == oldPath) m_pageTextsPath = newPath;
        if (m_plainLoadedPath == oldPath) m_plainLoadedPath = newPath;
        if (m_htmlLoadedPath == oldPath) m_htmlLoadedPath = newPath;
        if (m_imageLoadedPath == oldPath) m_imageLoadedPath = newPath;
        if (m_blockPath == oldPath) m_blockPath = newPath;
        if (m_blockRequestedPath == oldPath) m_blockRequestedPath = newPath;
        if (m_findPath == oldPath) m_findPath = newPath;
        if (m_sourceLabels.contains(oldPath)) {
            m_sourceLabels.insert(newPath, m_sourceLabels.take(oldPath));
        }
        if (m_sourceTitles.contains(oldPath)) {
            m_sourceTitles.insert(newPath, m_sourceTitles.take(oldPath));
        }
        m_pdfView->setSourcePath(newPath);
        m_liquidView->setSourcePath(newPath);
    }
    m_addButton->setEnabled(m_hasNote);
    m_addButton->setToolTip(m_hasNote ? tr("Attach a source to this note")
                                      : tr("Create or select a note first"));
    m_removeButton->setVisible(!m_excursionMode && !m_paths.isEmpty() && m_hasNote);
    if (m_backButton) m_backButton->setVisible(!m_excursionMode && !m_hasNote && !m_paths.isEmpty());
    updateDock();
    rebuildTabs();
    persistCurrentView();
}

void SourcePane::loadNoteDocuments(const QVector<QString> &paths, bool hasNote)
{
    persistCurrentView();
    m_hasNote = hasNote;
    m_index = -1;
    // Keep the current view when the new note has sources: select() replaces
    // it, and if the same document is already loaded it is reused instead of
    // being parsed again.
    if (paths.isEmpty()) {
        clearView();
    }
    setDocuments(paths);
}

void SourcePane::setDocuments(const QVector<QString> &paths)
{
    m_paths = paths;

    if (m_index >= paths.size()) {
        m_index = paths.size() - 1;
    }
    if (m_index < 0 && !paths.isEmpty()) {
        m_index = 0;
    }

    const bool hasDocuments = !paths.isEmpty();
    // Nothing to show: hide the pane entirely (the editor's "+ Source"
    // button brings it back by attaching a document).
    if (hasDocuments != isVisibleTo(parentWidget())) {
        setVisible(hasDocuments);
    }
    emit hasDocumentsChanged(hasDocuments);
    m_addButton->setVisible(!m_excursionMode);
    if (m_backButton) m_backButton->setVisible(!m_excursionMode && !m_hasNote && hasDocuments);
    if (m_dock) m_dock->setVisible(!m_excursionMode);
    // A standalone document is deleted from Home; there is no note whose
    // source list could be edited here.
    m_removeButton->setVisible(!m_excursionMode && hasDocuments && m_hasNote);
    m_pinButton->hide(); // pinning lives in the PDF's right-click menu
    m_statusLabel->setVisible(!m_excursionMode && hasDocuments && !m_statusLabel->text().isEmpty());
    if (!hasDocuments) {
        m_statusLabel->clear();
    }

    m_addButton->setEnabled(m_hasNote);
    m_addButton->setToolTip(m_hasNote ? tr("Attach a source to this note")
                                      : tr("Create or select a note first"));
    if (m_index >= 0) {
        select(m_index);
    } else {
        clearView();
    }
    rebuildTabs();
}

QVector<QString> SourcePane::documents() const
{
    return m_paths;
}

int SourcePane::currentIndex() const
{
    return m_index;
}

void SourcePane::addDocument()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        tr("Add source document"),
        QString(),
        tr("Documents (*.pdf *.epub *.html *.htm *.txt *.md *.png *.jpg *.jpeg *.webp *.bmp *.gif *.tif *.tiff);;All files (*)"));
    if (!path.isEmpty()) {
        addDocumentPath(path);
    }
}

void SourcePane::addDocumentPath(const QString &path)
{
    if (path.isEmpty() || !m_hasNote) {
        return;
    }
    const QString copy = m_importer ? m_importer(path) : path;
    if (copy.isEmpty()) {
        QMessageBox::warning(this, tr("Add source"), tr("Could not copy the file into the note."));
        return;
    }
    // Same bytes already attached (e.g. picked twice): just show it.
    const QByteArray sha = AnchorResolver::fileSha256(copy);
    for (int i = 0; i < m_paths.size(); ++i) {
        if (m_paths.at(i) == copy || shaFor(m_paths.at(i)) == sha) {
            if (m_paths.at(i) != copy) {
                QFile::setPermissions(copy, QFile::permissions(copy) | QFileDevice::WriteOwner);
                QFile::remove(copy);
            }
            select(i);
            return;
        }
    }
    {
        persistCurrentView();
        m_paths.append(copy);
        m_index = m_paths.size() - 1;
        emit documentsChanged(m_paths);
        setDocuments(m_paths);
    }
}

void SourcePane::removeCurrent()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    persistCurrentView();
    m_paths.removeAt(m_index);
    m_index = m_paths.isEmpty() ? -1 : qMin(m_index, m_paths.size() - 1);
    emit documentsChanged(m_paths);
    setDocuments(m_paths);
}

QPdfDocument *SourcePane::pdfDocumentFor(const QString &path, const QString &stamp)
{
    auto it = m_pdfCache.find(path);
    if (it != m_pdfCache.end() && it->stamp == stamp && it->document) {
        it->used = ++m_pdfUseCounter;
        return it->document;
    }

    auto *document = new QPdfDocument(this);
    document->load(path);
    if (it != m_pdfCache.end()) {
        if (it->document != m_pdfDocument) {
            it->document->deleteLater();
        }
        it->document = document;
        it->stamp = stamp;
        it->used = ++m_pdfUseCounter;
        it->pageTexts.clear();
    } else {
        m_pdfCache.insert(path, {stamp, document, ++m_pdfUseCounter});
    }

    // Keep the most recently used few; never evict the document the view is
    // about to show or the one still attached.
    while (m_pdfCache.size() > 3) {
        QString victim;
        quint64 oldest = std::numeric_limits<quint64>::max();
        for (auto entry = m_pdfCache.cbegin(); entry != m_pdfCache.cend(); ++entry) {
            if (entry->document == document || entry->document == m_pdfDocument) {
                continue;
            }
            if (entry->used < oldest) {
                oldest = entry->used;
                victim = entry.key();
            }
        }
        if (victim.isEmpty()) {
            break;
        }
        if (QPdfDocument *dead = m_pdfCache.take(victim).document) {
            dead->deleteLater();
        }
    }
    return document;
}

QString SourcePane::nativePageTextFor(const QString &path, int page)
{
    auto entry = m_pdfCache.find(path);
    if (entry == m_pdfCache.end() || !entry->document || page < 0) return {};
    const auto cached = entry->nativePageTexts.constFind(page);
    if (cached != entry->nativePageTexts.cend()) return cached.value();
    if (entry->document->status() != QPdfDocument::Status::Ready
        || page >= entry->document->pageCount()) {
        return {};
    }
    const QString text = entry->document->getAllText(page).text();
    entry->nativePageTexts.insert(page, text);
    return text;
}

QString SourcePane::pageTextFor(const QString &path, int page)
{
    auto entry = m_pdfCache.find(path);
    if (entry == m_pdfCache.end() || !entry->document || page < 0) return {};
    const auto cached = entry->pageTexts.constFind(page);
    if (cached != entry->pageTexts.cend()) return cached.value();
    if (entry->document->status() != QPdfDocument::Status::Ready
        || page >= entry->document->pageCount()) {
        return {};
    }
    OcrPage ocr = ocrPageFor(path, page);
    if (ocr.valid() && !ocr.text.isEmpty()) {
        entry->pageTexts.insert(page, ocr.text);
        return ocr.text;
    }
    const QString text = nativePageTextFor(path, page);
    if (!Ocr::needsOcr(text)) {
        entry->pageTexts.insert(page, text);
        return text;
    }
    // Sparse/native-before-OCR text is not cached: the OCR result may replace
    // it later (and a completed empty OCR classification falls back here).
    if (OcrCache::instance().checked(AnchorResolver::cachedFileSha256(path), page)) {
        entry->pageTexts.insert(page, text);
    }
    return text;
}

OcrPage SourcePane::ocrPageFor(const QString &path, int page)
{
    if (path.isEmpty() || page < 0) return {};
    const QByteArray sha = AnchorResolver::cachedFileSha256(path);
    if (sha.size() != 32) return {};
    const QString key = QString::fromLatin1(sha.toHex()) + QLatin1Char(':')
        + QString::number(page) + QLatin1Char(':') + Ocr::recipe();
    const auto cached = m_ocrPageCache.constFind(key);
    if (cached != m_ocrPageCache.cend()) return cached.value();
    OcrPage loaded;
    if (OcrCache::instance().page(sha, page, &loaded) && loaded.valid()) {
        m_ocrPageCache.insert(key, loaded);
        return loaded;
    }
    return {};
}

QString SourcePane::imageOcrText(const QString &path)
{
    return ocrPageFor(path, 0).text;
}

bool SourcePane::applyOcrHighlights(int page, int start, int length, const QColor &color,
                                    bool transient)
{
    if (length <= 0 || m_index < 0 || m_index >= m_paths.size()) return false;
    const QString path = m_paths.at(m_index);
    const OcrPage ocr = ocrPageFor(path, page);
    if (!ocr.valid()) return false;
    const QVector<QRectF> boxes = ocr.boxesForRange(start, start + length);
    if (boxes.isEmpty()) return false;
    if (m_imageShown && page == 0) {
        m_imageView->setHighlights(boxes, color);
    } else {
        m_pdfView->setOcrHighlight(page, boxes, color, transient);
    }
    return true;
}

void SourcePane::select(int index)
{
    if (index < 0 || index >= m_paths.size()) {
        return;
    }
    const bool changed = (index != m_index);
    if (changed) {
        persistCurrentView();
        m_pdfView->flushHistory();
    }
    m_index = index;
    m_dock->setCurrent(index);
    if (changed) {
        rebuildTabs();
    }

    clearParagraphHighlight();
    const QString path = m_paths.at(index);
    // Reading mode follows the source, not the pane: switching from a liquid
    // source to a page source (or to another note's source) keeps each one's
    // own choice.
    applyLiquidState(storedLiquidFor(path));
    const QString suffix = QFileInfo(path).suffix().toLower();
    const QFileInfo info(path);
    const QString stamp = QStringLiteral("%1|%2")
                              .arg(info.size())
                              .arg(info.lastModified().toMSecsSinceEpoch());
    const bool sameDocument = path == m_loadedPath && stamp == m_loadedStamp;

    m_pdfQuote.clear();
    m_regionPage = -1;
    m_regionRect = QRectF();
    if (m_zoomRegionButton) m_zoomRegionButton->setEnabled(false);
    if (m_cropButton) m_cropButton->setEnabled(false);
    if (m_saveRegionButton) m_saveRegionButton->setEnabled(false);
    if (suffix == QStringLiteral("pdf")) {
        m_imageShown = false;
        m_liquidView->setImage(QImage());
        m_pdfDocument = pdfDocumentFor(path, stamp);
        if (m_pdfView->document() != m_pdfDocument) {
            m_pdfView->setDocument(m_pdfDocument);
        }
        m_pdfView->setSourcePath(path);
        if (path != m_pageTextsPath || stamp != m_pageTextsStamp) {
            m_pageTexts.clear();
            auto entry = m_pdfCache.find(path);
            if (entry != m_pdfCache.end()) entry->nativePageTexts.clear();
            m_pageTextsPath = path;
            m_pageTextsStamp = stamp;
        }
        m_liquidView->setPdfDocument(m_pdfDocument);
        m_liquidView->setSourcePath(path);
        const bool reload = changed || !sameDocument;
        if (reload) {
            m_markSha = shaFor(path);
            loadSourceMarks();
            restoreSourceView();
            updateNavigator();
        }
        m_plainShown = false;
        m_stack->setCurrentWidget(m_pdfView);
        m_pdfTools->setVisible(!m_liquidMode);
        updatePageLabel();
        updateMarkButtons();
    } else if (Ocr::isImagePath(path)) {
        m_pdfDocument = nullptr;
        m_liquidView->setPdfDocument(nullptr);
        m_liquidView->setSourcePath(QString());
        m_pdfTools->hide();
        updateNavigator();
        updateMarkButtons();
        m_pdfView->setDocumentSha({});
        m_pdfView->setAnnotations({});
        m_pdfView->clearHighlight();
        m_markSha = shaFor(path);
        const bool reload = changed || !sameDocument || m_imageLoadedPath != path
            || m_imageLoadedStamp != stamp || m_imageView->image().isNull();
        if (reload) {
            QString imageError;
            const QImage image = Ocr::loadImage(path, nullptr, &imageError);
            m_imageView->setImage(image);
            if (image.isNull()) {
                m_imageView->setMessage(imageError.isEmpty()
                    ? tr("The image could not be read.") : imageError);
            }
            m_liquidView->setImage(image);
            m_imageLoadedPath = path;
            m_imageLoadedStamp = stamp;
        } else {
            m_liquidView->setImage(m_imageView->image());
        }
        m_imageShown = true;
        m_plainShown = false;
        m_stack->setCurrentWidget(m_imageView);
    } else {
        // Previous PDF/image must not leak into a text source's liquid crops.
        m_imageShown = false;
        m_liquidView->setImage(QImage());
        m_liquidView->setPdfDocument(nullptr);
        m_liquidView->setSourcePath(QString());
        m_pdfDocument = nullptr;
        m_markSha.clear();
        m_pdfView->setDocumentSha({});
        m_pdfView->setAnnotations({});
        m_pdfTools->hide();
        updateNavigator();
        updateMarkButtons();
        const bool htmlSource = suffix == QStringLiteral("html")
            || suffix == QStringLiteral("htm") || suffix == QStringLiteral("epub");
        if (htmlSource) {
            if (path != m_htmlLoadedPath || stamp != m_htmlLoadedStamp) {
                bool plain = false;
                const QString content = SourceBlockExtractor::sourceContent(path, &plain);
                if (plain) {
                    m_plainView->setPlainText(content);
                    m_plainTextCache = content;
                    m_plainTextCacheValid = true;
                } else {
                    mTextView->setHtml(content);
                    m_htmlTextCache.clear();
                    m_htmlTextCacheValid = false;
                }
                m_htmlLoadedPath = path;
                m_htmlLoadedStamp = stamp;
                m_plainShown = plain;
            }
            if (m_plainShown) {
                m_textSource = m_plainTextCache;
                m_textSourceValid = m_plainTextCacheValid;
                m_stack->setCurrentWidget(m_plainView);
            } else {
                m_textSource = m_htmlTextCache;
                m_textSourceValid = m_htmlTextCacheValid;
                m_stack->setCurrentWidget(mTextView);
            }
        } else {
            if (path != m_plainLoadedPath || stamp != m_plainLoadedStamp) {
                bool plain = false;
                const QString content = SourceBlockExtractor::sourceContent(path, &plain);
                if (plain) {
                    m_plainView->setPlainText(content);
                    m_plainTextCache = content;
                    m_plainTextCacheValid = true;
                } else {
                    mTextView->setHtml(content);
                    m_htmlTextCache.clear();
                    m_htmlTextCacheValid = false;
                }
                m_plainLoadedPath = path;
                m_plainLoadedStamp = stamp;
                m_plainShown = plain;
            }
            m_plainShown = true;
            m_textSource = m_plainTextCache;
            m_textSourceValid = m_plainTextCacheValid;
            m_stack->setCurrentWidget(m_plainView);
        }
    }
    if (!sameDocument) {
        m_loadedPath = path;
        m_loadedStamp = stamp;
    }

    refreshMarks();
    if (changed) {
        m_liquidTarget = {};
        m_pendingLiquidPage = m_pendingLiquidOffset = -1;
    }
    if (m_liquidMode) {
        requestBlocksForCurrent();
        m_stack->setCurrentWidget(m_liquidView);
    } else {
        prefetchBlocksForCurrent();
    }
    if (changed) {
        emit currentChanged(index);
    }
}

void SourcePane::jumpToPage(int page)
{
    if (m_index < 0 || m_index >= m_paths.size()
        || QFileInfo(m_paths.at(m_index)).suffix().toLower() != QStringLiteral("pdf")) {
        return;
    }
    if (!m_pdfDocument || page < 0 || page >= m_pdfDocument->pageCount()) {
        return;
    }
    // Keep the hidden PDF in step even when Liquid is showing, so toggling
    // back lands on the same page.
    if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
        navigator->jump(page, QPointF());
    }
    if (!m_liquidMode) {
        return;
    }
    if (m_currentBlocks.isEmpty()) {
        m_pendingLiquidPage = page;
        m_pendingLiquidY = 0;
        m_pendingLiquidOffset = -1;
        requestBlocksForCurrent();
    } else {
        m_liquidView->scrollToPosition({page, 0});
        m_liquidView->setFocus();
    }
}

void SourcePane::focusRegion(int page, const QRectF &sourceRect)
{
    if (m_index < 0 || m_index >= m_paths.size()
        || QFileInfo(m_paths.at(m_index)).suffix().toLower() != QStringLiteral("pdf")) {
        return;
    }
    if (!m_pdfDocument || page < 0 || page >= m_pdfDocument->pageCount()) return;
    if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
        navigator->jump(page, QPointF());
    }
    if (!sourceRect.isEmpty()) m_pdfView->zoomToRect(page, sourceRect);
}

void SourcePane::setSourcesExpanded(bool expanded)
{
    m_dock->setExpanded(expanded && !m_paths.isEmpty());
}
QByteArray SourcePane::shaFor(const QString &path)
{
    // Persistent size+mtime cache: opening a note never reads a whole source
    // just to learn its hash, even on the first open after a restart.
    // (Note copies are read-only, so a change is rare and re-hashes.)
    return AnchorResolver::cachedFileSha256(path);
}

const QVector<QString> &SourcePane::pageTexts()
{
    const bool hasPath = m_index >= 0 && m_index < m_paths.size();
    const QString path = hasPath ? m_paths.at(m_index) : QString();
    if (m_pageTexts.isEmpty() && hasPath && m_pdfDocument
        && m_pdfDocument->status() == QPdfDocument::Status::Ready) {
        for (int page = 0; page < m_pdfDocument->pageCount(); ++page) {
            m_pageTexts.append(nativePageTextFor(path, page));
        }
    }
    return m_pageTexts;
}

ResolveResult SourcePane::resolveLoaded(const Anchor &anchor, const QByteArray &sha)
{
    const bool isPdf = m_index >= 0
        && QFileInfo(m_paths.at(m_index)).suffix().toLower() == QStringLiteral("pdf");
    if (!isPdf) {
        return AnchorResolver::resolve(anchor, loadedText(), sha);
    }
    // Fast path without extracting any text: same bytes, so only the one
    // page the offsets point into is needed to confirm the characters.
    if (m_pdfDocument && anchor.sourceSha256 == sha
        && anchor.page < m_pdfDocument->pageCount()) {
        const QString path = m_index >= 0 && m_index < m_paths.size()
            ? m_paths.at(m_index) : QString();
        QString text = !m_pageTexts.isEmpty() && anchor.page < m_pageTexts.size()
            ? m_pageTexts.at(anchor.page) : nativePageTextFor(path, anchor.page);
        if (text.isEmpty()) text = nativePageTextFor(path, anchor.page);
        if (text.mid(anchor.start, anchor.end - anchor.start) == anchor.text) {
            ResolveResult result;
            result.anchor = anchor;
            result.status = AnchorStatus::Exact;
            result.matchCount = 1;
            return result;
        }
    }
    return AnchorResolver::resolvePages(anchor, pageTexts(), sha);
}

void SourcePane::setImporter(std::function<QString(const QString &)> importer)
{
    m_importer = std::move(importer);
}

