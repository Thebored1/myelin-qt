#include "liquidview.h"

#include "pdfiumlib.h"
#include "pinchzoom.h"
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
#include <QHelpEvent>
#include <QToolTip>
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

namespace {
// A figure or table at a readable size: the original page region rendered
// to fit the window, on white, over a dimmed backdrop. Click or Esc closes.
class FigureLightbox : public QWidget
{
public:
    FigureLightbox(QWidget *window, const QString &path, int page, const QRectF &box)
        : QWidget(window)
    {
        setAttribute(Qt::WA_DeleteOnClose);
        setFocusPolicy(Qt::StrongFocus);
        setGeometry(window->rect());
        const qreal dpr = devicePixelRatioF();
        const QSizeF room = QSizeF(width() * 0.94, height() * 0.9);
        // Up to 4x the printed size, never past the window.
        const qreal scale = std::min({room.width() / box.width(), room.height() / box.height(), qreal(4.0)});
        m_image = Pdfium::renderRegion(path, page, box, scale * dpr);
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
} // namespace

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
        if (m_formulaFlags.contains(block) && formulaBadge(block, top).contains(event->position())) {
            // The badge opens the review at this crop's first doubtful formula.
            const QVector<FormulaRecord> &records = m_formulaPages[m_blocks.at(block).page];
            QRectF box;
            for (const int r : m_blockFormulas.value(block)) {
                const int c = FormulaCorrectionStore::match(m_formulaCorrections, records.at(r).page,
                                                            records.at(r).box);
                if (FormulaStatus::of(records.at(r), c >= 0 ? &m_formulaCorrections.at(c) : nullptr)
                    == FormulaStatus::NeedsReview) {
                    box = records.at(r).box;
                    break;
                }
            }
            emit formulaReviewRequested(m_blocks.at(block).page, box);
            event->accept();
            return;
        }
        if (visualArea(block, top).contains(event->position())) {
            if (m_pdf && expandButton(block, top).contains(event->position())) {
                new FigureLightbox(window(), m_sourcePath, m_blocks.at(block).page, m_blocks.at(block).box);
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
    if (const Inline *item = inlineAt(block, offset); item && item->end > item->start) {
        start = item->start; // a formula is one word
        end = item->end;
    }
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
            new FigureLightbox(window(), m_sourcePath, m_blocks.at(block).page, m_blocks.at(block).box);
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
        if (!qFuzzyIsNull(PinchZoom::wheelSteps(event))) {
            setZoom(m_zoom * PinchZoom::wheelFactor(event, 1.1));
        }
        event->accept();
        return;
    }
    QAbstractScrollArea::wheelEvent(event);
}

bool LiquidView::viewportEvent(QEvent *event)
{
    if (event->type() == QEvent::ToolTip) {
        const auto *help = static_cast<QHelpEvent *>(event);
        const qreal scroll = verticalScrollBar()->value();
        for (auto it = m_formulaFlags.cbegin(); it != m_formulaFlags.cend(); ++it) {
            if (formulaBadge(it.key(), textTop(it.key()) - scroll).contains(help->pos())) {
                QToolTip::showText(help->globalPos(),
                    tr("%n formula reading(s) need a look: the two recognisers disagree", nullptr, it.value()),
                    viewport());
                return true;
            }
        }
        QToolTip::hideText();
    }
    const qreal factor = PinchZoom::gestureFactor(event);
    if (factor > 0) {
        setZoom(m_zoom * factor);
        event->accept();
        return true;
    }
    return QAbstractScrollArea::viewportEvent(event);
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
    QAction *review = nullptr, *copyLatex = nullptr, *reviewAll = nullptr;
    int formulaPage = -1;
    QRectF formulaBox;
    QString formulaLatex;
    addFormulaActions(&menu, viewport()->mapFromGlobal(event->globalPos()), &review, &copyLatex,
                      &reviewAll, &formulaPage, &formulaBox, &formulaLatex);
    QAction *chosen = menu.exec(event->globalPos());
    if (chosen && chosen == copyLatex) {
        QApplication::clipboard()->setText(formulaLatex);
        return;
    }
    if (chosen && chosen == review) {
        emit formulaReviewRequested(formulaPage, formulaBox);
        return;
    }
    if (chosen && chosen == reviewAll) {
        emit formulaReviewRequested(-1, QRectF());
        return;
    }
    if (chosen == copy && hasSelection()) {
        QApplication::clipboard()->setText(selectedText());
    } else if (chosen == all) {
        selectAll();
    } else if (chosen == pin && hasSelection()) {
        emit pinRequested();
    }
}
