#pragma once

#include "canvasstore.h"
#include "anchor.h"

#include <QColor>
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QWidget>

#include <memory>

class HistoryStore;
class QTabletEvent;
class QPdfDocument;
class QPdfPageRenderer;
class QTextLayout;

// A 1080-logical-unit-wide Canvas Work: free-placed text and live source
// windows (PDF page regions / images, never frozen crops), plus an ordered
// list of camera views. In Read mode scrolling physically moves the canvas
// between those views; the reader can explore the overview and resume.
class CanvasWidget : public QWidget
{
    Q_OBJECT
public:
    enum class Mode { Edit, Read };
    enum class Tool { Select, Draw, Erase };
    enum class BrushStyle { Pen, Marker, Highlighter };

    explicit CanvasWidget(QWidget *parent = nullptr);
    ~CanvasWidget() override;

    void setCanvas(const CanvasWork &canvas);
    const CanvasWork &canvas() const { return m_canvas; }

    void setMode(Mode mode);
    Mode mode() const { return m_mode; }

    // Native illustration tools: freehand brush strokes are stored as vector
    // strokes inside Drawing objects; erasing removes individual strokes.
    void setTool(Tool tool);
    Tool tool() const { return m_tool; }
    void setBrush(const QColor &color, qreal width, qreal opacity = 1.0);
    QColor brushColor() const { return m_brushColor; }
    qreal brushWidth() const { return m_brushWidth; }
    qreal brushOpacity() const { return m_brushOpacity; }
    void setBrushStyle(BrushStyle style);
    BrushStyle brushStyle() const { return m_brushStyle; }
    void setPressureEnabled(bool enabled);
    bool pressureEnabled() const { return m_pressureEnabled; }
    // Maps raw tablet pressure 0..1 to [pressureMin, 1] for capturing strokes.
    void setPressureMin(qreal fraction);
    qreal pressureMin() const { return m_pressureMin; }
    // Exponential stabilizer: 0 = raw input, 0.9 = heavy smoothing.
    void setSmoothing(qreal fraction);
    qreal smoothing() const { return m_smoothing; }
    // Canonical display list of the in-progress stroke (empty when idle);
    // used by tests to prove live preview and final geometry are identical.
    QJsonObject activeStrokeDisplay() const;

    bool hasSelection() const;
    CanvasObject selectedObject() const;
    QVector<int> selectionIndices() const; // editable multi-selection
    void selectObjects(const QVector<QString> &ids);
    void updateSelectedObject(const CanvasObject &object);
    void addTextObject();
    void addLabelObject();
    void addShapeObject(const QString &shape);
    void addVisualObject(const QString &visualKind);
    void addDrawingObject();
    void clearSelectedStrokes();
    bool hasCanvasBoard() const;
    void clearCanvasBoard();
    bool addSourceObject(const QString &path, const SourceInfo &info = SourceInfo(),
                         const QString &relatedLibraryId = {});
    void removeSelectedObject();

    // Editable composition operations. All stay vector/data on the canvas.
    bool groupSelection();
    int ungroupSelection();
    void alignSelection(int mode);      // 0 left,1 hcenter,2 right,3 top,4 vcenter,5 bottom
    void distributeSelection(int axis); // 0 horizontal, 1 vertical
    void bringToFront();
    void sendToBack();
    void bringForward();
    void sendBackward();
    void applyMaskToSelection(const QString &mask);
    int nextCalloutNumber() const;

    // Undo/redo covers every canvas edit (objects, links, groups, views).
    // When a HistoryStore is attached, history persists across restarts.
    void setHistoryStore(HistoryStore *store);
    void setCanvasStore(CanvasStore *store);
    CanvasStore *canvasStore() const { return m_canvasStore; }
    enum class SourceVerificationState { Unverified, Verifying, Verified, Failed };
    QStringList sourceProblems() const { return m_sourceProblems; }
    SourceVerificationState sourceVerificationState() const { return m_verificationState; }
    // Explicit synchronous re-check (used by tests/author actions); normal
    // Canvas opening verifies asynchronously so the GUI never hashes files on
    // the open/paint path.
    void refreshSourceVerification();
    void flushHistory();
    bool restoreHistoryRevision(qint64 revisionId);

    // Curated stages / retained alternatives.
    bool captureStage(const QString &name, const QString &role, const QString &decision,
                      bool showInProcess, const QByteArray &snapshotBytes = QByteArray(),
                      QString *error = nullptr);
    bool updateStage(const CanvasStage &stage);
    bool removeStage(const QString &id);
    bool moveStage(const QString &id, int delta);
    bool retainSelectionAlternative(const QString &name, const QString &status,
                                    const QString &decision, bool showInProcess,
                                    QString *error = nullptr);
    bool updateAlternative(const CanvasAlternative &alternative);
    bool removeAlternative(const QString &id);
    bool promoteAlternative(const QString &id, QString *error = nullptr);
    QString selectionGroupId() const;
    bool canUndo() const;
    bool canRedo() const;
    void undo();
    void redo();
    void setTitle(const QString &title);

    // Source metadata for the inspector/follower.
    QSizeF sourceExtent(const QString &path, int page); // PDF points / image pixels
    int sourcePageCount(const QString &path);

    // Explicit observation -> decision support links.
    bool addSupportLink(const QString &fromId, const QString &toId, const QString &label);
    // Generic link accept: validates endpoints and evidence locator, fills the
    // source-library/revision identity from the placed Source, then records
    // one undoable link. Associations stay loose; anchor/region are evidence.
    bool addCanvasLink(const CanvasLink &input);
    int removeLinksForSelected();
    bool selectedHasLinks() const;
    bool selectedCanLink() const;

    // Directed view path.
    void addView();
    // Drag-capture mode: left-dragging a rectangle on the canvas records it
    // as the next view. Stays enabled across captures until explicitly exited.
    void setViewCaptureEnabled(bool enabled);
    bool viewCaptureEnabled() const { return m_captureView; }
    void addViewFromWorldRect(const QRectF &worldRect);
    void removeView(int index);
    void moveView(int from, int to);
    bool renameView(int index, const QString &name);
    bool reframeView(int index); // record the current camera into an existing view
    // Scene-content changes retain the camera; this acknowledges the current
    // scene without breaking the framing. Broken frames must be reframed.
    bool acknowledgeViewScene(int index);
    // Effective zoom for the current viewport (viewport-aspect fit for views
    // authored with an intended frame; legacy views keep their stored zoom).
    qreal effectiveViewZoom(const CanvasView &view) const;
    int currentRouteView() const; // nearest view on the route, -1 without views
    const QVector<CanvasView> &views() const { return m_canvas.views; }
    void goToView(int index, bool animate = true);
    void overview();
    void resumeRoute();
    void pauseRoute();
    void setRoutePosition(qreal position);
    qreal routePosition() const { return m_routePos; }
    bool exploring() const { return m_exploring; }

    // Camera access (also used by tests/benchmarks).
    QPointF cameraCenter() const { return QPointF(m_centerX, m_centerY); }
    qreal cameraZoom() const { return m_zoom; }
    qreal cameraScale() const;
    QPointF worldToViewport(const QPointF &world) const;
    QPointF viewportToWorld(const QPointF &view) const;
    void fitWorldRect(const QRectF &worldRect);
    // Multiply the zoom, keeping the world point under `cursor` fixed
    // (Ctrl+wheel and pinch).
    void zoomAround(const QPointF &cursor, qreal factor);

signals:
    void edited();
    void viewsChanged();
    void selectionChanged();
    void followSourceRequested(const QString &path, int page, const QRectF &sourceRect);
    void evidenceLinkActivated(const CanvasLink &link);
    void viewCaptureChanged(bool enabled);
    void toolChanged(int tool);
    void exploringChanged(bool exploring);
    // Emitted only when the nearest route view changes (not per scroll step).
    void routeViewChanged(int index);
    void editRequested(); // Edit-mode double-click on a non-source object
    void statusMessage(const QString &message);
    void historyChanged();
    void historyRestored();
    void sourceVerificationChanged(bool ok, const QStringList &problems);

protected:
    bool event(QEvent *event) override; // touchpad pinch (native zoom gesture)
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void tabletEvent(QTabletEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    struct TextCache
    {
        QString text;
        QString family;
        qreal fontSize = 0;
        qreal width = 0;
        bool bold = false;
        bool italic = false;
        int align = 0;
        std::shared_ptr<QTextLayout> layout;
        qreal height = 0;
    };
    struct SourceDoc
    {
        QPdfDocument *document = nullptr;
        QPdfPageRenderer *renderer = nullptr;
    };

    static constexpr qreal kStripHeight = 256.0;
    static constexpr int kMaxPageImages = 8;

    bool isImageSource(const QString &path) const;
    bool isPdfSource(const QString &path) const;
    QString pageKey(const QString &path, int page) const;
    int objectIndexForId(const QString &id) const;
    bool activateLinkInRead(int index);
    void setExploring(bool exploring);
    void paintLinks(QPainter &painter);
    const TextCache &ensureTextCache(const CanvasObject &object);
    QRectF objectLocalRect(int index); // upright box, as tall as its text
    QRectF objectBounds(int index);    // what it covers on the sheet
    // Viewport position of the turning handle, and the edge point it hangs from.
    QPointF rotateHandle(int index, QPointF *edge = nullptr);
    void rebuildSpatialIndex();
    void unindexObject(int index, const QRectF &bounds);
    void indexObject(int index, const QRectF &bounds);
    void recomputeContentHeight();
    QString computeViewFrameSignature(const CanvasView &view);
    QString computeViewContentSignature(const CanvasView &view);
    void populateViewIntent(CanvasView &view);
    QRectF currentVisibleWorldRect() const;
    void refreshViewStaleness();
    QPointF viewCenter(const CanvasView &view) const;
    int hitTestObject(const QPointF &worldPoint);
    QVector<int> visibleObjects(const QRectF &worldRect);

    void ensureSourceDoc(const QString &path);
    const QImage *ensureImage(const QString &path);
    void requestPageImage(const QString &path, int page);
    void touchPageLru(const QString &key);
    void clearSourceCaches();

    void paintTextObject(QPainter &painter, const CanvasObject &object);
    void paintSourceObject(QPainter &painter, const CanvasObject &object);
    void paintShapeObject(QPainter &painter, const CanvasObject &object);
    void paintConnectorObject(QPainter &painter, const CanvasObject &object);
    void paintVisualObject(QPainter &painter, const CanvasObject &object);
    void paintDrawingObject(QPainter &painter, const CanvasObject &object);
    void paintDraftStroke(QPainter &painter);
    void paintBrushCursor(QPainter &painter);
    void clearVisualCache(const QString &id = {});
    void paintSelection(QPainter &painter);
    void paintCalloutBadge(QPainter &painter, const QRectF &bounds, int number) const;
    bool connectorEndpoints(const CanvasObject &object, QPointF *from, QPointF *to);
    QString groupIdForObject(const QString &objectId) const;
    void selectOnly(int index);
    void toggleSelection(int index);
    void selectGroupOf(int index);
    bool selectionContainsId(const QString &id) const;
    QRectF selectionBounds();
    QPointF snappedMoveDelta(const QRectF &proposed, const QSet<int> &moving);
    void reindexSelected();
    int primaryIndex() const;
    void paintRouteHud(QPainter &painter);
    void paintViewCapture(QPainter &painter);
    struct HistoryEntry
    {
        CanvasWork canvas;
        QStringList selection;
        QString primaryId;
    };
    HistoryEntry currentHistoryEntry() const;
    void pushHistoryState(const HistoryEntry &entry);
    // Discrete commands never coalesce, even when they share a label. Only
    // continuous gestures (drag move/resize) pass coalesce=true.
    void pushUndoSnapshot(const QString &summary = QStringLiteral("Canvas edit"),
                          bool coalesce = false);
    void clampObjectToSheet(CanvasObject &object) const;
    void restoreHistoryEntry(const HistoryEntry &entry);
    // False, leaving the canvas as it is, when the snapshot can't be read.
    bool restoreFromCanvasBytes(const QByteArray &bytes);
    CanvasWork canvasFromSnapshot(const QByteArray &bytes) const;
    void flushPendingHistory();
    HistoryEntry m_dragBefore;
    bool m_dragChanged = false;
    HistoryStore *m_history = nullptr;
    CanvasStore *m_canvasStore = nullptr;
    QString m_pendingHistorySummary;
    bool m_pendingHistory = false;

    QPointF viewportSize() const;
    qreal currentScale() const;
    void resetCamera();
    void setCamera(qreal centerX, qreal centerY, qreal zoom);
    void startCameraAnimation(const QPointF &center, qreal zoom, int durationMs = 260);
    void stopCameraAnimation();
    void tickCameraAnimation();
    void applyRouteCamera();
    qreal contentHeight() const { return m_contentHeight; }
    qreal viewWidthVisible() const;

    CanvasWork m_canvas;
    Mode m_mode = Mode::Edit;
    int m_selected = -1;
    qreal m_centerX = CanvasWork::kWidth / 2;
    qreal m_centerY = 360;
    qreal m_zoom = 1.0;
    qreal m_contentHeight = 1440;
    bool m_cameraSet = false;

    // Spatial index: canvas y strips -> object indices.
    QHash<int, QVector<int>> m_strips;
    QHash<QString, int> m_objectIndexById;
    QHash<QString, TextCache> m_textCaches;
    struct DrawingTile
    {
        qreal scale = 0;
        QImage image;
        quint64 lastUsed = 0;
    };
    struct VisualCacheEntry
    {
        QString visualKind;
        qreal w = 0;
        qreal h = 0;
        qreal scale = 0;
        QImage image;
        // Cheap invalidation key for cached native drawing strokes.
        int strokeCount = 0;
        int pointCount = 0;
        QString firstColor;
        qreal firstWidth = 0;
        qreal firstOpacity = 0;
        QPointF firstPoint;
        QPointF lastPoint;
        // Canonical stroke display list and world-space tiles rendered at the
        // scale needed by the current viewport (crisp during close zoom).
        QJsonObject drawingDisplay;
        QHash<quint64, DrawingTile> drawingTiles;
        qint64 drawingTileBytes = 0;
    };
    QHash<QString, VisualCacheEntry> m_visualCache;
    quint64 m_drawingCacheTick = 0;
    QStringList m_sourceProblems;
    SourceVerificationState m_verificationState = SourceVerificationState::Unverified;
    int m_verificationSerial = 0;
    void startSourceVerification();

    // Sources rendered live.
    QHash<QString, SourceDoc> m_docs;
    QHash<QString, QImage> m_images;
    QHash<QString, QImage> m_pageImages;
    QHash<QString, QImage> m_grayImages;
    QHash<QString, QImage> m_grayPageImages;
    QList<QString> m_pageLru;
    QSet<QString> m_pendingPages;
    QSet<QString> m_selectionIds; // multi-selection; m_selected is the primary
    QHash<int, QPointF> m_dragStartPositions;

    // Mouse / tablet interaction.
    enum class Drag { None, Pan, MoveObject, ResizeObject, RotateObject, DrawStroke, EraseStroke };
    Drag m_drag = Drag::None;
    Tool m_tool = Tool::Select;
    QColor m_brushColor;
    qreal m_brushWidth = 4.0;
    qreal m_brushOpacity = 1.0;
    QVector<QPointF> m_draftStrokePoints; // world coordinates
    QVector<qreal> m_draftStrokePressures;
    QString m_drawTargetId;               // selected drawing panel receiving the stroke
    BrushStyle m_brushStyle = BrushStyle::Pen;
    bool m_pressureEnabled = true;
    qreal m_pressureMin = 0.35;
    qreal m_smoothing = 0.35;
    bool m_draftStraight = false;
    bool m_draftUsesPressure = false;
    bool m_tabletActive = false;
    QPointF m_hoverView;
    bool m_hoverInside = false;
    qreal mappedPressure(qreal raw) const;
    struct DraftTargetPlan
    {
        int index = -1;
        bool board = true;
        QRectF oldBounds;
        QRectF newBounds;
    };
    DraftTargetPlan planDraftTarget() const;
    // The draft in the target's upright frame (a turned panel), else as drawn.
    QVector<QPointF> draftPoints() const;
    CanvasStroke draftStrokeForBounds(const QRectF &bounds) const;
    CanvasObject draftPreviewObject() const;
    bool beginDraftStroke(const QPointF &world, qreal pressure = 1.0,
                          bool straight = false);
    void extendDraftStroke(const QPointF &world, qreal pressure = 1.0);
    void endDraftStroke();
    void eraseStrokeAt(const QPointF &world);
    int canvasBoardIndex() const;
    QPointF m_pressView;
    QPointF m_pressWorld;
    QPointF m_dragStartCenter;
    QPointF m_dragObjectStart; // object x,y at press
    qreal m_dragStartW = 0;
    qreal m_dragStartRotation = 0;
    qreal m_dragStartAngle = 0; // degrees, pointer about the pivot
    qreal m_dragStartH = 0;
    QRectF m_dragOldBounds;
    QPointF m_pressCameraCenter;
    qreal m_pressCameraZoom = 1.0;
    bool m_pressWasExploring = false;
    bool m_linkActivatedOnPress = false;
    QString m_pressFocusId;

    // Reading route.
    void notifyRouteView();
    qreal m_routePos = 0;
    int m_lastRouteView = -1;
    bool m_exploring = false;
    QString m_focusedLinkObject; // Read-mode evidence reveal
    bool m_captureView = false;
    bool m_capturingView = false;
    QPointF m_captureStartWorld;
    QPointF m_captureCurrentWorld;

    // Camera animation.
    QVector<HistoryEntry> m_undoHistory;
    QVector<HistoryEntry> m_redoHistory;
    QTimer *m_animTimer = nullptr;
    QElapsedTimer m_animClock;
    bool m_animating = false;
    int m_animDuration = 260;
    qreal m_animFromX = 0, m_animFromY = 0, m_animFromZoom = 1;
    qreal m_animToX = 0, m_animToY = 0, m_animToZoom = 1;
};
