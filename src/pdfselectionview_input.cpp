#include "pdfselectionview.h"

#include "pinchzoom.h"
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

void PdfSelectionView::mousePressEvent(QMouseEvent *event)
{
    const bool insideSpan = pressInsideCurrentSpan(event->position());
    m_pressedInsideSpan = insideSpan;
    if (!insideSpan) {
        // A transient paragraph highlight is a search result, not a mark:
        // clicking anywhere else in the page removes it. The double-click
        // selection that precedes a triple-click stays until the triple is
        // handled below.
        const bool wasTransient = m_highlightTransient || m_ocrHighlightTransient;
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
                    updateSelectionPreview(m_queuedPoint);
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
    const QList<QPolygonF> bounds = previewBoundsForRange(m_selectionPage, start, end);
    if (!bounds.isEmpty()) {
        m_previewPage = m_selectionPage;
        m_previewBounds = bounds;
        m_selectionPreview = true;
    } else {
        m_selection = document()->getSelectionAtIndex(m_selectionPage, start, end - start);
        m_selectionPreview = false;
        m_previewBounds.clear();
        m_previewPage = -1;
    }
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
        if (m_selectionPreview && m_selectionPage >= 0
            && m_wordSelEnd > m_wordSelStart) {
            m_selection = document()->getSelectionAtIndex(
                m_selectionPage, m_wordSelStart, m_wordSelEnd - m_wordSelStart);
            m_selectionPreview = false;
            m_previewBounds.clear();
            m_previewPage = -1;
            viewport()->update();
        }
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
            if (m_highlightTransient || m_ocrHighlightTransient) {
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
    m_selectionPreview = false;
    m_previewBounds.clear();
    m_previewPage = -1;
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
        // Fractional steps: a touchpad pinch sent as Ctrl+wheel is a stream
        // of deltas far below one notch.
        if (!qFuzzyIsNull(PinchZoom::wheelSteps(event))) zoomBy(PinchZoom::wheelFactor(event, 1.1));
        event->accept();
        return;
    }
    QPdfView::wheelEvent(event);
}

bool PdfSelectionView::viewportEvent(QEvent *event)
{
    const qreal factor = PinchZoom::gestureFactor(event);
    if (factor > 0) {
        zoomBy(factor);
        event->accept();
        return true;
    }
    return QPdfView::viewportEvent(event);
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
            && event->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier))
        || (event->key() == Qt::Key_Y
            && event->modifiers() == Qt::ControlModifier)) {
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
