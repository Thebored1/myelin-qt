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

namespace {

// All per-source view state (Liquid mode, page, zoom, markup visibility) is
// keyed by one source file's absolute path, not by its bytes or by whichever
// source was opened last. Notes and documents each keep a private copy at a
// stable path, so identical copies stay independent. Source marks are a
// separate, content-addressed store keyed by doc_sha (see sourcemark.h).
QString sourceViewGroupFor(const QString &path)
{
    const QByteArray key = QCryptographicHash::hash(
        QFileInfo(path).absoluteFilePath().toUtf8(), QCryptographicHash::Sha1);
    return QStringLiteral("sourceview/path/") + QString::fromLatin1(key.toHex());
}

bool storedLiquidFor(const QString &path)
{
    if (path.isEmpty()) return false;
    return QSettings().value(sourceViewGroupFor(path) + QStringLiteral("/liquid"), false).toBool();
}

void storeLiquidFor(const QString &path, bool enabled)
{
    if (path.isEmpty()) return;
    QSettings().setValue(sourceViewGroupFor(path) + QStringLiteral("/liquid"), enabled);
}

// Lay out one toolbar group: items fill the first line and the remainder
// moves to hidden wrapped lines behind the "⋯" toggle. This is the same
// algorithm as the note format bar (layoutFormatBar in mainwindow.cpp), so
// both toolbars collapse at the same widths.
void layoutToolGroup(QWidget *host, QWidget *rowWidget, QWidget *overflowWidget,
                     QPushButton *more, const QVector<QWidget *> &items,
                     int &cachedWidth, int available)
{
    if (!rowWidget || !overflowWidget || !more || available <= 0) return;
    if (available == cachedWidth) return;
    cachedWidth = available;

    auto *row = static_cast<QHBoxLayout *>(rowWidget->layout());
    auto *overflow = static_cast<QVBoxLayout *>(overflowWidget->layout());
    while (QLayoutItem *item = row->takeAt(0)) delete item;
    // Move items out of old overflow lines before deleting those lines.
    for (QWidget *w : items) w->setParent(host);
    more->setParent(host);
    while (QLayoutItem *item = overflow->takeAt(0)) {
        delete item->widget();
        delete item;
    }

    const int spacing = row->spacing();
    auto width = [spacing](QWidget *w) { return w->sizeHint().width() + spacing; };
    int total = 0;
    for (QWidget *w : items) total += width(w);
    const bool overflowing = total > available;
    const int budget = overflowing ? available - width(more) : available;

    // First line limited by budget, the rest by the full width.
    QVector<QVector<QWidget *>> lines(1);
    int used = 0;
    for (QWidget *w : items) {
        const int limit = lines.size() == 1 ? budget : available;
        if (used + width(w) > limit && !lines.last().isEmpty()) {
            lines.append(QVector<QWidget *>());
            used = 0;
        }
        lines.last().append(w);
        used += width(w);
    }
    for (int l = 0; l < lines.size(); ++l) {
        QHBoxLayout *line = row;
        if (l > 0) {
            auto *holder = new QWidget(overflowWidget);
            line = new QHBoxLayout(holder);
            line->setContentsMargins(0, 0, 0, 0);
            line->setSpacing(spacing);
            overflow->addWidget(holder);
        }
        for (int i = 0; i < lines[l].size(); ++i) {
            QWidget *w = lines[l][i];
            line->addWidget(w);
            // Separators only between groups, never at a line's edge.
            const bool separator = w->property("_separator").toBool();
            w->setVisible(!(separator && (i == 0 || i == lines[l].size() - 1)));
        }
        line->addStretch(1);
    }
    if (overflowing) row->addWidget(more);
    more->setVisible(overflowing);
    overflowWidget->setVisible(overflowing && more->isChecked());
}

bool renderMarkedPdf(QPdfDocument &document, const QVector<SourceMark> &marks,
                     const QString &path, QString *error)
{
    {
        QPdfWriter writer(path);
        writer.setResolution(72);
        writer.setPageMargins(QMarginsF(0, 0, 0, 0));
        QPainter painter(&writer);
        if (!painter.isActive()) {
            if (error) *error = QStringLiteral("The PDF could not be written.");
            return false;
        }
        for (int page = 0; page < document.pageCount(); ++page) {
            const QSizeF size = document.pagePointSize(page);
            if (size.isEmpty()) continue;
            writer.setPageSize(QPageSize(size, QPageSize::Point));
            if (page > 0) writer.newPage();
            QPdfDocumentRenderOptions options;
            options.setScaledSize((size * 2.0).toSize());
            const QImage image = document.render(page, (size * 2.0).toSize(), options);
            if (!image.isNull()) {
                painter.drawImage(QRectF(QPointF(0, 0), size), image);
            }
            paintSourceMarks(painter, marks, page, QRectF(QPointF(0, 0), size), size);
        }
        painter.end();
    }
    if (QFileInfo(path).size() <= 0) {
        if (error) *error = QStringLiteral("The PDF could not be written.");
        return false;
    }
    return true;
}

} // namespace

// Ctrl+F page scanning, off the GUI thread. One QPdfDocument per source,
// created and used only here; page text is read once per document.
class SourcePane::FindWorker : public QObject
{
    Q_OBJECT
public:
    explicit FindWorker(std::shared_ptr<std::atomic<quint64>> latest)
        : m_latest(std::move(latest))
    {
    }
    void scan(quint64 serial, const QString &path, const QString &query)
    {
        m_reported = 0;
        if (m_latest->load() != serial) return;
        if (path != m_path) {
            m_path = path;
            m_texts.clear();
            m_document.reset(new QPdfDocument);
            m_document->load(path);
            m_texts = QVector<QString>(qMax(0, m_document->pageCount()));
        }
        QVector<int> batch;
        QElapsedTimer sent;
        sent.start();
        for (int page = 0; page < m_texts.size(); ++page) {
            if (m_latest->load() != serial) return; // a newer query took over
            QString &text = m_texts[page];
            if (text.isNull()) {
                text = m_document->getAllText(page).text();
                if (text.isNull()) text = QStringLiteral("");
                // QtPdf serialises all its documents on one lock: step aside
                // between pages so the GUI (rendering, the first match's
                // geometry) is never starved by back-to-back page reads.
                QThread::usleep(500);
            }
            for (qsizetype at = text.indexOf(query, 0, Qt::CaseInsensitive);
                 at >= 0 && batch.size() < 15000;
                 at = text.indexOf(query, at + query.size(), Qt::CaseInsensitive)) {
                batch << page << int(at) << int(query.size());
            }
            // Report early and then every ~50 ms: the first match shows at
            // once, the count grows as the scan goes.
            if (!batch.isEmpty() && (sent.elapsed() > 50 || m_reported == 0)) {
                emit hits(serial, batch, false);
                m_reported += batch.size();
                batch.clear();
                sent.restart();
            }
        }
        emit hits(serial, batch, true);
        m_reported = 0;
    }

    void scanText(quint64 serial, const QString &text, const QString &query)
    {
        if (m_latest->load() != serial || query.isEmpty()) return;
        QVector<int> batch;
        QElapsedTimer sent;
        sent.start();
        int reported = 0;
        int matched = 0;
        const qsizetype step = qMax<qsizetype>(1, query.size());
        for (qsizetype at = text.indexOf(query, 0, Qt::CaseInsensitive);
             at >= 0 && matched < 5000;
             at = text.indexOf(query, at + step, Qt::CaseInsensitive)) {
            if (m_latest->load() != serial) return;
            batch << 0 << int(at) << int(query.size());
            ++matched;
            // First match immediately, then progress batches every ~50 ms.
            if (reported == 0 || batch.size() >= 15000 || sent.elapsed() > 50) {
                emit hits(serial, batch, false);
                reported += batch.size() / 3;
                batch.clear();
                sent.restart();
            }
        }
        emit hits(serial, batch, true);
    }
signals:
    void hits(quint64 serial, const QVector<int> &triples, bool done);

private:
    std::shared_ptr<std::atomic<quint64>> m_latest;
    QString m_path;
    std::unique_ptr<QPdfDocument> m_document;
    QVector<QString> m_texts;
    qsizetype m_reported = 0;
};

SourcePane::SourcePane(QWidget *parent)
    : QWidget(parent)
    , m_pdfView(new PdfSelectionView(this))
    , mTextView(new QTextBrowser(this))
    , m_plainView(new QPlainTextEdit(this))
    , m_liquidView(new LiquidView(this))
    , m_stack(new QStackedWidget(this))
    , m_dock(new SourceDock(this))
    , m_addButton(new QPushButton(QStringLiteral("+ Source"), this))
    , m_removeButton(new QPushButton(QStringLiteral("Remove"), this))
    , m_pinButton(new QPushButton(QStringLiteral("Pin quote"), this))
    , m_statusLabel(new QLabel(this))
{
    setObjectName(QStringLiteral("Pane"));
    setAttribute(Qt::WA_StyledBackground, true);
    m_addButton->setObjectName(QStringLiteral("Ghost"));
    m_removeButton->setObjectName(QStringLiteral("Ghost"));
    m_pinButton->setObjectName(QStringLiteral("Accent"));
    m_pinButton->setText(QStringLiteral("✦ Pin quote"));
    for (QPushButton *b : {m_addButton, m_removeButton, m_pinButton}) {
        b->setCursor(Qt::PointingHandCursor);
    }
    m_statusLabel->setObjectName(QStringLiteral("Card"));
    m_pdfView->setDocument(nullptr);
    m_pdfView->setSelectionCallback(
        [this](const QString &text, int start, int end, int page) {
            m_pdfQuote = text;
            m_pdfQuoteStart = start;
            m_pdfQuoteEnd = end;
            m_pdfQuotePage = page;
        });
    m_pdfView->setPinCallback([this] { pinQuote(); });
    m_pdfView->setParagraphCallback([this](int page, int offset, int *start, int *end) {
        if (m_currentBlocks.isEmpty() || m_blockDocSha.isEmpty()) {
            return false;
        }
        const SourceBlock *block = blockForSpan(page, offset, offset);
        if (!block || block->recipe != QLatin1String("text")) {
            return false;
        }
        *start = block->textStart;
        *end = block->textEnd;
        return true;
    });
    m_pdfView->setTransientClearedCallback([this] {
        m_paragraphHighlightActive = false;
        m_pdfQuote.clear();
        if (m_statusLabel->text().startsWith(tr("Found paragraph"))) {
            m_statusLabel->clear();
            m_statusLabel->hide();
        }
    });
    m_pdfView->setPageMode(QPdfView::PageMode::MultiPage);
    m_pdfView->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    mTextView->setOpenExternalLinks(true);
    mTextView->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(mTextView, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        QMenu *menu = mTextView->createStandardContextMenu(pos);
        QAction *pin = menu->addAction(tr("Pin quote as anchor"));
        pin->setEnabled(mTextView->textCursor().hasSelection());
        if (menu->exec(mTextView->viewport()->mapToGlobal(pos)) == pin) {
            pinQuote();
        }
        delete menu;
    });

    m_plainView->setReadOnly(true);
    m_plainView->setContextMenuPolicy(Qt::CustomContextMenu);
    m_plainView->document()->setDocumentMargin(8);
    connect(m_plainView, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        QMenu *menu = m_plainView->createStandardContextMenu(pos);
        QAction *pin = menu->addAction(tr("Pin quote as anchor"));
        pin->setEnabled(m_plainView->textCursor().hasSelection());
        if (menu->exec(m_plainView->viewport()->mapToGlobal(pos)) == pin) {
            pinQuote();
        }
        delete menu;
    });

    m_stack->addWidget(m_pdfView);
    m_stack->addWidget(mTextView);
    m_stack->addWidget(m_plainView);
    m_stack->addWidget(m_liquidView);
    m_liquidView->setPlaceholder(tr("Reflowing the source…"));

    m_navigator = new QWidget(this);
    m_navigator->setObjectName(QStringLiteral("Pane"));
    m_navigator->setFixedWidth(146);
    Theme::tint(m_navigator, Theme::Surface);
    auto *navLayout = new QVBoxLayout(m_navigator);
    navLayout->setContentsMargins(0, 0, 0, 0);
    navLayout->setSpacing(0);
    m_navTabs = new QTabWidget(m_navigator);
    m_thumbnails = new QListWidget(m_navTabs);
    m_thumbnails->setViewMode(QListView::IconMode);
    m_thumbnails->setMovement(QListView::Static);
    m_thumbnails->setResizeMode(QListView::Adjust);
    m_thumbnails->setIconSize(QSize(96, 124));
    m_thumbnails->setGridSize(QSize(136, 154));
    m_thumbnails->setSpacing(4);
    m_thumbnails->setUniformItemSizes(true);
    m_outline = new QTreeView(m_navTabs);
    m_bookmarkModel = new QPdfBookmarkModel(this);
    m_outline->setModel(m_bookmarkModel);
    m_outline->setHeaderHidden(true);
    m_outline->setRootIsDecorated(true);
    m_navTabs->addTab(m_thumbnails, tr("Pages"));
    m_navTabs->addTab(m_outline, tr("Outline"));
    navLayout->addWidget(m_navTabs);
    m_navigator->hide();
    m_thumbRenderer = new QPdfPageRenderer(this);
    m_thumbRenderer->setRenderMode(QPdfPageRenderer::RenderMode::MultiThreaded);
    connect(m_thumbRenderer, &QPdfPageRenderer::pageRendered, this,
            [this](int page, QSize, const QImage &image, QPdfDocumentRenderOptions, quint64) {
                if (QListWidgetItem *item = m_thumbnails->item(page)) {
                    item->setIcon(QIcon(QPixmap::fromImage(image)));
                }
            });
    connect(m_thumbnails, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0) jumpToPage(row);
    });
    connect(m_outline, &QTreeView::clicked, this, [this](const QModelIndex &index) {
        const int page = index.data(int(QPdfBookmarkModel::Role::Page)).toInt();
        if (page >= 0) jumpToPage(page);
    });

    const QString blockDb = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/sourceblocks.sqlite");
    m_blockIndex = new SourceBlockIndex(blockDb, this);
    connect(m_blockIndex, &SourceBlockIndex::blocksReady, this, &SourcePane::onBlocksReady);
    connect(m_blockIndex, &SourceBlockIndex::failed, this, &SourcePane::onBlocksFailed);
    connect(m_blockIndex, &SourceBlockIndex::progress, this, &SourcePane::onBlocksProgress);
    connect(m_blockIndex, &SourceBlockIndex::blocksAssigned, this, &SourcePane::blocksAssigned);
    connect(m_blockIndex, &SourceBlockIndex::blocksReady, this,
            [this](const QString &path, const QByteArray &docSha, const QVector<SourceBlock> &) {
                emit blockWorkFinished(path);
                emit documentBlocksReady(docSha);
            });
    connect(m_blockIndex, &SourceBlockIndex::progress, this, &SourcePane::blockProgress);
    connect(m_blockIndex, &SourceBlockIndex::failed, this,
            [this](const QString &path, const QString &) { emit blockWorkFinished(path); });

    const QString markDb = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/sourcemarks.sqlite");
    m_markStorePath = markDb;
    m_markStore = new SourceMarkStore(markDb);
    m_markStore->open();
    m_viewSaveTimer = new QTimer(this);
    m_viewSaveTimer->setSingleShot(true);
    m_viewSaveTimer->setInterval(400);
    connect(m_viewSaveTimer, &QTimer::timeout, this, &SourcePane::saveSourceView);
    m_pdfView->setAnnotationsChangedCallback([this] {
        saveSourceMarks();
        updateMarkButtons();
    });
    m_pdfView->setSelectionChangedCallback([this] { updateMarkButtons(); });
    m_pdfView->setRegionSelectedCallback([this](int page, const QRectF &rect) {
        m_regionPage = page;
        m_regionRect = rect;
        if (m_zoomRegionButton) m_zoomRegionButton->setEnabled(true);
        if (m_cropButton) m_cropButton->setEnabled(true);
        if (m_saveRegionButton) m_saveRegionButton->setEnabled(true);
        m_statusLabel->show();
        m_statusLabel->setText(tr("Region selected on p.%1 — %2 × %3 pt")
                                   .arg(page + 1)
                                   .arg(qRound(rect.width()))
                                   .arg(qRound(rect.height())));
    });

    m_removeButton->setToolTip(QStringLiteral("Remove the current source"));
    m_pinButton->setToolTip(QStringLiteral("Create an anchor from the exact quote"));
    m_statusLabel->setWordWrap(true);

    auto *header = new QWidget(this);
    header->setObjectName(QStringLiteral("PaneHeader"));
    header->setAttribute(Qt::WA_StyledBackground, true);
    header->setFixedHeight(40);
    auto *buttons = new QHBoxLayout(header);
    buttons->setContentsMargins(8, 6, 8, 6);
    buttons->setSpacing(4);
    // The open source's name (switching is done from the dock below).
    m_tabs = new QHBoxLayout;
    m_tabs->setContentsMargins(0, 0, 0, 0);
    m_tabs->setSpacing(2);
    buttons->addLayout(m_tabs, 1); // the name takes the room the buttons leave
    m_liquidButton = new QPushButton(tr("Liquid"), this);
    m_liquidButton->setObjectName(QStringLiteral("Ghost"));
    m_liquidButton->setCheckable(true);
    m_liquidButton->setCursor(Qt::PointingHandCursor);
    m_liquidButton->setToolTip(tr("Reflow this source into a reading column"));
    buttons->addWidget(m_liquidButton);
    buttons->addWidget(m_addButton);
    buttons->addWidget(m_removeButton);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    // The tool rows share the header's band (as in the note screen), so there
    // is no gap between the title row and the toolbar.
    layout->setSpacing(0);
    layout->addWidget(header);

    m_pdfTools = new QWidget(this);
    // Same band as the note format bar: a shade under the pane.
    m_pdfTools->setObjectName(QStringLiteral("PaneHeader"));
    m_pdfTools->setAttribute(Qt::WA_StyledBackground, true);
    auto *toolRows = new QVBoxLayout(m_pdfTools);
    toolRows->setContentsMargins(8, 4, 8, 4);
    toolRows->setSpacing(2);
    auto iconButton = [this](const QString &glyph, const QString &tip, bool checkable = false) {
        auto *button = new QPushButton(glyph, this);
        button->setObjectName(QStringLiteral("Ghost"));
        button->setToolTip(tip);
        button->setCursor(Qt::PointingHandCursor);
        button->setCheckable(checkable);
        button->setFixedSize(22, 22);
        button->setFocusPolicy(Qt::NoFocus);
        return button;
    };
    auto separator = [this](QHBoxLayout *row) {
        auto *holder = new QWidget(m_pdfTools);
        holder->setFixedSize(9, 18);
        holder->setProperty("_separator", true);
        // Space only: groups read by the gap, no divider line.
        row->addWidget(holder);
    };
    auto overflowButton = [this](const QString &tip) {
        auto *button = new QPushButton(QStringLiteral("⋯"), m_pdfTools);
        button->setObjectName(QStringLiteral("Ghost"));
        button->setToolTip(tip);
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::NoFocus);
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        button->setFixedHeight(22);
        button->setMinimumWidth(24);
        button->hide();
        return button;
    };

    m_readToolRow = new QWidget(m_pdfTools);
    m_readToolOverflow = new QWidget(m_pdfTools);
    auto *readRow = new QHBoxLayout(m_readToolRow);
    readRow->setContentsMargins(0, 0, 0, 0);
    readRow->setSpacing(2);
    auto *readOverflow = new QVBoxLayout(m_readToolOverflow);
    readOverflow->setContentsMargins(0, 0, 0, 0);
    readOverflow->setSpacing(2);
    m_readToolOverflow->hide();
    toolRows->addWidget(m_readToolRow);
    toolRows->addWidget(m_readToolOverflow);
    m_pagePrev = iconButton(QStringLiteral("‹"), tr("Previous page"));
    m_pageNext = iconButton(QStringLiteral("›"), tr("Next page"));
    m_pageLabel = new QLabel(QStringLiteral("– / –"), this);
    m_pageLabel->setObjectName(QStringLiteral("StatusMono"));
    m_pageLabel->setAlignment(Qt::AlignCenter);
    m_pageLabel->setFixedWidth(64);
    m_zoomOut = iconButton(QStringLiteral("−"), tr("Zoom out"));
    m_fitWidth = iconButton(QStringLiteral("Fit"), tr("Fit width"));
    m_zoomIn = iconButton(QStringLiteral("+"), tr("Zoom in"));
    auto *findButton = iconButton(QStringLiteral("⌕"), tr("Find in source (Ctrl+F)"));
    m_markupButton = iconButton(QStringLiteral("◉"), tr("Show or hide marks"), true);
    m_markupButton->setChecked(true);
    m_zoomRegionButton = iconButton(QStringLiteral("⤢"), tr("Zoom to the selected page region"));
    m_zoomRegionButton->setEnabled(false);
    m_cropButton = iconButton(QStringLiteral("⧉"), tr("Copy the selected page region as an image"));
    m_cropButton->setEnabled(false);
    m_saveRegionButton = iconButton(QStringLiteral("▣"), tr("Save the selected region as a visual mark"));
    m_saveRegionButton->setEnabled(false);
    m_navigatorButton = iconButton(QStringLiteral("▤"), tr("Pages and outline"), true);
    auto *saveView = iconButton(QStringLiteral("⌖"), tr("Save this page and zoom as the opening view"));
    auto *exportPdf = iconButton(QStringLiteral("⤓"), tr("Export a flattened PDF with marks"));
    readRow->addWidget(m_pagePrev);
    readRow->addWidget(m_pageLabel);
    readRow->addWidget(m_pageNext);
    separator(readRow);
    readRow->addWidget(m_zoomOut);
    readRow->addWidget(m_fitWidth);
    readRow->addWidget(m_zoomIn);
    separator(readRow);
    readRow->addWidget(findButton);
    readRow->addWidget(m_markupButton);
    separator(readRow);
    readRow->addWidget(m_zoomRegionButton);
    readRow->addWidget(m_cropButton);
    readRow->addWidget(m_saveRegionButton);
    separator(readRow);
    readRow->addWidget(m_navigatorButton);
    readRow->addWidget(saveView);
    readRow->addWidget(exportPdf);
    for (int i = 0; i < readRow->count(); ++i) {
        if (QWidget *w = readRow->itemAt(i)->widget()) m_readToolItems.append(w);
    }
    readRow->addStretch(1);
    m_readToolMore = overflowButton(tr("More page controls"));
    connect(m_readToolMore, &QPushButton::toggled, this, [this](bool on) {
        m_readToolOverflow->setVisible(on && m_readToolOverflow->layout()->count() > 0);
    });

    m_markToolRow = new QWidget(m_pdfTools);
    m_markToolOverflow = new QWidget(m_pdfTools);
    auto *markRow = new QHBoxLayout(m_markToolRow);
    markRow->setContentsMargins(0, 0, 0, 0);
    markRow->setSpacing(2);
    auto *markOverflow = new QVBoxLayout(m_markToolOverflow);
    markOverflow->setContentsMargins(0, 0, 0, 0);
    markOverflow->setSpacing(2);
    m_markToolOverflow->hide();
    toolRows->addWidget(m_markToolRow);
    toolRows->addWidget(m_markToolOverflow);
    m_toolGroup = new QButtonGroup(this);
    m_toolGroup->setExclusive(true);
    auto addTool = [&](PdfSelectionView::Tool tool, const QString &glyph, const QString &tip) {
        QPushButton *button = iconButton(glyph, tip, true);
        m_toolGroup->addButton(button, int(tool));
        markRow->addWidget(button);
        return button;
    };
    auto *textTool = addTool(PdfSelectionView::Tool::Text, QStringLiteral("I"), tr("Select text"));
    textTool->setChecked(true);
    addTool(PdfSelectionView::Tool::Select, QStringLiteral("↖"), tr("Select and edit marks"));
    addTool(PdfSelectionView::Tool::Pan, QStringLiteral("✋"), tr("Pan the page"));
    addTool(PdfSelectionView::Tool::Highlight, QStringLiteral("▮"), tr("Highlight text"));
    addTool(PdfSelectionView::Tool::Ink, QStringLiteral("✎"), tr("Pen"));
    addTool(PdfSelectionView::Tool::Label, QStringLiteral("T"), tr("Text label"));
    addTool(PdfSelectionView::Tool::Box, QStringLiteral("□"), tr("Box"));
    addTool(PdfSelectionView::Tool::Ellipse, QStringLiteral("○"), tr("Circle / ellipse"));
    addTool(PdfSelectionView::Tool::Line, QStringLiteral("╱"), tr("Line"));
    addTool(PdfSelectionView::Tool::Arrow, QStringLiteral("→"), tr("Arrow"));
    addTool(PdfSelectionView::Tool::Region, QStringLiteral("⬚"), tr("Select a page region"));
    addTool(PdfSelectionView::Tool::Eraser, QStringLiteral("⌫"), tr("Erase a mark"));
    separator(markRow);
    m_colorButton = iconButton(QString(), tr("Mark colour"));
    QPixmap swatch(12, 12);
    swatch.fill(m_pdfView->markColor());
    m_colorButton->setIcon(QIcon(swatch));
    m_colorButton->setIconSize(QSize(12, 12));
    markRow->addWidget(m_colorButton);
    m_widthSpin = new QSpinBox(this);
    m_widthSpin->setRange(1, 16);
    m_widthSpin->setValue(2);
    m_widthSpin->setFixedWidth(40);
    m_widthSpin->setToolTip(tr("Stroke width"));
    markRow->addWidget(m_widthSpin);
    separator(markRow);
    m_undoButton = iconButton(QStringLiteral("↶"), tr("Undo mark edit"));
    m_redoButton = iconButton(QStringLiteral("↷"), tr("Redo mark edit"));
    m_deleteMarkButton = iconButton(QStringLiteral("✕"), tr("Delete selected mark"));
    markRow->addWidget(m_undoButton);
    markRow->addWidget(m_redoButton);
    markRow->addWidget(m_deleteMarkButton);
    for (int i = 0; i < markRow->count(); ++i) {
        if (QWidget *w = markRow->itemAt(i)->widget()) m_markToolItems.append(w);
    }
    markRow->addStretch(1);
    m_markToolMore = overflowButton(tr("More mark tools"));
    connect(m_markToolMore, &QPushButton::toggled, this, [this](bool on) {
        m_markToolOverflow->setVisible(on && m_markToolOverflow->layout()->count() > 0);
    });
    m_pdfTools->installEventFilter(this);
    layoutSourceTools();
    m_pdfTools->hide();
    layout->addWidget(m_pdfTools);
    layout->addSpacing(6);

    auto *statusRow = new QHBoxLayout;
    statusRow->setContentsMargins(8, 0, 8, 0);
    statusRow->addWidget(m_statusLabel);
    layout->addLayout(statusRow);
    auto *viewRow = new QHBoxLayout;
    viewRow->setContentsMargins(0, 0, 0, 0);
    viewRow->setSpacing(0);
    viewRow->addWidget(m_navigator);
    viewRow->addWidget(m_stack, 1);
    layout->addLayout(viewRow, 1);
    // The dock floats over the bottom edge of the view (not in the layout),
    // so the source keeps its full height.
    m_dock->hide();
    connect(m_dock, &SourceDock::geometryWanted, this, &SourcePane::placeDock);
    connect(m_dock, &SourceDock::infoRequested, this, [this](int i) {
        if (i >= 0 && i < m_paths.size()) emit sourceInfoRequested(m_paths.at(i));
    });

    auto *addMenu = new QMenu(this);
    m_addMenu = addMenu;
    addMenu->addAction(tr("From file…"), this, &SourcePane::addDocument);
    addMenu->addAction(tr("By arXiv ID…"), this, &SourcePane::addArxivRequested);
    addMenu->addAction(tr("By DOI…"), this, &SourcePane::addDoiRequested);
    connect(m_addButton, &QPushButton::clicked, this, [this, addMenu] {
        addMenu->popup(m_addButton->mapToGlobal(QPoint(0, m_addButton->height())));
    });
    connect(m_removeButton, &QPushButton::clicked, this, &SourcePane::removeCurrent);
    connect(m_pinButton, &QPushButton::clicked, this, &SourcePane::pinQuote);
    connect(m_dock, &SourceDock::clicked, this, &SourcePane::select);
    connect(m_liquidButton, &QPushButton::toggled, this, &SourcePane::setLiquidMode);
    connect(m_liquidView, &LiquidView::pinRequested, this, &SourcePane::pinQuote);
    connect(m_liquidView, &LiquidView::transientCleared, this, [this] {
        m_paragraphHighlightActive = false;
        m_liquidTarget = {};
        if (m_statusLabel->text().startsWith(tr("Found paragraph"))) {
            m_statusLabel->clear();
            m_statusLabel->hide();
        }
    });

    if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
        connect(navigator, &QPdfPageNavigator::currentPageChanged, this, [this](int) {
            updatePageLabel();
            if (!m_restoringView) m_viewSaveTimer->start();
        });
    }
    connect(m_pagePrev, &QPushButton::clicked, this, [this] {
        if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
            navigator->jump(qMax(0, navigator->currentPage() - 1), QPointF());
        }
    });
    connect(m_pageNext, &QPushButton::clicked, this, [this] {
        if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
            navigator->jump(qMin(m_pdfDocument ? m_pdfDocument->pageCount() - 1 : 0,
                                 navigator->currentPage() + 1), QPointF());
        }
    });
    connect(m_zoomOut, &QPushButton::clicked, this, [this] {
        m_pdfView->setZoomMode(QPdfView::ZoomMode::Custom);
        m_pdfView->setZoomFactor(qBound<qreal>(0.25, m_pdfView->zoomFactor() / 1.1, 5.0));
        m_viewSaveTimer->start();
    });
    connect(m_zoomIn, &QPushButton::clicked, this, [this] {
        m_pdfView->setZoomMode(QPdfView::ZoomMode::Custom);
        m_pdfView->setZoomFactor(qBound<qreal>(0.25, m_pdfView->zoomFactor() * 1.1, 5.0));
        m_viewSaveTimer->start();
    });
    connect(m_fitWidth, &QPushButton::clicked, this, [this] {
        m_pdfView->setZoomMode(QPdfView::ZoomMode::FitToWidth);
        m_viewSaveTimer->start();
    });
    connect(findButton, &QPushButton::clicked, this, &SourcePane::findRequested);
    connect(m_markupButton, &QPushButton::toggled, this, [this](bool on) {
        m_pdfView->setMarkupVisible(on);
        m_viewSaveTimer->start();
    });
    connect(m_zoomRegionButton, &QPushButton::clicked, this, [this] {
        if (m_regionPage < 0 || m_regionRect.isEmpty()) return;
        m_pdfView->zoomToRect(m_regionPage, m_regionRect);
        m_viewSaveTimer->start();
        m_statusLabel->show();
        m_statusLabel->setText(tr("Framed the selected region. The PDF is unchanged."));
    });
    connect(m_saveRegionButton, &QPushButton::clicked, this, [this] {
        if (m_regionPage < 0 || m_regionRect.isEmpty()) return;
        SourceMark mark;
        mark.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        mark.docSha256 = m_markSha;
        mark.page = m_regionPage;
        mark.kind = SourceMarkKind::Region;
        mark.color = m_pdfView->markColor();
        mark.width = m_pdfView->markWidth();
        mark.rect = m_regionRect;
        mark.created = mark.modified = QDateTime::currentDateTime();
        m_pdfView->addAnnotation(mark);
        m_statusLabel->show();
        m_statusLabel->setText(tr("Saved the region as a visual mark."));
    });
    connect(m_cropButton, &QPushButton::clicked, this, [this] {
        if (m_regionPage < 0 || m_regionRect.isEmpty() || !m_pdfDocument) return;
        const QSizeF page = m_pdfDocument->pagePointSize(m_regionPage);
        if (page.isEmpty()) return;
        const qreal scale = 2.0;
        QPdfDocumentRenderOptions options;
        options.setScaledSize((page * scale).toSize());
        const QRect clip = QRectF(m_regionRect.topLeft() * scale,
                                  m_regionRect.size() * scale).toAlignedRect();
        options.setScaledClipRect(clip);
        const QImage image = m_pdfDocument->render(m_regionPage, clip.size(), options);
        if (image.isNull()) return;
        QApplication::clipboard()->setImage(image);
        m_statusLabel->show();
        m_statusLabel->setText(tr("Copied the selected region to the clipboard."));
    });
    connect(saveView, &QPushButton::clicked, this, [this] {
        saveSourceView();
        m_statusLabel->show();
        m_statusLabel->setText(tr("Saved this page and zoom as the opening view."));
    });
    connect(m_navigatorButton, &QPushButton::toggled, this, [this](bool on) {
        m_navigator->setVisible(on && m_pdfDocument != nullptr);
        if (on) updateNavigator();
    });
    connect(exportPdf, &QPushButton::clicked, this, &SourcePane::exportPdf);
    connect(m_toolGroup, &QButtonGroup::idClicked, this, [this](int id) {
        m_pdfView->setTool(PdfSelectionView::Tool(id));
        updateMarkButtons();
    });
    connect(m_colorButton, &QPushButton::clicked, this, [this] {
        const QColor color = QColorDialog::getColor(m_pdfView->markColor(), this,
                                                     tr("Mark colour"));
        if (!color.isValid()) return;
        m_pdfView->setMarkColor(color);
        QPixmap swatch(12, 12);
        swatch.fill(color);
        m_colorButton->setIcon(QIcon(swatch));
    });
    connect(m_widthSpin, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        m_pdfView->setMarkWidth(value);
    });
    connect(m_undoButton, &QPushButton::clicked, m_pdfView, &PdfSelectionView::undo);
    connect(m_redoButton, &QPushButton::clicked, m_pdfView, &PdfSelectionView::redo);
    connect(m_deleteMarkButton, &QPushButton::clicked, m_pdfView,
            &PdfSelectionView::deleteSelectedMark);
    connect(m_pdfView, &QPdfView::zoomModeChanged, this, [this](QPdfView::ZoomMode) {
        if (!m_restoringView) m_viewSaveTimer->start();
    });
    connect(m_pdfView, &QPdfView::zoomFactorChanged, this, [this](qreal) {
        if (!m_restoringView) m_viewSaveTimer->start();
    });
    updateMarkButtons();

    m_removeButton->hide();
}

SourcePane::~SourcePane()
{
    // Persist the page/zoom before the widgets go away, and stop the debounce
    // timer so it can never fire against a destroyed view.
    if (m_viewSaveTimer) m_viewSaveTimer->stop();
    saveSourceView();
    if (m_findThread) {
        m_findLatest->store(0);
        m_findThread->quit();
        m_findThread->wait();
    }
    delete m_markStore;
    m_markStore = nullptr;
}

void SourcePane::persistCurrentView()
{
    if (m_viewSaveTimer) m_viewSaveTimer->stop();
    saveSourceView();
}

void SourcePane::pruneOrphanedContent(const QVector<QString> &liveSourcePaths,
                                      const QVector<QByteArray> &keepDocs)
{
    if (m_blockIndex) {
        m_blockIndex->pruneOrphanedContent(liveSourcePaths, keepDocs, m_markStorePath);
    }
}

void SourcePane::loadSourceMarks()
{
    if (m_markSha.isEmpty() || !m_markStore) {
        m_pdfView->setAnnotations({});
        updateMarkButtons();
        return;
    }
    m_pdfView->setDocumentSha(m_markSha);
    m_pdfView->setAnnotations(m_markStore->load(m_markSha));
    updateMarkButtons();
}

void SourcePane::saveSourceMarks()
{
    if (m_markSha.isEmpty() || !m_markStore) return;
    QVector<SourceMark> marks = m_pdfView->annotations();
    // Text highlights use the same block substrate as note anchors. The
    // block may not have been loaded when the highlight was drawn, so fill
    // it in here without changing the page offsets.
    if (m_markSha == m_blockDocSha) {
        for (SourceMark &mark : marks) {
            if (mark.kind != SourceMarkKind::Highlight || !mark.blockId.isEmpty()) continue;
            if (const SourceBlock *block = blockForSpan(mark.page, mark.start, mark.end)) {
                mark.blockId = block->id;
                mark.blockStart = mark.start - block->textStart;
                mark.blockEnd = mark.end - block->textStart;
            }
        }
    }
    m_markStore->replaceAll(m_markSha, marks);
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

void SourcePane::updateMarkButtons()
{
    if (m_undoButton) m_undoButton->setEnabled(m_pdfView->canUndo());
    if (m_redoButton) m_redoButton->setEnabled(m_pdfView->canRedo());
    if (m_deleteMarkButton) m_deleteMarkButton->setEnabled(m_pdfView->hasSelectedMark());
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

bool SourcePane::exportPdfTo(const QString &path, QString *error)
{
    if (!m_pdfDocument || m_index < 0 || m_index >= m_paths.size()) {
        if (error) *error = tr("No PDF is open.");
        return false;
    }
    return renderMarkedPdf(*m_pdfDocument, m_pdfView->annotations(), path, error);
}

void SourcePane::exportPdf()
{
    if (!m_pdfDocument || m_index < 0 || m_index >= m_paths.size()) return;
    QString path = QFileDialog::getSaveFileName(this, tr("Export PDF with marks"),
                                                QFileInfo(m_paths.at(m_index)).completeBaseName()
                                                    + QStringLiteral("-marked.pdf"),
                                                tr("PDF (*.pdf)"));
    if (path.isEmpty()) return;
    if (!path.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) path += QStringLiteral(".pdf");
    const QString sourcePath = m_paths.at(m_index);
    const QVector<SourceMark> marks = m_pdfView->annotations();
    m_statusLabel->show();
    m_statusLabel->setText(tr("Exporting flattened PDF…"));
    // Flattening renders every page at 2x; do it off the GUI thread so a long
    // paper never freezes the window.
    auto result = std::make_shared<QPair<bool, QString>>(false, QString());
    QThread *thread = QThread::create([sourcePath, marks, path, result] {
        QPdfDocument document;
        if (document.load(sourcePath) != QPdfDocument::Error::None) {
            result->second = QObject::tr("The PDF could not be opened.");
            return;
        }
        result->first = renderMarkedPdf(document, marks, path, &result->second);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [this, path, result] {
        if (!result->first) {
            QMessageBox::warning(this, tr("Export PDF"),
                                 result->second.isEmpty() ? tr("The PDF could not be written.")
                                                          : result->second);
            return;
        }
        m_statusLabel->show();
        m_statusLabel->setText(tr("Exported a flattened PDF with marks to %1")
                                   .arg(QFileInfo(path).fileName()));
    }, Qt::QueuedConnection);
    thread->start();
}

void SourcePane::applyLiquidState(bool enabled)
{
    m_liquidMode = enabled;
    if (!m_liquidButton) return;
    const QSignalBlocker blocker(m_liquidButton);
    m_liquidButton->setText(enabled ? tr("Liquid ✓") : tr("Liquid"));
    m_liquidButton->setChecked(enabled);
}

void SourcePane::setLiquidMode(bool enabled)
{
    const bool wasLiquid = m_liquidMode && m_stack->currentWidget() == m_liquidView;
    applyLiquidState(enabled);
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    // Each source remembers its own reading mode.
    storeLiquidFor(m_paths.at(m_index), enabled);
    const bool isPdf = QFileInfo(m_paths.at(m_index)).suffix().compare(
                           QStringLiteral("pdf"), Qt::CaseInsensitive) == 0;
    if (enabled) {
        // Keep the reading place: what is at the top of the original view
        // is at the top of the liquid column.
        m_pendingLiquidPage = -1;
        m_pendingLiquidOffset = -1;
        if (isPdf) {
            const int pages = m_pdfDocument ? m_pdfDocument->pageCount() : 0;
            for (int page = 0; page < pages; ++page) {
                const QRectF rect = m_pdfView->pageRect(page);
                if (rect.bottom() > 0) {
                    const qreal points = m_pdfDocument->pagePointSize(page).height();
                    m_pendingLiquidPage = page;
                    m_pendingLiquidY = rect.height() > 0 ? qMax<qreal>(0, -rect.top())
                                                               * points / rect.height()
                                                         : 0;
                    break;
                }
            }
        } else {
            const QTextCursor top = m_plainShown ? m_plainView->cursorForPosition(QPoint(4, 4))
                                                 : mTextView->cursorForPosition(QPoint(4, 4));
            m_pendingLiquidOffset = top.position();
        }
        if (m_pdfTools) m_pdfTools->hide();
        requestBlocksForCurrent();
        m_stack->setCurrentWidget(m_liquidView);
        m_liquidView->setFocus();
    } else {
        if (wasLiquid) {
            const LiquidView::Position position = m_liquidView->topPosition();
            if (isPdf && position.page >= 0) {
                if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
                    navigator->jump(position.page, QPointF(0, position.y));
                }
            } else if (!isPdf && !m_liquidView->blocks().isEmpty()) {
                // Text sources: the top block's first character.
                for (const SourceBlock &block : m_liquidView->blocks()) {
                    if (block.box.top() >= position.y && block.textStart >= 0) {
                        QTextDocument *doc = textDocument();
                        QTextCursor cursor(doc);
                        cursor.setPosition(qMin(block.textStart, doc->characterCount() - 1));
                        QAbstractScrollArea *view = m_plainShown
                            ? static_cast<QAbstractScrollArea *>(m_plainView)
                            : static_cast<QAbstractScrollArea *>(mTextView);
                        const QRect rect = m_plainShown ? m_plainView->cursorRect(cursor)
                                                        : mTextView->cursorRect(cursor);
                        view->verticalScrollBar()->setValue(view->verticalScrollBar()->value()
                                                            + rect.top());
                        break;
                    }
                }
            }
        }
        showOriginalView();
        if (m_pdfTools) {
            m_pdfTools->setVisible(QFileInfo(m_paths.at(m_index)).suffix().compare(
                                       QStringLiteral("pdf"), Qt::CaseInsensitive) == 0);
        }
    }
}

void SourcePane::showOriginalView()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    if (QFileInfo(m_paths.at(m_index)).suffix().compare(QStringLiteral("pdf"),
                                                       Qt::CaseInsensitive) == 0) {
        m_stack->setCurrentWidget(m_pdfView);
        if (m_pdfTools) m_pdfTools->setVisible(true);
    } else {
        m_stack->setCurrentWidget(m_plainShown ? static_cast<QWidget *>(m_plainView)
                                               : static_cast<QWidget *>(mTextView));
    }
}

void SourcePane::requestBlocksForCurrent()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    const QString path = m_paths.at(m_index);
    if (m_blockPath == path && !m_currentBlocks.isEmpty()) {
        if (m_liquidView->blocks().isEmpty()
            || m_liquidView->blocks().constFirst().docSha256 != m_blockDocSha) {
            m_liquidView->setBlocks(m_currentBlocks);
            refreshLiquidMarks();
        }
        applyLiquidTarget(m_pendingLiquidPage < 0 && m_pendingLiquidOffset < 0);
        if (m_pendingLiquidPage >= 0) {
            m_liquidView->scrollToPosition({m_pendingLiquidPage, m_pendingLiquidY});
        } else if (m_pendingLiquidOffset >= 0) {
            if (const SourceBlock *block = blockForSpan(0, m_pendingLiquidOffset, m_pendingLiquidOffset)) {
                m_liquidView->scrollToSpan(block->id, 0);
            }
        }
        m_pendingLiquidPage = m_pendingLiquidOffset = -1;
        return;
    }
    prefetchBlocksForCurrent();
    m_liquidView->setBlocks({});
    m_liquidView->setPlaceholder(tr("Reflowing the source…"));
}

void SourcePane::prefetchBlocksForCurrent()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    const QString path = m_paths.at(m_index);
    if (m_blockPath == path && (!m_currentBlocks.isEmpty() || m_blockRequestedPath == path)) {
        return;
    }
    const QByteArray sha = shaFor(path);
    m_blockPath = path;
    m_blockRequestedPath = path;
    m_blockDocSha = sha;
    m_currentBlocks.clear();
    m_blockIndexById.clear();
    m_blocksByPage.clear();
    if (sha.isEmpty()) {
        m_blockRequestedPath.clear();
        return;
    }
    m_blockIndex->request(path, sha);
}

void SourcePane::applyLiquidTarget(bool scroll)
{
    const LiquidTarget &t = m_liquidTarget;
    if (t.page < 0 && t.blockId.isEmpty()) {
        m_liquidView->clearAnchorHighlight();
        return;
    }
    QVector<LiquidView::Mark> marks;
    // Active block ID: one exact span. A retired block ID falls through to
    // the page offsets, which are recipe-independent.
    if (!t.blockId.isEmpty() && m_blockIndexById.contains(t.blockId)) {
        const SourceBlock &block = m_currentBlocks.at(m_blockIndexById.value(t.blockId));
        const int start = qBound(0, t.blockStart, int(block.text.size()));
        const int end = qBound(start, t.blockEnd, int(block.text.size()));
        if (block.recipe == QLatin1String("text") && end > start
            && QStringView(block.text).mid(start, end - start) == t.quote) {
            marks.append({block.id, start, end, t.color});
        }
    }
    // Page offsets: every active block the span covers. This is what makes
    // an old anchor (or a paragraph that breaks across blocks) highlight
    // exactly like the PDF view's one-selection overlay.
    if (marks.isEmpty() && t.page >= 0 && t.start >= 0) {
        for (int index : m_blocksByPage.value(t.page)) {
            const SourceBlock &block = m_currentBlocks.at(index);
            const int start = qMax(t.start, block.textStart);
            const int end = qMin(t.end, block.textEnd);
            if (end > start) {
                marks.append({block.id, start - block.textStart, end - block.textStart, t.color});
            }
        }
    }
    if (marks.isEmpty()) {
        m_liquidView->clearAnchorHighlight();
        return;
    }
    m_liquidView->setHighlights(marks, t.transient);
    if (t.select) {
        m_liquidView->selectSpans(marks);
    }
    if (scroll) {
        m_liquidView->scrollToSpan(marks.first().blockId, marks.first().start);
    }
}

void SourcePane::onBlocksReady(const QString &path, const QByteArray &docSha,
                               const QVector<SourceBlock> &blocks)
{
    if (path != m_blockPath || docSha != m_blockDocSha) {
        return;
    }
    m_currentBlocks = blocks;
    m_blockIndexById.clear();
    m_blocksByPage.clear();
    for (int i = 0; i < m_currentBlocks.size(); ++i) {
        const SourceBlock &block = m_currentBlocks.at(i);
        m_blockIndexById.insert(block.id, i);
        if (block.recipe == QLatin1String("text") && block.textStart >= 0) {
            m_blocksByPage[block.page].append(i);
        }
    }
    for (QVector<int> &indices : m_blocksByPage) {
        std::sort(indices.begin(), indices.end(), [this](int a, int b) {
            return m_currentBlocks.at(a).textStart < m_currentBlocks.at(b).textStart;
        });
    }
    if (m_blockRequestedPath == path) m_blockRequestedPath.clear();
    if (m_liquidMode && m_index >= 0 && m_index < m_paths.size() && m_paths.at(m_index) == path) {
        requestBlocksForCurrent();
    }
}

void SourcePane::onBlocksFailed(const QString &path, const QString &error)
{
    if (path != m_blockPath) {
        return;
    }
    if (m_blockRequestedPath == path) m_blockRequestedPath.clear();
    m_liquidView->setBlocks({});
    m_liquidView->setPlaceholder(error);
}

void SourcePane::onBlocksProgress(const QString &path, int page, int pages)
{
    if (path == m_blockPath && m_currentBlocks.isEmpty()) {
        m_liquidView->setPlaceholder(tr("Reflowing… page %1 of %2").arg(page).arg(pages));
    }
}

const SourceBlock *SourcePane::blockForSpan(int page, int start, int end) const
{
    // Binary search the page's blocks (sorted by textStart) for the one
    // that contains [start, end).
    auto it = m_blocksByPage.constFind(page);
    if (it == m_blocksByPage.cend()) return nullptr;
    const QVector<int> &indices = it.value();
    auto after = std::upper_bound(indices.cbegin(), indices.cend(), start, [this](int value, int index) {
        return value < m_currentBlocks.at(index).textStart;
    });
    if (after == indices.cbegin()) return nullptr;
    const SourceBlock &block = m_currentBlocks.at(*(after - 1));
    return block.textStart <= start && block.textEnd >= end ? &block : nullptr;
}

QVector<Anchor> SourcePane::anchorsForSpan(const QString &pageText, int page, int start, int end,
                                           const QByteArray &sha, const QString &path) const
{
    QVector<Anchor> anchors;
    if (sha == m_blockDocSha) {
        for (int index : m_blocksByPage.value(page)) {
            const SourceBlock &block = m_currentBlocks.at(index);
            int s = qMax(start, block.textStart);
            int e = qMin(end, block.textEnd);
            while (s < e && pageText.at(s).isSpace()) ++s;
            while (e > s && pageText.at(e - 1).isSpace()) --e;
            if (e <= s) continue;
            Anchor anchor = AnchorResolver::make(pageText, page, s, e, sha, path);
            anchor.blockId = block.id;
            anchor.blockStart = quint32(s - block.textStart);
            anchor.blockEnd = quint32(e - block.textStart);
            anchors.append(anchor);
        }
    }
    if (anchors.isEmpty()) {
        anchors.append(AnchorResolver::make(pageText, page, start, end, sha, path));
    }
    return anchors;
}

QTextDocument *SourcePane::textDocument() const
{
    return m_plainShown ? m_plainView->document() : mTextView->document();
}

QString SourcePane::loadedText()
{
    if (!m_textSourceValid) {
        m_textSource = m_plainShown ? m_textSource : mTextView->toPlainText();
        m_textSourceValid = true;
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
    m_textSource.clear();
    m_textSourceValid = false;
    m_loadedPath.clear();
    m_loadedStamp.clear();
    m_blockPath.clear();
    m_blockDocSha.clear();
    m_currentBlocks.clear();
    m_blockIndexById.clear();
    m_blocksByPage.clear();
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

namespace {
// Tab that shows as much of its label as fits, cut with "…" at the end,
// re-elided on resize. Its size hint asks for the full label (capped), its
// minimum is small, so tabs share whatever width the pane has.
class ElidedTab : public QPushButton
{
public:
    ElidedTab(const QString &label, QWidget *parent) : QPushButton(parent), m_label(label)
    {
        // Up to its full name, shrinking (with an ellipsis) only when the
        // header runs out of room.
        setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        setText(m_label);
    }
    QSize sizeHint() const override
    {
        const QSize base = QPushButton::sizeHint();
        const int full = fontMetrics().horizontalAdvance(m_label) + 24;
        return QSize(full, base.height());
    }
    QSize minimumSizeHint() const override { return QSize(48, QPushButton::sizeHint().height()); }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QPushButton::resizeEvent(event);
        const QString shown = fontMetrics().elidedText(m_label, Qt::ElideRight, qMax(0, width() - 20));
        if (shown != text()) setText(shown);
    }

private:
    QString m_label;
};
} // namespace

void SourcePane::setSourceTitles(const QHash<QString, QString> &titles)
{
    if (titles != m_sourceTitles) {
        m_sourceTitles = titles;
        rebuildTabs();
    }
}

void SourcePane::rebuildTabs()
{
    while (QLayoutItem *item = m_tabs->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    updateDock();
    if (m_paths.isEmpty()) {
        auto *empty = new QLabel(m_hasNote ? tr("No sources") : tr("Sources"), this);
        empty->setObjectName(QStringLiteral("TabChipIdle"));
        m_tabs->addWidget(empty);
        return;
    }
    // Only the open source is named here.
    {
        const int i = qBound(0, m_index, int(m_paths.size()) - 1);
        const QString title = m_sourceTitles.value(m_paths.at(i));
        const QString name = title.isEmpty() ? QFileInfo(m_paths.at(i)).completeBaseName() : title;
        auto *tab = new ElidedTab(name, this);
        tab->setObjectName(i == m_index ? QStringLiteral("SourceTabActive")
                                        : QStringLiteral("SourceTab"));
        const QString label = m_sourceLabels.value(m_paths.at(i), tr("Local file"));
        tab->setToolTip(tr("%1\n%2  (Ctrl+%3)\nRight-click to set DOI / arXiv ID")
                            .arg(label, QFileInfo(m_paths.at(i)).fileName()).arg(i + 1));
        tab->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(tab, &QWidget::customContextMenuRequested, this, [this, i, tab](const QPoint &pos) {
            QMenu menu(tab);
            QAction *info = menu.addAction(tr("Paper identifier and licence…"));
            if (menu.exec(tab->mapToGlobal(pos)) == info && i < m_paths.size()) {
                emit sourceInfoRequested(m_paths.at(i));
            }
        });
        tab->setCursor(Qt::PointingHandCursor);
        connect(tab, &QPushButton::clicked, this, [this, i] { select(i); });
        m_tabs->addWidget(tab);
        m_tabs->addStretch(1);
    }
}

void SourcePane::updateDock()
{
    QVector<QString> names;
    QVector<QString> details;
    QVector<QString> kinds;
    names.reserve(m_paths.size());
    for (const QString &path : std::as_const(m_paths)) {
        const QFileInfo info(path);
        const QString title = m_sourceTitles.value(path);
        names.append(title.isEmpty() ? info.completeBaseName() : title);
        details.append(m_sourceLabels.value(path, tr("Local file")));
        const QString suffix = info.suffix().toLower();
        kinds.append(suffix == QLatin1String("htm") ? QStringLiteral("html")
                     : suffix == QLatin1String("markdown") ? QStringLiteral("md")
                                                           : suffix);
    }
    m_dock->setDetails(details);
    m_dock->setKinds(kinds);
    m_dock->setNames(names);
    m_dock->setCurrent(m_index);
    m_dock->setVisible(!m_paths.isEmpty());
    placeDock();
}

void SourcePane::placeDock()
{
    // Anchored at the left: a hovered dot widens to the right, so it never
    // slides out from under the pointer.
    const int left = 10;
    const int w = m_dock->preferredWidth(width() - 2 * left);
    m_dock->setGeometry(left, height() - SourceDock::kHeight, w, SourceDock::kHeight);
    m_dock->raise();
}

bool SourcePane::eventFilter(QObject *object, QEvent *event)
{
    if (object == m_pdfTools && (event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
        layoutSourceTools();
    }
    return QWidget::eventFilter(object, event);
}

void SourcePane::layoutSourceTools()
{
    if (!m_pdfTools) return;
    const int available = m_pdfTools->width() - 16;
    layoutToolGroup(m_pdfTools, m_readToolRow, m_readToolOverflow, m_readToolMore,
                    m_readToolItems, m_readToolLayoutWidth, available);
    layoutToolGroup(m_pdfTools, m_markToolRow, m_markToolOverflow, m_markToolMore,
                    m_markToolItems, m_markToolLayoutWidth, available);
}

void SourcePane::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    placeDock();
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
    m_addButton->setVisible(true);
    // A standalone document is deleted from Home; there is no note whose
    // source list could be edited here.
    m_removeButton->setVisible(hasDocuments && m_hasNote);
    m_pinButton->hide(); // pinning lives in the PDF's right-click menu
    m_statusLabel->setVisible(hasDocuments && !m_statusLabel->text().isEmpty());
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
        tr("Documents (*.pdf *.epub *.html *.htm *.txt *.md);;All files (*)"));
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

void SourcePane::select(int index)
{
    if (index < 0 || index >= m_paths.size()) {
        return;
    }
    const bool changed = (index != m_index);
    if (changed) persistCurrentView();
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
        if (!sameDocument) {
            m_pageTexts.clear();
            m_pdfDocument = pdfDocumentFor(path, stamp);
            m_pdfView->setDocument(m_pdfDocument);
            m_pdfView->setSourcePath(path);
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
    } else {
        // Previous PDF must not leak into a text source's liquid crops.
        m_liquidView->setPdfDocument(nullptr);
        m_liquidView->setSourcePath(QString());
        m_pdfDocument = nullptr;
        m_markSha.clear();
        m_pdfView->setDocumentSha({});
        m_pdfView->setAnnotations({});
        m_pdfTools->hide();
        updateNavigator();
        if (!sameDocument) {
            m_pageTexts.clear();
            // The same loader the block extractor uses: liquid blocks, this
            // view and every anchor share one set of character offsets.
            bool plain = false;
            const QString content = SourceBlockExtractor::sourceContent(path, &plain);
            const QString &html = content;
            const QString &plainText = content;
            if (plain) {
                m_plainView->setPlainText(plainText);
                m_textSource = plainText;
                m_textSourceValid = true;
            } else {
                mTextView->setHtml(html);
                m_textSource.clear();
                m_textSourceValid = false;
            }
            m_plainShown = plain;
        }
        m_stack->setCurrentWidget(m_plainShown ? static_cast<QWidget *>(m_plainView)
                                               : static_cast<QWidget *>(mTextView));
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
    if (m_pageTexts.isEmpty() && m_pdfDocument
        && m_pdfDocument->status() == QPdfDocument::Status::Ready) {
        for (int page = 0; page < m_pdfDocument->pageCount(); ++page) {
            m_pageTexts.append(m_pdfDocument->getAllText(page).text());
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
        const QString text = m_pageTexts.isEmpty()
            ? m_pdfDocument->getAllText(anchor.page).text() : m_pageTexts.at(anchor.page);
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

void SourcePane::refreshMarks()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    const QString path = m_paths.at(m_index);
    const bool isPdf = QFileInfo(path).suffix().toLower() == QStringLiteral("pdf");
    // Hashing is only needed when an anchor is actually drawn; a note with no
    // referenced quotes must not touch its source bytes at all.
    QByteArray sha;
    bool shaKnown = false;
    auto documentSha = [&]() -> const QByteArray & {
        if (!shaKnown) {
            sha = shaFor(path);
            shaKnown = true;
        }
        return sha;
    };
    QColor color(255, 214, 64, 170); // highlighter yellow

    QVector<PdfSelectionView::Mark> marks;
    QList<QTextEdit::ExtraSelection> extras;
    for (qsizetype i = 0; i < m_anchors.size(); ++i) {
        const Anchor &anchor = m_anchors.at(i);
        if (!m_referenced.value(i, false) || documentIndexFor(anchor) != m_index) {
            continue;
        }
        Anchor placed = anchor;
        if (anchor.sourceSha256 != documentSha()) {
            // Source changed: only mark what the ladder can place exactly.
            const ResolveResult result = resolveLoaded(anchor, sha);
            if (result.status != AnchorStatus::Exact && result.status != AnchorStatus::Relocated) {
                continue;
            }
            placed = result.anchor;
        }
        const int length = static_cast<int>(placed.end - placed.start);
        if (isPdf) {
            marks.append({placed.page, static_cast<int>(placed.start), length, color});
        } else {
            QTextDocument *doc = textDocument();
            QTextEdit::ExtraSelection extra;
            extra.cursor = QTextCursor(doc);
            const int last = doc->characterCount() - 1;
            extra.cursor.setPosition(qMin(static_cast<int>(placed.start), last));
            extra.cursor.setPosition(qMin(static_cast<int>(placed.end), last), QTextCursor::KeepAnchor);
            extra.format.setBackground(color);
            extras.append(extra);
        }
    }
    if (isPdf) {
        // Selection geometry depends only on the document bytes, so cache it
        // per (page,start,length): getSelectionAtIndex() extracts page text
        // and costs 4-18 ms per anchor on every render.
        m_pdfView->setMarks(marks, path + QLatin1Char('|')
                                       + QString::fromLatin1(documentSha().toHex()));
    } else if (m_plainShown) {
        m_plainView->setExtraSelections(extras);
    } else {
        mTextView->setExtraSelections(extras);
    }
}

void SourcePane::setSourceLabels(const QHash<QString, QString> &labels)
{
    if (labels != m_sourceLabels) {
        m_sourceLabels = labels;
        rebuildTabs();
    }
}

void SourcePane::setReferencedAnchors(const QVector<bool> &referenced)
{
    if (referenced == m_referenced) {
        return; // typing that doesn't touch a token costs nothing here
    }
    m_referenced = referenced;
    refreshMarks();
    refreshLiquidMarks();
}

void SourcePane::pruneBlocks(const QSet<QByteArray> &referenced)
{
    m_blockIndex->prune(referenced);
}

void SourcePane::assignBlocks(const QVector<BlockAssignment> &assignments)
{
    m_blockIndex->assignBlocks(assignments);
}

void SourcePane::setKnownAnchors(const QVector<Anchor> &anchors)
{
    m_anchors = anchors;
    // Version labels are derived, not stored: per source, each new hash
    // in anchor order is the next version.
    m_versions.clear();
    for (const Anchor &anchor : anchors) {
        versionFor(anchor.sourceUri, anchor.sourceSha256);
    }
    refreshMarks();
    refreshLiquidMarks();
}

quint32 SourcePane::versionFor(const QString &uri, const QByteArray &sha)
{
    QHash<QByteArray, quint32> &known = m_versions[uri];
    if (known.contains(sha)) {
        return known.value(sha);
    }
    quint32 highest = 0;
    for (quint32 version : std::as_const(known)) {
        highest = qMax(highest, version);
    }
    known.insert(sha, highest + 1);
    return highest + 1;
}

int SourcePane::documentIndexFor(const Anchor &anchor)
{
    // Identity first: the bytes the anchor was made against.
    for (int i = 0; i < m_paths.size(); ++i) {
        if (shaFor(m_paths.at(i)) == anchor.sourceSha256) {
            return i;
        }
    }
    // Otherwise the locator hint: the same file, possibly edited since.
    if (!anchor.sourceUri.isEmpty()) {
        for (int i = 0; i < m_paths.size(); ++i) {
            if (m_paths.at(i) == anchor.sourceUri) {
                return i;
            }
        }
    }
    return -1;
}

ResolveResult SourcePane::resolveAnchor(const Anchor &anchor)
{
    ResolveResult result;
    result.anchor = anchor;
    result.status = AnchorStatus::Broken;

    const int documentIndex = documentIndexFor(anchor);
    if (documentIndex < 0) {
        return result;
    }
    // Resolve against the anchor's own document, not whatever is on screen.
    if (documentIndex != m_index) {
        select(documentIndex);
    }
    const QString path = m_paths.at(documentIndex);
    const QByteArray currentSha = shaFor(path);
    return resolveLoaded(anchor, currentSha);
}

void SourcePane::pinQuote()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    if (!m_hasNote) {
        QMessageBox::information(this, tr("Pin quote"),
                                 tr("Open or create a note to pin a quote into."));
        return;
    }
    if (m_liquidMode && m_liquidView->hasSelection()) {
        pinLiquidSelection();
        return;
    }

    const QString path = m_paths.at(m_index);
    const QByteArray sha = shaFor(path);
    if (sha.isEmpty()) {
        QMessageBox::warning(this, tr("Pin quote"), tr("The source file could not be read."));
        return;
    }

    const bool isPdf = QFileInfo(path).suffix().toLower() == QStringLiteral("pdf");
    int page = 0;
    int start = -1;
    int end = -1;
    QString pageText;
    if (isPdf) {
        if (m_pdfQuote.isEmpty() || !m_pdfView->hasSelection()) {
            QMessageBox::information(this, tr("Pin quote"),
                                     tr("Drag over text in the PDF to select the exact quote."));
            return;
        }
        // Page-local QPdfSelection indices: no text search, no guessing.
        page = m_pdfQuotePage;
        start = m_pdfQuoteStart;
        end = m_pdfQuoteEnd;
        pageText = m_pdfDocument->getAllText(page).text();
    } else {
        const QTextCursor cursor = m_plainShown ? m_plainView->textCursor()
                                                : mTextView->textCursor();
        if (!cursor.hasSelection()) {
            QMessageBox::information(this, tr("Pin quote"),
                                     tr("Select the exact quote in the source first."));
            return;
        }
        pageText = loadedText();
        start = cursor.selectionStart();
        end = cursor.selectionEnd();
    }

    // Text is sliced from the source by offsets, never typed or generated.
    // A quote that crosses paragraphs becomes one anchor per block, each
    // pointing at its block ID, exactly as a liquid selection does.
    if (m_blockPath != path) prefetchBlocksForCurrent();
    const QVector<Anchor> anchors = anchorsForSpan(pageText, page, start, end, sha, path);
    if (anchors.size() == 1 && anchors.first().text.trimmed().isEmpty()) {
        QMessageBox::warning(this, tr("Pin quote"), tr("The selection is empty."));
        return;
    }
    m_statusLabel->show();
    m_statusLabel->setText(anchors.size() == 1
        ? tr("Pinned p.%1 [%2–%3] of %4 v%5")
              .arg(page + 1).arg(anchors.first().start).arg(anchors.first().end)
              .arg(QFileInfo(path).fileName()).arg(versionFor(path, sha))
        : tr("Pinned %1 paragraphs from p.%2 of %3")
              .arg(anchors.size()).arg(page + 1).arg(QFileInfo(path).fileName()));
    emit quotesPinned(anchors);
}

void SourcePane::refreshLiquidMarks()
{
    QVector<LiquidView::Mark> marks;
    if (m_index < 0 || m_currentBlocks.isEmpty()) {
        m_liquidView->setMarks(marks);
        return;
    }
    const QColor color(255, 214, 64, 150); // the PDF view's highlighter yellow
    for (qsizetype i = 0; i < m_anchors.size(); ++i) {
        if (!m_referenced.value(i, false)) {
            continue;
        }
        const Anchor &anchor = m_anchors.at(i);
        if (documentIndexFor(anchor) != m_index) {
            continue;
        }
        if (anchor.sourceSha256 != m_blockDocSha) {
            // Source changed: place the exact text with the same resolver the
            // PDF view uses, then split the relocated span over active
            // blocks. Marking raw old offsets would paint the wrong words.
            const ResolveResult result = resolveLoaded(anchor, m_blockDocSha);
            if (result.status != AnchorStatus::Exact
                && result.status != AnchorStatus::Relocated) {
                continue;
            }
            for (int index : m_blocksByPage.value(result.anchor.page)) {
                const SourceBlock &block = m_currentBlocks.at(index);
                const int s = qMax(int(result.anchor.start), block.textStart);
                const int e = qMin(int(result.anchor.end), block.textEnd);
                if (e > s) {
                    marks.append({block.id, s - block.textStart, e - block.textStart, color});
                }
            }
            continue;
        }
        // 1. Its own active block.
        auto own = m_blockIndexById.constFind(anchor.blockId);
        if (own != m_blockIndexById.cend()) {
            const SourceBlock &block = m_currentBlocks.at(own.value());
            const int start = qBound(0, int(anchor.blockStart), int(block.text.size()));
            const int end = qBound(start, int(anchor.blockEnd), int(block.text.size()));
            // The block span counts only if it still holds the quote.
            if (block.recipe == QLatin1String("text") && end > start
                && QStringView(block.text).mid(start, end - start) == anchor.text) {
                marks.append({block.id, start, end, color});
                continue;
            }
        }
        // 2. Same bytes, no own block (pinned before blocks): an active block
        // that holds the page span is checked against the quote for free.
        bool placed = false;
        for (int index : m_blocksByPage.value(anchor.page)) {
            const SourceBlock &block = m_currentBlocks.at(index);
            if (block.recipe != QLatin1String("text") || int(anchor.start) < block.textStart
                || int(anchor.end) > block.textEnd) {
                continue;
            }
            const int s = int(anchor.start) - block.textStart;
            const int e = int(anchor.end) - block.textStart;
            if (e > s && QStringView(block.text).mid(s, e - s) == anchor.text) {
                marks.append({block.id, s, e, color});
                placed = true;
            }
            break;
        }
        if (placed) continue;
        // 3. Otherwise the resolver checks the quote against the page text,
        // then the span is split over whichever active blocks it covers.
        const ResolveResult result = resolveLoaded(anchor, m_blockDocSha);
        if (result.status != AnchorStatus::Exact && result.status != AnchorStatus::Relocated) {
            continue;
        }
        for (int index : m_blocksByPage.value(result.anchor.page)) {
            const SourceBlock &block = m_currentBlocks.at(index);
            const int s = qMax(int(result.anchor.start), block.textStart);
            const int e = qMin(int(result.anchor.end), block.textEnd);
            if (e > s) marks.append({block.id, s - block.textStart, e - block.textStart, color});
        }
    }
    m_liquidView->setMarks(marks);
}

void SourcePane::pinLiquidSelection()
{
    const QString path = m_paths.at(m_index);
    const QByteArray sha = shaFor(path);
    if (sha.isEmpty() || sha != m_blockDocSha) {
        return;
    }
    const auto spans = m_liquidView->selectionSpans();
    if (spans.isEmpty()) {
        return;
    }
    const bool isPdf = QFileInfo(path).suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0;
    QVector<Anchor> anchors;
    for (const LiquidView::SelectionSpan &span : spans) {
        QString pageText;
        if (isPdf) {
            if (!m_pdfDocument || span.page < 0 || span.page >= m_pdfDocument->pageCount()) continue;
            pageText = span.page < m_pageTexts.size() ? m_pageTexts.at(span.page)
                                                      : m_pdfDocument->getAllText(span.page).text();
        } else {
            pageText = loadedText();
        }
        Anchor anchor = AnchorResolver::make(pageText, span.page, span.pageStart, span.pageEnd,
                                             sha, path);
        // The block holds the same characters; refuse anything else.
        if (anchor.text != span.text || anchor.text.trimmed().isEmpty()) continue;
        anchor.blockId = span.blockId;
        anchor.blockStart = quint32(span.blockStart);
        anchor.blockEnd = quint32(span.blockEnd);
        anchors.append(anchor);
    }
    if (anchors.isEmpty()) {
        return;
    }
    m_statusLabel->show();
    m_statusLabel->setText(anchors.size() == 1
        ? tr("Pinned p.%1 [%2–%3] of %4 v%5")
              .arg(anchors.first().page + 1).arg(anchors.first().start).arg(anchors.first().end)
              .arg(QFileInfo(path).fileName()).arg(versionFor(path, sha))
        : tr("Pinned %1 paragraphs of %2").arg(anchors.size()).arg(QFileInfo(path).fileName()));
    m_liquidView->clearSelection();
    emit quotesPinned(anchors);
}

void SourcePane::showAnchor(const Anchor &anchor, AnchorStatus status, int matchCount)
{
    if (m_paragraphHighlightActive) {
        m_paragraphHighlightActive = false;
        m_pdfView->clearSelection();
    }
    QColor color;
    switch (status) {
    case AnchorStatus::Exact:
        // All is well: say nothing (the green mark on the page is enough).
        m_statusLabel->clear();
        m_statusLabel->hide();
        color = Theme::Success; color.setAlpha(120);
        break;
    case AnchorStatus::Relocated:
        m_statusLabel->show(), m_statusLabel->setText(tr("Relocated — source changed; exact text found at p.%1 [%2–%3]")
                                   .arg(anchor.page + 1).arg(anchor.start).arg(anchor.end));
        color = Theme::Warning; color.setAlpha(130);
        break;
    case AnchorStatus::Ambiguous:
        m_statusLabel->show(), m_statusLabel->setText(tr("Ambiguous — %1 matching quotes, not re-anchored").arg(matchCount));
        break;
    case AnchorStatus::Broken:
        m_statusLabel->show(), m_statusLabel->setText(tr("Broken — quote not found in this source: “%1”")
                                   .arg(anchor.text.simplified().left(60)));
        break;
    }
    {
        // Status colour via palette (no stylesheet): red broken, amber ambiguous.
        QPalette pal = m_statusLabel->palette();
        pal.setColor(QPalette::WindowText,
                     status == AnchorStatus::Broken ? Theme::Danger
                     : status == AnchorStatus::Ambiguous ? Theme::Warning
                     : Theme::TextDim);
        m_statusLabel->setPalette(pal);
    }

    const int documentIndex = documentIndexFor(anchor);
    if (documentIndex < 0) {
        m_statusLabel->show(), m_statusLabel->setText(m_statusLabel->text() + tr("  •  source file is not bound to this note"));
        return;
    }
    if (documentIndex != m_index) {
        select(documentIndex);
    }
    const bool placeable = status == AnchorStatus::Exact || status == AnchorStatus::Relocated;

    if (m_liquidMode) {
        m_liquidTarget = {};
        if (placeable) {
            // Same status colour as the PDF view; block ID first, page
            // offsets for anchors made before blocks existed.
            m_liquidTarget.page = anchor.page;
            m_liquidTarget.start = int(anchor.start);
            m_liquidTarget.end = int(anchor.end);
            if (anchor.sourceSha256 == m_blockDocSha || status == AnchorStatus::Exact) {
                m_liquidTarget.blockId = anchor.blockId;
                m_liquidTarget.blockStart = int(anchor.blockStart);
                m_liquidTarget.blockEnd = int(anchor.blockEnd);
                m_liquidTarget.quote = anchor.text;
            }
            m_liquidTarget.color = color;
        }
        if (m_currentBlocks.isEmpty()) {
            requestBlocksForCurrent(); // applied when the blocks arrive
        } else {
            applyLiquidTarget(true);
        }
        m_stack->setCurrentWidget(m_liquidView);
        return;
    }

    if (QFileInfo(m_paths.at(documentIndex)).suffix().toLower() == QStringLiteral("pdf")) {
        QPdfPageNavigator *navigator = m_pdfView->pageNavigator();
        if (!placeable) {
            m_pdfView->clearHighlight();
            return;
        }
        const int length = static_cast<int>(anchor.end - anchor.start);
        m_pdfView->setHighlight(anchor.page, static_cast<int>(anchor.start), length, color);
        const auto selection = m_pdfView->selectionAt(
            anchor.page, static_cast<int>(anchor.start), length);
        if (navigator) {
            const QPointF location = !selection || selection->boundingRectangle().isEmpty()
                ? QPointF()
                : selection->boundingRectangle().topLeft() - QPointF(0, 40);
            navigator->jump(anchor.page, location);
        }
    } else if (placeable) {
        QTextDocument *doc = textDocument();
        const int last = doc->characterCount() - 1;
        QTextCursor cursor(doc);
        cursor.setPosition(qMin(static_cast<int>(anchor.start), last));
        cursor.setPosition(qMin(static_cast<int>(anchor.end), last), QTextCursor::KeepAnchor);
        if (m_plainShown) {
            m_plainView->setTextCursor(cursor);
            m_plainView->ensureCursorVisible();
        } else {
            mTextView->setTextCursor(cursor);
            mTextView->ensureCursorVisible();
        }
    }
}

bool SourcePane::showParagraph(const QString &path, int page, int start, int end)
{
    const int index = m_paths.indexOf(path);
    if (index < 0) {
        return false;
    }
    select(index);

    if (m_liquidMode) {
        // Transient, selected (so Copy / Pin quote work), scrolled into view.
        QColor color = Theme::Violet;
        color.setAlpha(110);
        m_liquidTarget = {};
        m_liquidTarget.page = page;
        m_liquidTarget.start = start;
        m_liquidTarget.end = end;
        m_liquidTarget.color = color;
        m_liquidTarget.transient = true;
        m_liquidTarget.select = true;
        m_paragraphHighlightActive = true;
        if (m_currentBlocks.isEmpty()) {
            requestBlocksForCurrent();
        } else {
            applyLiquidTarget(true);
        }
        m_stack->setCurrentWidget(m_liquidView);
        m_statusLabel->show();
        m_statusLabel->setText(tr("Found paragraph — p.%1. Pin quote to cite.").arg(page + 1));
        QPalette pal = m_statusLabel->palette();
        pal.setColor(QPalette::WindowText, Theme::TextDim);
        m_statusLabel->setPalette(pal);
        return true;
    }

    const int length = qMax(0, end - start);
    QColor color = Theme::Violet;
    color.setAlpha(110);
    if (QFileInfo(path).suffix().toLower() == QStringLiteral("pdf")) {
        if (length <= 0) {
            return false;
        }
        m_pdfView->setHighlight(page, start, length, color, true);
        m_paragraphHighlightActive = true;
        // Real selection, not just a painted overlay: after the jump the
        // quote can be copied or pinned from the PDF's context menu.
        m_pdfView->selectSpan(page, start, length);
        if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
            const auto selection = m_pdfView->selectionAt(page, start, length);
            const QPointF location = !selection || selection->boundingRectangle().isEmpty()
                ? QPointF()
                : selection->boundingRectangle().topLeft() - QPointF(0, 40);
            navigator->jump(page, location);
        }
    } else {
        // Text sources are not indexed semantically yet; keep the fallback
        // useful by selecting the same character span in the text view.
        QTextDocument *doc = textDocument();
        const int last = doc->characterCount() - 1;
        QTextCursor cursor(doc);
        cursor.setPosition(qMin(start, last));
        cursor.setPosition(qMin(end, last), QTextCursor::KeepAnchor);
        if (m_plainShown) {
            m_plainView->setTextCursor(cursor);
            m_plainView->ensureCursorVisible();
        } else {
            mTextView->setTextCursor(cursor);
            mTextView->ensureCursorVisible();
        }
    }

    m_statusLabel->show();
    m_statusLabel->setText(tr("Found paragraph — p.%1. Select it and Pin quote to cite.")
                               .arg(page + 1));
    QPalette pal = m_statusLabel->palette();
    pal.setColor(QPalette::WindowText, Theme::TextDim);
    m_statusLabel->setPalette(pal);
    return true;
}

QWidget *SourcePane::findHost() const
{
    return m_stack;
}

QString SourcePane::selectedTextForFind() const
{
    if (m_liquidMode && m_stack->currentWidget() == m_liquidView) return m_liquidView->selectedText();
    if (m_stack->currentWidget() == m_pdfView) return m_pdfView->selectedText();
    if (m_stack->currentWidget() == m_plainView) return m_plainView->textCursor().selectedText();
    if (m_stack->currentWidget() == mTextView) return mTextView->textCursor().selectedText();
    return {};
}

void SourcePane::clearFind()
{
    if (m_findLatest) m_findLatest->store(++m_findSerial); // cancels a running scan
    const bool had = !m_findQuery.isEmpty();
    m_findQuery.clear();
    m_findHits.clear();
    m_findIndex = -1;
    m_findStartOffset = 0;
    m_findTextMode = false;
    m_findPath.clear();
    m_findSearching = false;
    m_liquidView->clearFind();
    if (had) clearParagraphHighlight();
}

void SourcePane::find(const QString &query, int direction)
{
    if (query.isEmpty() || m_index < 0) {
        clearFind();
        emit findCount(-1, query.isEmpty() ? -1 : 0, false);
        return;
    }
    // Liquid: the reflowed blocks are in memory.
    if (m_liquidMode && m_stack->currentWidget() == m_liquidView) {
        m_findQuery = query;
        const QPair<int, int> r = m_liquidView->findStep(query, direction);
        emit findCount(r.first, r.second, false);
        return;
    }
    const QWidget *shown = m_stack->currentWidget();
    const bool isText = shown == m_plainView || shown == mTextView;
    if (isText) {
        // Text sources: scan the exact displayed text on the find worker. A
        // QTextDocument find loop over a whole book runs on the GUI thread;
        // off it, typing never waits and the hit offsets map 1:1 to cursors.
        const bool rescan = query != m_findQuery || direction == 0 || m_findSerial == 0
            || !m_findTextMode || m_loadedPath != m_findPath;
        if (rescan) {
            m_findQuery = query;
            m_findHits.clear();
            m_findIndex = -1;
            m_findSearching = true;
            m_findTextMode = true;
            m_findPath = m_loadedPath;
            const QTextCursor current = shown == m_plainView
                ? m_plainView->textCursor() : mTextView->textCursor();
            m_findStartOffset = current.selectionStart();
            if (!m_findThread) {
                m_findThread = new QThread(this);
                m_findWorker = new FindWorker(m_findLatest);
                m_findWorker->moveToThread(m_findThread);
                connect(m_findThread, &QThread::finished, m_findWorker, &QObject::deleteLater);
                connect(m_findWorker, &FindWorker::hits, this, &SourcePane::onFindHits);
                m_findThread->start();
            }
            const quint64 serial = ++m_findSerial;
            m_findLatest->store(serial);
            const QString text = loadedText();
            QMetaObject::invokeMethod(m_findWorker, [worker = m_findWorker, serial, text, query] {
                worker->scanText(serial, text, query);
            }, Qt::QueuedConnection);
            emit findCount(-1, 0, true);
            return;
        }
        if (m_findHits.isEmpty()) return;
        const int n = int(m_findHits.size());
        m_findIndex = ((m_findIndex < 0 ? 0 : m_findIndex) + (direction < 0 ? n - 1 : 1)) % n;
        showFindHit();
        emit findCount(m_findIndex, n, m_findSearching);
        return;
    }
    if (!m_pdfDocument) {
        emit findCount(-1, 0, false);
        return;
    }
    // PDF: pages are read and searched on the find thread (its own
    // QPdfDocument, page text cached per document); hits come back in page
    // order. A newer query cancels an older scan between pages.
    const bool rescan = query != m_findQuery || direction == 0 || m_findSerial == 0
        || m_findTextMode || m_loadedPath != m_findPath;
    if (rescan) {
        m_findQuery = query;
        m_findHits.clear();
        m_findIndex = -1;
        m_findSearching = true;
        m_findTextMode = false;
        m_findPath = m_loadedPath;
        const QPdfPageNavigator *navigator = m_pdfView->pageNavigator();
        m_findStartPage = navigator ? navigator->currentPage() : 0;
        if (!m_findThread) {
            m_findThread = new QThread(this);
            m_findWorker = new FindWorker(m_findLatest);
            m_findWorker->moveToThread(m_findThread);
            connect(m_findThread, &QThread::finished, m_findWorker, &QObject::deleteLater);
            connect(m_findWorker, &FindWorker::hits, this, &SourcePane::onFindHits);
            m_findThread->start();
        }
        const quint64 serial = ++m_findSerial;
        m_findLatest->store(serial);
        const QString path = m_loadedPath;
        QMetaObject::invokeMethod(m_findWorker, [worker = m_findWorker, serial, path, query] {
            worker->scan(serial, path, query);
        }, Qt::QueuedConnection);
        emit findCount(-1, 0, true);
        return;
    }
    if (m_findHits.isEmpty()) return;
    const int n = int(m_findHits.size());
    m_findIndex = ((m_findIndex < 0 ? 0 : m_findIndex) + (direction < 0 ? n - 1 : 1)) % n;
    showFindHit();
    emit findCount(m_findIndex, n, m_findSearching);
}

void SourcePane::onFindHits(quint64 serial, const QVector<int> &triples, bool done)
{
    if (serial != m_findSerial || m_findQuery.isEmpty()) return; // stale scan
    if (m_findPath != m_loadedPath) return; // source changed under the scan
    for (int k = 0; k + 2 < triples.size(); k += 3) {
        m_findHits.append({triples.at(k), triples.at(k + 1), triples.at(k + 2)});
    }
    m_findSearching = !done;
    if (m_findIndex < 0 && !m_findHits.isEmpty()) {
        // First match on or after the page/cursor being read, else wrap.
        for (int k = 0; k < m_findHits.size(); ++k) {
            const bool after = m_findTextMode
                ? m_findHits.at(k).start >= m_findStartOffset
                : m_findHits.at(k).page >= m_findStartPage;
            if (after) {
                m_findIndex = k;
                break;
            }
        }
        if (m_findIndex < 0 && done) m_findIndex = 0;
        if (m_findIndex >= 0) showFindHit();
    }
    emit findCount(m_findIndex, int(m_findHits.size()), !done);
}

void SourcePane::showFindHit()
{
    if (m_findIndex < 0 || m_findIndex >= m_findHits.size()) return;
    const FindHit &hit = m_findHits.at(m_findIndex);
    if (m_findTextMode) {
        const bool plain = m_stack->currentWidget() == m_plainView;
        QTextDocument *doc = plain ? m_plainView->document() : mTextView->document();
        const int last = qMax(0, doc->characterCount() - 1);
        const int start = qBound(0, hit.start, last);
        const int end = qBound(start, hit.start + hit.length, last);
        QTextCursor cursor(doc);
        cursor.setPosition(start);
        cursor.setPosition(end, QTextCursor::KeepAnchor);
        if (plain) {
            m_plainView->setTextCursor(cursor);
            m_plainView->ensureCursorVisible();
        } else {
            mTextView->setTextCursor(cursor);
            mTextView->ensureCursorVisible();
        }
        return;
    }
    QColor color = Theme::Warning;
    color.setAlpha(150);
    m_pdfView->setHighlight(hit.page, hit.start, hit.length, color, true);
    m_pdfView->selectSpan(hit.page, hit.start, hit.length);
    if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
        const auto selection = m_pdfView->selectionAt(hit.page, hit.start, hit.length);
        const QPointF location = !selection || selection->boundingRectangle().isEmpty()
            ? QPointF()
            : selection->boundingRectangle().topLeft() - QPointF(0, 80);
        navigator->jump(hit.page, location);
    }
}

SourceBlockRules::AnchorMigration SourcePane::migrateAnchorToActive(const Anchor &anchor) const
{
    if (m_currentBlocks.isEmpty() || m_blockDocSha != anchor.sourceSha256) {
        return {};
    }
    if (m_blockIndexById.contains(anchor.blockId)) {
        return {}; // already on an active block
    }
    return SourceBlockRules::migrateAnchorToBlocks(anchor, m_currentBlocks);
}

Anchor SourcePane::anchorForSpan(const QString &path, int page, int start, int end)
{
    const int index = m_paths.indexOf(path);
    if (index < 0) {
        return {};
    }
    if (index != m_index) {
        select(index);
    }
    const QByteArray sha = shaFor(path);
    QString pageText;
    if (QFileInfo(path).suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0) {
        if (!m_pdfDocument || page < 0 || page >= m_pdfDocument->pageCount()) {
            return {};
        }
        pageText = m_pdfDocument->getAllText(page).text();
    } else {
        pageText = loadedText();
        page = 0;
    }
    if (pageText.isEmpty()) {
        return {};
    }
    Anchor anchor = AnchorResolver::make(pageText, page, start, end, sha, path);
    if (sha == m_blockDocSha) {
        if (const SourceBlock *block = blockForSpan(page, start, end)) {
            anchor.blockId = block->id;
            anchor.blockStart = quint32(start - block->textStart);
            anchor.blockEnd = quint32(end - block->textStart);
        }
    }
    return anchor;
}

void SourcePane::clearParagraphHighlight()
{
    if (!m_paragraphHighlightActive) {
        return;
    }
    m_paragraphHighlightActive = false;
    m_pdfView->clearSelection();
    m_pdfView->clearHighlight();
    m_pdfQuote.clear();
    if (m_liquidView->hasTransientHighlight()) {
        m_liquidView->clearAnchorHighlight();
        m_liquidView->clearSelection();
    }
    if (m_liquidTarget.transient) m_liquidTarget = {};
    if (m_statusLabel->text().startsWith(tr("Found paragraph"))) {
        m_statusLabel->clear();
        m_statusLabel->hide();
    }
}

void SourcePane::clearTransientHighlightUnlessInside(QWidget *clicked)
{
    if (!m_paragraphHighlightActive) {
        return;
    }
    if (clicked == m_pdfView || (m_pdfView && clicked == m_pdfView->viewport())
        || clicked == m_liquidView || clicked == m_liquidView->viewport()) {
        return; // the view decides whether the click hit the span
    }
    clearParagraphHighlight();
}

#include "sourcepane.moc"
