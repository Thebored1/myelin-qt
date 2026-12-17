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

namespace {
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
    m_focusedLinkObject.clear();
    m_routePos = 0;
    m_textCaches.clear();
    m_objectIndexById.clear();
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

bool CanvasWidget::isPdfSource(const QString &path) const
{
    return QFileInfo(path).suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0;
}

int CanvasWidget::objectIndexForId(const QString &id) const
{
    return m_objectIndexById.value(id, -1);
}

QString CanvasWidget::pageKey(const QString &path, int page) const
{
    return path + QChar(0x1f) + QString::number(page);
}


void CanvasWidget::setMode(Mode mode)
{
    if (m_mode == mode) return;
    stopCameraAnimation();
    const bool wasExploring = m_exploring;
    m_mode = mode;
    m_selected = -1;
    m_drag = Drag::None;
    m_exploring = false;
    m_focusedLinkObject.clear();
    emit selectionChanged();
    if (wasExploring) emit exploringChanged(false);
    if (m_mode == Mode::Read && !m_canvas.views.isEmpty()) {
        m_routePos = qBound<qreal>(0, m_routePos, qreal(m_canvas.views.size() - 1));
        goToView(qBound(0, qRound(m_routePos), int(m_canvas.views.size()) - 1), true);
    } else {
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
    m_objectIndexById.clear();
    for (int i = 0; i < m_canvas.objects.size(); ++i) {
        m_objectIndexById.insert(m_canvas.objects.at(i).id, i);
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
