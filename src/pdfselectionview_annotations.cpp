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

