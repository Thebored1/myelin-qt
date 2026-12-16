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
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfPageRenderer>
#include <QTextLayout>
#include <QTextOption>
#include <QUuid>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace {
constexpr qreal kMinZoom = 0.25;
constexpr qreal kMaxZoom = 6.0;
constexpr qreal kPageRenderScale = 2.0;
constexpr int kMaxPageDimension = 2200;
constexpr qreal kHandlePx = 11.0;
constexpr qreal kRouteStep = 0.35;

QFont textFont(const CanvasObject &object)
{
    QFont font(Theme::NoteFamily);
    font.setFamilies(Theme::noteFamilies());
    font.setPixelSize(qMax(8, qRound(object.fontSize)));
    font.setBold(object.bold);
    font.setItalic(object.italic);
    font.setStyleStrategy(QFont::PreferNoShaping);
    return font;
}
} // namespace

CanvasWidget::CanvasWidget(QWidget *parent)
    : QWidget(parent)
    , m_animTimer(new QTimer(this))
{
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAttribute(Qt::WA_OpaquePaintEvent, false);
    m_animTimer->setInterval(16);
    connect(m_animTimer, &QTimer::timeout, this, &CanvasWidget::tickCameraAnimation);
}

CanvasWidget::~CanvasWidget()
{
    clearSourceCaches();
}

void CanvasWidget::clearSourceCaches()
{
    for (auto it = m_docs.begin(); it != m_docs.end(); ++it) {
        delete it.value().renderer;
        it.value().renderer = nullptr;
        delete it.value().document;
        it.value().document = nullptr;
    }
    m_docs.clear();
    m_images.clear();
    m_pageImages.clear();
    m_pageLru.clear();
    m_pendingPages.clear();
}

void CanvasWidget::setCanvas(const CanvasWork &canvas)
{
    stopCameraAnimation();
    clearSourceCaches();
    m_canvas = canvas;
    m_selected = -1;
    m_drag = Drag::None;
    m_exploring = false;
    m_routePos = 0;
    m_textCaches.clear();
    m_cameraSet = false;
    recomputeContentHeight();
    rebuildSpatialIndex();
    if (m_mode == Mode::Read && !m_canvas.views.isEmpty()) {
        setRoutePosition(0);
        applyRouteCamera();
    }
    update();
}

bool CanvasWidget::isImageSource(const QString &path) const
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("png") || suffix == QLatin1String("jpg")
        || suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp")
        || suffix == QLatin1String("bmp") || suffix == QLatin1String("gif");
}

QString CanvasWidget::pageKey(const QString &path, int page) const
{
    return path + QChar(0x1f) + QString::number(page);
}

qreal CanvasWidget::cameraScale() const
{
    if (width() <= 0) return 1.0;
    return width() * m_zoom / CanvasWork::kWidth;
}

qreal CanvasWidget::currentScale() const
{
    return qMax<qreal>(0.001, cameraScale());
}

QPointF CanvasWidget::worldToViewport(const QPointF &world) const
{
    const qreal s = currentScale();
    return QPointF((world.x() - m_centerX) * s + width() / 2.0,
                   (world.y() - m_centerY) * s + height() / 2.0);
}

QPointF CanvasWidget::viewportToWorld(const QPointF &view) const
{
    const qreal s = currentScale();
    return QPointF((view.x() - width() / 2.0) / s + m_centerX,
                   (view.y() - height() / 2.0) / s + m_centerY);
}

void CanvasWidget::resetCamera()
{
    if (width() <= 0) return;
    m_cameraSet = true;
    m_zoom = 1.0;
    m_centerX = CanvasWork::kWidth / 2;
    const qreal s = currentScale();
    const qreal visibleHeight = height() / qMax<qreal>(0.001, s);
    m_centerY = visibleHeight / 2.0; // top of the canvas at the top of the viewport
    update();
}

void CanvasWidget::setCamera(qreal centerX, qreal centerY, qreal zoom)
{
    m_centerX = centerX;
    m_centerY = centerY;
    m_zoom = qBound<qreal>(kMinZoom, zoom, kMaxZoom);
    m_cameraSet = true;
    update();
}

void CanvasWidget::startCameraAnimation(const QPointF &center, qreal zoom, int durationMs)
{
    if (durationMs <= 0) {
        stopCameraAnimation();
        setCamera(center.x(), center.y(), zoom);
        return;
    }
    m_animating = true;
    m_animDuration = durationMs;
    m_animFromX = m_centerX;
    m_animFromY = m_centerY;
    m_animFromZoom = m_zoom;
    m_animToX = center.x();
    m_animToY = center.y();
    m_animToZoom = qBound<qreal>(kMinZoom, zoom, kMaxZoom);
    m_animClock.restart();
    if (!m_animTimer->isActive()) m_animTimer->start();
}

void CanvasWidget::stopCameraAnimation()
{
    if (m_animTimer) m_animTimer->stop();
    m_animating = false;
}

void CanvasWidget::tickCameraAnimation()
{
    if (!m_animating) {
        m_animTimer->stop();
        return;
    }
    const qreal t = m_animDuration > 0
        ? qBound<qreal>(0.0, qreal(m_animClock.elapsed()) / m_animDuration, 1.0)
        : 1.0;
    const qreal e = t * t * (3.0 - 2.0 * t);
    m_centerX = m_animFromX + (m_animToX - m_animFromX) * e;
    m_centerY = m_animFromY + (m_animToY - m_animFromY) * e;
    m_zoom = qBound<qreal>(kMinZoom,
        std::exp(std::log(m_animFromZoom) + (std::log(m_animToZoom) - std::log(m_animFromZoom)) * e),
        kMaxZoom);
    if (t >= 1.0) {
        m_centerX = m_animToX;
        m_centerY = m_animToY;
        m_zoom = m_animToZoom;
        m_animating = false;
        m_animTimer->stop();
    }
    update();
}

void CanvasWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (!m_cameraSet && width() > 0) resetCamera();
    update();
}

void CanvasWidget::setMode(Mode mode)
{
    if (m_mode == mode) return;
    stopCameraAnimation();
    m_mode = mode;
    m_selected = -1;
    m_drag = Drag::None;
    emit selectionChanged();
    if (m_mode == Mode::Read) {
        if (!m_canvas.views.isEmpty()) {
            m_routePos = qBound<qreal>(0, m_routePos, qreal(m_canvas.views.size() - 1));
            m_exploring = false;
            goToView(qBound(0, qRound(m_routePos), int(m_canvas.views.size()) - 1), true);
        } else {
            m_exploring = false;
            update();
        }
    } else {
        m_exploring = false;
        update();
    }
}

bool CanvasWidget::hasSelection() const
{
    return m_selected >= 0 && m_selected < m_canvas.objects.size();
}

CanvasObject CanvasWidget::selectedObject() const
{
    return hasSelection() ? m_canvas.objects.at(m_selected) : CanvasObject();
}

const CanvasWidget::TextCache &CanvasWidget::ensureTextCache(const CanvasObject &object)
{
    TextCache &cache = m_textCaches[object.id];
    if (cache.layout && cache.text == object.text && qFuzzyCompare(cache.fontSize, object.fontSize)
        && qFuzzyCompare(cache.width, object.w) && cache.bold == object.bold
        && cache.italic == object.italic && cache.align == object.align) {
        return cache;
    }
    cache.text = object.text;
    cache.fontSize = object.fontSize;
    cache.width = object.w;
    cache.bold = object.bold;
    cache.italic = object.italic;
    cache.align = object.align;

    const QFont font = textFont(object);
    auto layout = std::make_shared<QTextLayout>(object.text, font);
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    option.setAlignment(object.align == 1 ? Qt::AlignHCenter
                        : object.align == 2 ? Qt::AlignRight : Qt::AlignLeft);
    layout->setTextOption(option);
    layout->setCacheEnabled(true);
    layout->beginLayout();
    qreal y = 0;
    for (;;) {
        QTextLine line = layout->createLine();
        if (!line.isValid()) break;
        line.setLineWidth(qMax<qreal>(20, object.w));
        line.setPosition(QPointF(0, y));
        y += line.height();
    }
    layout->endLayout();
    cache.layout = std::move(layout);
    cache.height = qMax(y, QFontMetricsF(font).height());
    return cache;
}

QRectF CanvasWidget::objectBounds(int index)
{
    if (index < 0 || index >= m_canvas.objects.size()) return {};
    const CanvasObject &object = m_canvas.objects.at(index);
    if (object.kind == QLatin1String("text")) {
        const TextCache &cache = ensureTextCache(object);
        return QRectF(object.x, object.y, object.w, cache.height);
    }
    return object.bounds();
}

void CanvasWidget::unindexObject(int index, const QRectF &bounds)
{
    if (bounds.isNull() || bounds.height() <= 0) return;
    const int first = int(std::floor(bounds.top() / kStripHeight));
    const int last = int(std::floor(bounds.bottom() / kStripHeight));
    for (int strip = first; strip <= last; ++strip) {
        auto it = m_strips.find(strip);
        if (it == m_strips.end()) continue;
        it.value().removeAll(index);
        if (it.value().isEmpty()) m_strips.erase(it);
    }
}

void CanvasWidget::indexObject(int index, const QRectF &bounds)
{
    if (bounds.isNull() || bounds.height() <= 0) return;
    const int first = int(std::floor(bounds.top() / kStripHeight));
    const int last = int(std::floor(bounds.bottom() / kStripHeight));
    for (int strip = first; strip <= last; ++strip) {
        m_strips[strip].append(index);
    }
}

void CanvasWidget::rebuildSpatialIndex()
{
    m_strips.clear();
    for (int i = 0; i < m_canvas.objects.size(); ++i) {
        indexObject(i, objectBounds(i));
    }
}

void CanvasWidget::recomputeContentHeight()
{
    qreal bottom = 1440.0;
    for (int i = 0; i < m_canvas.objects.size(); ++i) {
        bottom = qMax(bottom, objectBounds(i).bottom() + 160.0);
    }
    for (const CanvasView &view : m_canvas.views) {
        bottom = qMax(bottom, view.centerY + 300.0);
    }
    m_contentHeight = bottom;
}

QVector<int> CanvasWidget::visibleObjects(const QRectF &worldRect)
{
    const int first = int(std::floor(worldRect.top() / kStripHeight));
    const int last = int(std::floor(worldRect.bottom() / kStripHeight));
    QSet<int> seen;
    QVector<int> indices;
    for (int strip = first; strip <= last; ++strip) {
        auto it = m_strips.constFind(strip);
        if (it == m_strips.cend()) continue;
        for (int index : it.value()) {
            if (seen.contains(index)) continue;
            if (!objectBounds(index).intersects(worldRect)) continue;
            seen.insert(index);
            indices.append(index);
        }
    }
    std::sort(indices.begin(), indices.end()); // explicit canvas order = z order
    return indices;
}

int CanvasWidget::hitTestObject(const QPointF &worldPoint)
{
    const int strip = int(std::floor(worldPoint.y() / kStripHeight));
    int best = -1;
    auto it = m_strips.constFind(strip);
    if (it != m_strips.cend()) {
        for (int index : it.value()) {
            if (index > best && objectBounds(index).contains(worldPoint)) best = index;
        }
    }
    return best;
}

void CanvasWidget::ensureSourceDoc(const QString &path)
{
    if (path.isEmpty() || m_docs.contains(path) || isImageSource(path)) return;
    SourceDoc state;
    state.document = new QPdfDocument(this);
    state.document->load(path);
    state.renderer = new QPdfPageRenderer(this);
    state.renderer->setRenderMode(QPdfPageRenderer::RenderMode::MultiThreaded);
    state.renderer->setDocument(state.document);
    connect(state.document, &QPdfDocument::statusChanged, this,
            [this](QPdfDocument::Status) { update(); });
    connect(state.renderer, &QPdfPageRenderer::pageRendered, this,
            [this, path](int page, QSize, const QImage &image,
                         QPdfDocumentRenderOptions, quint64) {
                if (!m_docs.contains(path)) return;
                const QString key = pageKey(path, page);
                m_pendingPages.remove(key);
                if (!image.isNull()) {
                    m_pageImages.insert(key, image);
                    touchPageLru(key);
                }
                update();
            });
    m_docs.insert(path, state);
}

const QImage *CanvasWidget::ensureImage(const QString &path)
{
    auto it = m_images.find(path);
    if (it != m_images.end()) return &it.value();
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QImage image = reader.read();
    it = m_images.insert(path, image);
    return &it.value();
}

void CanvasWidget::requestPageImage(const QString &path, int page)
{
    if (path.isEmpty() || isImageSource(path)) return;
    const QString key = pageKey(path, page);
    if (m_pageImages.contains(key) || m_pendingPages.contains(key)) return;
    ensureSourceDoc(path);
    auto it = m_docs.find(path);
    if (it == m_docs.end() || !it.value().document || !it.value().renderer) return;
    if (it.value().document->status() != QPdfDocument::Status::Ready) return;
    if (page < 0 || page >= it.value().document->pageCount()) return;
    QSizeF points = it.value().document->pagePointSize(page);
    if (points.isEmpty()) return;
    qreal scale = kPageRenderScale;
    const qreal largest = qMax(points.width(), points.height()) * scale;
    if (largest > kMaxPageDimension) scale *= kMaxPageDimension / largest;
    const QSize target(qMax(1, qRound(points.width() * scale)),
                       qMax(1, qRound(points.height() * scale)));
    QPdfDocumentRenderOptions options;
    options.setScaledSize(target);
    m_pendingPages.insert(key);
    it.value().renderer->requestPage(page, target, options);
}

void CanvasWidget::touchPageLru(const QString &key)
{
    m_pageLru.removeAll(key);
    m_pageLru.append(key);
    while (m_pageLru.size() > kMaxPageImages) {
        const QString victim = m_pageLru.takeFirst();
        m_pageImages.remove(victim);
    }
}

QSizeF CanvasWidget::sourceExtent(const QString &path, int page)
{
    if (path.isEmpty()) return {};
    if (isImageSource(path)) {
        const QImage *image = ensureImage(path);
        return image && !image->isNull() ? QSizeF(image->size()) : QSizeF();
    }
    ensureSourceDoc(path);
    auto it = m_docs.constFind(path);
    if (it == m_docs.cend() || !it.value().document) return {};
    if (it.value().document->status() != QPdfDocument::Status::Ready) return {};
    if (page < 0 || page >= it.value().document->pageCount()) return {};
    return it.value().document->pagePointSize(page);
}

int CanvasWidget::sourcePageCount(const QString &path)
{
    if (path.isEmpty()) return 0;
    if (isImageSource(path)) return 1;
    ensureSourceDoc(path);
    auto it = m_docs.constFind(path);
    if (it == m_docs.cend() || !it.value().document) return 0;
    const QPdfDocument::Status status = it.value().document->status();
    if (status == QPdfDocument::Status::Error || status == QPdfDocument::Status::Null) return 0;
    return qMax(1, it.value().document->pageCount());
}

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
    painter.save();
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(250, 250, 248));
    painter.drawRect(target);

    if (isImageSource(object.sourcePath)) {
        const QImage *image = ensureImage(object.sourcePath);
        if (image && !image->isNull()) {
            const QRectF whole(QPointF(0, 0), QSizeF(image->size()));
            const QRectF crop = object.sourceRect.isEmpty() ? whole : object.sourceRect;
            painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
            painter.setClipRect(target);
            painter.drawImage(target, *image, crop);
        } else {
            QFont font(Theme::NoteFamily);
            font.setPixelSize(16);
            painter.setFont(font);
            painter.setPen(Theme::TextMuted);
            painter.drawText(target, Qt::AlignCenter, tr("Image unavailable"));
        }
    } else if (!object.sourcePath.isEmpty()) {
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
                    const QImage &image = imageIt.value();
                    const QRectF src(crop.x() * image.width() / points.width(),
                                     crop.y() * image.height() / points.height(),
                                     crop.width() * image.width() / points.width(),
                                     crop.height() * image.height() / points.height());
                    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
                    painter.setClipRect(target);
                    painter.drawImage(target, image, src);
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
    }

    painter.setPen(QPen(Theme::BorderHi, 1.0 / s));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(target);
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

void CanvasWidget::addTextObject()
{
    CanvasObject object;
    object.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    object.kind = QStringLiteral("text");
    object.text = QStringLiteral("New text");
    object.fontSize = 30;
    // Drop near the middle of what the author is looking at.
    const QPointF center = viewportToWorld(QPointF(width() / 2.0, height() / 2.0));
    object.w = qMin<qreal>(520, CanvasWork::kWidth - 80);
    object.x = qBound<qreal>(-200, center.x() - object.w / 2, CanvasWork::kWidth - 40);
    object.y = qMax<qreal>(0, center.y() - 60);
    object.h = 80;
    m_canvas.objects.append(object);
    m_selected = m_canvas.objects.size() - 1;
    const QRectF bounds = objectBounds(m_selected);
    indexObject(m_selected, bounds);
    recomputeContentHeight();
    emit selectionChanged();
    emit edited();
    update();
}

bool CanvasWidget::addSourceObject(const QString &path)
{
    if (path.isEmpty()) return false;
    const int pages = sourcePageCount(path);
    if (pages <= 0) {
        emit statusMessage(tr("Could not read that source."));
        return false;
    }
    CanvasObject object;
    object.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    object.kind = QStringLiteral("source");
    object.sourcePath = path;
    object.page = 0;
    const QSizeF extent = sourceExtent(path, 0);
    const qreal aspect = extent.height() > 0 ? extent.width() / extent.height() : 1.0;
    object.w = qMin<qreal>(560, CanvasWork::kWidth - 80);
    object.h = qMax<qreal>(120, object.w / qMax<qreal>(0.1, aspect));
    const QPointF center = viewportToWorld(QPointF(width() / 2.0, height() / 2.0));
    object.x = qBound<qreal>(-200, center.x() - object.w / 2, CanvasWork::kWidth - 40);
    object.y = qMax<qreal>(0, center.y() - object.h / 2);
    m_canvas.objects.append(object);
    if (!m_canvas.sources.contains(path)) m_canvas.sources.append(path);
    m_selected = m_canvas.objects.size() - 1;
    indexObject(m_selected, objectBounds(m_selected));
    recomputeContentHeight();
    emit selectionChanged();
    emit edited();
    update();
    return true;
}

void CanvasWidget::removeSelectedObject()
{
    if (!hasSelection()) return;
    const int index = m_selected;
    unindexObject(index, objectBounds(index));
    m_textCaches.remove(m_canvas.objects.at(index).id);
    m_canvas.objects.removeAt(index);
    m_selected = -1;
    // Indices after the removed object shifted: rebuild the small strip table.
    rebuildSpatialIndex();
    recomputeContentHeight();
    emit selectionChanged();
    emit edited();
    update();
}

void CanvasWidget::updateSelectedObject(const CanvasObject &object)
{
    if (!hasSelection()) return;
    const int index = m_selected;
    const QRectF oldBounds = objectBounds(index);
    unindexObject(index, oldBounds);
    const QString id = m_canvas.objects.at(index).id;
    CanvasObject next = object;
    next.id = id;
    next.w = qMax<qreal>(40, next.w);
    next.h = qMax<qreal>(30, next.h);
    m_canvas.objects[index] = next;
    if (next.kind == QLatin1String("text")) {
        ensureTextCache(next);
    } else {
        m_textCaches.remove(id);
    }
    indexObject(index, objectBounds(index));
    recomputeContentHeight();
    emit edited();
    update();
}

void CanvasWidget::addView()
{
    CanvasView view;
    view.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    view.centerX = m_centerX;
    view.centerY = m_centerY;
    view.zoom = m_zoom;
    m_canvas.views.append(view);
    m_routePos = m_canvas.views.size() - 1;
    m_exploring = false;
    recomputeContentHeight();
    emit viewsChanged();
    emit edited();
    emit statusMessage(tr("Recorded view %1").arg(m_canvas.views.size()));
    update();
}

void CanvasWidget::removeView(int index)
{
    if (index < 0 || index >= m_canvas.views.size()) return;
    m_canvas.views.removeAt(index);
    m_routePos = m_canvas.views.isEmpty() ? 0
        : qBound<qreal>(0, m_routePos, qreal(m_canvas.views.size() - 1));
    if (m_mode == Mode::Read && !m_exploring && !m_canvas.views.isEmpty()) applyRouteCamera();
    emit viewsChanged();
    emit edited();
    update();
}

void CanvasWidget::moveView(int from, int to)
{
    if (from < 0 || from >= m_canvas.views.size()) return;
    to = qBound(0, to, int(m_canvas.views.size()) - 1);
    if (from == to) return;
    m_canvas.views.move(from, to);
    if (m_mode == Mode::Read && !m_exploring && !m_canvas.views.isEmpty()) applyRouteCamera();
    emit viewsChanged();
    emit edited();
    update();
}

void CanvasWidget::goToView(int index, bool animate)
{
    if (index < 0 || index >= m_canvas.views.size()) return;
    stopCameraAnimation();
    m_routePos = index;
    m_exploring = false;
    const CanvasView &view = m_canvas.views.at(index);
    if (animate) {
        startCameraAnimation(QPointF(view.centerX, view.centerY), view.zoom);
    } else {
        setCamera(view.centerX, view.centerY, view.zoom);
    }
    update();
}

void CanvasWidget::overview()
{
    const qreal h = qMax<qreal>(1, contentHeight());
    const qreal padding = 36;
    const qreal cropW = qMax<qreal>(100, width() - padding * 2);
    const qreal cropH = qMax<qreal>(100, height() - padding * 2);
    const qreal scale = qMin(cropW / CanvasWork::kWidth, cropH / h);
    const qreal zoom = qBound<qreal>(kMinZoom, scale * CanvasWork::kWidth / qMax(1, width()), kMaxZoom);
    if (m_mode == Mode::Read) m_exploring = true;
    startCameraAnimation(QPointF(CanvasWork::kWidth / 2, h / 2), zoom);
    emit statusMessage(tr("Canvas overview"));
}

void CanvasWidget::resumeRoute()
{
    if (m_mode != Mode::Read) return;
    if (m_canvas.views.isEmpty()) {
        m_exploring = false;
        resetCamera();
        return;
    }
    m_exploring = false;
    const int index = qBound(0, qRound(m_routePos), int(m_canvas.views.size()) - 1);
    m_routePos = index;
    const CanvasView &view = m_canvas.views.at(index);
    startCameraAnimation(QPointF(view.centerX, view.centerY), view.zoom);
    update();
}

void CanvasWidget::applyRouteCamera()
{
    if (m_canvas.views.isEmpty()) return;
    const int n = int(m_canvas.views.size());
    const qreal pos = qBound<qreal>(0, m_routePos, qreal(n - 1));
    const int i = qMin(int(std::floor(pos)), n - 1);
    const int j = qMin(i + 1, n - 1);
    const qreal f = pos - i;
    const CanvasView &a = m_canvas.views.at(i);
    const CanvasView &b = m_canvas.views.at(j);
    m_centerX = a.centerX + (b.centerX - a.centerX) * f;
    m_centerY = a.centerY + (b.centerY - a.centerY) * f;
    m_zoom = qBound<qreal>(kMinZoom,
        std::exp(std::log(a.zoom) + (std::log(b.zoom) - std::log(a.zoom)) * f), kMaxZoom);
    m_cameraSet = true;
    update();
}

void CanvasWidget::setRoutePosition(qreal position)
{
    const qreal maxPos = m_canvas.views.isEmpty() ? 0 : qreal(m_canvas.views.size() - 1);
    m_routePos = qBound<qreal>(0, position, maxPos);
    stopCameraAnimation();
    if (m_mode == Mode::Read) {
        m_exploring = false;
        applyRouteCamera();
    }
    update();
}

void CanvasWidget::wheelEvent(QWheelEvent *event)
{
    const QPoint angle = event->angleDelta();
    if (m_mode == Mode::Read) {
        if (m_canvas.views.size() >= 2) {
            const qreal steps = angle.y() / 120.0;
            if (!qFuzzyIsNull(steps)) {
                stopCameraAnimation();
                m_exploring = false;
                setRoutePosition(m_routePos - steps * kRouteStep);
            }
        }
        event->accept();
        return;
    }
    if (event->modifiers() & Qt::ControlModifier) {
        const qreal steps = angle.y() / 120.0;
        if (!qFuzzyIsNull(steps)) {
            const QPointF cursor = event->position();
            const QPointF before = viewportToWorld(cursor);
            const qreal nextZoom = qBound<qreal>(kMinZoom, m_zoom * std::pow(1.12, steps), kMaxZoom);
            m_zoom = nextZoom;
            const qreal s = currentScale();
            // Keep the world point under the cursor fixed while zooming.
            m_centerX = before.x() - (cursor.x() - width() / 2.0) / s;
            m_centerY = before.y() - (cursor.y() - height() / 2.0) / s;
            update();
        }
        event->accept();
        return;
    }
    const qreal s = currentScale();
    const qreal dx = (event->modifiers() & Qt::ShiftModifier ? angle.y() : angle.x()) / 120.0;
    const qreal dy = (event->modifiers() & Qt::ShiftModifier ? 0 : angle.y()) / 120.0;
    m_centerX -= dx * 80.0 / s;
    m_centerY -= dy * 80.0 / s;
    update();
    event->accept();
}

void CanvasWidget::mousePressEvent(QMouseEvent *event)
{
    setFocus();
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    m_pressView = event->position();
    m_pressWorld = viewportToWorld(m_pressView);
    stopCameraAnimation();
    if (m_mode == Mode::Edit) {
        if (hasSelection()) {
            const QRectF bounds = objectBounds(m_selected);
            const QPointF handle = worldToViewport(bounds.bottomRight());
            if (QLineF(handle, m_pressView).length() <= kHandlePx) {
                m_drag = Drag::ResizeObject;
                m_dragStartW = m_canvas.objects.at(m_selected).w;
                m_dragStartH = m_canvas.objects.at(m_selected).h;
                m_dragOldBounds = bounds;
                m_dragObjectStart = QPointF(m_canvas.objects.at(m_selected).x,
                                            m_canvas.objects.at(m_selected).y);
                event->accept();
                return;
            }
        }
        const int hit = hitTestObject(m_pressWorld);
        if (hit >= 0) {
            m_selected = hit;
            m_drag = Drag::MoveObject;
            m_dragOldBounds = objectBounds(hit);
            m_dragObjectStart = QPointF(m_canvas.objects.at(hit).x, m_canvas.objects.at(hit).y);
            emit selectionChanged();
            update();
            event->accept();
            return;
        }
        if (m_selected >= 0) {
            m_selected = -1;
            emit selectionChanged();
        }
        m_drag = Drag::Pan;
        m_dragStartCenter = QPointF(m_centerX, m_centerY);
        event->accept();
        return;
    }
    // Read mode: dragging explores the same canvas without changing the route.
    m_drag = Drag::Pan;
    m_exploring = true;
    m_dragStartCenter = QPointF(m_centerX, m_centerY);
    update();
    event->accept();
}

void CanvasWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (m_drag == Drag::None) {
        QWidget::mouseMoveEvent(event);
        return;
    }
    const QPointF pos = event->position();
    if (m_drag == Drag::Pan) {
        const qreal s = currentScale();
        m_centerX = m_dragStartCenter.x() - (pos.x() - m_pressView.x()) / s;
        m_centerY = m_dragStartCenter.y() - (pos.y() - m_pressView.y()) / s;
        update();
        return;
    }
    if (!hasSelection()) {
        m_drag = Drag::None;
        return;
    }
    const int index = m_selected;
    const QPointF world = viewportToWorld(pos);
    const qreal oldBottom = objectBounds(index).bottom();
    unindexObject(index, m_dragOldBounds);
    CanvasObject &object = m_canvas.objects[index];
    if (m_drag == Drag::MoveObject) {
        object.x = m_dragObjectStart.x() + (world.x() - m_pressWorld.x());
        object.y = m_dragObjectStart.y() + (world.y() - m_pressWorld.y());
    } else {
        const qreal nextW = qMax<qreal>(40, m_dragStartW + (world.x() - m_pressWorld.x()));
        object.w = nextW;
        if (object.kind == QLatin1String("source")) {
            object.h = qMax<qreal>(30, m_dragStartH + (world.y() - m_pressWorld.y()));
        } else {
            m_textCaches.remove(object.id);
        }
    }
    const QRectF newBounds = objectBounds(index);
    m_dragOldBounds = newBounds;
    indexObject(index, newBounds);
    if (newBounds.bottom() > oldBottom) m_contentHeight = qMax(m_contentHeight, newBounds.bottom() + 160);
    update();
    event->accept();
}

void CanvasWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_drag != Drag::None) {
        const Drag finished = m_drag;
        m_drag = Drag::None;
        if (finished == Drag::MoveObject || finished == Drag::ResizeObject) {
            recomputeContentHeight();
            emit edited();
        }
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void CanvasWidget::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton) return;
    const QPointF world = viewportToWorld(event->position());
    if (m_mode == Mode::Edit) {
        const int hit = hitTestObject(world);
        if (hit >= 0) {
            if (m_selected != hit) {
                m_selected = hit;
                emit selectionChanged();
            }
            const CanvasObject &object = m_canvas.objects.at(hit);
            if (object.kind == QLatin1String("source")) {
                emit followSourceRequested(object.sourcePath, object.page, object.sourceRect);
            }
            update();
            event->accept();
            return;
        }
    } else {
        // Read mode: double-click opens the live source window full-screen;
        // closing it returns to this exact canvas camera.
        const int stored = m_selected;
        const int hit = hitTestObject(world);
        if (hit >= 0) {
            const CanvasObject &object = m_canvas.objects.at(hit);
            if (object.kind == QLatin1String("source")) {
                emit followSourceRequested(object.sourcePath, object.page, object.sourceRect);
                event->accept();
                return;
            }
        }
        m_selected = stored;
    }
}

void CanvasWidget::keyPressEvent(QKeyEvent *event)
{
    if (m_mode == Mode::Read) {
        if (event->key() == Qt::Key_PageDown || event->key() == Qt::Key_Space) {
            const int next = qMin(int(m_canvas.views.size()) - 1, int(std::floor(m_routePos)) + 1);
            if (next >= 0) goToView(next, true);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_PageUp) {
            const int prev = qMax(0, int(std::ceil(m_routePos)) - 1);
            if (!m_canvas.views.isEmpty()) goToView(prev, true);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Home && !m_canvas.views.isEmpty()) {
            goToView(0, true);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_End && !m_canvas.views.isEmpty()) {
            goToView(int(m_canvas.views.size()) - 1, true);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape && m_exploring) {
            resumeRoute();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal) {
            m_exploring = true;
            startCameraAnimation(QPointF(m_centerX, m_centerY), m_zoom * 1.15, 160);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Minus) {
            m_exploring = true;
            startCameraAnimation(QPointF(m_centerX, m_centerY), m_zoom / 1.15, 160);
            event->accept();
            return;
        }
    }
    if (m_mode == Mode::Edit && hasSelection()) {
        if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            removeSelectedObject();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Escape) {
            m_selected = -1;
            emit selectionChanged();
            update();
            event->accept();
            return;
        }
        qreal dx = 0, dy = 0;
        const qreal step = (event->modifiers() & Qt::ShiftModifier) ? 10.0 : 1.0;
        if (event->key() == Qt::Key_Left) dx = -step;
        else if (event->key() == Qt::Key_Right) dx = step;
        else if (event->key() == Qt::Key_Up) dy = -step;
        else if (event->key() == Qt::Key_Down) dy = step;
        if (dx != 0 || dy != 0) {
            const int index = m_selected;
            const QRectF oldBounds = objectBounds(index);
            unindexObject(index, oldBounds);
            m_canvas.objects[index].x += dx;
            m_canvas.objects[index].y += dy;
            indexObject(index, objectBounds(index));
            recomputeContentHeight();
            emit edited();
            update();
            event->accept();
            return;
        }
    }
    QWidget::keyPressEvent(event);
}
