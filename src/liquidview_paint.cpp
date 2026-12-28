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
            const Typeset *set = typeset(i);
            if (set) drawTypeset(&painter, *set, area.topLeft());
            // Pages are white: crops keep their page colour on any theme.
            if (!set) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(Qt::white);
                painter.drawRoundedRect(area.adjusted(-6, -6, 6, 6), 4, 4);
            }
            auto crop = m_crops.constFind(i);
            if (!set && crop == m_crops.cend()) {
                const_cast<LiquidView *>(this)->requestCrop(i);
                crop = m_crops.constFind(i);
            }
            if (set) {
                // Drawn above.
            } else if (crop != m_crops.cend()) {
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
            paintFormulaBadge(&painter, i, top);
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
        drawInlines(&painter, i, l, QPointF(left, top));
    }
}

