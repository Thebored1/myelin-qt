#include "sourcepane.h"
#include "pdfiumlib.h"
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
#include "ocr.h"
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

namespace {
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

void SourcePane::buildUi()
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
        if (!block || !SourceBlockRules::isTextRecipe(block->recipe)) {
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
    m_stack->addWidget(m_imageView);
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
        emit marksEdited();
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
    // Back for standalone media sits beside the open source's name; inside a
    // note the Home button covers leaving the work, and the dock below switches
    // sources.
    m_backButton = new QPushButton(tr("← Back"), this);
    m_backButton->setObjectName(QStringLiteral("SourceBackButton"));
    m_backButton->setToolTip(tr("Back (Alt+Left)"));
    m_backButton->setCursor(Qt::PointingHandCursor);
    m_backButton->setFocusPolicy(Qt::NoFocus);
    m_backButton->setVisible(false);
    connect(m_backButton, &QPushButton::clicked, this, &SourcePane::backRequested);
    buttons->addWidget(m_backButton);
    m_tabs = new QHBoxLayout;
    m_tabs->setContentsMargins(0, 0, 0, 0);
    m_tabs->setSpacing(2);
    buttons->addLayout(m_tabs, 1); // the name takes the room the buttons leave
    m_liquidButton = new QPushButton(tr("Liquid"), this);
    m_liquidButton->setObjectName(QStringLiteral("Ghost"));
    m_liquidButton->setCheckable(true);
    m_liquidButton->setCursor(Qt::PointingHandCursor);
    m_liquidButton->setToolTip(tr("Reflow this source into a reading column"));
    m_historyButton = new QPushButton(tr("History"), this);
    m_historyButton->setObjectName(QStringLiteral("Ghost"));
    m_historyButton->setCursor(Qt::PointingHandCursor);
    m_historyButton->setToolTip(tr("View, restore or delete PDF marks history"));
    m_historyButton->setFocusPolicy(Qt::NoFocus);
    m_historyButton->setEnabled(false);
    buttons->addWidget(m_liquidButton);
    buttons->addWidget(m_historyButton);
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
    connect(m_historyButton, &QPushButton::clicked, this, &SourcePane::openHistory);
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
        if (m_index < 0 || m_index >= m_paths.size()) return;
        const QImage image = Pdfium::renderRegion(m_paths.at(m_index), m_regionPage, m_regionRect, 2.0);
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
            // Parent the menu to the pane, not the tab: accepting the action can
            // promote the workspace item, which rebuilds and deletes the tab while
            // this handler is still on the stack.
            QMenu menu(this);
            QAction *info = menu.addAction(tr("Paper identifier and licence…"));
            if (menu.exec(tab->mapToGlobal(pos)) == info && i < m_paths.size()) {
                const QString path = m_paths.at(i);
                // Let the menu and its event unwind before the slot can rebuild tabs.
                QTimer::singleShot(0, this, [this, path] { emit sourceInfoRequested(path); });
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
