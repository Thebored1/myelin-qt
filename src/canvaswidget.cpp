#include "canvaswidget.h"

#include "canvasvalidation.h"
#include "canvasvisuals.h"
#include "historystore.h"
#include "theme.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QThreadPool>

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
    QFont font(object.fontFamily.isEmpty() ? Theme::InterfaceFamily : object.fontFamily);
    font.setPixelSize(qMax(8, qRound(object.fontSize)));
    font.setBold(object.bold);
    font.setItalic(object.italic);
    // Inter reads the same without shaping and lays out faster; a face the
    // author picked keeps its kerning and ligatures.
    if (object.fontFamily.isEmpty()) font.setStyleStrategy(QFont::PreferNoShaping);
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
    setAttribute(Qt::WA_TabletTracking, true);
    m_brushColor = Theme::DefaultStroke;
    connect(Theme::Notifier::instance(), &Theme::Notifier::changed, this, [this] {
        m_textCaches.clear(); // laid out and painted with the old colours
        m_visualCache.clear();
        update();
    });
    m_animTimer->setInterval(16);
    connect(m_animTimer, &QTimer::timeout, this, &CanvasWidget::tickCameraAnimation);
}

CanvasWidget::~CanvasWidget()
{
    clearSourceCaches();
}

void CanvasWidget::refreshSourceVerification()
{
    ++m_verificationSerial;
    QStringList problems;
    if (m_canvasStore) {
        m_canvasStore->ensureSourceHashes(m_canvas);
        CanvasValidation::verifyWorkSources(m_canvas, &problems);
    }
    const bool changed = problems != m_sourceProblems
        || m_verificationState != (problems.isEmpty() ? SourceVerificationState::Verified
                                                      : SourceVerificationState::Failed);
    m_sourceProblems = problems;
    m_verificationState = problems.isEmpty() ? SourceVerificationState::Verified
                                             : SourceVerificationState::Failed;
    if (changed) emit sourceVerificationChanged(problems.isEmpty(), problems);
    if (!problems.isEmpty()) {
        emit statusMessage(tr("Source verification failed — export blocked: %1")
                               .arg(problems.value(0)));
    }
    update();
}

void CanvasWidget::startSourceVerification()
{
    const int serial = ++m_verificationSerial;
    m_sourceProblems.clear();
    if (!m_canvasStore) {
        m_verificationState = SourceVerificationState::Unverified;
        update();
        return;
    }
    m_verificationState = SourceVerificationState::Verifying;
    update();
    const CanvasWork snapshot = m_canvas;
    QPointer<CanvasWidget> self(this);
    QThreadPool::globalInstance()->start([self, serial, snapshot]() {
        QStringList problems;
        CanvasValidation::verifyWorkSources(snapshot, &problems);
        if (!self) return;
        QMetaObject::invokeMethod(self.data(), [self, serial, problems]() {
            if (!self || serial != self->m_verificationSerial) return;
            self->m_sourceProblems = problems;
            self->m_verificationState = problems.isEmpty()
                ? SourceVerificationState::Verified : SourceVerificationState::Failed;
            emit self->sourceVerificationChanged(problems.isEmpty(), problems);
            if (!problems.isEmpty()) {
                emit self->statusMessage(tr("Source verification failed — export blocked: %1")
                                             .arg(problems.value(0)));
            }
            self->update();
        }, Qt::QueuedConnection);
    });
}

void CanvasWidget::clampObjectToSheet(CanvasObject &object) const
{
    object.w = qBound<qreal>(20, object.w, CanvasWork::kWidth);
    object.h = qMax<qreal>(20, object.h);
    if (object.isRotated()) {
        // Keep what the turned object covers on the sheet, where it can fit.
        const QRectF covered = object.worldBounds();
        if (covered.width() <= CanvasWork::kWidth) {
            object.x += qBound<qreal>(0, covered.left(), CanvasWork::kWidth - covered.width())
                - covered.left();
        }
        object.y += qMax<qreal>(0, covered.top()) - covered.top();
        return;
    }
    object.x = qBound<qreal>(0, object.x, CanvasWork::kWidth - object.w);
    object.y = qMax<qreal>(0, object.y);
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
    m_grayImages.clear();
    m_grayPageImages.clear();
    m_pageLru.clear();
    m_pendingPages.clear();
}

void CanvasWidget::setCanvas(const CanvasWork &canvas)
{
    if (m_history) flushPendingHistory();
    stopCameraAnimation();
    clearSourceCaches();
    const bool another = m_canvas.id != canvas.id;
    m_canvas = canvas;
    if (m_tool != Tool::Select) setTool(Tool::Select);
    if (m_canvasStore) m_canvasStore->ensureSourceHashes(m_canvas);
    m_undoHistory.clear();
    m_redoHistory.clear();
    m_dragChanged = false;
    m_pendingHistory = false;
    m_pendingHistorySummary.clear();
    m_selected = -1;
    m_selectionIds.clear();
    m_drag = Drag::None;
    m_draftStrokePoints.clear();
    m_draftStrokePressures.clear();
    m_draftUsesPressure = false;
    m_draftStraight = false;
    m_drawTargetId.clear();
    m_hoverInside = false;
    m_tabletActive = false;
    m_exploring = false;
    m_focusedLinkObject.clear();
    m_routePos = 0;
    m_textCaches.clear();
    m_visualCache.clear();
    m_objectIndexById.clear();
    m_cameraSet = false;
    recomputeContentHeight();
    rebuildSpatialIndex();
    // Another work starts at its own top, not where the last one was left.
    if (another && width() > 0) resetCamera();
    if (m_mode == Mode::Read && !m_canvas.views.isEmpty()) {
        setRoutePosition(0);
        applyRouteCamera();
    }
    if (m_history && !m_canvas.id.isEmpty()) {
        QJsonObject object = m_canvas.toJson();
        object.remove(QStringLiteral("modified"));
        const QByteArray live = QJsonDocument(object).toJson(QJsonDocument::Compact);
        if (!m_history->hasAny(QStringLiteral("canvas"), m_canvas.id)) {
            m_history->record(QStringLiteral("canvas"), m_canvas.id, live,
                              QStringLiteral("Initial canvas"));
        } else {
            const QByteArray current = m_history->currentSnapshot(QStringLiteral("canvas"),
                                                                   m_canvas.id);
            if (current.isEmpty()) {
                m_history->record(QStringLiteral("canvas"), m_canvas.id, live,
                                  QStringLiteral("Opened canvas"));
            } else if (current != live) {
                m_history->record(QStringLiteral("canvas"), m_canvas.id, live,
                                  QStringLiteral("Recovered canvas state"));
            }
        }
    }
    emit historyChanged();
    startSourceVerification();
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
    if (mode != Mode::Edit) setViewCaptureEnabled(false);
    stopCameraAnimation();
    const bool wasExploring = m_exploring;
    m_mode = mode;
    m_selected = -1;
    m_selectionIds.clear(); // a stale multi-selection must not survive Read
    m_drag = Drag::None;
    if (m_tool != Tool::Select) setTool(Tool::Select);
    m_draftStrokePoints.clear();
    m_draftStrokePressures.clear();
    m_draftUsesPressure = false;
    m_drawTargetId.clear();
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

void CanvasWidget::setTool(Tool tool)
{
    if (m_mode != Mode::Edit && tool != Tool::Select) return;
    if (m_tool == tool) return;
    if (tool != Tool::Select && m_captureView) setViewCaptureEnabled(false);
    if (m_drag == Drag::DrawStroke || m_drag == Drag::EraseStroke) {
        m_drag = Drag::None;
        m_dragChanged = false;
    }
    m_draftStrokePoints.clear();
    m_draftStrokePressures.clear();
    m_draftUsesPressure = false;
    m_drawTargetId.clear();
    m_tool = tool;
    if (m_tool == Tool::Select) unsetCursor();
    else setCursor(Qt::CrossCursor);
    emit toolChanged(int(m_tool));
    update();
}

void CanvasWidget::setBrush(const QColor &color, qreal width, qreal opacity)
{
    m_brushColor = color.isValid() ? color : Theme::DefaultStroke;
    m_brushWidth = qBound<qreal>(0.5, width, 64.0);
    m_brushOpacity = qBound<qreal>(0.0, opacity, 1.0);
    update();
}

void CanvasWidget::setBrushStyle(BrushStyle style)
{
    if (m_brushStyle == style) return;
    m_brushStyle = style;
    update();
}

void CanvasWidget::setPressureEnabled(bool enabled)
{
    if (m_pressureEnabled == enabled) return;
    m_pressureEnabled = enabled;
    update();
}

void CanvasWidget::setPressureMin(qreal fraction)
{
    m_pressureMin = qBound<qreal>(0.05, fraction, 1.0);
}

void CanvasWidget::setSmoothing(qreal fraction)
{
    m_smoothing = qBound<qreal>(0.0, fraction, 0.92);
}

qreal CanvasWidget::mappedPressure(qreal raw) const
{
    const qreal value = qBound<qreal>(0.0, raw, 1.0);
    if (m_brushStyle != BrushStyle::Pen || !m_pressureEnabled) return 1.0;
    return m_pressureMin + (1.0 - m_pressureMin) * value;
}

int CanvasWidget::canvasBoardIndex() const
{
    for (int i = 0; i < m_canvas.objects.size(); ++i) {
        const CanvasObject &object = m_canvas.objects.at(i);
        if (object.kind == QLatin1String("drawing") && object.canvasBoard) return i;
    }
    return -1;
}

bool CanvasWidget::hasCanvasBoard() const
{
    return canvasBoardIndex() >= 0;
}

bool CanvasWidget::hasSelection() const
{
    return m_selected >= 0 && m_selected < m_canvas.objects.size();
}

CanvasObject CanvasWidget::selectedObject() const
{
    const int index = primaryIndex();
    return index >= 0 ? m_canvas.objects.at(index) : CanvasObject();
}

const CanvasWidget::TextCache &CanvasWidget::ensureTextCache(const CanvasObject &object)
{
    TextCache &cache = m_textCaches[object.id];
    const qreal layoutWidth = qMax<qreal>(20, object.w - (object.callout > 0 ? 30 : 0));
    if (cache.layout && cache.text == object.text && cache.family == object.fontFamily && qFuzzyCompare(cache.fontSize, object.fontSize)
        && qFuzzyCompare(cache.width, layoutWidth) && cache.bold == object.bold
        && cache.italic == object.italic && cache.align == object.align) {
        return cache;
    }
    cache.text = object.text;
    cache.family = object.fontFamily;
    cache.fontSize = object.fontSize;
    cache.width = layoutWidth;
    cache.bold = object.bold;
    cache.italic = object.italic;
    cache.align = object.align;

    const QFont font = textFont(object);
    // QTextLayout breaks at a line separator, not at the newline that is stored.
    QString shown = object.text;
    shown.replace(QLatin1Char('\n'), QChar::LineSeparator);
    auto layout = std::make_shared<QTextLayout>(shown, font);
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
        line.setLineWidth(layoutWidth);
        line.setPosition(QPointF(0, y));
        y += line.height();
    }
    layout->endLayout();
    cache.layout = std::move(layout);
    cache.height = qMax(y, QFontMetricsF(font).height());
    return cache;
}

QRectF CanvasWidget::objectLocalRect(int index)
{
    if (index < 0 || index >= m_canvas.objects.size()) return {};
    const CanvasObject &object = m_canvas.objects.at(index);
    if (object.isTextLike()) {
        const TextCache &cache = ensureTextCache(object);
        return QRectF(object.x, object.y, object.w, qMax<qreal>(object.h, cache.height));
    }
    return object.bounds();
}

QPointF CanvasWidget::rotateHandle(int index, QPointF *edge)
{
    if (index < 0 || index >= m_canvas.objects.size()) return {};
    const CanvasObject &object = m_canvas.objects.at(index);
    const QRectF local = objectLocalRect(index);
    const qreal gap = kRotateHandleGapPx / qMax<qreal>(0.01, currentScale());
    QPointF from = worldToViewport(object.toWorld(QPointF(local.center().x(), local.top())));
    QPointF handle = worldToViewport(object.toWorld(QPointF(local.center().x(), local.top() - gap)));
    // At the top of the sheet the handle would sit out of view: hang it below.
    if (!QRectF(rect()).adjusted(4, 4, -4, -4).contains(handle)) {
        const QPointF below = worldToViewport(object.toWorld(
            QPointF(local.center().x(), local.bottom() + gap)));
        if (QRectF(rect()).adjusted(4, 4, -4, -4).contains(below)) {
            from = worldToViewport(object.toWorld(QPointF(local.center().x(), local.bottom())));
            handle = below;
        }
    }
    if (edge) *edge = from;
    return handle;
}

QRectF CanvasWidget::objectBounds(int index)
{
    if (index < 0 || index >= m_canvas.objects.size()) return {};
    const CanvasObject &object = m_canvas.objects.at(index);
    if (object.kind == QLatin1String("connector")) {
        QPointF a, b;
        if (connectorEndpoints(object, &a, &b)) {
            return QRectF(a, b).normalized().adjusted(-8, -8, 8, 8);
        }
    }
    const QRectF local = objectLocalRect(index);
    return object.isRotated() ? object.worldRect(local) : local;
}

int CanvasWidget::primaryIndex() const
{
    if (m_selected >= 0 && m_selected < m_canvas.objects.size()
        && m_selectionIds.contains(m_canvas.objects.at(m_selected).id)) {
        return m_selected;
    }
    const QVector<int> selected = selectionIndices();
    return selected.isEmpty() ? -1 : selected.first();
}

QVector<int> CanvasWidget::selectionIndices() const
{
    QVector<int> out;
    for (int i = 0; i < m_canvas.objects.size(); ++i) {
        if (m_selectionIds.contains(m_canvas.objects.at(i).id)) out.append(i);
    }
    if (out.isEmpty() && m_selected >= 0 && m_selected < m_canvas.objects.size()) {
        out.append(m_selected);
    }
    return out;
}

bool CanvasWidget::selectionContainsId(const QString &id) const
{
    return m_selectionIds.contains(id);
}

void CanvasWidget::selectObjects(const QVector<QString> &ids)
{
    m_selectionIds.clear();
    m_selected = -1;
    for (const QString &id : ids) {
        const int index = objectIndexForId(id);
        if (index < 0) continue;
        m_selectionIds.insert(id);
        m_selected = index;
    }
    emit selectionChanged();
    update();
}

QString CanvasWidget::groupIdForObject(const QString &objectId) const
{
    for (const CanvasGroup &group : m_canvas.groups) {
        if (group.objectIds.contains(objectId)) return group.id;
    }
    return {};
}

void CanvasWidget::selectOnly(int index)
{
    m_selectionIds.clear();
    m_selected = index;
    if (index >= 0 && index < m_canvas.objects.size()) {
        m_selectionIds.insert(m_canvas.objects.at(index).id);
    }
    emit selectionChanged();
    update();
}

void CanvasWidget::toggleSelection(int index)
{
    if (index < 0 || index >= m_canvas.objects.size()) return;
    const QString id = m_canvas.objects.at(index).id;
    if (m_selectionIds.contains(id)) {
        m_selectionIds.remove(id);
        if (m_selected == index) {
            const QVector<int> rest = selectionIndices();
            m_selected = rest.isEmpty() ? -1 : rest.first();
        }
    } else {
        m_selectionIds.insert(id);
        m_selected = index;
    }
    emit selectionChanged();
    update();
}

void CanvasWidget::selectGroupOf(int index)
{
    if (index < 0 || index >= m_canvas.objects.size()) return;
    const QString id = m_canvas.objects.at(index).id;
    const QString groupId = groupIdForObject(id);
    m_selectionIds.clear();
    m_selected = index;
    if (!groupId.isEmpty()) {
        for (const CanvasGroup &group : m_canvas.groups) {
            if (group.id == groupId) {
                for (const QString &member : group.objectIds) m_selectionIds.insert(member);
                break;
            }
        }
    } else {
        m_selectionIds.insert(id);
    }
    emit selectionChanged();
    update();
}

QRectF CanvasWidget::selectionBounds()
{
    QRectF bounds;
    for (int index : selectionIndices()) bounds = bounds.united(objectBounds(index));
    return bounds;
}

QPointF CanvasWidget::snappedMoveDelta(const QRectF &proposed, const QSet<int> &moving)
{
    const qreal threshold = 6.0;
    qreal dx = 0, dy = 0;
    qreal bestX = threshold + 1, bestY = threshold + 1;
    const qreal canvasLines[] = {0, CanvasWork::kWidth / 2, CanvasWork::kWidth};
    for (qreal line : canvasLines) {
        for (qreal edge : {proposed.left(), proposed.center().x(), proposed.right()}) {
            const qreal d = line - edge;
            if (qAbs(d) < bestX && qAbs(d) <= threshold) { bestX = qAbs(d); dx = d; }
        }
    }
    for (int i = 0; i < m_canvas.objects.size(); ++i) {
        if (moving.contains(i) || m_canvas.objects.at(i).canvasBoard) continue;
        const QRectF other = objectBounds(i);
        if (other.isEmpty()) continue;
        for (qreal line : {other.left(), other.center().x(), other.right()}) {
            for (qreal edge : {proposed.left(), proposed.center().x(), proposed.right()}) {
                const qreal d = line - edge;
                if (qAbs(d) < bestX && qAbs(d) <= threshold) { bestX = qAbs(d); dx = d; }
            }
        }
        for (qreal line : {other.top(), other.center().y(), other.bottom()}) {
            for (qreal edge : {proposed.top(), proposed.center().y(), proposed.bottom()}) {
                const qreal d = line - edge;
                if (qAbs(d) < bestY && qAbs(d) <= threshold) { bestY = qAbs(d); dy = d; }
            }
        }
    }
    return QPointF(dx, dy);
}

void CanvasWidget::reindexSelected()
{
    rebuildSpatialIndex();
}

bool CanvasWidget::connectorEndpoints(const CanvasObject &object, QPointF *from, QPointF *to)
{
    if (!from || !to) return false;
    const int fromIndex = objectIndexForId(object.fromId);
    const int toIndex = objectIndexForId(object.toId);
    const bool validFrom = fromIndex >= 0
        && m_canvas.objects.at(fromIndex).kind != QLatin1String("connector");
    const bool validTo = toIndex >= 0
        && m_canvas.objects.at(toIndex).kind != QLatin1String("connector");
    if (validFrom && validTo) {
        const QRectF a = objectLocalRect(fromIndex);
        const QRectF b = objectLocalRect(toIndex);
        *from = m_canvas.objects.at(fromIndex).toWorld(
            QPointF(a.left() + object.fromPort.x() * a.width(),
                    a.top() + object.fromPort.y() * a.height()));
        *to = m_canvas.objects.at(toIndex).toWorld(
            QPointF(b.left() + object.toPort.x() * b.width(),
                    b.top() + object.toPort.y() * b.height()));
        return true;
    }
    if (fromIndex >= 0 && toIndex >= 0) return false;
    const QRectF b = object.bounds();
    if (object.points.size() >= 2) {
        *from = QPointF(b.left() + object.points.first().x() * b.width(),
                        b.top() + object.points.first().y() * b.height());
        *to = QPointF(b.left() + object.points.last().x() * b.width(),
                      b.top() + object.points.last().y() * b.height());
        return true;
    }
    if (!object.fromId.isEmpty() && !object.toId.isEmpty()) return false;
    *from = b.topLeft();
    *to = b.bottomRight();
    return true;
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
        const qreal extra = m_canvas.objects.at(i).canvasBoard ? 0.0 : 160.0;
        bottom = qMax(bottom, objectBounds(i).bottom() + extra);
    }
    for (const CanvasView &view : m_canvas.views) {
        const QPointF center = viewCenter(view);
        bottom = qMax(bottom, center.y() + 300.0);
    }
    m_contentHeight = bottom;
    refreshViewStaleness();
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
    const qreal tolerance = 5.0 / qMax<qreal>(0.25, currentScale());
    auto it = m_strips.constFind(strip);
    if (it != m_strips.cend()) {
        for (int index : it.value()) {
            if (index <= best) continue;
            const CanvasObject &object = m_canvas.objects.at(index);
            if (object.kind == QLatin1String("drawing")) {
                if (objectBounds(index).adjusted(-tolerance, -tolerance,
                                                tolerance, tolerance).contains(worldPoint)
                    && drawingHitTest(object, object.toLocal(worldPoint), tolerance)) {
                    best = index;
                }
            } else if (object.isRotated()
                           ? objectLocalRect(index).contains(object.toLocal(worldPoint))
                           : objectBounds(index).contains(worldPoint)) {
                best = index;
            }
        }
    }
    return best;
}
