#include "sourceexcursion.h"

#include "findbar.h"
#include "ocr.h"
#include "pinchzoom.h"
#include "sourcepane.h"
#include "theme.h"

#include <QAction>
#include <QApplication>
#include <QDesktopServices>
#include <QFileInfo>
#include <QGraphicsPixmapItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QKeySequence>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>

namespace {
class ImageInspectView : public QGraphicsView
{
public:
    ImageInspectView(const QImage &image, const QRectF &cropPixels, QWidget *parent)
        : QGraphicsView(parent)
        , m_scene(new QGraphicsScene(this))
    {
        setScene(m_scene);
        setRenderHint(QPainter::Antialiasing, true);
        setRenderHint(QPainter::SmoothPixmapTransform, true);
        setDragMode(QGraphicsView::ScrollHandDrag);
        setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
        setResizeAnchor(QGraphicsView::AnchorViewCenter);
        setFrameShape(QFrame::NoFrame);
        setBackgroundBrush(Theme::SourceBg);
        m_pixmap = m_scene->addPixmap(QPixmap::fromImage(image));
        m_pixmap->setTransformationMode(Qt::SmoothTransformation);
        m_scene->setSceneRect(0, 0, image.width(), image.height());
        if (!cropPixels.isEmpty()) {
            QPen pen(Theme::Warning);
            pen.setWidthF(2.0);
            pen.setCosmetic(true);
            QGraphicsRectItem *rect = m_scene->addRect(
                cropPixels, pen, QBrush(QColor(255, 214, 64, 45)));
            rect->setZValue(10);
        }
    }

    void fitImage()
    {
        if (!m_pixmap) return;
        fitInView(m_pixmap, Qt::KeepAspectRatio);
        m_fit = true;
    }

    void actualSize()
    {
        resetTransform();
        m_fit = false;
    }

    void zoomBy(qreal factor)
    {
        const qreal current = transform().m11();
        const qreal next = current * factor;
        if (next < 0.02 || next > 40.0) return;
        scale(factor, factor);
        m_fit = false;
    }

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QGraphicsView::resizeEvent(event);
        if (m_fit && m_pixmap) fitInView(m_pixmap, Qt::KeepAspectRatio);
    }

    void wheelEvent(QWheelEvent *event) override
    {
        if (event->modifiers() & Qt::ControlModifier) {
            if (!qFuzzyIsNull(PinchZoom::wheelSteps(event))) {
                zoomBy(PinchZoom::wheelFactor(event, 1.15));
            }
            event->accept();
            return;
        }
        QGraphicsView::wheelEvent(event);
    }

    bool viewportEvent(QEvent *event) override
    {
        const qreal factor = PinchZoom::gestureFactor(event);
        if (factor > 0) {
            // AnchorUnderMouse keeps the pinched point under the fingers.
            zoomBy(factor);
            event->accept();
            return true;
        }
        return QGraphicsView::viewportEvent(event);
    }

private:
    QGraphicsScene *m_scene = nullptr;
    QGraphicsPixmapItem *m_pixmap = nullptr;
    bool m_fit = true;
};

QPushButton *toolButton(const QString &text, const QString &tip, QWidget *parent)
{
    auto *button = new QPushButton(text, parent);
    button->setObjectName(QStringLiteral("Ghost"));
    button->setToolTip(tip);
    button->setCursor(Qt::PointingHandCursor);
    button->setFocusPolicy(Qt::NoFocus);
    return button;
}
} // namespace

SourceExcursionDialog::SourceExcursionDialog(const QString &path, const QImage &image,
                                             const QSizeF &extent, const QRectF &sourceCrop,
                                             int page, HistoryStore *history,
                                             QWidget *parent)
    : QDialog(parent)
    , m_path(path)
{
    setModal(true);
    setWindowTitle(tr("Source · %1").arg(QFileInfo(path).fileName()));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);

    auto *top = new QHBoxLayout;
    top->setSpacing(6);
    auto *back = toolButton(tr("← Back to canvas"), tr("Return to the exact canvas camera (Esc)"), this);
    top->addWidget(back);
    auto *name = new QLabel(QFileInfo(path).fileName(), this);
    name->setObjectName(QStringLiteral("Section"));
    top->addWidget(name);
    top->addStretch(1);

    auto *openOriginal = toolButton(tr("Open original ↗"),
                                    tr("Open the source copy in the system application "
                                       "for surveys, measurements or model inspection"), this);
    connect(openOriginal, &QPushButton::clicked, this, [this] {
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(m_path))) {
            QMessageBox::warning(this, tr("Open original"),
                                 tr("Could not open %1 in the system application.").arg(m_path));
        }
    });
    connect(back, &QPushButton::clicked, this, &QDialog::accept);

    const QString suffix = QFileInfo(path).suffix().toLower();
    const bool nativeSource = suffix == QLatin1String("pdf") || suffix == QLatin1String("epub")
        || suffix == QLatin1String("html") || suffix == QLatin1String("htm")
        || suffix == QLatin1String("txt") || suffix == QLatin1String("md")
        || Ocr::isImagePath(path);
    if (nativeSource) {
        // Source continuity: a Canvas Source window opens the real Source
        // surface (selection, marks, search, Liquid, page navigation and
        // history) at the same identity and page/region, not a dead image.
        auto *pane = new SourcePane(this);
        m_sourcePane = pane;
        pane->setHistoryStore(history);
        pane->setExcursionMode(true);
        pane->loadNoteDocuments({path}, false);
        pane->setSourcesExpanded(false);
        pane->select(0);
        if (history) {
            // Marks history is content-addressed by source bytes inside the
            // pane; passing the shared store keeps undo/redo consistent.
        }
        layout->addWidget(pane, 1);
        auto *findBar = new FindBar(pane);
        connect(pane, &SourcePane::findCount, findBar, &FindBar::setCount);
        connect(pane, &SourcePane::findRequested, this, [pane, findBar] {
            findBar->open(pane->selectedTextForFind());
        });
        connect(findBar, &FindBar::queryChanged, this, [pane](const QString &query) {
            pane->find(query, 0);
        });
        connect(findBar, &FindBar::next, this, [pane, findBar] {
            pane->find(findBar->query(), 1);
        });
        connect(findBar, &FindBar::previous, this, [pane, findBar] {
            pane->find(findBar->query(), -1);
        });
        connect(findBar, &FindBar::closed, pane, &SourcePane::clearFind);
        auto *findAction = new QAction(this);
        findAction->setShortcut(QKeySequence::Find);
        findAction->setShortcutContext(Qt::WindowShortcut);
        connect(findAction, &QAction::triggered, this, [pane, findBar] {
            findBar->open(pane->selectedTextForFind());
        });
        addAction(findAction);
        if (suffix == QLatin1String("pdf")) {
            QTimer::singleShot(0, pane, [pane, page, sourceCrop] {
                pane->focusRegion(page, sourceCrop);
            });
        }
        const QRect screen = QApplication::primaryScreen()
            ? QApplication::primaryScreen()->availableGeometry() : QRect(0, 0, 1200, 800);
        resize(qMin(qBound(760, int(screen.width() * 0.86), 1500), screen.width() - 40),
               qMin(qBound(560, int(screen.height() * 0.86), 1000), screen.height() - 60));
        return;
    }

    if (image.isNull() || extent.isEmpty()) {
        top->addWidget(openOriginal);
        layout->addLayout(top);
        auto *message = new QLabel(
            tr("Myelin does not render this source format in a canvas window.\n"
               "Open the original to inspect it, compare it with the canvas, and return here."),
            this);
        message->setAlignment(Qt::AlignCenter);
        message->setWordWrap(true);
        QPalette pal = message->palette();
        pal.setColor(QPalette::WindowText, Theme::TextDim);
        message->setPalette(pal);
        layout->addWidget(message, 1);
        const QRect screen = QApplication::primaryScreen()
            ? QApplication::primaryScreen()->availableGeometry() : QRect(0, 0, 1000, 700);
        resize(qMin(560, screen.width() - 80), qMin(260, screen.height() - 120));
        return;
    }

    QRectF cropPixels;
    if (!sourceCrop.isEmpty() && extent.width() > 0 && extent.height() > 0) {
        const qreal sx = image.width() / extent.width();
        const qreal sy = image.height() / extent.height();
        cropPixels = QRectF(sourceCrop.x() * sx, sourceCrop.y() * sy,
                            sourceCrop.width() * sx, sourceCrop.height() * sy)
                         .intersected(QRectF(0, 0, image.width(), image.height()));
    }
    auto *view = new ImageInspectView(image, cropPixels, this);
    auto *fit = toolButton(tr("Fit"), tr("Fit the whole source in the window"), this);
    auto *actual = toolButton(tr("1:1"), tr("Actual pixels"), this);
    auto *zoomOut = toolButton(tr("−"), tr("Zoom out (Ctrl+wheel)"), this);
    auto *zoomIn = toolButton(tr("+"), tr("Zoom in (Ctrl+wheel)"), this);
    connect(fit, &QPushButton::clicked, view, &ImageInspectView::fitImage);
    connect(actual, &QPushButton::clicked, view, &ImageInspectView::actualSize);
    connect(zoomOut, &QPushButton::clicked, view, [view] { view->zoomBy(1.0 / 1.25); });
    connect(zoomIn, &QPushButton::clicked, view, [view] { view->zoomBy(1.25); });
    top->addWidget(fit);
    top->addWidget(actual);
    top->addWidget(zoomOut);
    top->addWidget(zoomIn);
    top->addWidget(openOriginal);
    layout->addLayout(top);
    layout->addWidget(view, 1);

    const QRect screen = QApplication::primaryScreen()
        ? QApplication::primaryScreen()->availableGeometry() : QRect(0, 0, 1200, 800);
    const int w = qBound(640, int(screen.width() * 0.86), 1400);
    const int h = qBound(480, int(screen.height() * 0.86), 960);
    resize(qMin(w, screen.width() - 40), qMin(h, screen.height() - 60));
    view->fitImage();
    QTimer::singleShot(0, view, &ImageInspectView::fitImage);
}

void SourceExcursionDialog::showEvidenceAnchor(const Anchor &anchor)
{
    m_pendingAnchor = anchor;
    if (!m_sourcePane) return;
    SourcePane *pane = m_sourcePane;
    QTimer::singleShot(0, pane, [pane, anchor] {
        pane->showAnchor(anchor, AnchorStatus::Exact, 1);
    });
}


void SourceExcursionDialog::showSearchHit(const QString &path, int page, const QString &query,
                                          int start, int end, bool ocrDerived)
{
    m_pendingSearchPath = path;
    m_pendingSearchPage = page;
    m_pendingSearchQuery = query;
    m_pendingSearchStart = start;
    m_pendingSearchEnd = end;
    m_pendingSearchDerived = ocrDerived;
    m_hasPendingSearch = true;
    if (!m_sourcePane) return;
    SourcePane *pane = m_sourcePane;
    QTimer::singleShot(0, pane, [pane, path, page, query, start, end, ocrDerived] {
        pane->showSearchHit(path, page, query, start, end, ocrDerived);
    });
}
