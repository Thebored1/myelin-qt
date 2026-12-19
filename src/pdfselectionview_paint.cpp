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

void PdfSelectionView::paintSelection(QPainter &painter, int page,
                                      const QPdfSelection &selection,
                                      const QColor &color) const
{
    paintSelectionBounds(painter, page, selection.bounds(), color);
}

void PdfSelectionView::paintSelectionBounds(QPainter &painter, int page,
                                            const QList<QPolygonF> &bounds,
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
    glyphs.reserve(bounds.size());
    for (const QPolygonF &polygon : bounds) {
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
    if (m_ocrHighlightPage >= 0 && !m_ocrHighlightBoxes.isEmpty()) {
        QList<QPolygonF> polygons;
        polygons.reserve(m_ocrHighlightBoxes.size());
        for (const QRectF &box : m_ocrHighlightBoxes) {
            polygons.append(QPolygonF(box));
        }
        paintSelectionBounds(painter, m_ocrHighlightPage, polygons, m_ocrHighlightColor);
    }
    if (m_selectionPreview && m_previewPage >= 0 && !m_previewBounds.isEmpty()) {
        QColor color = palette().color(QPalette::Highlight);
        color.setAlpha(110);
        paintSelectionBounds(painter, m_previewPage, m_previewBounds, color);
    } else if (hasSelection()) {
        QColor color = palette().color(QPalette::Highlight);
        color.setAlpha(110);
        paintSelection(painter, m_selectionPage, *m_selection, color);
    }
}
