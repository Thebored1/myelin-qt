#include "pdfselectionview.h"
#include "theme.h"
#include "pdfiumlib.h"
#include "sourceblock.h"

#include <QApplication>
#include <QFile>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QScreen>
#include <QScrollBar>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace {
bool wordChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_') || c == QChar(0x00AD)
        || c == QChar(0xFFFE) || c == QLatin1Char('\'') || c == QChar(0x2019);
}

QSizeF scaledPageSize(const QPdfView *view, int page)
{
    // Mirrors QPdfView's own layout (pages sized in points * logical DPI / 72,
    // then scaled by the zoom mode).
    QSizeF size = view->document()->pagePointSize(page);
    const QScreen *screen = view->screen() ? view->screen() : QGuiApplication::primaryScreen();
    const qreal dpi = screen ? screen->logicalDotsPerInch() / 72.0 : 1.0;
    size *= dpi;
    const QMargins margins = view->documentMargins();
    const QSize viewport = view->viewport()->size();
    switch (view->zoomMode()) {
    case QPdfView::ZoomMode::FitToWidth:
        if (size.width() > 0) {
            size *= qreal(viewport.width() - margins.left() - margins.right()) / size.width();
        }
        break;
    case QPdfView::ZoomMode::FitInView: {
        const QSizeF avail(viewport.width() - margins.left() - margins.right(),
                           viewport.height() - margins.top() - margins.bottom());
        size = size.scaled(avail, Qt::KeepAspectRatio);
        break;
    }
    case QPdfView::ZoomMode::Custom:
        size *= view->zoomFactor();
        break;
    }
    return QSizeF(size.toSize());
}
} // namespace

PdfSelectionView::PdfSelectionView(QWidget *parent)
    : QPdfView(parent)
{
    setMouseTracking(true);
    // QPdfView fills around pages with the Dark role; match the pane surface.
    QPalette pal = palette();
    pal.setColor(QPalette::Dark, Theme::SourceBg);
    pal.setColor(QPalette::Window, Theme::SourceBg);
    setPalette(pal);
    viewport()->setPalette(pal);
    viewport()->setCursor(Qt::IBeamCursor);
    setFocusPolicy(Qt::StrongFocus);
    connect(this, &QPdfView::documentChanged, this, [this] {
        clearSelection();
        clearHighlight();
        m_marks.clear();
        m_holdPage = -1;
    });
}

void PdfSelectionView::setSelectionCallback(SelectionCallback callback)
{
    m_callback = std::move(callback);
}

void PdfSelectionView::setPinCallback(std::function<void()> callback)
{
    m_pin = std::move(callback);
}

void PdfSelectionView::setTransientClearedCallback(std::function<void()> callback)
{
    m_transientCleared = std::move(callback);
}

void PdfSelectionView::setParagraphCallback(ParagraphCallback callback)
{
    m_paragraph = std::move(callback);
}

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

void PdfSelectionView::clearSelection()
{
    m_selectionPage = -1;
    m_selection.reset();
    viewport()->update();
}

void PdfSelectionView::setHighlight(int page, int start, int length, const QColor &color,
                                    bool transient)
{
    if (!document() || page < 0 || page >= document()->pageCount() || length <= 0) {
        clearHighlight();
        return;
    }
    // Through the span cache: highlighting and then selecting the same span
    // (search hits, Ctrl+F) parses the page once, not twice.
    const auto selection = selectionAt(page, start, length);
    if (!selection) {
        clearHighlight();
        return;
    }
    m_highlightPage = page;
    m_highlight = *selection;
    m_highlightColor = color;
    m_highlightTransient = transient;
    viewport()->update();
}

std::optional<QPdfSelection> PdfSelectionView::selectionAt(int page, int start, int length)
{
    if (!document() || page < 0 || page >= document()->pageCount() || length <= 0) {
        return std::nullopt;
    }
    const QString key = QStringLiteral("%1:%2:%3").arg(page).arg(start).arg(length);
    auto &spans = m_selectionCache[m_selectionCacheKey];
    auto it = spans.constFind(key);
    if (it != spans.constEnd()) {
        return it.value();
    }
    const QPdfSelection selection = document()->getSelectionAtIndex(page, start, length);
    spans.insert(key, selection);
    return selection;
}

void PdfSelectionView::setMarks(const QVector<Mark> &marks, const QString &documentKey)
{
    m_selectionCacheKey = documentKey;
    if (!m_selectionCache.contains(documentKey)) {
        // Keep geometry for the handful of documents a session cycles
        // through; opening an unrelated note must not evict the others.
        if (m_selectionCache.size() >= 16) {
            m_selectionCache.clear();
        }
        m_selectionCache.insert(documentKey, {});
    }
    m_marks.clear();
    if (document()) {
        // Only offsets here. Geometry is fetched in paintEvent for the marks
        // on visible pages, so pinning a whole-document quote stays instant.
        for (const Mark &mark : marks) {
            if (mark.page >= 0 && mark.page < document()->pageCount() && mark.length > 0) {
                m_marks.append({mark.page, mark.start, mark.length, mark.color,
                                std::nullopt, false});
            }
        }
    }
    viewport()->update();
}

void PdfSelectionView::clearHighlight()
{
    m_highlightPage = -1;
    m_highlight.reset();
    m_highlightTransient = false;
    viewport()->update();
}

void PdfSelectionView::selectSpan(int page, int start, int length)
{
    const auto selection = selectionAt(page, start, length);
    if (!selection) {
        return;
    }
    m_selectionPage = page;
    m_selection = *selection;
    m_dragging = false;
    viewport()->update();
    notify();
}

void PdfSelectionView::paintSelection(QPainter &painter, int page,
                                      const QPdfSelection &selection,
                                      const QColor &color) const
{
    const QRectF rect = pageRect(page);
    const QSizeF points = document()->pagePointSize(page);
    if (rect.isEmpty() || points.isEmpty()) {
        return;
    }
    QTransform transform;
    transform.translate(rect.left(), rect.top());
    transform.scale(rect.width() / points.width(), rect.height() / points.height());

    // QPdfSelection returns one tight box per glyph. Drawing each box on its
    // own leaves white seams between letters and words, and darker seams
    // where boxes overlap under Multiply. Merge each text line into a single
    // band first, like the export's quote rectangles.
    QVector<QRectF> glyphs;
    glyphs.reserve(selection.bounds().size());
    for (const QPolygonF &polygon : selection.bounds()) {
        const QRectF box = polygon.boundingRect();
        if (!box.isEmpty()) glyphs.append(box);
    }
    if (glyphs.isEmpty()) {
        return;
    }
    std::sort(glyphs.begin(), glyphs.end(), [](const QRectF &a, const QRectF &b) {
        const qreal ay = a.center().y();
        const qreal by = b.center().y();
        if (!qFuzzyCompare(ay, by)) return ay < by;
        return a.left() < b.left();
    });

    struct Line
    {
        QVector<QRectF> glyphs;
        QRectF bounds;
    };
    QVector<Line> lines;
    for (const QRectF &glyph : std::as_const(glyphs)) {
        Line *same = nullptr;
        for (Line &line : lines) {
            const qreal overlap = std::min(line.bounds.bottom(), glyph.bottom())
                - std::max(line.bounds.top(), glyph.top());
            const qreal height = qMax(line.bounds.height(), glyph.height());
            if (overlap > 0.3 * qMin(line.bounds.height(), glyph.height())
                && qAbs(line.bounds.center().y() - glyph.center().y()) < 0.7 * height) {
                same = &line;
                break;
            }
        }
        if (!same) {
            lines.append({{glyph}, glyph});
            continue;
        }
        same->glyphs.append(glyph);
        same->bounds = same->bounds.united(glyph);
    }

    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    QVector<QRectF> bands;
    for (Line &line : lines) {
        std::sort(line.glyphs.begin(), line.glyphs.end(),
                  [](const QRectF &a, const QRectF &b) { return a.left() < b.left(); });
        // One band per text line. Word spaces close up; a wide gap (a table
        // column or a second PDF column) starts a new band.
        const qreal maxGap = qMax<qreal>(12, 2.0 * line.bounds.height());
        QRectF band;
        bool haveBand = false;
        for (const QRectF &glyph : std::as_const(line.glyphs)) {
            if (!haveBand) {
                band = glyph;
                haveBand = true;
            } else if (glyph.left() - band.right() <= maxGap) {
                band = band.united(glyph);
            } else {
                bands.append(band);
                band = glyph;
            }
        }
        if (haveBand) bands.append(band);
    }

    for (QRectF band : std::as_const(bands)) {
        band = transform.mapRect(band.adjusted(-1, -1, 1, 1));
        painter.drawRoundedRect(band, 2, 2);
    }
}

void PdfSelectionView::paintEvent(QPaintEvent *event)
{
    QPdfView::paintEvent(event);
    if (!document()) {
        return;
    }
    QPainter painter(viewport());
    painter.setCompositionMode(QPainter::CompositionMode_Multiply);
    const QRect visible = viewport()->rect();
    for (PlacedMark &mark : m_marks) {
        if (!pageRect(mark.page).intersects(visible)) {
            continue; // off-screen pages cost nothing
        }
        if (!mark.resolved) {
            mark.selection = selectionAt(mark.page, mark.start, mark.length);
            mark.resolved = true;
        }
        if (mark.selection && mark.selection->isValid()) {
            paintSelection(painter, mark.page, *mark.selection, mark.color);
        }
    }
    if (m_highlightPage >= 0 && m_highlight && m_highlight->isValid()) {
        paintSelection(painter, m_highlightPage, *m_highlight, m_highlightColor);
    }
    if (hasSelection()) {
        QColor color = palette().color(QPalette::Highlight);
        color.setAlpha(110);
        paintSelection(painter, m_selectionPage, *m_selection, color);
    }
}

void PdfSelectionView::updateSelection(QPointF to)
{
    if (m_selectionPage < 0) {
        return;
    }
    const QPointF start = toPagePoint(m_press, m_selectionPage);
    const QPointF end = toPagePoint(to, m_selectionPage);
    m_selection = document()->getSelection(m_selectionPage, start, end);
    viewport()->update();
}

PdfSelectionView::~PdfSelectionView()
{
    setSourcePath(QString());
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

void PdfSelectionView::selectSpanAtIndex(int page, int start, int end)
{
    if (!document() || page < 0 || page >= document()->pageCount()) {
        return;
    }
    const int size = int(document()->getAllText(page).text().size());
    start = qBound(0, start, size);
    end = qBound(start, end, size);
    if (end <= start) {
        return;
    }
    m_selectionPage = page;
    m_selection = document()->getSelectionAtIndex(page, start, end - start);
    m_dragging = false;
    viewport()->update();
    if (hasSelection()) {
        notify();
    }
}

void PdfSelectionView::zoomBy(qreal factor)
{
    // FitToWidth/FitInView keep zoomFactor at 1.0 while the page is scaled
    // to the viewport. Convert the current on-screen scale to a Custom
    // factor first, so the first Ctrl+= step grows from what is visible.
    qreal base = zoomFactor();
    if (zoomMode() != QPdfView::ZoomMode::Custom) {
        QPdfDocument *doc = document();
        const int page = pageNavigator() ? pageNavigator()->currentPage() : 0;
        const QScreen *scr = screen() ? screen() : QGuiApplication::primaryScreen();
        const qreal dpi = scr ? scr->logicalDotsPerInch() / 72.0 : 1.0;
        if (doc && page >= 0 && page < doc->pageCount() && dpi > 0) {
            const QRectF rect = pageRect(page);
            const QSizeF points = doc->pagePointSize(page);
            if (!rect.isEmpty() && !points.isEmpty()) {
                base = rect.width() / (points.width() * dpi);
            }
        }
    }
    setZoomMode(QPdfView::ZoomMode::Custom);
    setZoomFactor(qBound<qreal>(0.1, base * factor, 10.0));
}

void PdfSelectionView::selectAllOnPage()
{
    if (!document()) {
        return;
    }
    int page = pageAt(viewport()->rect().center());
    if (page < 0 && pageNavigator()) {
        page = pageNavigator()->currentPage();
    }
    if (page < 0 || page >= document()->pageCount()) {
        return;
    }
    const QString text = document()->getAllText(page).text();
    if (!text.isEmpty()) {
        selectSpanAtIndex(page, 0, int(text.size()));
    }
}

bool PdfSelectionView::pressInsideCurrentSpan(QPointF viewPoint) const
{
    if (!document() || m_selectionPage < 0) {
        return false;
    }
    if (pageAt(viewPoint) != m_selectionPage) {
        return false;
    }
    const QPointF point = toPagePoint(viewPoint, m_selectionPage);
    auto inside = [&point](const QPdfSelection &selection) {
        if (!selection.isValid()) {
            return false;
        }
        for (const QPolygonF &polygon : selection.bounds()) {
            if (polygon.boundingRect().adjusted(-3, -3, 3, 3).contains(point)) {
                return true;
            }
        }
        return false;
    };
    if (m_selection && inside(*m_selection)) {
        return true;
    }
    return m_highlight && m_highlightPage == m_selectionPage && inside(*m_highlight);
}

void PdfSelectionView::mousePressEvent(QMouseEvent *event)
{
    const bool insideSpan = pressInsideCurrentSpan(event->position());
    m_pressedInsideSpan = insideSpan;
    if (!insideSpan) {
        // A transient paragraph highlight is a search result, not a mark:
        // clicking anywhere else in the page removes it. The double-click
        // selection that precedes a triple-click stays until the triple is
        // handled below.
        const bool wasTransient = m_highlightTransient;
        if (wasTransient) {
            clearHighlight();
        }
        if (wasTransient && m_transientCleared) {
            m_transientCleared();
        }
    }
    if (event->button() != Qt::LeftButton || !document()) {
        QPdfView::mousePressEvent(event);
        return;
    }
    m_wordDrag = false;
    setFocus(Qt::MouseFocusReason);

    const int page = pageAt(event->position());
    // Third click of a triple: the block/paragraph under the pointer. The
    // exact block makes this agree with LiquidView's triple-click.
    if (page >= 0
        && QDateTime::currentMSecsSinceEpoch() - m_lastDoubleClick
               < QApplication::doubleClickInterval()) {
        const int hitIndex = indexAt(page, event->position());
        if (hitIndex >= 0) {
            const QString text = document()->getAllText(page).text();
            int start = -1;
            int end = -1;
            const bool haveBlock = m_paragraph && m_paragraph(page, hitIndex, &start, &end);
            if (!haveBlock) {
                // Line fallback while blocks are still being extracted.
                start = text.lastIndexOf(QLatin1Char('\n'), hitIndex);
                start = start < 0 ? 0 : start + 1;
                end = text.indexOf(QLatin1Char('\n'), hitIndex);
                if (end < 0) end = int(text.size());
            }
            if (end > start) {
                m_dragging = false;
                m_lastDoubleClick = 0;
                selectSpanAtIndex(page, start, end);
                event->accept();
                return;
            }
        }
        m_lastDoubleClick = 0;
    }

    // Shift-click extends the current page selection to the clicked point.
    if ((event->modifiers() & Qt::ShiftModifier) && hasSelection()
        && page >= 0 && page == m_selectionPage) {
        const int anchor = m_selection->startIndex();
        const int other = indexAt(page, event->position());
        if (other >= 0) {
            m_dragging = false;
            selectSpanAtIndex(page, qMin(anchor, other), qMax(anchor, other));
            event->accept();
            return;
        }
    }

    if (!insideSpan && m_selection) {
        clearSelection();
    }
    m_press = event->position();
    m_selectionPage = page;
    if (!insideSpan) {
        m_selection.reset();
    }
    m_dragging = m_selectionPage >= 0;
    viewport()->update();
}

void PdfSelectionView::mouseMoveEvent(QMouseEvent *event)
{
    if (m_wordDrag && (event->buttons() & Qt::LeftButton)) {
        m_queuedPoint = event->position();
        if (!m_selectionQueued) {
            m_selectionQueued = true;
            QMetaObject::invokeMethod(this, [this] {
                m_selectionQueued = false;
                if (m_wordDrag) {
                    updateWordSelection(m_queuedPoint);
                }
            }, Qt::QueuedConnection);
        }
        return;
    }
    if (m_dragging) {
        m_queuedPoint = event->position();
        if (!m_selectionQueued) {
            m_selectionQueued = true;
            QMetaObject::invokeMethod(this, [this] {
                m_selectionQueued = false;
                if (m_dragging) {
                    updateSelection(m_queuedPoint);
                }
            }, Qt::QueuedConnection);
        }
        return;
    }
    QPdfView::mouseMoveEvent(event);
}

void PdfSelectionView::updateWordSelection(QPointF to)
{
    if (m_selectionPage < 0 || pageAt(to) != m_selectionPage) {
        return; // word drags stay on the page they started on
    }
    const int at = indexAt(m_selectionPage, to);
    const int size = int(m_wordText.size());
    if (at < 0 || at >= size) {
        return; // between words or off the text: keep the last range
    }
    int start = m_wordStart;
    int end = m_wordEnd;
    if (at >= m_wordStart) {
        end = at + 1;
        while (end < size && wordChar(m_wordText.at(end))) ++end;
        end = qMax(end, m_wordEnd);
    } else {
        start = at;
        while (start > 0 && wordChar(m_wordText.at(start - 1))) --start;
    }
    if (start == m_wordSelStart && end == m_wordSelEnd) {
        return; // same words: no geometry lookup
    }
    m_wordSelStart = start;
    m_wordSelEnd = end;
    m_selection = document()->getSelectionAtIndex(m_selectionPage, start, end - start);
    viewport()->update();
}

void PdfSelectionView::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_wordDrag) {
        m_wordDrag = false;
        if (hasSelection()) {
            notify();
        }
        return;
    }
    if (event->button() != Qt::LeftButton || !m_dragging) {
        QPdfView::mouseReleaseEvent(event);
        return;
    }
    m_dragging = false;
    if ((event->position() - m_press).manhattanLength() < 3) {
        if (!m_pressedInsideSpan) {
            clearSelection();
            if (m_highlightTransient) {
                clearHighlight();
            }
        }
        return;
    }
    updateSelection(event->position());
    if (hasSelection() && !m_selection->text().isEmpty()) {
        notify();
    }
}

void PdfSelectionView::mouseDoubleClickEvent(QMouseEvent *event)
{
    const int page = pageAt(event->position());
    if (page < 0 || !document()) {
        return;
    }
    // Expand the character under the pointer to a whitespace-delimited word.
    const QString text = document()->getAllText(page).text();
    const int at = indexAt(page, event->position());
    if (at < 0 || text.isEmpty()) {
        return;
    }
    int start = qBound(0, at, static_cast<int>(text.size()) - 1);
    int end = start;
    while (start > 0 && wordChar(text.at(start - 1))) {
        --start;
    }
    while (end < text.size() && wordChar(text.at(end))) {
        ++end;
    }
    if (end <= start) {
        return;
    }
    m_selectionPage = page;
    m_selection = document()->getSelectionAtIndex(page, start, end - start);
    m_dragging = false;
    m_lastDoubleClick = QDateTime::currentMSecsSinceEpoch();
    // Keep the button held and drag: the selection grows word by word.
    m_wordDrag = (event->buttons() & Qt::LeftButton) != 0;
    m_wordText = text;
    m_wordStart = m_wordSelStart = start;
    m_wordEnd = m_wordSelEnd = end;
    viewport()->update();
    notify();
}

void PdfSelectionView::notify()
{
    if (m_callback && hasSelection()) {
        m_callback(m_selection->text(), m_selection->startIndex(),
                   m_selection->endIndex(), m_selectionPage);
    }
}

void PdfSelectionView::copySelection() const
{
    if (hasSelection()) {
        QGuiApplication::clipboard()->setText(m_selection->text());
    }
}

void PdfSelectionView::wheelEvent(QWheelEvent *event)
{
    if (event->modifiers() & Qt::ControlModifier) {
        const int steps = event->angleDelta().y() / 120;
        if (steps != 0) {
            zoomBy(std::pow(1.1, steps));
            event->accept();
            return;
        }
    }
    QPdfView::wheelEvent(event);
}

void PdfSelectionView::keyPressEvent(QKeyEvent *event)
{
    if (event->matches(QKeySequence::Copy)) {
        copySelection();
        return;
    }
    if (event->matches(QKeySequence::SelectAll)) {
        selectAllOnPage();
        event->accept();
        return;
    }
    if (event->modifiers() & Qt::ControlModifier) {
        if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal) {
            zoomBy(1.1);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Minus) {
            zoomBy(1.0 / 1.1);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_0) {
            setZoomMode(QPdfView::ZoomMode::FitToWidth);
            event->accept();
            return;
        }
    }
    if (event->key() == Qt::Key_Escape && hasSelection()) {
        clearSelection();
        return;
    }
    // Same reading keys as LiquidView.
    QScrollBar *bar = verticalScrollBar();
    switch (event->key()) {
    case Qt::Key_Home:
        bar->setValue(0);
        event->accept();
        return;
    case Qt::Key_End:
        bar->setValue(bar->maximum());
        event->accept();
        return;
    case Qt::Key_PageUp:
        bar->triggerAction(QAbstractSlider::SliderPageStepSub);
        event->accept();
        return;
    case Qt::Key_PageDown:
        bar->triggerAction(QAbstractSlider::SliderPageStepAdd);
        event->accept();
        return;
    case Qt::Key_Space:
        bar->triggerAction(event->modifiers() & Qt::ShiftModifier
                               ? QAbstractSlider::SliderPageStepSub
                               : QAbstractSlider::SliderPageStepAdd);
        event->accept();
        return;
    case Qt::Key_Up:
        bar->triggerAction(QAbstractSlider::SliderSingleStepSub);
        event->accept();
        return;
    case Qt::Key_Down:
        bar->triggerAction(QAbstractSlider::SliderSingleStepAdd);
        event->accept();
        return;
    default:
        break;
    }
    QPdfView::keyPressEvent(event);
}

void PdfSelectionView::contextMenuEvent(QContextMenuEvent *event)
{
    QMenu menu(this);
    QAction *copy = menu.addAction(tr("Copy"));
    copy->setShortcut(QKeySequence::Copy);
    copy->setEnabled(hasSelection());
    QAction *all = menu.addAction(tr("Select all on page"));
    all->setShortcut(QKeySequence::SelectAll);
    all->setEnabled(document() != nullptr);
    QAction *pin = menu.addAction(tr("Pin quote as anchor"));
    pin->setEnabled(hasSelection() && m_pin);
    QAction *chosen = menu.exec(event->globalPos());
    if (chosen == copy) {
        copySelection();
    } else if (chosen == all) {
        selectAllOnPage();
    } else if (chosen == pin && m_pin) {
        m_pin();
    }
}
