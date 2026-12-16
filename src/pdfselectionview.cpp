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
        m_annotations.clear();
        m_annotationsByPage.clear();
        m_undo.clear();
        m_redo.clear();
        m_selectedMark = -1;
        m_drawingMark = false;
        m_markDragging = false;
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

void PdfSelectionView::setTool(Tool tool)
{
    if (m_tool == tool) return;
    m_tool = tool;
    m_drawingMark = false;
    m_markDragging = false;
    m_draftMark = SourceMark();
    m_regionRect = QRectF();
    m_regionPage = -1;
    updateToolCursor();
    viewport()->update();
}

void PdfSelectionView::updateToolCursor()
{
    viewport()->setCursor(m_tool == Tool::Text ? Qt::IBeamCursor
                          : m_tool == Tool::Select ? Qt::ArrowCursor
                          : m_tool == Tool::Pan ? Qt::OpenHandCursor
                                               : Qt::CrossCursor);
}

void PdfSelectionView::setMarkColor(const QColor &color)
{
    if (!color.isValid()) return;
    m_markColor = color;
    if (m_selectedMark >= 0 && m_selectedMark < m_annotations.size()) {
        pushAnnotationHistory();
        m_annotations[m_selectedMark].color = color;
        m_annotations[m_selectedMark].modified = QDateTime::currentDateTime();
        commitAnnotations();
    }
}

void PdfSelectionView::setMarkWidth(qreal width)
{
    m_markWidth = qBound<qreal>(0.5, width, 24.0);
    if (m_selectedMark >= 0 && m_selectedMark < m_annotations.size()) {
        pushAnnotationHistory();
        m_annotations[m_selectedMark].width = m_markWidth;
        m_annotations[m_selectedMark].modified = QDateTime::currentDateTime();
        commitAnnotations();
    }
}

void PdfSelectionView::setDocumentSha(const QByteArray &sha)
{
    if (m_docSha == sha) return;
    m_docSha = sha;
    m_selectionCacheKey = QString::fromLatin1(sha.toHex());
    m_annotations.clear();
    m_annotationsByPage.clear();
    m_undo.clear();
    m_redo.clear();
    m_selectedMark = -1;
    viewport()->update();
}

void PdfSelectionView::setAnnotations(const QVector<SourceMark> &marks)
{
    m_annotations = marks;
    for (SourceMark &mark : m_annotations) {
        if (mark.docSha256.isEmpty()) mark.docSha256 = m_docSha;
    }
    m_undo.clear();
    m_redo.clear();
    m_selectedMark = -1;
    rebuildAnnotationIndex();
    viewport()->update();
}

void PdfSelectionView::addAnnotation(const SourceMark &mark)
{
    if (!mark.isValid()) return;
    pushAnnotationHistory();
    m_annotations.append(mark);
    m_selectedMark = int(m_annotations.size()) - 1;
    commitAnnotations();
}

void PdfSelectionView::setAnnotationsChangedCallback(std::function<void()> callback)
{
    m_annotationsChanged = std::move(callback);
}

void PdfSelectionView::setSelectionChangedCallback(std::function<void()> callback)
{
    m_selectionChanged = std::move(callback);
}

void PdfSelectionView::setRegionSelectedCallback(
    std::function<void(int, const QRectF &)> callback)
{
    m_regionSelected = std::move(callback);
}

void PdfSelectionView::setMarkupVisible(bool visible)
{
    m_markupVisible = visible;
    viewport()->update();
}

void PdfSelectionView::zoomToRect(int page, const QRectF &rect)
{
    if (!document() || page < 0 || page >= document()->pageCount()
        || rect.width() <= 1 || rect.height() <= 1) {
        return;
    }
    const QRectF pageBounds = pageRect(page);
    const QSizeF points = document()->pagePointSize(page);
    if (pageBounds.isEmpty() || points.isEmpty()) return;
    const qreal current = pageBounds.width() / points.width();
    const qreal desired = (viewport()->width() * 0.92) / rect.width();
    if (current > 0 && desired > 0) zoomBy(desired / current);
    if (QPdfPageNavigator *navigator = pageNavigator()) {
        navigator->jump(page, rect.topLeft());
    }
}

void PdfSelectionView::pushAnnotationHistory()
{
    m_undo.append(m_annotations);
    if (m_undo.size() > 100) m_undo.removeFirst();
    m_redo.clear();
}

void PdfSelectionView::commitAnnotations()
{
    rebuildAnnotationIndex();
    viewport()->update();
    if (m_annotationsChanged) m_annotationsChanged();
}

void PdfSelectionView::rebuildAnnotationIndex()
{
    m_annotationsByPage.clear();
    for (int i = 0; i < m_annotations.size(); ++i) {
        const int page = m_annotations.at(i).page;
        if (page >= 0) m_annotationsByPage[page].append(i);
    }
}

void PdfSelectionView::deleteSelectedMark()
{
    if (m_selectedMark < 0 || m_selectedMark >= m_annotations.size()) return;
    pushAnnotationHistory();
    m_annotations.removeAt(m_selectedMark);
    m_selectedMark = -1;
    m_activeHandle = -1;
    if (m_selectionChanged) m_selectionChanged();
    commitAnnotations();
}

void PdfSelectionView::setSelectedMarkColor(const QColor &color)
{
    if (m_selectedMark < 0 || m_selectedMark >= m_annotations.size()) return;
    if (!color.isValid()) return;
    pushAnnotationHistory();
    m_annotations[m_selectedMark].color = color;
    m_annotations[m_selectedMark].modified = QDateTime::currentDateTime();
    commitAnnotations();
}

void PdfSelectionView::setSelectedMarkWidth(qreal width)
{
    if (m_selectedMark < 0 || m_selectedMark >= m_annotations.size()) return;
    pushAnnotationHistory();
    m_annotations[m_selectedMark].width = qBound<qreal>(0.5, width, 24.0);
    m_annotations[m_selectedMark].modified = QDateTime::currentDateTime();
    commitAnnotations();
}

void PdfSelectionView::undo()
{
    if (m_undo.isEmpty()) return;
    m_redo.append(m_annotations);
    m_annotations = m_undo.takeLast();
    m_selectedMark = -1;
    m_activeHandle = -1;
    commitAnnotations();
}

void PdfSelectionView::redo()
{
    if (m_redo.isEmpty()) return;
    m_undo.append(m_annotations);
    m_annotations = m_redo.takeLast();
    m_selectedMark = -1;
    m_activeHandle = -1;
    commitAnnotations();
}

QTransform PdfSelectionView::pageTransform(int page) const
{
    const QRectF rect = pageRect(page);
    const QSizeF points = document() ? document()->pagePointSize(page) : QSizeF();
    QTransform transform;
    if (rect.isEmpty() || points.isEmpty()) return transform;
    transform.translate(rect.left(), rect.top());
    transform.scale(rect.width() / points.width(), rect.height() / points.height());
    return transform;
}

int PdfSelectionView::annotationAt(int page, QPointF point) const
{
    auto distance = [](const QPointF &p, const QPointF &a, const QPointF &b) {
        const QPointF ab = b - a;
        const qreal length = ab.x() * ab.x() + ab.y() * ab.y();
        if (length <= 0) return QLineF(p, a).length();
        const qreal t = qBound<qreal>(0, QPointF::dotProduct(p - a, ab) / length, 1);
        return QLineF(p, a + t * ab).length();
    };
    const QVector<int> indices = m_annotationsByPage.value(page);
    for (int k = indices.size() - 1; k >= 0; --k) {
        const int i = indices.at(k);
        const SourceMark &mark = m_annotations.at(i);
        const qreal tolerance = qMax<qreal>(5, mark.width + 3);
        switch (mark.kind) {
        case SourceMarkKind::Highlight:
        case SourceMarkKind::Label:
        case SourceMarkKind::Box:
        case SourceMarkKind::Ellipse:
        case SourceMarkKind::Region:
            if (mark.bounds().adjusted(-tolerance, -tolerance, tolerance, tolerance)
                    .contains(point)) {
                return i;
            }
            break;
        case SourceMarkKind::Ink:
        case SourceMarkKind::Line:
        case SourceMarkKind::Arrow:
            for (int k = 1; k < mark.points.size(); ++k) {
                if (distance(point, mark.points.at(k - 1), mark.points.at(k)) <= tolerance) {
                    return i;
                }
            }
            break;
        }
    }
    return -1;
}

int PdfSelectionView::handleAt(const SourceMark &mark, QPointF point) const
{
    if (mark.kind == SourceMarkKind::Line || mark.kind == SourceMarkKind::Arrow) {
        if (mark.points.size() < 2) return -1;
        const qreal tolerance = 8;
        if (QLineF(point, mark.points.first()).length() <= tolerance) return 0;
        if (QLineF(point, mark.points.last()).length() <= tolerance) return 1;
        return -1;
    }
    const QRectF b = mark.bounds();
    const QPointF corners[] = {b.topLeft(), b.topRight(), b.bottomRight(), b.bottomLeft()};
    for (int i = 0; i < 4; ++i) {
        if (QLineF(point, corners[i]).length() <= 8) return i;
    }
    return -1;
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

void PdfSelectionView::drawArrowHead(QPainter &painter, const QPointF &from,
                                     const QPointF &to, qreal width) const
{
    const QLineF line(from, to);
    if (line.length() <= 0.1) return;
    const qreal angle = std::atan2(-line.dy(), line.dx());
    const qreal size = qMax<qreal>(8, width * 3.5);
    const QPointF a = to - QPointF(std::cos(angle - M_PI / 7) * size,
                                   -std::sin(angle - M_PI / 7) * size);
    const QPointF b = to - QPointF(std::cos(angle + M_PI / 7) * size,
                                   -std::sin(angle + M_PI / 7) * size);
    painter.drawLine(to, a);
    painter.drawLine(to, b);
}

void PdfSelectionView::paintAnnotations(QPainter &painter)
{
    if (!m_markupVisible || !document()) return;
    const QRect visible = viewport()->rect();
    const QColor selectionColor = palette().color(QPalette::Highlight);

    auto drawOne = [&](const SourceMark &mark, bool draft) {
        if (mark.page < 0 || mark.page >= document()->pageCount()) return;
        const QRectF page = pageRect(mark.page);
        if (!page.intersects(visible)) return;
        if (mark.kind == SourceMarkKind::Highlight) {
            if (mark.end <= mark.start) return;
            const auto selection = selectionAt(mark.page, mark.start, mark.end - mark.start);
            if (!selection || !selection->isValid()) return;
            QColor color = mark.color;
            color.setAlpha(draft ? 70 : 100);
            const auto previous = painter.compositionMode();
            painter.setCompositionMode(QPainter::CompositionMode_Multiply);
            paintSelection(painter, mark.page, *selection, color);
            painter.setCompositionMode(previous);
            return;
        }

        painter.save();
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        painter.setTransform(pageTransform(mark.page));
        QPen pen(mark.color, mark.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        if (draft) pen.setStyle(Qt::DashLine);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        switch (mark.kind) {
        case SourceMarkKind::Ink: {
            if (mark.points.size() >= 2) {
                QPainterPath path(mark.points.first());
                for (int i = 1; i < mark.points.size(); ++i) path.lineTo(mark.points.at(i));
                painter.drawPath(path);
            }
            break;
        }
        case SourceMarkKind::Label: {
            QColor fill = mark.color;
            fill.setAlpha(220);
            painter.setPen(Qt::NoPen);
            painter.setBrush(fill);
            painter.drawRoundedRect(mark.rect, 3, 3);
            QFont font = painter.font();
            font.setPixelSize(11);
            painter.setFont(font);
            painter.setPen(Qt::white);
            painter.drawText(mark.rect.adjusted(4, 2, -4, -2),
                             Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignVCenter, mark.text);
            break;
        }
        case SourceMarkKind::Box:
            painter.drawRect(mark.rect);
            break;
        case SourceMarkKind::Ellipse:
            painter.drawEllipse(mark.rect);
            break;
        case SourceMarkKind::Line:
        case SourceMarkKind::Arrow:
            if (mark.points.size() >= 2) {
                const QPointF from = mark.points.first();
                const QPointF to = mark.points.last();
                painter.drawLine(from, to);
                if (mark.kind == SourceMarkKind::Arrow) drawArrowHead(painter, from, to, mark.width);
            }
            break;
        case SourceMarkKind::Region:
            painter.drawRect(mark.rect);
            break;
        default:
            break;
        }
        painter.restore();
    };

    const int pageCount = document()->pageCount();
    for (auto it = m_annotationsByPage.cbegin(); it != m_annotationsByPage.cend(); ++it) {
        const int page = it.key();
        if (page < 0 || page >= pageCount || !pageRect(page).intersects(visible)) continue;
        for (int index : it.value()) drawOne(m_annotations.at(index), false);
    }
    if (m_drawingMark) drawOne(m_draftMark, true);

    if (m_regionRect.isValid() && m_regionPage >= 0) {
        painter.save();
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        painter.setTransform(pageTransform(m_regionPage));
        QPen pen(Theme::Text, 1.5, Qt::DashLine);
        painter.setPen(pen);
        QColor fill = Theme::Violet;
        fill.setAlpha(35);
        painter.setBrush(fill);
        painter.drawRect(m_regionRect);
        painter.restore();
    }

    if (m_selectedMark >= 0 && m_selectedMark < m_annotations.size()) {
        const SourceMark &mark = m_annotations.at(m_selectedMark);
        painter.save();
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        painter.setTransform(pageTransform(mark.page));
        const QRectF b = mark.bounds();
        QPen pen(Theme::Text, 1, Qt::DashLine);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(b);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Theme::Text);
        if (mark.kind == SourceMarkKind::Line || mark.kind == SourceMarkKind::Arrow) {
            for (const QPointF &p : mark.points) {
                painter.drawRect(QRectF(p.x() - 3, p.y() - 3, 6, 6));
            }
        } else {
            const QPointF corners[] = {b.topLeft(), b.topRight(), b.bottomRight(), b.bottomLeft()};
            for (const QPointF &p : corners) {
                painter.drawRect(QRectF(p.x() - 3, p.y() - 3, 6, 6));
            }
        }
        painter.restore();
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
    paintAnnotations(painter);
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
    if (m_tool == Tool::Pan) {
        m_panning = true;
        m_panPress = event->position();
        m_panScroll = QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
        viewport()->setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (m_tool != Tool::Text && m_tool != Tool::Highlight) {
        if (page < 0) {
            m_selectedMark = -1;
            viewport()->update();
            event->accept();
            return;
        }
        const QPointF point = toPagePoint(event->position(), page);
        if (m_tool == Tool::Select) {
            const int hit = annotationAt(page, point);
            m_selectedMark = hit;
            m_activeHandle = hit >= 0 ? handleAt(m_annotations.at(hit), point) : -1;
            m_markHistoryPushed = false;
            if (hit >= 0) {
                m_markBefore = m_annotations.at(hit);
                m_markPress = point;
                m_markDragging = true;
            }
            if (m_selectionChanged) m_selectionChanged();
            viewport()->update();
            event->accept();
            return;
        }
        if (m_tool == Tool::Eraser) {
            const int hit = annotationAt(page, point);
            if (hit >= 0) {
                pushAnnotationHistory();
                m_annotations.removeAt(hit);
                m_selectedMark = -1;
                commitAnnotations();
            }
            event->accept();
            return;
        }
        if (m_tool == Tool::Label) {
            bool ok = false;
            const QString text = QInputDialog::getText(this, tr("Text label"), tr("Label:"),
                                                       QLineEdit::Normal, QString(), &ok);
            if (ok && !text.trimmed().isEmpty()) {
                SourceMark mark;
                mark.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                mark.docSha256 = m_docSha;
                mark.page = page;
                mark.kind = SourceMarkKind::Label;
                mark.color = m_markColor;
                mark.width = m_markWidth;
                mark.text = text.trimmed();
                mark.rect = QRectF(point, QSizeF(qMax<qreal>(60, mark.text.size() * 6.0), 18));
                mark.created = mark.modified = QDateTime::currentDateTime();
                pushAnnotationHistory();
                m_annotations.append(mark);
                m_selectedMark = int(m_annotations.size()) - 1;
                commitAnnotations();
            }
            event->accept();
            return;
        }
        SourceMark draft;
        draft.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        draft.docSha256 = m_docSha;
        draft.page = page;
        draft.kind = m_tool == Tool::Ink ? SourceMarkKind::Ink
            : m_tool == Tool::Box ? SourceMarkKind::Box
            : m_tool == Tool::Ellipse ? SourceMarkKind::Ellipse
            : m_tool == Tool::Line ? SourceMarkKind::Line
            : m_tool == Tool::Arrow ? SourceMarkKind::Arrow
            : SourceMarkKind::Region;
        draft.color = m_markColor;
        draft.width = m_markWidth;
        draft.created = draft.modified = QDateTime::currentDateTime();
        if (draft.kind == SourceMarkKind::Ink) {
            draft.points.append(point);
        } else if (draft.kind == SourceMarkKind::Line || draft.kind == SourceMarkKind::Arrow) {
            draft.points = {point, point};
        } else {
            draft.rect = QRectF(point, point);
        }
        m_draftMark = draft;
        m_markPress = point;
        m_drawingMark = true;
        m_selectedMark = -1;
        viewport()->update();
        event->accept();
        return;
    }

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
    if (m_panning) {
        const QPointF delta = event->position() - m_panPress;
        horizontalScrollBar()->setValue(m_panScroll.x() - qRound(delta.x()));
        verticalScrollBar()->setValue(m_panScroll.y() - qRound(delta.y()));
        event->accept();
        return;
    }
    if (m_markDragging && m_selectedMark >= 0 && m_selectedMark < m_annotations.size()) {
        if (!m_markHistoryPushed) {
            pushAnnotationHistory();
            m_markHistoryPushed = true;
        }
        SourceMark &mark = m_annotations[m_selectedMark];
        const QPointF point = toPagePoint(event->position(), mark.page);
        if (m_activeHandle >= 0) {
            if (mark.kind == SourceMarkKind::Line || mark.kind == SourceMarkKind::Arrow) {
                if (m_activeHandle < mark.points.size()) {
                    mark.points[m_activeHandle] = point;
                }
            } else {
                QRectF bounds = m_markBefore.bounds();
                QRectF next = bounds;
                if (m_activeHandle == 0) next.setTopLeft(point);
                else if (m_activeHandle == 1) next.setTopRight(point);
                else if (m_activeHandle == 2) next.setBottomRight(point);
                else if (m_activeHandle == 3) next.setBottomLeft(point);
                next = next.normalized();
                if (next.width() < 2 || next.height() < 2) return;
                if (mark.kind == SourceMarkKind::Ink) {
                    mark.points.clear();
                    for (const QPointF &p : m_markBefore.points) {
                        const qreal fx = bounds.width() > 0 ? (p.x() - bounds.left()) / bounds.width() : 0;
                        const qreal fy = bounds.height() > 0 ? (p.y() - bounds.top()) / bounds.height() : 0;
                        mark.points.append(QPointF(next.left() + fx * next.width(),
                                                   next.top() + fy * next.height()));
                    }
                } else {
                    mark.rect = next;
                }
            }
        } else {
            const QPointF delta = point - m_markPress;
            mark.rect = m_markBefore.rect.translated(delta);
            mark.points.clear();
            for (const QPointF &p : m_markBefore.points) mark.points.append(p + delta);
        }
        mark.modified = QDateTime::currentDateTime();
        viewport()->update();
        return;
    }
    if (m_drawingMark) {
        const QPointF point = toPagePoint(event->position(), m_draftMark.page);
        if (m_draftMark.kind == SourceMarkKind::Ink) {
            if (m_draftMark.points.isEmpty()
                || QLineF(m_draftMark.points.last(), point).length() > 0.8) {
                m_draftMark.points.append(point);
            }
        } else if (m_draftMark.kind == SourceMarkKind::Line
                   || m_draftMark.kind == SourceMarkKind::Arrow) {
            if (m_draftMark.points.size() < 2) m_draftMark.points = {m_markPress, point};
            else m_draftMark.points[1] = point;
        } else {
            m_draftMark.rect = QRectF(m_markPress, point).normalized();
        }
        viewport()->update();
        return;
    }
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
    if (event->button() == Qt::LeftButton && m_panning) {
        m_panning = false;
        viewport()->setCursor(Qt::OpenHandCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_markDragging) {
        m_markDragging = false;
        m_activeHandle = -1;
        if (m_markHistoryPushed) commitAnnotations();
        m_markHistoryPushed = false;
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_drawingMark) {
        m_drawingMark = false;
        const SourceMark draft = m_draftMark;
        m_draftMark = SourceMark();
        if (draft.kind == SourceMarkKind::Region) {
            m_regionRect = draft.rect;
            m_regionPage = draft.page;
            if (m_regionSelected) m_regionSelected(draft.page, draft.rect);
        } else {
            bool valid = draft.isValid();
            if (draft.kind == SourceMarkKind::Line || draft.kind == SourceMarkKind::Arrow) {
                valid = valid && QLineF(draft.points.first(), draft.points.last()).length() > 2;
            }
            if (valid) {
                pushAnnotationHistory();
                m_annotations.append(draft);
                m_selectedMark = int(m_annotations.size()) - 1;
                commitAnnotations();
            }
        }
        viewport()->update();
        event->accept();
        return;
    }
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
        if (m_tool == Tool::Highlight) {
            bool exists = false;
            for (const SourceMark &mark : std::as_const(m_annotations)) {
                if (mark.kind == SourceMarkKind::Highlight && mark.page == m_selectionPage
                    && mark.start == m_selection->startIndex()
                    && mark.end == m_selection->endIndex()) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                SourceMark mark;
                mark.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                mark.docSha256 = m_docSha;
                mark.page = m_selectionPage;
                mark.kind = SourceMarkKind::Highlight;
                mark.color = m_markColor;
                mark.width = m_markWidth;
                mark.text = m_selection->text();
                mark.start = m_selection->startIndex();
                mark.end = m_selection->endIndex();
                mark.rect = m_selection->boundingRectangle();
                mark.created = mark.modified = QDateTime::currentDateTime();
                pushAnnotationHistory();
                m_annotations.append(mark);
                m_selectedMark = int(m_annotations.size()) - 1;
                commitAnnotations();
            }
        }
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
    if (event->matches(QKeySequence::Undo)) {
        undo();
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Redo)
        || (event->key() == Qt::Key_Z
            && event->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier))) {
        redo();
        event->accept();
        return;
    }
    if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace)
        && m_selectedMark >= 0) {
        deleteSelectedMark();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape && m_selectedMark >= 0) {
        m_selectedMark = -1;
        viewport()->update();
        event->accept();
        return;
    }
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
