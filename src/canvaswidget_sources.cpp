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
        m_grayPageImages.remove(victim);
    }
}

QSizeF CanvasWidget::sourceExtent(const QString &path, int page)
{
    if (path.isEmpty()) return {};
    if (isImageSource(path)) {
        const QImage *image = ensureImage(path);
        return image && !image->isNull() ? QSizeF(image->size()) : QSizeF();
    }
    if (!isPdfSource(path)) {
        return QFileInfo::exists(path) ? QSizeF(4, 3) : QSizeF();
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
    if (isImageSource(path)) {
        const QImage *image = ensureImage(path);
        return image && !image->isNull() ? 1 : 0;
    }
    if (!isPdfSource(path)) return QFileInfo(path).isFile() ? 1 : 0;
    ensureSourceDoc(path);
    auto it = m_docs.constFind(path);
    if (it == m_docs.cend() || !it.value().document) return 0;
    const QPdfDocument::Status status = it.value().document->status();
    if (status == QPdfDocument::Status::Error || status == QPdfDocument::Status::Null) return 0;
    return qMax(1, it.value().document->pageCount());
}
