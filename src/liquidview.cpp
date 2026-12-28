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

#include "liquidview_p.h"

using namespace LiquidDetail;

namespace LiquidDetail {
QString displayText(const QString &text, bool code, bool ocr)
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
            bool afterHyphen = i > 0 && (in[i - 1] == QChar(0xFFFE)
                || (in[i - 1] == QLatin1Char('\r') && i > 1 && in[i - 2] == QChar(0xFFFE)));
            // OCR keeps the printed hyphen of a word broken across lines
            // ("deal-\ning"): shown as a soft hyphen, the word reads whole.
            // Display only: the text, its offsets and the block ID keep it.
            if (ocr && !code && !afterHyphen && i > 1 && i + 1 < n
                && in[i - 1] == QLatin1Char('-') && in[i - 2].isLetter()
                && in[i + 1].isLower()) {
                d[i - 1] = QChar(0x00AD);
                afterHyphen = true;
            }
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

bool wordChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QChar(0x00AD)
        || c == QChar(0xFFFE) || c == QLatin1Char('\'') || c == QChar(0x2019);
}
} // namespace LiquidDetail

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
    m_pagesTimer = new QTimer(this);
    m_pagesTimer->setSingleShot(true);
    m_pagesTimer->setInterval(120);
    connect(m_pagesTimer, &QTimer::timeout, this, &LiquidView::emitVisiblePages);
    connect(Theme::Notifier::instance(), &Theme::Notifier::changed, this, [this] {
        m_mathImages.clear(); // drawn in the old text colour; sizes stay
        viewport()->update();
    });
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
    m_ocrWords.clear();
    clearCropSelection();
    if (m_pdfiumDoc) {
        // A render job may still hold the old handle: close it under the
        // mutex and mark it, so the job skips it.
        QMutexLocker lock(&Pdfium::mutex());
        if (m_pdfiumDoc->document) {
            if (const Pdfium::Api *pdf = Pdfium::api()) {
                pdf->CloseDocument(static_cast<FPDF_DOCUMENT>(m_pdfiumDoc->document));
            }
        }
        m_pdfiumDoc->document = nullptr;
        m_pdfiumDoc->closed = true;
    }
    m_pdfiumDoc = std::make_shared<PdfiumDoc>();
    m_pdfiumDoc->path = path;
    m_crops.clear();
    m_pendingCrops.clear();
    m_cropRequested.clear();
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
    m_ocrWords.clear();
    indexFormulaBlocks();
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
    m_lastPages.clear();
    schedulePagesUpdate();
}

void LiquidView::setPdfDocument(QPdfDocument *document)
{
    if (m_pdf == document) return;
    m_pdf = document;
    m_crops.clear();
    m_pendingCrops.clear();
    m_cropRequested.clear();
}

void LiquidView::cropRendered(quint64 id, const QImage &image)
{
    if (!m_pendingCrops.contains(id)) return; // stale: blocks, width or source changed
    const int index = m_pendingCrops.take(id);
    if (m_cropRequested.value(index) != id || image.isNull()) return;
    QImage crop = image;
    crop.setDevicePixelRatio(devicePixelRatioF());
    m_crops.insert(index, crop);
    viewport()->update();
}

void LiquidView::setImage(const QImage &image)
{
    m_image = image;
    m_crops.clear();
    m_pendingCrops.clear();
    m_cropRequested.clear();
    viewport()->update();
}

void LiquidView::setPlaceholder(const QString &text)
{
    m_placeholder = text;
    viewport()->update();
}


void LiquidView::resizeEvent(QResizeEvent *event)
{
    QAbstractScrollArea::resizeEvent(event);
    relayout();
    schedulePagesUpdate();
}

void LiquidView::scrollContentsBy(int, int)
{
    if (!m_adjusting) {
        m_hold = {}; // the reader scrolled: the next resize holds the new spot
        makeVisibleExact();
    }
    schedulePagesUpdate();
    viewport()->update();
}
