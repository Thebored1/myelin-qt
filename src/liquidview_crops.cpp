#include "liquidview.h"

#include "ocr.h"
#include "pdfiumlib.h"
#include "theme.h"

#include <QApplication>
#include <QPointer>
#include <QThreadPool>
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

const LiquidView::CropChars *LiquidView::cropChars(int index) const
{
    const auto cached = m_cropChars.constFind(index);
    if (cached != m_cropChars.cend()) return cached->boxes.isEmpty() ? nullptr : &cached.value();
    CropChars &out = m_cropChars[index]; // empty = no text here
    if (index < 0 || index >= m_blocks.size()) return nullptr;
    // Scanned formulas with readings: LaTeX plus the words around it.
    if (formulaCropChars(index, out)) return &out;
    const Pdfium::Api *pdf = Pdfium::api();
    if (!pdf || m_sourcePath.isEmpty()
        || !m_sourcePath.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
        return ocrCropChars(index, out) ? &out : nullptr;
    }
    const SourceBlock &block = m_blocks.at(index);
    QMutexLocker lock(&Pdfium::mutex());
    if (!m_pdfiumDoc || m_pdfiumDoc->closed) return nullptr;
    if (!m_pdfiumDoc->document) {
        m_pdfiumDoc->document = pdf->LoadDocument(QFile::encodeName(m_sourcePath).constData(), nullptr);
        if (!m_pdfiumDoc->document) return nullptr;
    }
    FPDF_PAGE page = pdf->LoadPage(static_cast<FPDF_DOCUMENT>(m_pdfiumDoc->document), block.page);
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
    lock.unlock();
    // A scanned page has no text layer: its OCR words are the crop's text.
    if (out.boxes.isEmpty()) ocrCropChars(index, out);
    return out.boxes.isEmpty() ? nullptr : &out;
}

bool LiquidView::ocrCropChars(int index, CropChars &out) const
{
    const SourceBlock &block = m_blocks.at(index);
    if (block.docSha256.size() != 32) return false;
    auto words = m_ocrWords.constFind(block.page);
    if (words == m_ocrWords.cend()) {
        // Once per page, on the first interaction with one of its crops.
        QVector<QPair<QRectF, QString>> list;
        OcrPage page;
        if (OcrCache::instance().page(block.docSha256, block.page, &page)) {
            list.reserve(page.words.size());
            for (const OcrWord &word : std::as_const(page.words)) list.append({word.box, word.text});
        }
        words = m_ocrWords.insert(block.page, list);
    }
    // Word boxes, read in OCR order (rows of a table, lines of a formula);
    // each character takes an equal share of its word.
    for (const auto &[box, text] : *words) {
        if (!block.box.contains(box.center()) || text.isEmpty()) continue;
        char sep = 0;
        if (!out.boxes.isEmpty()) {
            const QRectF &prev = out.boxes.constLast();
            sep = box.top() > prev.bottom() - 1 || box.right() < prev.left() ? '\n' : ' ';
        }
        const qreal step = box.width() / text.size();
        for (int k = 0; k < text.size(); ++k) {
            out.sep.append(k == 0 ? sep : 0);
            out.boxes.append(QRectF(box.left() + k * step, box.top(), step, box.height()));
            out.chars.append(QString(text.at(k)));
        }
    }
    if (!out.sep.isEmpty()) out.sep[0] = 0;
    return !out.boxes.isEmpty();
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


void LiquidView::requestCrop(int index)
{
    if (m_cropRequested.contains(index)) return;
    const SourceBlock &block = m_blocks.at(index);
    if (block.box.width() <= 0 || block.box.height() <= 0) return;
    if (!m_pdf && !m_image.isNull()) {
        // Standalone image: crop synchronously from the decoded pixels. The
        // block box is already in image pixels.
        const qreal dpr = devicePixelRatioF();
        const qreal targetW = qMax<qreal>(1, visualWidth(index) * dpr);
        const QRectF source = block.box.intersected(
            QRectF(QPointF(0, 0), QSizeF(m_image.width(), m_image.height())));
        if (source.width() <= 0 || source.height() <= 0) return;
        const qreal scale = targetW / source.width();
        QImage crop = m_image.copy(source.toAlignedRect());
        if (crop.isNull()) return;
        crop = crop.scaled(QSize(qMax(1, qRound(crop.width() * scale)),
                                 qMax(1, qRound(crop.height() * scale))),
                           Qt::KeepAspectRatio, Qt::SmoothTransformation);
        crop.setDevicePixelRatio(dpr);
        m_crops.insert(index, crop);
        m_cropRequested.insert(index, 1);
        viewport()->update();
        return;
    }
    if (!m_pdf || !m_pdfiumDoc || m_sourcePath.isEmpty()) return;
    const qreal dpr = devicePixelRatioF();
    const qreal scale = visualWidth(index) * dpr / block.box.width();
    const quint64 id = ++m_nextCropId;
    m_pendingCrops.insert(id, index);
    m_cropRequested.insert(index, id);
    // pdfium's offset render, off the GUI thread; one worker (pdfium is
    // serialised by its mutex anyway), latest blocks win through the id.
    static QThreadPool *pool = [] {
        auto *p = new QThreadPool;
        p->setMaxThreadCount(1);
        return p;
    }();
    const std::shared_ptr<PdfiumDoc> doc = m_pdfiumDoc;
    const QPointer<LiquidView> guard(const_cast<LiquidView *>(this));
    const int page = block.page;
    const QRectF box = block.box;
    pool->start([doc, guard, id, page, box, scale] {
        QImage image;
        {
            QMutexLocker lock(&Pdfium::mutex());
            const Pdfium::Api *pdf = Pdfium::api();
            if (!pdf || doc->closed) return;
            if (!doc->document) {
                doc->document = pdf->LoadDocument(QFile::encodeName(doc->path).constData(), nullptr);
            }
            if (!doc->document) return;
            image = Pdfium::renderRegion(static_cast<FPDF_DOCUMENT>(doc->document), page, box, scale);
        }
        QMetaObject::invokeMethod(qApp, [guard, id, image] {
            if (guard) guard->cropRendered(id, image);
        }, Qt::QueuedConnection);
    });
}

