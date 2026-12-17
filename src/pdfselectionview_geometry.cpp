#include "pdfselectionview.h"
#include "theme.h"
#include "pdfiumlib.h"
#include "sourceblock.h"

#include <QApplication>
#include <QFile>
#include <QClipboard>
#include <QInputDialog>
#include <QUuid>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLineF>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QScreen>
#include <QScrollBar>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

#include "pdfselectionview_p.h"

using namespace PdfSelectionDetail;

void PdfSelectionView::ensureLayout() const
{
    QPdfDocument *doc = document();
    const int pages = doc ? doc->pageCount() : 0;
    const int mode = int(zoomMode()) * 2 + int(pageMode());
    if (m_layoutDoc == doc && m_layoutPages == pages && m_layoutViewport == viewport()->size()
        && m_layoutZoom == zoomFactor() && m_layoutMode == mode) {
        return;
    }
    m_layoutDoc = doc;
    m_layoutPages = pages;
    m_layoutViewport = viewport()->size();
    m_layoutZoom = zoomFactor();
    m_layoutMode = mode;
    m_layout.clear();
    if (!doc) {
        return;
    }
    const QMargins margins = documentMargins();
    QVector<QSizeF> sizes;
    qreal totalWidth = 0;
    for (int i = 0; i < pages; ++i) {
        sizes.append(scaledPageSize(this, i));
        totalWidth = qMax(totalWidth, sizes.last().width());
    }
    totalWidth += margins.left() + margins.right();
    const qreal centre = totalWidth < viewport()->width() ? (viewport()->width() - totalWidth) / 2 : 0;
    qreal y = margins.top();
    for (int i = 0; i < pages; ++i) {
        const QSizeF size = sizes.at(i);
        m_layout.append(QRectF(QPointF((totalWidth - size.width()) / 2 + centre, y), size));
        if (pageMode() == QPdfView::PageMode::MultiPage) {
            y += size.height() + pageSpacing();
        }
    }
}

void PdfSelectionView::resizeEvent(QResizeEvent *event)
{
    // Fit-to-width rescales every page on a resize; QPdfView keeps the old
    // pixel offset, so the text under the reader drifts. Hold the page and
    // the fraction into it instead (from the layout that was on screen).
    const bool multi = pageMode() == QPdfView::PageMode::MultiPage;
    if (multi && m_holdPage < 0 && !m_layout.isEmpty()) {
        const qreal y = verticalScrollBar()->value();
        int page = 0;
        while (page + 1 < m_layout.size() && m_layout.at(page + 1).top() <= y) ++page;
        const QRectF rect = m_layout.at(page);
        m_holdPage = page;
        m_holdFraction = rect.height() > 0 ? (y - rect.top()) / rect.height() : 0;
    }
    m_holding = true;
    QPdfView::resizeEvent(event);
    if (multi && m_holdPage >= 0) {
        ensureLayout(); // the new size's page rects (cached until the next change)
        if (m_holdPage < m_layout.size()) {
            const QRectF rect = m_layout.at(m_holdPage);
            verticalScrollBar()->setValue(qRound(rect.top() + m_holdFraction * rect.height()));
        }
    }
    m_holding = false;
}

void PdfSelectionView::scrollContentsBy(int dx, int dy)
{
    if (!m_holding) m_holdPage = -1; // the reader scrolled (or jumped)
    QPdfView::scrollContentsBy(dx, dy);
}

QRectF PdfSelectionView::pageRect(int page) const
{
    ensureLayout();
    if (page < 0 || page >= m_layout.size()) {
        return {};
    }
    return m_layout.at(page).translated(-horizontalScrollBar()->value(),
                                        -verticalScrollBar()->value());
}

int PdfSelectionView::pageAt(QPointF viewPoint) const
{
    QPdfDocument *doc = document();
    if (!doc) {
        return -1;
    }
    const int count = doc->pageCount();
    if (pageMode() == QPdfView::PageMode::SinglePage) {
        const int page = pageNavigator() ? pageNavigator()->currentPage() : 0;
        return pageRect(page).contains(viewPoint) ? page : -1;
    }
    for (int page = 0; page < count; ++page) {
        const QRectF rect = pageRect(page);
        if (viewPoint.y() < rect.top()) {
            return -1; // in the gap above this page
        }
        if (rect.contains(viewPoint)) {
            return page;
        }
    }
    return -1;
}

QPointF PdfSelectionView::toPagePoint(QPointF viewPoint, int page) const
{
    const QRectF rect = pageRect(page);
    const QSizeF points = document()->pagePointSize(page);
    if (rect.isEmpty() || points.isEmpty()) {
        return {};
    }
    const qreal sx = points.width() / rect.width();
    const qreal sy = points.height() / rect.height();
    QPointF p((viewPoint.x() - rect.left()) * sx, (viewPoint.y() - rect.top()) * sy);
    p.setX(qBound<qreal>(0, p.x(), points.width()));
    p.setY(qBound<qreal>(0, p.y(), points.height()));
    return p;
}


void PdfSelectionView::setSourcePath(const QString &path)
{
    if (path == m_sourcePath) {
        return;
    }
    m_sourcePath = path;
    m_pageChars.clear();
    if (m_pdfiumDoc) {
        if (const Pdfium::Api *pdf = Pdfium::api()) {
            QMutexLocker lock(&Pdfium::mutex());
            pdf->CloseDocument(static_cast<FPDF_DOCUMENT>(m_pdfiumDoc));
        }
        m_pdfiumDoc = nullptr;
    }
}

const PdfSelectionView::PageChars *PdfSelectionView::pageChars(int page) const
{
    const auto cached = m_pageChars.constFind(page);
    if (cached != m_pageChars.cend()) {
        return cached->boxes.isEmpty() ? nullptr : &cached.value();
    }
    PageChars &chars = m_pageChars[page]; // empty = "pdfium cannot help here"
    const Pdfium::Api *pdf = Pdfium::api();
    if (!pdf || m_sourcePath.isEmpty() || !document()) {
        return nullptr;
    }
    const QString qtText = document()->getAllText(page).text();
    chars.text = qtText;
    QMutexLocker lock(&Pdfium::mutex());
    if (!m_pdfiumDoc) {
        m_pdfiumDoc = pdf->LoadDocument(QFile::encodeName(m_sourcePath).constData(), nullptr);
        if (!m_pdfiumDoc) return nullptr;
    }
    FPDF_PAGE pdfPage = pdf->LoadPage(static_cast<FPDF_DOCUMENT>(m_pdfiumDoc), page);
    if (!pdfPage) return nullptr;
    const double height = pdf->GetPageHeightF(pdfPage);
    FPDF_TEXTPAGE textPage = pdf->TextLoadPage(pdfPage);
    const int count = textPage ? pdf->TextCountChars(textPage) : 0;
    QString mine;
    if (count > 0) {
        QVector<unsigned short> buffer(count + 1, 0);
        const int written = pdf->TextGetText(textPage, 0, count, buffer.data());
        mine = QString::fromUtf16(reinterpret_cast<const char16_t *>(buffer.constData()),
                                  qBound(0, written - 1, count));
    }
    const QVector<int> map = alignPdfText(mine, qtText);
    if (!map.isEmpty()) {
        chars.boxes.reserve(count);
        chars.index.reserve(count);
        for (int i = 0; i < count && i < mine.size(); ++i) {
            if (mine.at(i).isSpace() || pdf->TextIsGenerated(textPage, i) == 1) continue;
            FS_RECTF r {};
            if (!pdf->TextGetLooseCharBox(textPage, i, &r)) continue;
            const QRectF box(r.left, height - r.top, r.right - r.left, r.top - r.bottom);
            if (box.width() <= 0 || box.height() <= 0) continue;
            chars.boxes.append(box);
            chars.index.append(map.at(i));
        }
    }
    if (textPage) pdf->TextClosePage(textPage);
    pdf->ClosePage(pdfPage);
    return chars.boxes.isEmpty() ? nullptr : &chars;
}

int PdfSelectionView::charAt(int page, QPointF point) const
{
    const PageChars *chars = pageChars(page);
    if (!chars) {
        // No pdfium geometry: QtPdf's hit-test (strict, but correct).
        const QPdfSelection hit = document()->getSelection(page, point, point + QPointF(1, 1));
        return hit.isValid() ? hit.startIndex() : -1;
    }
    // The box under the point, else the nearest box on the same line within
    // a few points (gaps between letters and words still hit).
    int best = -1;
    qreal bestDistance = 6;
    for (int i = 0; i < chars->boxes.size(); ++i) {
        const QRectF &box = chars->boxes.at(i);
        if (point.y() < box.top() - 1 || point.y() > box.bottom() + 1) continue;
        if (point.x() >= box.left() && point.x() <= box.right()) return chars->index.at(i);
        const qreal distance = point.x() < box.left() ? box.left() - point.x() : point.x() - box.right();
        if (distance < bestDistance) {
            bestDistance = distance;
            best = i;
        }
    }
    return best < 0 ? -1 : chars->index.at(best);
}

int PdfSelectionView::indexAt(int page, QPointF viewPoint) const
{
    if (!document() || page < 0 || page >= document()->pageCount()) {
        return -1;
    }
    return charAt(page, toPagePoint(viewPoint, page));
}

