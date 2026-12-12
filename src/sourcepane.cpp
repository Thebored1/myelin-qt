#include "sourcepane.h"

#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QPdfView>

#include "anchor.h"
#include "liquidview.h"
#include "pdfselectionview.h"
#include "sourceblock.h"
#include "theme.h"

#include <QFileDialog>
#include <QDateTime>
#include <QFileInfo>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPdfSelection>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QStackedWidget>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QScrollBar>
#include <QTextBrowser>

#include <limits>
#include <QVBoxLayout>

#include <zlib.h>

#include <algorithm>

namespace {


} // namespace

DotBar::DotBar(QWidget *parent)
    : QWidget(parent)
{
    setFixedHeight(22);
    setMouseTracking(true);
}

void DotBar::setCount(int count)
{
    m_count = qMax(0, count);
    if (m_current >= m_count) {
        m_current = m_count - 1;
    }
    update();
}

void DotBar::setCurrent(int index)
{
    m_current = index;
    update();
}

void DotBar::setLabels(const QVector<QString> &labels)
{
    m_labels = labels;
    update();
}

void DotBar::setExpanded(bool expanded)
{
    if (m_expanded == expanded) {
        return;
    }
    m_expanded = expanded;
    update();
}

// Horizontal extent of each dot; the hovered one widens into a labelled pill
// and the dots after it move right instead of being drawn over.
static QVector<QPair<int, int>> dotSpans(const DotBar *bar, int count, int hovered,
                                          const QVector<QString> &labels)
{
    QVector<QPair<int, int>> spans;
    const QFontMetrics metrics(bar->font());
    int x = 4;
    for (int i = 0; i < count; ++i) {
        int width = 12;
        if (i == hovered && i < labels.size() && !labels.at(i).isEmpty()) {
            width = metrics.horizontalAdvance(QStringLiteral("%1  %2").arg(i + 1).arg(labels.at(i))) + 20;
        }
        spans.append({x, width});
        x += width + 4;
    }
    return spans;
}

int DotBar::indexAt(int x) const
{
    if (m_expanded && m_count > 0) {
        const int segment = (width() - 8) / m_count;
        const int index = segment > 0 ? (x - 4) / segment : -1;
        return (index >= 0 && index < m_count) ? index : -1;
    }
    const auto spans = dotSpans(this, m_count, m_hovered, m_labels);
    for (int i = 0; i < spans.size(); ++i) {
        if (x >= spans[i].first - 2 && x < spans[i].first + spans[i].second + 2) {
            return i;
        }
    }
    return -1;
}

void DotBar::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    if (m_expanded && m_count > 0) {
        const int segment = qMax(24, (width() - 8) / m_count);
        const QFontMetrics metrics(font());
        for (int i = 0; i < m_count; ++i) {
            const QRect rect(4 + i * segment, 2, segment - 3, height() - 4);
            const bool active = (i == m_current);
            painter.setPen(QPen(active ? palette().color(QPalette::Highlight)
                                       : palette().color(QPalette::Mid), 1));
            painter.setBrush(active ? palette().color(QPalette::Highlight)
                                     : palette().color(QPalette::Window));
            painter.drawRoundedRect(rect, 6, 6);
            const QString name = i < m_labels.size() ? m_labels.at(i) : QString();
            painter.setPen(active ? palette().color(QPalette::HighlightedText)
                                   : palette().color(QPalette::Text));
            painter.drawText(rect.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft,
                             metrics.elidedText(QStringLiteral("%1  %2").arg(i + 1).arg(name),
                                                Qt::ElideRight, rect.width() - 8));
        }
        return;
    }

    const auto spans = dotSpans(this, m_count, m_hovered, m_labels);
    const int y = height() / 2;
    for (int i = 0; i < m_count; ++i) {
        const auto [x, w] = spans.at(i);
        const bool active = (i == m_current);
        if (w > 12) {
            const QRect pill(x, 2, w, height() - 4);
            painter.setPen(QPen(palette().color(QPalette::Highlight), 1));
            painter.setBrush(palette().color(QPalette::Window));
            painter.drawRoundedRect(pill, pill.height() / 2.0, pill.height() / 2.0);
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(pill.adjusted(10, 0, -6, 0), Qt::AlignVCenter | Qt::AlignLeft,
                             QStringLiteral("%1  %2").arg(i + 1).arg(m_labels.at(i)));
        } else {
            painter.setPen(Qt::NoPen);
            painter.setBrush(active ? palette().color(QPalette::Highlight)
                                     : palette().color(QPalette::Mid));
            const int radius = active ? 5 : 4;
            painter.drawEllipse(QPoint(x + 6, y), radius, radius);
        }
    }
}

void DotBar::mousePressEvent(QMouseEvent *event)
{
    const int index = indexAt(static_cast<int>(event->position().x()));
    if (index >= 0) {
        emit clicked(index);
    }
}

void DotBar::mouseMoveEvent(QMouseEvent *event)
{
    const int index = indexAt(static_cast<int>(event->position().x()));
    if (index != m_hovered) {
        m_hovered = index;
        update();
    }
}

void DotBar::leaveEvent(QEvent *)
{
    if (m_hovered >= 0) {
        m_hovered = -1;
        update();
    }
}

SourcePane::SourcePane(QWidget *parent)
    : QWidget(parent)
    , m_pdfView(new PdfSelectionView(this))
    , mTextView(new QTextBrowser(this))
    , m_plainView(new QPlainTextEdit(this))
    , m_liquidView(new LiquidView(this))
    , m_stack(new QStackedWidget(this))
    , m_dots(new DotBar(this))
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
    // One tab per attached document, like the reference's chat tabs.
    m_tabs = new QHBoxLayout;
    m_tabs->setContentsMargins(0, 0, 0, 0);
    m_tabs->setSpacing(2);
    buttons->addLayout(m_tabs);
    buttons->addStretch(1);
    m_liquidButton = new QPushButton(tr("Liquid"), this);
    m_liquidButton->setObjectName(QStringLiteral("Ghost"));
    m_liquidButton->setCheckable(true);
    m_liquidButton->setCursor(Qt::PointingHandCursor);
    m_liquidButton->setToolTip(tr("Reflow this source into a reading column"));
    buttons->addWidget(m_liquidButton);
    buttons->addWidget(m_addButton);
    buttons->addWidget(m_removeButton);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 8);
    layout->setSpacing(6);
    layout->addWidget(header);
    auto *statusRow = new QHBoxLayout;
    statusRow->setContentsMargins(8, 0, 8, 0);
    statusRow->addWidget(m_statusLabel);
    layout->addLayout(statusRow);
    layout->addWidget(m_stack, 1);
    m_dots->setContentsMargins(8, 0, 8, 0);
    layout->addWidget(m_dots);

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
    connect(m_dots, &DotBar::clicked, this, &SourcePane::select);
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

    m_removeButton->hide();
}

SourcePane::~SourcePane() = default;

void SourcePane::setLiquidMode(bool enabled)
{
    const bool wasLiquid = m_liquidMode && m_stack->currentWidget() == m_liquidView;
    m_liquidMode = enabled;
    if (m_liquidButton) m_liquidButton->setText(enabled ? tr("Liquid ✓") : tr("Liquid"));
    if (m_liquidButton && m_liquidButton->isChecked() != enabled) {
        const QSignalBlocker blocker(m_liquidButton);
        m_liquidButton->setChecked(enabled);
    }
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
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
    m_liquidView->setBlocks({});
    m_pdfDocument = nullptr;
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
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        setText(m_label);
    }
    QSize sizeHint() const override
    {
        const QSize base = QPushButton::sizeHint();
        const int full = fontMetrics().horizontalAdvance(m_label) + 24;
        return QSize(qMin(full, 240), base.height());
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
    if (m_paths.isEmpty()) {
        auto *empty = new QLabel(m_hasNote ? tr("No sources") : tr("Sources"), this);
        empty->setObjectName(QStringLiteral("TabChipIdle"));
        m_tabs->addWidget(empty);
        return;
    }
    for (int i = 0; i < m_paths.size(); ++i) {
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
    }
}

void SourcePane::setDocuments(const QVector<QString> &paths)
{
    m_paths = paths;
    m_dots->setCount(paths.size());

    QVector<QString> labels;
    for (const QString &path : paths) {
        labels.append(QFileInfo(path).fileName());
    }
    m_dots->setLabels(labels);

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
    m_removeButton->setVisible(hasDocuments);
    m_pinButton->hide(); // pinning lives in the PDF's right-click menu
    m_dots->setVisible(hasDocuments);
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
    m_index = index;
    m_dots->setCurrent(index);
    if (changed) {
        rebuildTabs();
    }

    clearParagraphHighlight();
    const QString path = m_paths.at(index);
    const QString suffix = QFileInfo(path).suffix().toLower();
    const QFileInfo info(path);
    const QString stamp = QStringLiteral("%1|%2")
                              .arg(info.size())
                              .arg(info.lastModified().toMSecsSinceEpoch());
    const bool sameDocument = path == m_loadedPath && stamp == m_loadedStamp;

    m_pdfQuote.clear();
    if (suffix == QStringLiteral("pdf")) {
        if (!sameDocument) {
            m_pageTexts.clear();
            m_pdfDocument = pdfDocumentFor(path, stamp);
            m_pdfView->setDocument(m_pdfDocument);
        }
        m_liquidView->setPdfDocument(m_pdfDocument);
        if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
            navigator->jump(0, QPointF());
        }
        m_plainShown = false;
        m_stack->setCurrentWidget(m_pdfView);
    } else {
        // Previous PDF must not leak into a text source's liquid crops.
        m_liquidView->setPdfDocument(nullptr);
        m_pdfDocument = nullptr;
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
    m_dots->setExpanded(expanded && !m_paths.isEmpty());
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
        m_statusLabel->show(), m_statusLabel->setText(tr("Verified — byte-identical source, characters match at p.%1")
                                   .arg(anchor.page + 1));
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
