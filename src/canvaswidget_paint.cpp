#include "canvaswidget.h"

#include "theme.h"

#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QLineF>
#include <QImageReader>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfPageRenderer>
#include <QPolygonF>
#include <QTextLayout>
#include <QTextOption>
#include <QUuid>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>


#include "canvaswidget_p.h"

using namespace CanvasDetail;

void CanvasWidget::paintTextObject(QPainter &painter, const CanvasObject &object)
{
    const TextCache &cache = ensureTextCache(object);
    if (!cache.layout) return;
    painter.save();
    painter.setPen(Theme::Text);
    cache.layout->draw(&painter, QPointF(object.x, object.y));
    painter.restore();
}

void CanvasWidget::paintSourceObject(QPainter &painter, const CanvasObject &object)
{
    const QRectF target(object.x, object.y, object.w, object.h);
    const qreal s = currentScale();
    const bool image = isImageSource(object.sourcePath);
    const bool pdf = isPdfSource(object.sourcePath);
    painter.save();
    painter.setPen(Qt::NoPen);
    painter.setBrush(image || pdf ? QColor(250, 250, 248) : Theme::Raised);
    painter.drawRect(target);

    if (image) {
        const QImage *img = ensureImage(object.sourcePath);
        if (img && !img->isNull()) {
            const QRectF whole(QPointF(0, 0), QSizeF(img->size()));
            const QRectF crop = object.sourceRect.isEmpty() ? whole : object.sourceRect;
            painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
            painter.setClipRect(target);
            painter.drawImage(target, *img, crop);
        } else {
            QFont font(Theme::NoteFamily);
            font.setPixelSize(16);
            painter.setFont(font);
            painter.setPen(Theme::TextMuted);
            painter.drawText(target, Qt::AlignCenter, tr("Image unavailable"));
        }
    } else if (pdf) {
        ensureSourceDoc(object.sourcePath);
        auto docIt = m_docs.constFind(object.sourcePath);
        bool drawn = false;
        if (docIt != m_docs.cend() && docIt.value().document
            && docIt.value().document->status() == QPdfDocument::Status::Ready) {
            QPdfDocument *document = docIt.value().document;
            const int page = qBound(0, object.page, qMax(0, document->pageCount() - 1));
            const QSizeF points = document->pagePointSize(page);
            if (!points.isEmpty()) {
                const QRectF crop = object.sourceRect.isEmpty()
                    ? QRectF(QPointF(0, 0), points) : object.sourceRect;
                const QString key = pageKey(object.sourcePath, page);
                auto imageIt = m_pageImages.constFind(key);
                if (imageIt != m_pageImages.cend() && !imageIt.value().isNull()) {
                    const QImage &pageImage = imageIt.value();
                    const QRectF src(crop.x() * pageImage.width() / points.width(),
                                     crop.y() * pageImage.height() / points.height(),
                                     crop.width() * pageImage.width() / points.width(),
                                     crop.height() * pageImage.height() / points.height());
                    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
                    painter.setClipRect(target);
                    painter.drawImage(target, pageImage, src);
                    drawn = true;
                } else {
                    requestPageImage(object.sourcePath, page);
                }
            }
        }
        if (!drawn) {
            QFont font(Theme::NoteFamily);
            font.setPixelSize(16);
            painter.setFont(font);
            painter.setPen(Theme::TextMuted);
            painter.drawText(target, Qt::AlignCenter,
                             object.sourcePath.isEmpty() ? tr("No source")
                                                         : tr("Rendering p. %1…").arg(object.page + 1));
        }
    } else if (!object.sourcePath.isEmpty()) {
        // Survey / measurements / model or another external source: inspect it
        // in its own application; the canvas keeps a live card pointing at it.
        const QString name = QFileInfo(object.sourcePath).fileName();
        QFont font(Theme::NoteFamily);
        font.setPixelSize(18);
        font.setBold(true);
        painter.setFont(font);
        painter.setPen(Theme::Text);
        const QFontMetrics fm(font);
        const QRectF inner = target.adjusted(16, 16, -16, -16);
        painter.drawText(QRectF(inner.left(), inner.top(), inner.width(), 28),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         fm.elidedText(name, Qt::ElideMiddle, int(inner.width())));
        QFont sub(Theme::InterfaceMonoFamily);
        sub.setPixelSize(11);
        painter.setFont(sub);
        painter.setPen(Theme::TextMuted);
        painter.drawText(QRectF(inner.left(), inner.top() + 34, inner.width(),
                                qMax<qreal>(20, inner.height() - 34)),
                         Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                         tr("External source\nDouble-click to open the original ↗"));
    }

    painter.setPen(QPen(image || pdf ? Theme::BorderHi : Theme::Border, 1.0 / s));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(target);
    painter.restore();
}

void CanvasWidget::paintLinks(QPainter &painter)
{
    QString activeId;
    if (m_mode == Mode::Edit) {
        if (hasSelection()) activeId = m_canvas.objects.at(m_selected).id;
    } else if (!m_exploring || !m_focusedLinkObject.isEmpty()) {
        activeId = m_focusedLinkObject;
    }
    if (activeId.isEmpty()) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    QFont font(Theme::InterfaceMonoFamily);
    font.setPixelSize(11);
    painter.setFont(font);
    const QFontMetrics fm(font);
    for (const CanvasLink &link : m_canvas.links) {
        if (link.fromId != activeId && link.toId != activeId) continue;
        const int decisionIndex = objectIndexForId(link.fromId);
        const int observationIndex = objectIndexForId(link.toId);
        if (decisionIndex < 0 || observationIndex < 0) continue;
        const QRectF decisionWorld = objectBounds(decisionIndex);
        const QRectF observationWorld = objectBounds(observationIndex);
        const QPointF decisionTL = worldToViewport(decisionWorld.topLeft());
        const QPointF decisionBR = worldToViewport(decisionWorld.bottomRight());
        const QPointF obsTL = worldToViewport(observationWorld.topLeft());
        const QPointF obsBR = worldToViewport(observationWorld.bottomRight());
        const QRectF decisionView(QPointF(decisionTL.x(), decisionTL.y()),
                                  QPointF(decisionBR.x(), decisionBR.y()));
        const QRectF obsView(QPointF(obsTL.x(), obsTL.y()), QPointF(obsBR.x(), obsBR.y()));

        // Always mark both ends so the exact observation and decision stand out.
        QPen endPen(Theme::Warning, 1.5);
        painter.setPen(endPen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(decisionView.adjusted(-2, -2, 2, 2));
        painter.drawRect(obsView.adjusted(-2, -2, 2, 2));

        // Arrow points from the observation toward the decision it supports.
        const QPointF start = obsView.center();
        const QPointF finish = decisionView.center();
        const QLineF direct(start, finish);
        if (direct.length() > 1.0) {
            const QPointF normal((finish.y() - start.y()) / direct.length(),
                                 -(finish.x() - start.x()) / direct.length());
            const QPointF control((start.x() + finish.x()) / 2.0 + normal.x() * 34.0,
                                  (start.y() + finish.y()) / 2.0 + normal.y() * 34.0);
            QPainterPath path(start);
            path.quadTo(control, finish);
            QPen linkPen(Theme::AccentInk, 1.6, Qt::DashLine);
            painter.setPen(linkPen);
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(path);
            const QPointF dir = (finish - control);
            const qreal len = std::hypot(dir.x(), dir.y());
            if (len > 0.1) {
                const QPointF unit(dir.x() / len, dir.y() / len);
                const QPointF side(-unit.y(), unit.x());
                const QPointF tip = finish;
                const QPointF base(tip.x() - unit.x() * 10.0, tip.y() - unit.y() * 10.0);
                painter.setPen(Qt::NoPen);
                painter.setBrush(Theme::AccentInk);
                painter.drawPolygon(QPolygonF{tip, base + side * 4.0, base - side * 4.0});
            }
            const QString label = link.label.isEmpty() ? tr("supports") : link.label;
            const QSize textSize(fm.horizontalAdvance(label) + 14, fm.height() + 6);
            const QPointF mid((start.x() + 2.0 * control.x() + finish.x()) / 4.0,
                              (start.y() + 2.0 * control.y() + finish.y()) / 4.0);
            const QRectF pill(mid.x() - textSize.width() / 2.0,
                              mid.y() - textSize.height() / 2.0,
                              textSize.width(), textSize.height());
            painter.setPen(QPen(Theme::BorderHi, 1));
            painter.setBrush(QColor(20, 20, 20, 230));
            painter.drawRoundedRect(pill, Theme::RadiusPill, Theme::RadiusPill);
            painter.setPen(Theme::TextDim);
            painter.drawText(pill, Qt::AlignCenter, label);
        }
    }
    painter.restore();
}

void CanvasWidget::paintSelection(QPainter &painter)
{
    if (!hasSelection()) return;
    const QRectF bounds = objectBounds(m_selected);
    const QPointF tl = worldToViewport(bounds.topLeft());
    const QPointF br = worldToViewport(bounds.bottomRight());
    const QRectF viewRect(QPointF(tl.x(), tl.y()), QPointF(br.x(), br.y()));
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(Theme::AccentInk, 1.5));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(viewRect.adjusted(-1, -1, 1, 1));
    if (m_mode == Mode::Edit) {
        painter.setPen(QPen(Theme::Canvas, 1.5));
        painter.setBrush(Theme::AccentInk);
        painter.drawRect(QRectF(br.x() - kHandlePx / 2, br.y() - kHandlePx / 2,
                                kHandlePx, kHandlePx));
    }
    painter.restore();
}

void CanvasWidget::paintRouteHud(QPainter &painter)
{
    if (m_mode != Mode::Read) return;
    QString label;
    const int n = int(m_canvas.views.size());
    if (n == 0) {
        label = tr("No views yet — add views in Edit mode");
    } else {
        const int shown = qBound(1, qRound(m_routePos) + 1, n);
        label = m_exploring ? tr("Exploring · view %1 / %2").arg(shown).arg(n)
                            : tr("View %1 / %2 · scroll to move · drag to explore")
                                  .arg(shown).arg(n);
    }
    QFont font(Theme::InterfaceMonoFamily);
    font.setPixelSize(11);
    painter.save();
    painter.setFont(font);
    const QFontMetrics fm(font);
    const QSize size(fm.horizontalAdvance(label) + 24, fm.height() + 14);
    const QRectF pill(width() - size.width() - 16, 16, size.width(), size.height());
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(Theme::BorderHi, 1));
    painter.setBrush(QColor(20, 20, 20, 225));
    painter.drawRoundedRect(pill, Theme::RadiusCard, Theme::RadiusCard);
    painter.setPen(Theme::TextDim);
    painter.drawText(pill, Qt::AlignCenter, label);
    painter.restore();
}

void CanvasWidget::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.fillRect(rect(), Theme::SourceBg);
    const qreal s = currentScale();
    const QRectF worldRect = QRectF(viewportToWorld(QPointF(0, 0)),
                                    viewportToWorld(QPointF(width(), height())))
                                 .normalized();

    // Canvas sheet: fixed 1080 logical width, height grows with the work.
    painter.save();
    painter.translate(width() / 2.0 - m_centerX * s, height() / 2.0 - m_centerY * s);
    painter.scale(s, s);
    const QRectF sheet(0, 0, CanvasWork::kWidth, contentHeight());
    painter.setPen(Qt::NoPen);
    painter.setBrush(Theme::Surface);
    painter.drawRect(sheet);
    painter.setPen(QPen(Theme::BorderHi, 1.0 / s));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(sheet);

    const QVector<int> indices = visibleObjects(worldRect);
    for (int index : indices) {
        const CanvasObject &object = m_canvas.objects.at(index);
        if (object.kind == QLatin1String("text")) {
            paintTextObject(painter, object);
        } else {
            paintSourceObject(painter, object);
        }
    }
    painter.restore();

    paintLinks(painter);
    paintSelection(painter);
    paintRouteHud(painter);

    if (m_canvas.objects.isEmpty()) {
        QFont font(Theme::NoteFamily);
        font.setPixelSize(15);
        painter.setFont(font);
        painter.setPen(Theme::TextMuted);
        painter.drawText(rect(), Qt::AlignCenter,
                         m_mode == Mode::Edit
                             ? tr("Add text or a source to this canvas")
                             : tr("This canvas is empty"));
    }
}
