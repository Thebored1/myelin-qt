#include "liquidview.h"

#include "pdfiumlib.h"
#include "theme.h"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfPageRenderer>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSettings>
#include <QWheelEvent>
#include <QTextLayout>
#include <QTextOption>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {
constexpr qreal kMarginX = 28;
constexpr qreal kMarginY = 20;
constexpr qreal kBlockGap = 10;
constexpr int kMaxLayouts = 400;
constexpr int kRefineBudgetMs = 6;  // per idle slice

// Display text, replaced one-for-one so every offset stays in the block's
// (and the anchor's) coordinate system: pdfium's line-end hyphen marker
// becomes a soft hyphen (shown only if the reflowed line breaks there), hard
// line breaks inside a paragraph become spaces, and '\r' disappears.
QString displayText(const QString &text, bool code = false)
{
    const qsizetype n = text.size();
    const QChar *in = text.constData();
    qsizetype first = 0;
    while (first < n && in[first] != QLatin1Char('\r') && in[first] != QLatin1Char('\n')
           && in[first] != QLatin1Char('\t') && in[first] != QChar(0xFFFE)
           && !(in[first] == QLatin1Char(' ') && first + 1 < n && in[first + 1] == QLatin1Char(' '))) {
        ++first;
    }
    if (first == n) return text; // nothing to replace: share, don't copy
    QString out = text;
    QChar *d = out.data();
    for (qsizetype i = first; i < n; ++i) {
        const QChar c = in[i];
        if (c == QChar(0xFFFE)) {
            d[i] = QChar(0x00AD);
        } else if (c == QLatin1Char('\r')) {
            d[i] = QChar(0x200B);
        } else if (c == QLatin1Char('\n')) {
            const bool afterHyphen = i > 0 && (in[i - 1] == QChar(0xFFFE)
                || (in[i - 1] == QLatin1Char('\r') && i > 1 && in[i - 2] == QChar(0xFFFE)));
            // Code keeps its line breaks (U+2028 breaks a QTextLayout line).
            d[i] = code ? QChar(QChar::LineSeparator)
                        : afterHyphen ? QChar(0x200B) : QLatin1Char(' ');
        } else if (c == QLatin1Char('\t')) {
            d[i] = QLatin1Char(' ');
        }
    }
    if (code) return out; // spacing in code is meaningful
    // Runs of spaces (pdfium often doubles them) show as one.
    QChar last;
    for (qsizetype i = 0; i < n; ++i) {
        if (d[i] == QChar(0x200B)) continue;
        if (d[i] == QLatin1Char(' ') && last == QLatin1Char(' ')) {
            d[i] = QChar(0x200B);
            continue;
        }
        last = d[i];
    }
    return out;
}

bool blank(const QString &text)
{
    for (const QChar c : text) {
        if (!c.isSpace()) return false;
    }
    return true;
}

// A figure or table at a readable size: the original page region rendered
// to fit the window, on white, over a dimmed backdrop. Click or Esc closes.
class FigureLightbox : public QWidget
{
public:
    FigureLightbox(QWidget *window, QPdfDocument *document, int page, const QRectF &box)
        : QWidget(window)
    {
        setAttribute(Qt::WA_DeleteOnClose);
        setFocusPolicy(Qt::StrongFocus);
        setGeometry(window->rect());
        const qreal dpr = devicePixelRatioF();
        const QSizeF room = QSizeF(width() * 0.94, height() * 0.9);
        // Up to 4x the printed size, never past the window.
        const qreal scale = std::min({room.width() / box.width(), room.height() / box.height(), qreal(4.0)});
        const QSizeF pagePoints = document->pagePointSize(page);
        QPdfDocumentRenderOptions options;
        options.setScaledSize((pagePoints * scale * dpr).toSize());
        const QRect clip = QRectF(box.topLeft() * scale * dpr, box.size() * scale * dpr).toAlignedRect();
        options.setScaledClipRect(clip);
        m_image = document->render(page, clip.size(), options);
        m_image.setDevicePixelRatio(dpr);
        m_target = QRectF(QPointF(0, 0), box.size() * scale);
        m_target.moveCenter(rect().center());
        show();
        raise();
        setFocus();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(0, 0, 0, 170));
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.fillRect(m_target.adjusted(-12, -12, 12, 12), Qt::white);
        painter.drawImage(m_target, m_image);
    }
    void mousePressEvent(QMouseEvent *) override { close(); }
    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Escape || event->key() == Qt::Key_Space) close();
    }

private:
    QImage m_image;
    QRectF m_target;
};

bool wordChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QChar(0x00AD)
        || c == QChar(0xFFFE) || c == QLatin1Char('\'') || c == QChar(0x2019);
}
} // namespace

LiquidView::LiquidView(QWidget *parent)
    : QAbstractScrollArea(parent)
    , m_refineTimer(new QTimer(this))
{
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    viewport()->setAutoFillBackground(false);
    viewport()->setCursor(Qt::IBeamCursor);
    viewport()->setMouseTracking(true); // crop expand button on hover
    setFocusPolicy(Qt::StrongFocus);
    verticalScrollBar()->setSingleStep(24);
    m_zoom = qBound<qreal>(0.6, QSettings().value(QStringLiteral("liquid/zoom"), 1.0).toReal(), 2.5);
    m_columnMeasure = measureColumn();
    m_refineTimer->setSingleShot(true);
    m_refineTimer->setInterval(0);
    connect(m_refineTimer, &QTimer::timeout, this, &LiquidView::refineSome);
}

LiquidView::~LiquidView()
{
    qDeleteAll(m_layouts);
    setSourcePath(QString());
}

void LiquidView::setSourcePath(const QString &path)
{
    if (path == m_sourcePath) return;
    m_sourcePath = path;
    m_cropChars.clear();
    clearCropSelection();
    if (m_pdfiumDoc) {
        if (const Pdfium::Api *pdf = Pdfium::api()) {
            QMutexLocker lock(&Pdfium::mutex());
            pdf->CloseDocument(static_cast<FPDF_DOCUMENT>(m_pdfiumDoc));
        }
        m_pdfiumDoc = nullptr;
    }
}

const LiquidView::CropChars *LiquidView::cropChars(int index) const
{
    const auto cached = m_cropChars.constFind(index);
    if (cached != m_cropChars.cend()) return cached->boxes.isEmpty() ? nullptr : &cached.value();
    CropChars &out = m_cropChars[index]; // empty = no text here
    const Pdfium::Api *pdf = Pdfium::api();
    if (!pdf || m_sourcePath.isEmpty() || index < 0 || index >= m_blocks.size()) return nullptr;
    const SourceBlock &block = m_blocks.at(index);
    QMutexLocker lock(&Pdfium::mutex());
    if (!m_pdfiumDoc) {
        m_pdfiumDoc = pdf->LoadDocument(QFile::encodeName(m_sourcePath).constData(), nullptr);
        if (!m_pdfiumDoc) return nullptr;
    }
    FPDF_PAGE page = pdf->LoadPage(static_cast<FPDF_DOCUMENT>(m_pdfiumDoc), block.page);
    if (!page) return nullptr;
    const double height = pdf->GetPageHeightF(page);
    FPDF_TEXTPAGE text = pdf->TextLoadPage(page);
    const int count = text ? pdf->TextCountChars(text) : 0;
    // Characters between two kept ones decide the separator: a line break
    // (or text outside the crop) is a newline, a space a space.
    char pending = 0;
    for (int i = 0; i < count; ++i) {
        const uint code = pdf->TextGetUnicode(text, i);
        if (code == '\r' || code == '\n') {
            pending = '\n';
            continue;
        }
        if (QChar::isSpace(code) || code == 0) {
            if (pending == 0) pending = ' ';
            continue;
        }
        FS_RECTF r {};
        if (!pdf->TextGetLooseCharBox(text, i, &r)) continue;
        const QRectF box(r.left, height - r.top, r.right - r.left, r.top - r.bottom);
        if (box.width() <= 0 || box.height() <= 0 || !block.box.contains(box.center())) {
            if (!out.boxes.isEmpty()) pending = '\n';
            continue;
        }
        QString ch;
        if (QChar::requiresSurrogates(code)) {
            ch = QString::fromUcs4(reinterpret_cast<const char32_t *>(&code), 1);
        } else {
            ch = QChar(char16_t(code));
        }
        // pdfium sometimes leaves no space between words: a gap wider than
        // a third of the line height is one.
        if (pending == 0 && !out.boxes.isEmpty()) {
            const QRectF &prev = out.boxes.constLast();
            if (box.top() > prev.bottom() - 1) pending = '\n';
            else if (box.left() - prev.right() > box.height() / 3) pending = ' ';
        }
        out.sep.append(out.boxes.isEmpty() ? 0 : pending);
        out.boxes.append(box);
        out.chars.append(ch);
        pending = 0;
    }
    if (text) pdf->TextClosePage(text);
    pdf->ClosePage(page);
    return out.boxes.isEmpty() ? nullptr : &out;
}

qreal LiquidView::cropScale(int index) const
{
    const QRectF &box = m_blocks.at(index).box;
    return box.width() > 0 ? visualWidth(index) / box.width() : 1;
}

QPointF LiquidView::cropOrigin(int index, qreal top) const
{
    return visualArea(index, top).topLeft();
}

QPointF LiquidView::cropViewPoint(int index, const QPointF &pagePoint) const
{
    const qreal top = textTop(index) - verticalScrollBar()->value();
    const QRectF &box = m_blocks.at(index).box;
    return cropOrigin(index, top) + (pagePoint - box.topLeft()) * cropScale(index);
}

int LiquidView::cropCharAt(int index, const QPointF &viewPoint, bool nearest) const
{
    const CropChars *chars = cropChars(index);
    if (!chars) return -1;
    const qreal top = textTop(index) - verticalScrollBar()->value();
    const qreal scale = cropScale(index);
    const QPointF point = m_blocks.at(index).box.topLeft()
                        + (viewPoint - cropOrigin(index, top)) / scale;
    int best = -1;
    qreal bestDistance = nearest ? std::numeric_limits<qreal>::max() : 6;
    for (int k = 0; k < chars->boxes.size(); ++k) {
        const QRectF &b = chars->boxes.at(k);
        const bool onLine = point.y() >= b.top() - 1 && point.y() <= b.bottom() + 1;
        if (onLine && point.x() >= b.left() && point.x() <= b.right()) return k;
        const qreal dx = point.x() < b.left() ? b.left() - point.x()
                       : point.x() > b.right() ? point.x() - b.right() : 0;
        qreal distance = dx;
        if (!onLine) {
            if (!nearest) continue;
            const qreal dy = point.y() < b.top() ? b.top() - point.y() : point.y() - b.bottom();
            distance = dx + dy * 4; // rows matter more than columns
        }
        if (distance < bestDistance) {
            bestDistance = distance;
            best = k;
        }
    }
    return best;
}

void LiquidView::setCropSelection(int index, int anchor, int focus)
{
    if (m_cropBlock == index && m_cropAnchor == anchor && m_cropFocus == focus) return;
    m_selAnchorBlock = m_selFocusBlock = -1; // one selection at a time
    m_selAnchorOffset = m_selFocusOffset = 0;
    m_cropBlock = index;
    m_cropAnchor = anchor;
    m_cropFocus = focus;
    viewport()->update();
    emit selectionChanged();
}

void LiquidView::clearCropSelection()
{
    if (m_cropBlock < 0) return;
    m_cropBlock = -1;
    m_cropAnchor = m_cropFocus = 0;
    m_cropSelecting = false;
    m_cropWordMode = false;
    viewport()->update();
}

QString LiquidView::cropSelectedText() const
{
    const auto it = m_cropChars.constFind(m_cropBlock);
    if (it == m_cropChars.cend()) return QString();
    const CropChars &chars = it.value();
    const int from = qBound(0, qMin(m_cropAnchor, m_cropFocus), int(chars.chars.size()));
    const int to = qBound(0, qMax(m_cropAnchor, m_cropFocus), int(chars.chars.size()));
    QString out;
    for (int k = from; k < to; ++k) {
        if (k > from && chars.sep.at(k)) out += QLatin1Char(chars.sep.at(k));
        out += chars.chars.at(k);
    }
    return out;
}

bool LiquidView::cropWordChar(const CropChars &chars, int k) const
{
    const QString &c = chars.chars.at(k);
    return !c.isEmpty() && wordChar(c.at(0));
}

QRectF LiquidView::expandButton(int index, qreal top) const
{
    const QRectF area = visualArea(index, top);
    return QRectF(area.right() - 26, area.top() + 4, 22, 22);
}

bool LiquidView::isVisual(int index) const
{
    return m_blocks.at(index).recipe == QLatin1String("visual");
}

qreal LiquidView::measureColumn() const
{
    // The shared reading measure, scaled with zoom so a line keeps the same
    // words at any zoom.
    return Theme::ReadingColumnPx * m_zoom;
}

qreal LiquidView::columnWidth() const
{
    return qBound<qreal>(120, viewport()->width() - 2 * kMarginX, m_columnMeasure);
}

qreal LiquidView::columnLeft() const
{
    return qMax<qreal>(kMarginX, (viewport()->width() - columnWidth()) / 2);
}

QFont LiquidView::fontFor(const QString &kind) const
{
    if (kind == QLatin1String("code")) {
        QFont mono(Theme::CodeFamily);
        mono.setPointSizeF(Theme::UiPointSize * m_zoom);
        return mono;
    }
    QFont font(Theme::UiFamily, Theme::UiPointSize);
    font.setPointSizeF((font.pointSizeF() + 1.0) * m_zoom); // reading text, a touch larger
    if (kind == QLatin1String("heading")) {
        font.setWeight(QFont::DemiBold);
        font.setPointSizeF(font.pointSizeF() + 2.0 * m_zoom);
    } else if (kind == QLatin1String("caption")) {
        font.setItalic(true);
        font.setPointSizeF(font.pointSizeF() - 1.0 * m_zoom);
    } else if (kind == QLatin1String("note") || kind == QLatin1String("margin")) {
        font.setPointSizeF(font.pointSizeF() - 1.5 * m_zoom);
    }
    return font;
}

qreal LiquidView::marginTop(int index) const
{
    const QString &kind = m_blocks.at(index).kind;
    if (index == 0) return 0;
    if (kind == QLatin1String("heading")) return 14;
    if (kind == QLatin1String("code")) return 6;
    if (isVisual(index)) return 6;
    return 0;
}

// Figures may use the whole pane, not just the text column: a table
// squeezed to a reading measure is unreadable.
qreal LiquidView::visualWidth(int index) const
{
    const QRectF &box = m_blocks.at(index).box;
    const qreal room = qMax<qreal>(120, viewport()->width() - 24);
    return qMin(room, box.width() * 1.6 * m_zoom);
}

qreal LiquidView::visualHeight(int index) const
{
    const QRectF &box = m_blocks.at(index).box;
    if (box.width() <= 0 || box.height() <= 0) return 120;
    return visualWidth(index) * box.height() / box.width();
}

QRectF LiquidView::visualArea(int index, qreal top) const
{
    const qreal w = visualWidth(index);
    return QRectF((viewport()->width() - w) / 2, top, w, m_heights.at(index));
}

void LiquidView::setZoom(qreal zoom)
{
    zoom = qBound<qreal>(0.6, zoom, 2.5);
    if (qFuzzyCompare(zoom, m_zoom)) return;
    m_zoom = zoom;
    QSettings().setValue(QStringLiteral("liquid/zoom"), m_zoom);
    m_columnMeasure = measureColumn();
    m_metrics.clear();
    m_width = -1; // forces new layouts and crops at the new size
    relayout();
    viewport()->update();
}

qreal LiquidView::estimateHeight(int index) const
{
    if (isVisual(index)) return visualHeight(index);
    const QString &kind = m_blocks.at(index).kind;
    auto metrics = m_metrics.constFind(kind);
    if (metrics == m_metrics.cend()) {
        const QFontMetricsF fm(fontFor(kind));
        metrics = m_metrics.insert(kind, {fm.averageCharWidth(), fm.lineSpacing()});
    }
    const qreal textWidth = metrics.value().first * m_blocks.at(index).text.size();
    const qreal lines = std::max<qreal>(1, std::ceil(textWidth / columnWidth()));
    return lines * metrics.value().second;
}

// Display text of a block, made once. Spaces QtPdf dropped (recorded by the
// extractor as displaySpaces) are inserted here, with a source<->display
// offset map so selection, marks and anchors stay on the exact page text.
const QString &LiquidView::display(int index) const
{
    QString &shown = m_display[index];
    if (!shown.isNull()) return shown;
    const SourceBlock &block = m_blocks.at(index);
    const QString base = displayText(block.text, block.kind == QLatin1String("code"));
    if (block.displaySpaces.isEmpty()) {
        shown = base;
        return shown;
    }
    QVector<int> toDisplay(base.size() + 1);
    QVector<int> toSource;
    toSource.reserve(base.size() + block.displaySpaces.size() + 1);
    QString out;
    out.reserve(base.size() + block.displaySpaces.size());
    int next = 0;
    for (int i = 0; i <= base.size(); ++i) {
        while (next < block.displaySpaces.size() && block.displaySpaces.at(next) == i) {
            toSource.append(i);
            out.append(QLatin1Char(' '));
            ++next;
        }
        toDisplay[i] = int(out.size());
        if (i < base.size()) {
            toSource.append(i);
            out.append(base.at(i));
        }
    }
    toSource.append(int(base.size()));
    m_toDisplay.insert(index, toDisplay);
    m_toSource.insert(index, toSource);
    shown = out;
    return shown;
}

int LiquidView::toDisplay(int index, int offset) const
{
    display(index);
    auto it = m_toDisplay.constFind(index);
    if (it == m_toDisplay.cend()) return offset;
    return it.value().at(qBound(0, offset, int(it.value().size()) - 1));
}

int LiquidView::toSource(int index, int offset) const
{
    display(index);
    auto it = m_toSource.constFind(index);
    if (it == m_toSource.cend()) return offset;
    return it.value().at(qBound(0, offset, int(it.value().size()) - 1));
}

QTextLayout *LiquidView::layout(int index) const
{
    auto it = m_layouts.constFind(index);
    if (it != m_layouts.cend()) return it.value();
    if (m_layouts.size() >= kMaxLayouts) {
        qDeleteAll(m_layouts);
        m_layouts.clear();
    }
    auto *layout = new QTextLayout(display(index), fontFor(m_blocks.at(index).kind));
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout->setTextOption(option);
    layout->setCacheEnabled(true);
    layout->beginLayout();
    qreal y = 0;
    const qreal width = columnWidth();
    for (;;) {
        QTextLine line = layout->createLine();
        if (!line.isValid()) break;
        line.setLineWidth(width);
        line.setPosition(QPointF(0, y));
        y += line.height();
    }
    layout->endLayout();
    m_layouts.insert(index, layout);
    return layout;
}

void LiquidView::measure(int index)
{
    if (m_exact.at(index)) return;
    if (isVisual(index)) {
        m_heights[index] = visualHeight(index);
    } else {
        QTextLayout *l = layout(index);
        const int count = l->lineCount();
        m_heights[index] = count > 0 ? l->lineAt(count - 1).y() + l->lineAt(count - 1).height()
                                     : QFontMetricsF(fontFor(m_blocks.at(index).kind)).lineSpacing();
    }
    m_exact[index] = 1;
}

void LiquidView::rebuildTops()
{
    m_tops.resize(m_blocks.size() + 1);
    qreal y = kMarginY;
    for (int i = 0; i < m_blocks.size(); ++i) {
        m_tops[i] = y;
        y += marginTop(i) + m_heights.at(i) + kBlockGap;
    }
    m_tops[m_blocks.size()] = y + kMarginY;
    const int maximum = qMax(0, int(std::ceil(m_tops.last())) - viewport()->height());
    // Restore, not clear: callers that are themselves adjusting (holding the
    // reading position) must stay so, or their scroll looks like the user's.
    const bool adjusting = m_adjusting;
    m_adjusting = true;
    verticalScrollBar()->setRange(0, maximum);
    verticalScrollBar()->setPageStep(viewport()->height());
    m_adjusting = adjusting;
}

int LiquidView::indexAtY(qreal y) const
{
    if (m_blocks.isEmpty()) return -1;
    // Last block whose top is <= y.
    auto it = std::upper_bound(m_tops.cbegin(), m_tops.cbegin() + m_blocks.size(), y);
    const int index = int(it - m_tops.cbegin()) - 1;
    return qBound(0, index, int(m_blocks.size()) - 1);
}

int LiquidView::exactCount() const
{
    return int(std::count(m_exact.cbegin(), m_exact.cend(), char(1)));
}

void LiquidView::setBlocks(const QVector<SourceBlock> &blocks)
{
    m_blocks.clear();
    m_display.clear();
    m_indexById.clear();
    for (const SourceBlock &block : blocks) {
        const bool visual = block.recipe == QLatin1String("visual");
        if (!visual && blank(block.text)) continue;
        // Running headers and page numbers are page furniture, not reading.
        if (block.kind == QLatin1String("margin")) continue;
        m_indexById.insert(block.id, int(m_blocks.size()));
        m_blocks.append(block);
    }
    // Display text is made per block when it is first laid out.
    m_display = QVector<QString>(m_blocks.size());
    m_toDisplay.clear();
    m_toSource.clear();
    qDeleteAll(m_layouts);
    m_layouts.clear();
    m_crops.clear();
    m_pendingCrops.clear();
    m_cropRequested.clear();
    m_cropChars.clear();
    m_hold = {};
    clearFind();
    m_cropBlock = -1;
    m_cropSelecting = false;
    m_pressCrop = -1;
    m_hoverCrop = -1;
    m_marks.clear();
    m_markList.clear();
    m_highlights.clear();
    m_highlightTransient = false;
    m_selAnchorBlock = m_selFocusBlock = -1;
    m_selecting = false;
    m_width = -1;
    m_adjusting = true;
    verticalScrollBar()->setValue(0);
    m_adjusting = false;
    relayout();
    viewport()->update();
}

void LiquidView::setPdfDocument(QPdfDocument *document)
{
    if (m_pdf == document) return;
    m_pdf = document;
    if (!m_renderer) {
        m_renderer = new QPdfPageRenderer(this);
        m_renderer->setRenderMode(QPdfPageRenderer::RenderMode::MultiThreaded);
        connect(m_renderer, &QPdfPageRenderer::pageRendered, this,
                [this](int, QSize, const QImage &image, QPdfDocumentRenderOptions, quint64 id) {
                    if (!m_pendingCrops.contains(id)) return; // stale: blocks or width changed
                    const int index = m_pendingCrops.take(id);
                    if (m_cropRequested.value(index) != id) return;
                    QImage crop = image;
                    crop.setDevicePixelRatio(devicePixelRatioF());
                    m_crops.insert(index, crop);
                    viewport()->update();
                });
    }
    m_renderer->setDocument(document);
    m_crops.clear();
    m_pendingCrops.clear();
    m_cropRequested.clear();
}

void LiquidView::setPlaceholder(const QString &text)
{
    m_placeholder = text;
    viewport()->update();
}

QPair<int, int> LiquidView::topTextPosition() const
{
    if (m_blocks.isEmpty()) return {-1, -1};
    const qreal y = verticalScrollBar()->value();
    const int index = indexAtY(y);
    if (isVisual(index)) return {index, -1};
    const qreal localY = y - textTop(index);
    QTextLayout *l = layout(index);
    for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine line = l->lineAt(i);
        if (localY < line.y() + line.height() || i == l->lineCount() - 1) return {index, line.textStart()};
    }
    return {index, 0};
}

void LiquidView::captureHold()
{
    // The reading position as content, not pixels: the first character on
    // the top line (or a fraction of a figure). Held for a whole resize
    // drag, so per-event rounding never accumulates; a user scroll drops it.
    m_hold = {};
    if (m_blocks.isEmpty() || m_tops.size() != m_blocks.size() + 1) return;
    const qreal y = verticalScrollBar()->value();
    const int index = indexAtY(y);
    m_hold.block = index;
    const qreal localY = y - textTop(index);
    if (localY < 0 || isVisual(index)) {
        // In the margin above the block, or inside a figure.
        m_hold.above = localY;
        m_hold.fraction = isVisual(index) && m_heights.at(index) > 0 ? localY / m_heights.at(index) : 0;
        return;
    }
    QTextLayout *l = layout(index);
    for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine line = l->lineAt(i);
        if (localY < line.y() + line.height() || i == l->lineCount() - 1) {
            m_hold.character = line.textStart();
            m_hold.fraction = line.height() > 0 ? (localY - line.y()) / line.height() : 0;
            return;
        }
    }
}

qreal LiquidView::heldScroll()
{
    const int index = m_hold.block;
    measure(index); // exact height for the held block before placing it
    rebuildTops();
    if (isVisual(index)) return textTop(index) + m_hold.fraction * m_heights.at(index);
    if (m_hold.character < 0) return textTop(index) + m_hold.above;
    QTextLayout *l = layout(index);
    for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine line = l->lineAt(i);
        if (m_hold.character < line.textStart() + line.textLength() || i == l->lineCount() - 1) {
            // Whole pixels that stay on this line: rounding a spot near
            // its bottom must not tip the view onto the next line.
            const qreal top = textTop(index) + line.y();
            const qreal low = std::ceil(top);
            const qreal high = std::max(low, std::ceil(top + line.height()) - 1);
            return qBound(low, qreal(qRound(top + m_hold.fraction * line.height())), high);
        }
    }
    return textTop(index);
}

void LiquidView::relayout()
{
    // Keyed on the viewport width: figures use the whole pane, so they
    // change size even when the text column is at its maximum.
    const qreal width = viewport()->width();
    if (m_hold.block < 0 || m_hold.block >= m_blocks.size()) captureHold();
    if (width != m_width) {
        m_width = width;
        qDeleteAll(m_layouts);
        m_layouts.clear();
        m_crops.clear();
        m_cropRequested.clear();
        m_pendingCrops.clear();
        m_heights.resize(m_blocks.size());
        m_exact.fill(0, m_blocks.size());
        for (int i = 0; i < m_blocks.size(); ++i) m_heights[i] = estimateHeight(i);
    }
    rebuildTops();
    if (m_hold.block >= 0 && m_hold.block < m_blocks.size()) {
        m_adjusting = true;
        verticalScrollBar()->setValue(qRound(heldScroll()));
        m_adjusting = false;
    }
    makeVisibleExact();
    m_refineCursor = 0;
    if (exactCount() < m_blocks.size()) m_refineTimer->start();
}

void LiquidView::makeVisibleExact()
{
    if (m_blocks.isEmpty()) return;
    const qreal scroll = verticalScrollBar()->value();
    const int first = indexAtY(scroll);
    const qreal anchorOffset = scroll - m_tops.at(first);
    bool changed = false;
    // Measure from the top block until the viewport (plus a screen) is
    // covered by exact heights.
    qreal covered = 0;
    for (int i = first; i < m_blocks.size() && covered < viewport()->height() * 2; ++i) {
        if (!m_exact.at(i)) {
            const qreal before = m_heights.at(i);
            measure(i);
            changed = changed || before != m_heights.at(i);
        }
        covered += marginTop(i) + m_heights.at(i) + kBlockGap;
    }
    if (changed) {
        rebuildTops();
        m_adjusting = true;
        verticalScrollBar()->setValue(m_hold.block >= 0 ? qRound(heldScroll())
                                                        : int(m_tops.at(first) + anchorOffset));
        m_adjusting = false;
    }
}

void LiquidView::refineSome()
{
    if (m_blocks.isEmpty()) return;
    QElapsedTimer timer;
    timer.start();
    const qreal scroll = verticalScrollBar()->value();
    const int anchor = indexAtY(scroll);
    const qreal anchorOffset = scroll - m_tops.at(anchor);
    bool changed = false;
    while (m_refineCursor < m_blocks.size() && timer.elapsed() < kRefineBudgetMs) {
        const int i = m_refineCursor++;
        if (m_exact.at(i)) continue;
        const qreal before = m_heights.at(i);
        measure(i);
        // Layouts made only for measuring off-screen blocks are not kept.
        if (!isVisual(i) && (i < anchor - 5 || i > anchor + 60)) delete m_layouts.take(i);
        changed = changed || before != m_heights.at(i);
    }
    if (changed) {
        rebuildTops();
        m_adjusting = true;
        verticalScrollBar()->setValue(m_hold.block >= 0 ? qRound(heldScroll())
                                                        : int(m_tops.at(anchor) + anchorOffset));
        m_adjusting = false;
        viewport()->update();
    }
    if (m_refineCursor < m_blocks.size()) m_refineTimer->start();
}

void LiquidView::resizeEvent(QResizeEvent *event)
{
    QAbstractScrollArea::resizeEvent(event);
    relayout();
}

void LiquidView::scrollContentsBy(int, int)
{
    if (!m_adjusting) {
        m_hold = {}; // the reader scrolled: the next resize holds the new spot
        makeVisibleExact();
    }
    viewport()->update();
}

void LiquidView::setAnchorHighlight(const QByteArray &blockId, int start, int end,
                                    const QColor &color)
{
    setHighlights({Mark{blockId, start, end, color}}, false);
}

void LiquidView::setTransientHighlight(const QByteArray &blockId, int start, int end,
                                       const QColor &color)
{
    setHighlights({Mark{blockId, start, end, color}}, true);
}

void LiquidView::setHighlights(const QVector<Mark> &marks, bool transient)
{
    m_highlights = marks;
    m_highlightTransient = transient;
    viewport()->update();
}

void LiquidView::clearAnchorHighlight()
{
    m_highlights.clear();
    m_highlightTransient = false;
    viewport()->update();
}

void LiquidView::setMarks(const QVector<Mark> &marks)
{
    m_markList = marks;
    m_marks.clear();
    for (const Mark &mark : marks) {
        const int index = m_indexById.value(mark.blockId, -1);
        if (index >= 0) m_marks[index].append(mark);
    }
    viewport()->update();
}

void LiquidView::scrollToSpan(const QByteArray &blockId, int start)
{
    const int index = m_indexById.value(blockId, -1);
    if (index < 0) return;
    // Make the target and what precedes it on screen exact first, so the
    // scroll lands where the text really is.
    for (int i = qMax(0, index - 3); i <= index; ++i) measure(i);
    rebuildTops();
    qreal y = textTop(index);
    if (!isVisual(index)) {
        QTextLayout *l = layout(index);
        for (int i = 0; i < l->lineCount(); ++i) {
            const QTextLine line = l->lineAt(i);
            if (toDisplay(index, start) < line.textStart() + line.textLength()) {
                y += line.y();
                break;
            }
        }
    }
    verticalScrollBar()->setValue(int(y - viewport()->height() / 3.0));
    viewport()->update();
}

LiquidView::Position LiquidView::topPosition() const
{
    Position position;
    if (m_blocks.isEmpty()) return position;
    const qreal scroll = verticalScrollBar()->value();
    const int index = indexAtY(scroll);
    const SourceBlock &block = m_blocks.at(index);
    const qreal height = qMax<qreal>(1, m_tops.at(index + 1) - m_tops.at(index));
    const qreal fraction = qBound<qreal>(0, (scroll - m_tops.at(index)) / height, 1);
    position.page = block.page;
    position.y = block.box.top() + fraction * block.box.height();
    return position;
}

void LiquidView::scrollToPosition(const Position &position)
{
    m_hold = {}; // a jump: hold the new place on the next resize
    if (position.page < 0 || m_blocks.isEmpty()) return;
    int target = -1;
    for (int i = 0; i < m_blocks.size(); ++i) {
        const SourceBlock &block = m_blocks.at(i);
        if (block.page < position.page) continue;
        if (block.page > position.page || block.box.bottom() >= position.y) {
            target = i;
            break;
        }
    }
    if (target < 0) target = int(m_blocks.size()) - 1;
    for (int i = qMax(0, target - 3); i <= target; ++i) measure(i);
    rebuildTops();
    m_adjusting = true;
    verticalScrollBar()->setValue(int(m_tops.at(target)));
    m_adjusting = false;
    makeVisibleExact();
    viewport()->update();
}

void LiquidView::setSelection(int anchorBlock, int anchorOffset, int focusBlock, int focusOffset)
{
    m_cropBlock = -1;
    m_cropSelecting = false;
    m_selAnchorBlock = anchorBlock;
    m_selAnchorOffset = anchorOffset;
    m_selFocusBlock = focusBlock;
    m_selFocusOffset = focusOffset;
    viewport()->update();
    emit selectionChanged();
}

void LiquidView::clearSelection()
{
    m_selAnchorBlock = m_selFocusBlock = -1;
    m_selAnchorOffset = m_selFocusOffset = 0;
    m_selecting = false;
    clearCropSelection();
    viewport()->update();
}

void LiquidView::selectSpan(const QByteArray &blockId, int start, int end)
{
    selectSpans({Mark{blockId, start, end, QColor()}});
}

void LiquidView::selectSpans(const QVector<Mark> &spans)
{
    int first = -1;
    int last = -1;
    int firstOffset = 0;
    int lastOffset = 0;
    for (const Mark &span : spans) {
        const int index = m_indexById.value(span.blockId, -1);
        if (index < 0 || isVisual(index)) continue;
        const int size = int(m_blocks.at(index).text.size());
        const int start = qBound(0, span.start, size);
        const int end = qBound(start, span.end, size);
        if (end <= start) continue;
        if (first < 0 || index < first) {
            first = index;
            firstOffset = start;
        }
        if (last < 0 || index > last) {
            last = index;
            lastOffset = end;
        }
        if (index == first) firstOffset = qMin(firstOffset, start);
        if (index == last) lastOffset = qMax(lastOffset, end);
    }
    if (first < 0) {
        clearSelection();
        return;
    }
    setSelection(first, firstOffset, last, lastOffset);
}

QPair<int, int> LiquidView::findStep(const QString &query, int direction)
{
    if (query.isEmpty()) {
        clearFind();
        return {-1, 0};
    }
    if (query != m_findQuery) {
        // In memory, once per query: a 1000-block paper is ~1 ms.
        m_findQuery = query;
        m_findMatches.clear();
        m_findBlocks.clear();
        for (int i = 0; i < m_blocks.size() && m_findMatches.size() < 5000; ++i) {
            if (isVisual(i)) continue;
            const QString &text = m_blocks.at(i).text;
            for (qsizetype at = text.indexOf(query, 0, Qt::CaseInsensitive); at >= 0;
                 at = text.indexOf(query, at + query.size(), Qt::CaseInsensitive)) {
                m_findMatches.append({m_blocks.at(i).id, int(at), int(at + query.size()), QColor()});
                m_findBlocks.append(i);
            }
        }
        // Typing refines: stay on the block in view, else the first match
        // at or after the top of the view.
        const int from = m_findIndex >= 0 && m_findIndex < m_findBlocks.size()
            ? m_findBlocks.at(m_findIndex)
            : (m_blocks.isEmpty() ? 0 : indexAtY(verticalScrollBar()->value()));
        m_findIndex = -1;
        for (int k = 0; k < m_findBlocks.size(); ++k) {
            if (m_findBlocks.at(k) >= from) {
                m_findIndex = k;
                break;
            }
        }
        if (m_findIndex < 0 && !m_findMatches.isEmpty()) m_findIndex = 0;
    } else if (!m_findMatches.isEmpty()) {
        const int n = int(m_findMatches.size());
        m_findIndex = ((m_findIndex < 0 ? 0 : m_findIndex) + (direction < 0 ? n - 1 : direction > 0 ? 1 : 0)) % n;
    }
    if (m_findMatches.isEmpty()) {
        m_findIndex = -1;
        m_highlights.clear();
        clearSelection();
        viewport()->update();
        return {-1, 0};
    }
    QColor all = Theme::Warning; // amber, as in browsers; the current one stronger
    all.setAlpha(60);
    QColor current = Theme::Warning;
    current.setAlpha(150);
    QVector<Mark> marks = m_findMatches;
    for (Mark &mark : marks) mark.color = all;
    marks[m_findIndex].color = current;
    // The current match last: highlights paint in order, it stays on top.
    marks.append(marks.at(m_findIndex));
    setHighlights(marks, true);
    const Mark &hit = m_findMatches.at(m_findIndex);
    selectSpan(hit.blockId, hit.start, hit.end);
    scrollToSpan(hit.blockId, hit.start);
    return {m_findIndex, int(m_findMatches.size())};
}

void LiquidView::clearFind()
{
    m_findQuery.clear();
    m_findMatches.clear();
    m_findBlocks.clear();
    m_findIndex = -1;
}

bool LiquidView::hasSelection() const
{
    if (hasCropSelection()) return true;
    return m_selAnchorBlock >= 0 && m_selFocusBlock >= 0
        && (m_selAnchorBlock != m_selFocusBlock || m_selAnchorOffset != m_selFocusOffset);
}

QString LiquidView::selectedText() const
{
    if (hasCropSelection()) return cropSelectedText();
    QStringList parts;
    for (const SelectionSpan &span : selectionSpans()) {
        // What the reader sees, spaces included: soft hyphens and the
        // zero-width marks go, code line breaks come back as newlines.
        const int index = m_indexById.value(span.blockId);
        const int from = toDisplay(index, span.blockStart);
        const int to = toDisplay(index, span.blockEnd);
        parts.append(display(index).mid(from, to - from).remove(QChar(0x200B)).remove(QChar(0x00AD))
                         .replace(QChar(QChar::LineSeparator), QLatin1Char('\n')));
    }
    return parts.join(QStringLiteral("\n\n"));
}

QVector<LiquidView::SelectionSpan> LiquidView::selectionSpans() const
{
    QVector<SelectionSpan> spans;
    int firstBlock = -1, firstOffset = 0, lastBlock = -1, lastOffset = 0;
    if (!orderedSelection(&firstBlock, &firstOffset, &lastBlock, &lastOffset)) return spans;
    for (int i = firstBlock; i <= lastBlock; ++i) {
        if (isVisual(i)) continue;
        const SourceBlock &block = m_blocks.at(i);
        int start = (i == firstBlock) ? firstOffset : 0;
        int end = (i == lastBlock) ? lastOffset : int(block.text.size());
        // No leading/trailing whitespace in a quote.
        while (start < end && block.text.at(start).isSpace()) ++start;
        while (end > start && block.text.at(end - 1).isSpace()) --end;
        if (end <= start) continue;
        SelectionSpan span;
        span.blockId = block.id;
        span.blockStart = start;
        span.blockEnd = end;
        span.page = block.page;
        span.pageStart = block.textStart + start;
        span.pageEnd = block.textStart + end;
        span.text = block.text.mid(start, end - start);
        spans.append(span);
    }
    return spans;
}

bool LiquidView::orderedSelection(int *firstBlock, int *firstOffset, int *lastBlock,
                                  int *lastOffset) const
{
    if (m_selAnchorBlock < 0 || m_selFocusBlock < 0
        || (m_selAnchorBlock == m_selFocusBlock && m_selAnchorOffset == m_selFocusOffset)) {
        return false; // no text selection (a crop selection has no block offsets)
    }
    if (m_selAnchorBlock < m_selFocusBlock
        || (m_selAnchorBlock == m_selFocusBlock && m_selAnchorOffset <= m_selFocusOffset)) {
        *firstBlock = m_selAnchorBlock;
        *firstOffset = m_selAnchorOffset;
        *lastBlock = m_selFocusBlock;
        *lastOffset = m_selFocusOffset;
    } else {
        *firstBlock = m_selFocusBlock;
        *firstOffset = m_selFocusOffset;
        *lastBlock = m_selAnchorBlock;
        *lastOffset = m_selAnchorOffset;
    }
    return *lastBlock < m_blocks.size();
}

bool LiquidView::positionAt(const QPointF &viewPoint, int *blockIndex, int *offset) const
{
    if (m_blocks.isEmpty()) return false;
    const qreal y = viewPoint.y() + verticalScrollBar()->value();
    int index = indexAtY(y);
    // Between blocks: the gap belongs to the end of the block above.
    *blockIndex = index;
    if (isVisual(index)) {
        *offset = 0;
        return true;
    }
    QTextLayout *l = layout(index);
    const qreal localY = y - textTop(index);
    if (localY < 0) {
        *offset = 0;
        return true;
    }
    QTextLine line;
    for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine candidate = l->lineAt(i);
        if (localY < candidate.y() + candidate.height()) {
            line = candidate;
            break;
        }
    }
    if (!line.isValid()) {
        *offset = int(m_blocks.at(index).text.size());
        return true;
    }
    const int position = toSource(index, line.xToCursor(viewPoint.x() - columnLeft()));
    *offset = qBound(0, position, int(m_blocks.at(index).text.size()));
    return true;
}

void LiquidView::drawSpan(QPainter *painter, int index, QTextLayout *l, qreal x, qreal y,
                          int start, int end, const QColor &color) const
{
    if (start < 0 || end <= start) return;
    start = toDisplay(index, start);
    end = toDisplay(index, end);
    painter->setPen(Qt::NoPen);
    painter->setBrush(color);
    for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine line = l->lineAt(i);
        const int lineStart = line.textStart();
        const int lineEnd = lineStart + line.textLength();
        const int from = qMax(start, lineStart);
        const int to = qMin(end, lineEnd);
        if (to <= from) continue;
        const qreal x1 = line.cursorToX(from);
        const qreal x2 = line.cursorToX(to);
        painter->drawRoundedRect(QRectF(x + x1, y + line.y(), qMax<qreal>(2, x2 - x1), line.height()),
                                 2, 2);
    }
}

void LiquidView::requestCrop(int index)
{
    if (!m_pdf || !m_renderer || m_cropRequested.contains(index)) return;
    const SourceBlock &block = m_blocks.at(index);
    if (block.box.width() <= 0 || block.box.height() <= 0) return;
    const qreal dpr = devicePixelRatioF();
    const qreal width = visualWidth(index) * dpr;
    const qreal scale = width / block.box.width();
    const QSizeF pagePoints = m_pdf->pagePointSize(block.page);
    if (pagePoints.isEmpty()) return;
    QPdfDocumentRenderOptions options;
    options.setScaledSize((pagePoints * scale).toSize());
    const QRect clip = QRectF(block.box.topLeft() * scale, block.box.size() * scale).toAlignedRect();
    options.setScaledClipRect(clip);
    const quint64 id = m_renderer->requestPage(block.page, clip.size(), options);
    m_pendingCrops.insert(id, index);
    m_cropRequested.insert(index, id);
}

void LiquidView::paintEvent(QPaintEvent *)
{
    QPainter painter(viewport());
    painter.fillRect(viewport()->rect(), palette().color(QPalette::Base));
    if (m_blocks.isEmpty()) {
        painter.setPen(Theme::TextMuted);
        painter.drawText(viewport()->rect(), Qt::AlignCenter,
                         m_placeholder.isEmpty() ? tr("No reflowable content.") : m_placeholder);
        return;
    }
    const qreal scroll = verticalScrollBar()->value();
    const qreal left = columnLeft();
    const qreal width = columnWidth();
    int selFirst = -1, selFirstOffset = 0, selLast = -1, selLastOffset = 0;
    const bool hasSel = orderedSelection(&selFirst, &selFirstOffset, &selLast, &selLastOffset);
    QColor selection = palette().color(QPalette::Highlight);
    selection.setAlpha(90);
    QHash<int, QVector<Mark>> highlights; // block index -> spans
    for (const Mark &mark : std::as_const(m_highlights)) {
        const int index = m_indexById.value(mark.blockId, -1);
        if (index >= 0) highlights[index].append(mark);
    }

    for (int i = indexAtY(scroll); i < m_blocks.size(); ++i) {
        const qreal top = textTop(i) - scroll;
        if (top > viewport()->height()) break;
        if (top + m_heights.at(i) < 0) continue;
        const SourceBlock &block = m_blocks.at(i);
        if (isVisual(i)) {
            const QRectF area = visualArea(i, top);
            // Pages are white: crops keep their page colour on any theme.
            painter.setPen(Qt::NoPen);
            painter.setBrush(Qt::white);
            painter.drawRoundedRect(area.adjusted(-6, -6, 6, 6), 4, 4);
            auto crop = m_crops.constFind(i);
            if (crop != m_crops.cend()) {
                // Native pixels, never resampled: shrinking by even 0.3% with
                // nearest-neighbour drops whole pixel rows from the glyphs.
                const QImage &image = crop.value();
                const qreal dpr = image.devicePixelRatio();
                QRectF native(QPointF(0, 0), QSizeF(image.width() / dpr, image.height() / dpr));
                native.moveTopLeft(QPointF(qRound(area.center().x() - native.width() / 2), qRound(area.top())));
                painter.drawImage(native.topLeft(), image);
            } else {
                const_cast<LiquidView *>(this)->requestCrop(i);
            }
            if (i == m_cropBlock && hasCropSelection()) {
                // One rectangle per run of characters on a line, so the
                // translucent fill never doubles up where boxes overlap.
                const CropChars &chars = m_cropChars.value(i);
                const int from = qMin(m_cropAnchor, m_cropFocus);
                const int to = qMin(qMax(m_cropAnchor, m_cropFocus), int(chars.boxes.size()));
                const qreal scale = cropScale(i);
                const QPointF origin = area.topLeft() - block.box.topLeft() * scale;
                painter.setPen(Qt::NoPen);
                painter.setBrush(selection);
                QRectF run;
                for (int k = from; k < to; ++k) {
                    const QRectF b = chars.boxes.at(k);
                    if (!run.isNull() && b.top() < run.bottom() && b.bottom() > run.top()
                        && b.left() >= run.left() - 1) {
                        run = run.united(b);
                        continue;
                    }
                    if (!run.isNull()) {
                        painter.drawRect(QRectF(origin + run.topLeft() * scale, run.size() * scale));
                    }
                    run = b;
                }
                if (!run.isNull()) {
                    painter.drawRect(QRectF(origin + run.topLeft() * scale, run.size() * scale));
                }
            }
            if (i == m_hoverCrop && m_pdf) {
                // Expand button: opens the crop at a readable size.
                const QRectF button = expandButton(i, top);
                painter.setPen(Qt::NoPen);
                painter.setBrush(QColor(0, 0, 0, 150));
                painter.drawRoundedRect(button, 4, 4);
                painter.setPen(QPen(Qt::white, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                const QPointF c = button.center();
                const qreal a = 5, h = 3;
                painter.drawLine(c + QPointF(1.5, -1.5), c + QPointF(a, -a));
                painter.drawPolyline(QPolygonF{c + QPointF(a - h, -a), c + QPointF(a, -a), c + QPointF(a, -a + h)});
                painter.drawLine(c + QPointF(-1.5, 1.5), c + QPointF(-a, a));
                painter.drawPolyline(QPolygonF{c + QPointF(-a + h, a), c + QPointF(-a, a), c + QPointF(-a, a - h)});
            }
            auto hit = highlights.constFind(i);
            if (hit != highlights.cend() && !hit.value().isEmpty()) {
                QColor outline = hit.value().constLast().color;
                outline.setAlpha(220);
                painter.setPen(QPen(outline, 2));
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(area.adjusted(-2, -2, 2, 2), 4, 4);
            }
            continue;
        }
        QTextLayout *l = layout(i);
        if (block.kind == QLatin1String("code")) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(Theme::Raised);
            painter.drawRoundedRect(QRectF(left - 8, top - 4, width + 16, m_heights.at(i) + 8), 4, 4);
        }
        auto marks = m_marks.constFind(i);
        if (marks != m_marks.cend()) {
            for (const Mark &mark : marks.value()) {
                drawSpan(&painter, i, l, left, top, mark.start, mark.end, mark.color);
            }
        }
        auto hit = highlights.constFind(i);
        if (hit != highlights.cend()) {
            for (const Mark &mark : hit.value()) {
                drawSpan(&painter, i, l, left, top, mark.start, mark.end, mark.color);
            }
        }
        if (hasSel && i >= selFirst && i <= selLast) {
            const int start = i == selFirst ? selFirstOffset : 0;
            const int end = i == selLast ? selLastOffset : int(block.text.size());
            drawSpan(&painter, i, l, left, top, start, end, selection);
        }
        const QString &kind = block.kind;
        painter.setPen(kind == QLatin1String("note") || kind == QLatin1String("margin")
                               || kind == QLatin1String("caption")
                           ? Theme::TextDim
                           : Theme::Text);
        l->draw(&painter, QPointF(left, top));
    }
}

void LiquidView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) {
        QAbstractScrollArea::mousePressEvent(event);
        return;
    }
    setFocus(Qt::MouseFocusReason);
    int block = -1, offset = 0;
    if (!positionAt(event->position(), &block, &offset)) return;
    // A click outside a transient search-hit highlight clears it, figures
    // included: the search result is text, not the crop.
    if (hasTransientHighlight()) {
        bool inside = false;
        for (const Mark &mark : std::as_const(m_highlights)) {
            if (m_indexById.value(mark.blockId, -1) == block
                && offset >= mark.start && offset <= mark.end) {
                inside = true;
                break;
            }
        }
        if (!inside) {
            clearAnchorHighlight();
            emit transientCleared();
        }
    }
    // Crops: drag on text selects it; the expand button, or a click off
    // the text, opens the figure at a readable size.
    m_pressCrop = -1;
    if (isVisual(block)) {
        const qreal top = textTop(block) - verticalScrollBar()->value();
        if (visualArea(block, top).contains(event->position())) {
            if (m_pdf && expandButton(block, top).contains(event->position())) {
                new FigureLightbox(window(), m_pdf, m_blocks.at(block).page, m_blocks.at(block).box);
                event->accept();
                return;
            }
            m_selecting = false;
            m_wordMode = false;
            const int k = cropCharAt(block, event->position(), false);
            if (k >= 0) {
                const CropChars &chars = m_cropChars.value(block);
                const QRectF b = chars.boxes.at(k);
                const qreal pageX = b.left() + (event->position().x()
                    - cropViewPoint(block, b.topLeft()).x()) / cropScale(block);
                const int boundary = pageX > b.center().x() ? k + 1 : k;
                if (event->modifiers() & Qt::ShiftModifier && m_cropBlock == block) {
                    setCropSelection(block, m_cropAnchor, boundary);
                } else {
                    setCropSelection(block, boundary, boundary);
                }
                m_cropSelecting = true;
                m_cropWordMode = false;
            } else {
                if (hasSelection()) {
                    clearSelection();
                    emit selectionChanged();
                }
                m_pressCrop = block;
                m_pressAt = event->position();
            }
            event->accept();
            return;
        }
    }
    clearCropSelection();
    // Triple click: the whole paragraph.
    if (QDateTime::currentMSecsSinceEpoch() - m_lastDoubleClick
        < QApplication::doubleClickInterval() && !isVisual(block)) {
        setSelection(block, 0, block, int(m_blocks.at(block).text.size()));
        m_lastDoubleClick = 0;
        event->accept();
        return;
    }
    m_wordMode = false;
    if (event->modifiers() & Qt::ShiftModifier && m_selAnchorBlock >= 0) {
        setSelection(m_selAnchorBlock, m_selAnchorOffset, block, offset);
    } else {
        setSelection(block, offset, block, offset);
    }
    m_selecting = true;
    event->accept();
}

void LiquidView::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) {
        QAbstractScrollArea::mouseDoubleClickEvent(event);
        return;
    }
    int block = -1, offset = 0;
    if (!positionAt(event->position(), &block, &offset)) return;
    if (isVisual(block)) {
        const int k = cropCharAt(block, event->position(), false);
        if (k < 0) return;
        const CropChars &chars = m_cropChars.value(block);
        int start = k;
        int end = k + 1;
        if (cropWordChar(chars, k)) {
            while (start > 0 && chars.sep.at(start) == 0 && cropWordChar(chars, start - 1)) --start;
            while (end < chars.chars.size() && chars.sep.at(end) == 0 && cropWordChar(chars, end)) ++end;
        }
        m_pressCrop = -1;
        setCropSelection(block, start, end);
        m_cropSelecting = true;
        m_cropWordMode = true;
        m_cropWordStart = start;
        m_cropWordEnd = end;
        event->accept();
        return;
    }
    const QString &text = m_blocks.at(block).text;
    int start = qBound(0, offset, int(text.size()));
    int end = start;
    while (start > 0 && wordChar(text.at(start - 1))) --start;
    while (end < text.size() && wordChar(text.at(end))) ++end;
    m_lastDoubleClick = QDateTime::currentMSecsSinceEpoch();
    setSelection(block, start, block, end);
    // Keep the button held and drag: the selection grows word by word.
    m_selecting = true;
    m_wordMode = true;
    m_wordBlock = block;
    m_wordStart = start;
    m_wordEnd = end;
    event->accept();
}

void LiquidView::mouseMoveEvent(QMouseEvent *event)
{
    if (m_cropSelecting) {
        const auto it = m_cropChars.constFind(m_cropBlock);
        int k = cropCharAt(m_cropBlock, event->position(), true);
        if (k >= 0 && it != m_cropChars.cend()) {
            const CropChars &chars = it.value();
            const QRectF b = chars.boxes.at(k);
            const qreal pageX = b.left() + (event->position().x()
                - cropViewPoint(m_cropBlock, b.topLeft()).x()) / cropScale(m_cropBlock);
            int focus = pageX > b.center().x() ? k + 1 : k;
            int anchor = m_cropAnchor;
            if (m_cropWordMode) {
                // Whole words, keeping the double-clicked word selected: the
                // word under the pointer (k) joins in full.
                const int n = int(chars.chars.size());
                auto wordStartOf = [&](int c) {
                    while (c > 0 && chars.sep.at(c) == 0 && cropWordChar(chars, c - 1)
                           && cropWordChar(chars, c)) --c;
                    return c;
                };
                auto wordEndOf = [&](int c) {
                    if (!cropWordChar(chars, c)) return c + 1;
                    ++c;
                    while (c < n && chars.sep.at(c) == 0 && cropWordChar(chars, c)) ++c;
                    return c;
                };
                if (k >= m_cropWordStart) {
                    anchor = m_cropWordStart;
                    focus = k >= m_cropWordEnd ? wordEndOf(k) : m_cropWordEnd;
                } else {
                    anchor = m_cropWordEnd;
                    focus = wordStartOf(k);
                }
            }
            setCropSelection(m_cropBlock, anchor, focus);
        }
        event->accept();
        return;
    }
    if (m_pressCrop >= 0 && (event->position() - m_pressAt).manhattanLength() > 4) {
        m_pressCrop = -1; // a drag, not a click
    }
    if (!m_selecting) {
        // Hover: which crop (if any) shows its expand button. A binary
        // search over block tops; repaint only when it changes.
        int hover = -1;
        if (!m_blocks.isEmpty() && !(event->buttons() & Qt::LeftButton)) {
            const int i = indexAtY(event->position().y() + verticalScrollBar()->value());
            if (isVisual(i) && visualArea(i, textTop(i) - verticalScrollBar()->value())
                                   .contains(event->position())) {
                hover = i;
            }
        }
        if (hover != m_hoverCrop) {
            m_hoverCrop = hover;
            viewport()->update();
        }
        const bool onButton = hover >= 0 && m_pdf
            && expandButton(hover, textTop(hover) - verticalScrollBar()->value()).contains(event->position());
        const Qt::CursorShape shape = onButton ? Qt::PointingHandCursor : Qt::IBeamCursor;
        if (viewport()->cursor().shape() != shape) viewport()->setCursor(shape);
        QAbstractScrollArea::mouseMoveEvent(event);
        return;
    }
    if (event->position().y() < 0) {
        verticalScrollBar()->setValue(verticalScrollBar()->value() - 20);
    } else if (event->position().y() > viewport()->height()) {
        verticalScrollBar()->setValue(verticalScrollBar()->value() + 20);
    }
    int block = -1, offset = 0;
    if (!positionAt(event->position(), &block, &offset)) {
        event->accept();
        return;
    }
    if (m_wordMode && !isVisual(block)) {
        // Snap to whole words, keeping the double-clicked word selected.
        const QString &text = m_blocks.at(block).text;
        const bool forward = block > m_wordBlock || (block == m_wordBlock && offset >= m_wordStart);
        int anchor = forward ? m_wordStart : m_wordEnd;
        int focus = qBound(0, offset, int(text.size()));
        if (forward) {
            while (focus < text.size() && wordChar(text.at(focus))) ++focus;
            if (block == m_wordBlock) focus = qMax(focus, m_wordEnd);
        } else {
            while (focus > 0 && wordChar(text.at(focus - 1))) --focus;
        }
        if (block != m_selFocusBlock || focus != m_selFocusOffset || anchor != m_selAnchorOffset) {
            setSelection(m_wordBlock, anchor, block, focus);
        }
    } else if (block != m_selFocusBlock || offset != m_selFocusOffset) {
        setSelection(m_selAnchorBlock, m_selAnchorOffset, block, offset);
    }
    event->accept();
}

void LiquidView::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_cropSelecting) {
        m_cropSelecting = false;
        m_cropWordMode = false;
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_pressCrop >= 0) {
        const int block = m_pressCrop;
        m_pressCrop = -1;
        if (m_pdf && block < m_blocks.size()) {
            new FigureLightbox(window(), m_pdf, m_blocks.at(block).page, m_blocks.at(block).box);
        }
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_selecting) {
        m_selecting = false;
        m_wordMode = false;
        event->accept();
        return;
    }
    QAbstractScrollArea::mouseReleaseEvent(event);
}

void LiquidView::leaveEvent(QEvent *event)
{
    if (m_hoverCrop >= 0) {
        m_hoverCrop = -1;
        viewport()->update();
    }
    QAbstractScrollArea::leaveEvent(event);
}

void LiquidView::wheelEvent(QWheelEvent *event)
{
    if (event->modifiers() & Qt::ControlModifier) {
        const int steps = event->angleDelta().y() / 120;
        if (steps != 0) setZoom(m_zoom * std::pow(1.1, steps));
        event->accept();
        return;
    }
    QAbstractScrollArea::wheelEvent(event);
}

void LiquidView::keyPressEvent(QKeyEvent *event)
{
    if (event->modifiers() & Qt::ControlModifier) {
        if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal) {
            setZoom(m_zoom * 1.1);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Minus) {
            setZoom(m_zoom / 1.1);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_0) {
            setZoom(1.0);
            event->accept();
            return;
        }
    }
    if (event->matches(QKeySequence::Copy)) {
        if (hasSelection()) QApplication::clipboard()->setText(selectedText());
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::SelectAll)) {
        selectAll();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape && hasSelection()) {
        clearSelection();
        emit selectionChanged();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Home) {
        verticalScrollBar()->setValue(0);
    } else if (event->key() == Qt::Key_End) {
        verticalScrollBar()->setValue(verticalScrollBar()->maximum());
    } else if (event->key() == Qt::Key_PageUp) {
        verticalScrollBar()->triggerAction(QAbstractSlider::SliderPageStepSub);
    } else if (event->key() == Qt::Key_PageDown) {
        verticalScrollBar()->triggerAction(QAbstractSlider::SliderPageStepAdd);
    } else if (event->key() == Qt::Key_Up) {
        verticalScrollBar()->triggerAction(QAbstractSlider::SliderSingleStepSub);
    } else if (event->key() == Qt::Key_Down) {
        verticalScrollBar()->triggerAction(QAbstractSlider::SliderSingleStepAdd);
    } else if (event->key() == Qt::Key_Space) {
        verticalScrollBar()->triggerAction(event->modifiers() & Qt::ShiftModifier
                                               ? QAbstractSlider::SliderPageStepSub
                                               : QAbstractSlider::SliderPageStepAdd);
    } else {
        QAbstractScrollArea::keyPressEvent(event);
        return;
    }
    event->accept();
}

void LiquidView::selectAll()
{
    int first = -1;
    int last = -1;
    for (int i = 0; i < m_blocks.size(); ++i) {
        if (isVisual(i)) continue;
        if (first < 0) first = i;
        last = i;
    }
    if (first >= 0) {
        setSelection(first, 0, last, int(m_blocks.at(last).text.size()));
    }
}

void LiquidView::contextMenuEvent(QContextMenuEvent *event)
{
    QMenu menu(this);
    QAction *copy = menu.addAction(tr("Copy"));
    copy->setShortcut(QKeySequence::Copy);
    copy->setEnabled(hasSelection());
    QAction *all = menu.addAction(tr("Select all"));
    all->setShortcut(QKeySequence::SelectAll);
    all->setEnabled(!m_blocks.isEmpty());
    QAction *pin = menu.addAction(tr("Pin quote as anchor"));
    pin->setEnabled(!selectionSpans().isEmpty()); // crop text has no page offsets
    QAction *chosen = menu.exec(event->globalPos());
    if (chosen == copy && hasSelection()) {
        QApplication::clipboard()->setText(selectedText());
    } else if (chosen == all) {
        selectAll();
    } else if (chosen == pin && hasSelection()) {
        emit pinRequested();
    }
}
