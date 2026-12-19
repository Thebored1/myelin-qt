#include "imageview.h"

#include "theme.h"

#include <QPainter>
#include <QResizeEvent>
#include <QWheelEvent>

ImageSourceView::ImageSourceView(QWidget *parent)
    : QAbstractScrollArea(parent)
{
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    viewport()->setAutoFillBackground(false);
    setFocusPolicy(Qt::StrongFocus);
}

void ImageSourceView::setImage(const QImage &image)
{
    m_image = image;
    m_message.clear();
    m_zoom = 1.0;
    m_highlights.clear();
    viewport()->update();
}

void ImageSourceView::clear()
{
    m_image = QImage();
    m_message.clear();
    m_highlights.clear();
    m_zoom = 1.0;
    viewport()->update();
}

void ImageSourceView::setMessage(const QString &message)
{
    m_message = message;
    viewport()->update();
}

void ImageSourceView::setHighlights(const QVector<QRectF> &imageBoxes, const QColor &color)
{
    m_highlights = imageBoxes;
    m_highlightColor = color;
    viewport()->update();
}

void ImageSourceView::clearHighlights()
{
    if (m_highlights.isEmpty()) return;
    m_highlights.clear();
    viewport()->update();
}

QRectF ImageSourceView::imageRect() const
{
    if (m_image.isNull()) return {};
    const QSize available = viewport()->size();
    if (available.width() <= 0 || available.height() <= 0) return {};
    QSizeF size = m_image.size();
    // Fit to the viewport (never upscale) with a small breathing margin. If
    // the user zoomed in, allow scrolling via the scroll area.
    const qreal fit = qMin((available.width() - 24.0) / size.width(),
                           (available.height() - 24.0) / size.height());
    const qreal scale = qMax<qreal>(0.01, qMin(fit, 1.0)) * m_zoom;
    size *= scale;
    const qreal x = qMax<qreal>(12, (available.width() - size.width()) / 2.0);
    const qreal y = qMax<qreal>(12, (available.height() - size.height()) / 2.0);
    return QRectF(QPointF(x, y), size);
}

void ImageSourceView::resizeEvent(QResizeEvent *event)
{
    QAbstractScrollArea::resizeEvent(event);
    viewport()->update();
}

void ImageSourceView::wheelEvent(QWheelEvent *event)
{
    if (event->modifiers() & Qt::ControlModifier) {
        const qreal step = event->angleDelta().y() > 0 ? 1.1 : 1.0 / 1.1;
        m_zoom = qBound<qreal>(0.25, m_zoom * step, 8.0);
        viewport()->update();
        event->accept();
        return;
    }
    QAbstractScrollArea::wheelEvent(event);
}

void ImageSourceView::paintEvent(QPaintEvent *)
{
    QPainter painter(viewport());
    painter.fillRect(viewport()->rect(), palette().color(QPalette::Base));
    if (m_image.isNull()) {
        painter.setPen(Theme::TextMuted);
        painter.drawText(viewport()->rect(), Qt::AlignCenter,
                         m_message.isEmpty() ? tr("No image.") : m_message);
        return;
    }
    const QRectF target = imageRect();
    if (target.isEmpty()) return;
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.drawImage(target, m_image);
    if (!m_highlights.isEmpty()) {
        const qreal sx = target.width() / m_image.width();
        const qreal sy = target.height() / m_image.height();
        QColor fill = m_highlightColor.isValid() ? m_highlightColor : Theme::Warning;
        fill.setAlpha(110);
        painter.setPen(Qt::NoPen);
        painter.setBrush(fill);
        for (const QRectF &box : std::as_const(m_highlights)) {
            const QRectF mapped(target.left() + box.left() * sx,
                                target.top() + box.top() * sy,
                                box.width() * sx, box.height() * sy);
            painter.drawRoundedRect(mapped.adjusted(-1, -1, 1, 1), 2, 2);
        }
    }
}
