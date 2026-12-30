// Canvas command surface: the Insert / Compose / Curate header menus, the
// shared shortcut actions, right-click menus for the canvas and its views
// list, the mode-aware header + permanent selection sidebar, and the curated
// stage / alternative flows.
//
// Every command is a QAction created once. Menus are filled once; their
// enabled state is refreshed when they open (aboutToShow) or when the
// selection changes, never per paint or mouse move.

#include "mainwindow.h"

#include "inwindow.h"
#include "canvascuration.h"
#include "canvasstore.h"
#include "canvaswidget.h"
#include "historystore.h"

#include <QAction>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>

namespace {

void popupBelow(QMenu *menu, QPushButton *button)
{
    menu->popup(button->mapToGlobal(QPoint(0, button->height())));
}

} // namespace

void MainWindow::setupCanvasMenus(QPushButton *insertButton, QPushButton *composeButton,
                                  QPushButton *curateButton)
{
    // Shared actions. Shortcuts live on the canvas with WidgetShortcut so they
    // fire only while the canvas has focus (never while typing a title).
    auto make = [this](const char *key, const QString &text,
                       const QList<QKeySequence> &keys, std::function<void()> run) {
        auto *action = new QAction(text, m_canvas);
        if (!keys.isEmpty()) {
            action->setShortcuts(keys);
            action->setShortcutContext(Qt::WidgetShortcut);
            action->setShortcutVisibleInContextMenu(true);
            m_canvas->addAction(action);
        }
        connect(action, &QAction::triggered, this, [this, run] {
            if (!m_canvas) return;
            run();
            updateCanvasActions();
            m_canvas->setFocus();
        });
        m_canvasActions.insert(QLatin1String(key), action);
        return action;
    };
    make("edit", tr("Edit…"), {QKeySequence(Qt::Key_F2)}, [this] { editCanvasObject(); });
    make("delete", tr("Delete"), {QKeySequence(QKeySequence::Delete)},
         [this] { m_canvas->removeSelectedObject(); });
    make("selectAll", tr("Select all"), {QKeySequence(QKeySequence::SelectAll)}, [this] {
        QVector<QString> ids;
        ids.reserve(m_canvas->canvas().objects.size());
        for (const CanvasObject &object : m_canvas->canvas().objects) {
            if (!object.canvasBoard) ids.append(object.id);
        }
        m_canvas->selectObjects(ids);
    });
    make("group", tr("Group"), {QKeySequence(QStringLiteral("Ctrl+G"))},
         [this] { m_canvas->groupSelection(); });
    make("ungroup", tr("Ungroup"), {QKeySequence(QStringLiteral("Ctrl+Shift+G"))},
         [this] { m_canvas->ungroupSelection(); });
    // Shift+] arrives as '}' on most layouts; accept both spellings.
    make("front", tr("Bring to front"),
         {QKeySequence(QStringLiteral("Ctrl+Shift+]")), QKeySequence(QStringLiteral("Ctrl+}"))},
         [this] { m_canvas->bringToFront(); });
    make("forward", tr("Bring forward"), {QKeySequence(QStringLiteral("Ctrl+]"))},
         [this] { m_canvas->bringForward(); });
    make("backward", tr("Send backward"), {QKeySequence(QStringLiteral("Ctrl+["))},
         [this] { m_canvas->sendBackward(); });
    make("back", tr("Send to back"),
         {QKeySequence(QStringLiteral("Ctrl+Shift+[")), QKeySequence(QStringLiteral("Ctrl+{"))},
         [this] { m_canvas->sendToBack(); });
    make("link", tr("Link to an observation…"), {}, [this] { linkCanvasObject(); });
    make("unlink", tr("Remove support links"), {}, [this] { unlinkCanvasObject(); });
    make("retain", tr("Retain selection as alternative…"), {},
         [this] { retainCanvasAlternative(); });
    make("captureStage", tr("Capture stage…"), {}, [this] { captureCanvasStage(); });

    // ---- Insert ----
    auto *insertMenu = new QMenu(insertButton);
    insertMenu->addAction(tr("Text"), this, [this] {
        m_canvas->addTextObject();
        m_canvas->setFocus();
    });
    insertMenu->addAction(tr("Numbered callout label"), this, [this] {
        m_canvas->addLabelObject();
        m_canvas->setFocus();
    });
    QMenu *shapeMenu = insertMenu->addMenu(tr("Shape"));
    const QVector<QPair<QString, QString>> shapes{
        {tr("Rectangle"), QStringLiteral("rect")},
        {tr("Ellipse"), QStringLiteral("ellipse")},
        {tr("Frame"), QStringLiteral("frame")},
        {tr("Line"), QStringLiteral("line")},
        {tr("Arrow"), QStringLiteral("arrow")},
        {tr("Polygon"), QStringLiteral("polygon")},
        {tr("Connector"), QStringLiteral("connector")},
    };
    for (const auto &[label, shape] : shapes) {
        shapeMenu->addAction(label, this, [this, shape] {
            m_canvas->addShapeObject(shape);
            m_canvas->setFocus();
        });
    }
    QMenu *visualMenu = insertMenu->addMenu(tr("Structured visual"));
    const QVector<QPair<QString, QString>> visuals{
        {tr("Timeline"), QStringLiteral("timeline")},
        {tr("Matrix"), QStringLiteral("matrix")},
        {tr("Radar chart"), QStringLiteral("radar")},
        {tr("Map"), QStringLiteral("map")},
        {tr("Relational diagram"), QStringLiteral("relations")},
    };
    for (const auto &[label, kind] : visuals) {
        visualMenu->addAction(label, this, [this, kind] {
            m_canvas->addVisualObject(kind);
            m_canvas->setFocus();
        });
    }
    insertMenu->addAction(tr("Drawing (blank)"), this, [this] {
        m_canvas->addDrawingObject();
        m_canvas->setFocus();
    });
    insertMenu->addSeparator();
    insertMenu->addAction(tr("Live source…"), this, &MainWindow::addCanvasSource);
    m_canvasMenus.insert(QStringLiteral("insert"), insertMenu);
    connect(insertButton, &QPushButton::clicked, this,
            [insertButton, insertMenu] { popupBelow(insertMenu, insertButton); });

    // ---- Compose (selection geometry) ----
    auto *alignMenu = new QMenu(tr("Align"), this);
    const QVector<QPair<QString, int>> alignModes{
        {tr("Left edges"), 0}, {tr("Horizontal centers"), 1}, {tr("Right edges"), 2},
        {tr("Top edges"), 3}, {tr("Vertical middles"), 4}, {tr("Bottom edges"), 5}};
    for (const auto &[label, mode] : alignModes) {
        alignMenu->addAction(label, this, [this, mode] { m_canvas->alignSelection(mode); });
        if (mode == 2) alignMenu->addSeparator();
    }
    auto *distributeMenu = new QMenu(tr("Distribute"), this);
    distributeMenu->addAction(tr("Horizontally"), this, [this] { m_canvas->distributeSelection(0); });
    distributeMenu->addAction(tr("Vertically"), this, [this] { m_canvas->distributeSelection(1); });
    auto *orderMenu = new QMenu(tr("Order"), this);
    orderMenu->addAction(m_canvasActions.value(QStringLiteral("front")));
    orderMenu->addAction(m_canvasActions.value(QStringLiteral("forward")));
    orderMenu->addAction(m_canvasActions.value(QStringLiteral("backward")));
    orderMenu->addAction(m_canvasActions.value(QStringLiteral("back")));
    auto *maskMenu = new QMenu(tr("Mask"), this);
    for (const auto &[label, mask] : QVector<QPair<QString, QString>>{
             {tr("None"), QStringLiteral("none")},
             {tr("Rectangle"), QStringLiteral("rect")},
             {tr("Ellipse"), QStringLiteral("ellipse")},
             {tr("Polygon"), QStringLiteral("polygon")}}) {
        maskMenu->addAction(label, this, [this, mask] { m_canvas->applyMaskToSelection(mask); });
    }
    m_canvasMenus.insert(QStringLiteral("align"), alignMenu);
    m_canvasMenus.insert(QStringLiteral("distribute"), distributeMenu);
    m_canvasMenus.insert(QStringLiteral("order"), orderMenu);
    m_canvasMenus.insert(QStringLiteral("mask"), maskMenu);

    auto *composeMenu = new QMenu(composeButton);
    composeMenu->addAction(m_canvasActions.value(QStringLiteral("group")));
    composeMenu->addAction(m_canvasActions.value(QStringLiteral("ungroup")));
    composeMenu->addSeparator();
    composeMenu->addMenu(alignMenu);
    composeMenu->addMenu(distributeMenu);
    composeMenu->addMenu(orderMenu);
    composeMenu->addMenu(maskMenu);
    composeMenu->addSeparator();
    composeMenu->addAction(m_canvasActions.value(QStringLiteral("selectAll")));
    connect(composeMenu, &QMenu::aboutToShow, this, &MainWindow::updateCanvasActions);
    connect(composeButton, &QPushButton::clicked, this,
            [composeButton, composeMenu] { popupBelow(composeMenu, composeButton); });

    // ---- Curate (reader-visible process material) ----
    auto *curateMenu = new QMenu(curateButton);
    curateMenu->addAction(m_canvasActions.value(QStringLiteral("captureStage")));
    curateMenu->addAction(m_canvasActions.value(QStringLiteral("retain")));
    curateMenu->addSeparator();
    QAction *stagesAction = curateMenu->addAction(tr("Stages…"), this, &MainWindow::manageCanvasStages);
    QAction *compareAction = curateMenu->addAction(tr("Compare alternatives…"), this,
                                                   &MainWindow::compareCanvasAlternatives);
    QAction *pinAction = curateMenu->addAction(tr("Pin a revision from history…"), this,
                                               &MainWindow::openCanvasHistory);
    curateMenu->addSeparator();
    curateMenu->addAction(tr("Preview process view"), this, &MainWindow::openCanvasProcess);
    connect(curateMenu, &QMenu::aboutToShow, this, [this, stagesAction, compareAction, pinAction] {
        updateCanvasActions();
        const CanvasWork &work = m_canvas->canvas();
        const int stages = int(work.stages.size());
        const int alternatives = int(work.alternatives.size());
        stagesAction->setText(stages ? tr("Stages (%1)…").arg(stages) : tr("Stages…"));
        compareAction->setText(alternatives ? tr("Compare alternatives (%1)…").arg(alternatives)
                                            : tr("Compare alternatives…"));
        compareAction->setEnabled(alternatives > 0);
        pinAction->setEnabled(m_history && m_history->isOpen());
    });
    connect(curateButton, &QPushButton::clicked, this,
            [curateButton, curateMenu] { popupBelow(curateMenu, curateButton); });

    m_canvas->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_canvas, &QWidget::customContextMenuRequested, this, &MainWindow::showCanvasContextMenu);
    connect(m_canvas, &CanvasWidget::editRequested, this, &MainWindow::editCanvasObject,
            Qt::QueuedConnection); // open the dialog after the double-click finishes
}

void MainWindow::updateCanvasModeChrome()
{
    if (!m_canvas) return;
    const bool read = m_canvas->mode() == CanvasWidget::Mode::Read;
    // Hide before show so the header never briefly holds both sets.
    for (QWidget *w : read ? m_canvasEditChrome : m_canvasReadChrome) w->setVisible(false);
    for (QWidget *w : read ? m_canvasReadChrome : m_canvasEditChrome) w->setVisible(true);
    if (m_canvasTitle) m_canvasTitle->setReadOnly(read);
}

void MainWindow::showCanvasContextMenu(const QPoint &pos)
{
    if (!m_canvas) return;
    updateCanvasActions();
    QMenu menu(this);
    auto act = [this](const char *key) { return m_canvasActions.value(QLatin1String(key)); };
    if (m_canvas->mode() == CanvasWidget::Mode::Read) {
        menu.addAction(tr("Overview"), this, [this] { m_canvas->overview(); });
        if (!m_canvas->views().isEmpty()) {
            menu.addAction(m_canvas->exploring() ? tr("Return to route") : tr("Free inspect"), this,
                           [this] {
                               if (m_canvas->exploring()) m_canvas->resumeRoute();
                               else m_canvas->pauseRoute();
                           });
        }
        menu.addSeparator();
        menu.addAction(tr("Process view"), this, &MainWindow::openCanvasProcess);
        menu.addAction(tr("Back to editing"), this, [this] { m_canvasModeButton->setChecked(false); });
    } else if (m_canvas->hasSelection()) {
        const int count = int(m_canvas->selectionIndices().size());
        menu.addAction(act("edit"));
        if (m_canvas->selectedCanLink()) menu.addAction(act("link"));
        if (m_canvas->selectedHasLinks()) menu.addAction(act("unlink"));
        menu.addSeparator();
        if (count >= 2) menu.addAction(act("group"));
        if (!m_canvas->selectionGroupId().isEmpty()) menu.addAction(act("ungroup"));
        if (count >= 2) menu.addMenu(m_canvasMenus.value(QStringLiteral("align")));
        if (count >= 3) menu.addMenu(m_canvasMenus.value(QStringLiteral("distribute")));
        menu.addMenu(m_canvasMenus.value(QStringLiteral("order")));
        if (m_canvas->selectedObject().kind == QLatin1String("source")) {
            menu.addMenu(m_canvasMenus.value(QStringLiteral("mask")));
        }
        menu.addSeparator();
        menu.addAction(act("retain"));
        menu.addSeparator();
        menu.addAction(act("delete"));
    } else {
        // Empty canvas area: insert, record the camera, select.
        for (QAction *a : m_canvasMenus.value(QStringLiteral("insert"))->actions()) menu.addAction(a);
        menu.addSeparator();
        menu.addAction(tr("Add view here"), this, [this] {
            m_canvas->addView();
            refreshCanvasViews();
            m_canvasViews->setCurrentRow(int(m_canvas->views().size()) - 1);
        });
        menu.addAction(act("selectAll"));
        menu.addSeparator();
        menu.addAction(act("captureStage"));
    }
    menu.exec(m_canvas->mapToGlobal(pos));
}

void MainWindow::showCanvasViewMenu(const QPoint &pos)
{
    if (!m_canvas || !m_canvasViews) return;
    QListWidgetItem *item = m_canvasViews->itemAt(pos);
    const bool composing = m_canvas->mode() == CanvasWidget::Mode::Edit;
    QMenu menu(this);
    if (item) {
        const int row = m_canvasViews->row(item);
        const int count = m_canvasViews->count();
        menu.addAction(tr("Go to view"), this, [this, row] { m_canvas->goToView(row, true); });
        if (composing) {
            menu.addAction(tr("Rename…"), this, [this, row] { renameCanvasView(row); });
            if (row < m_canvas->views().size() && m_canvas->views().at(row).sceneChanged
                && !m_canvas->views().at(row).frameBroken) {
                menu.addAction(tr("Acknowledge content change (keep camera)"), this, [this, row] {
                    m_canvas->acknowledgeViewScene(row);
                    m_canvasViews->setCurrentRow(row);
                });
            }
            menu.addAction(tr("Update to current camera"), this, [this, row] {
                m_canvas->reframeView(row);
                m_canvasViews->setCurrentRow(row);
            });
            menu.addSeparator();
            QAction *up = menu.addAction(tr("Move earlier"), this, [this, row] {
                m_canvas->moveView(row, row - 1);
                m_canvasViews->setCurrentRow(row - 1);
            });
            up->setEnabled(row > 0);
            QAction *down = menu.addAction(tr("Move later"), this, [this, row] {
                m_canvas->moveView(row, row + 1);
                m_canvasViews->setCurrentRow(row + 1);
            });
            down->setEnabled(row + 1 < count);
            menu.addSeparator();
            menu.addAction(tr("Remove view"), this, [this, row] { m_canvas->removeView(row); });
        }
    } else if (composing) {
        menu.addAction(tr("Add view from current camera"), this, [this] {
            m_canvas->addView();
            refreshCanvasViews();
            m_canvasViews->setCurrentRow(int(m_canvas->views().size()) - 1);
        });
    }
    if (!menu.isEmpty()) menu.exec(m_canvasViews->viewport()->mapToGlobal(pos));
}

void MainWindow::renameCanvasView(int row)
{
    if (!m_canvas || row < 0 || row >= m_canvas->views().size()) return;
    bool ok = false;
    const QString name = InWindow::getText(
        this, tr("Name view"),
        tr("Name for view %1 (shown to readers; leave empty for “View %1”):").arg(row + 1),
        QLineEdit::Normal, m_canvas->views().at(row).name, &ok);
    if (!ok) return;
    m_canvas->renameView(row, name);
    m_canvasViews->setCurrentRow(row);
}

void MainWindow::captureCanvasStage()
{
    if (!m_canvas) return;
    QString name, role, decision;
    bool show = true;
    if (!promptStageMetadata(this, &name, &role, &decision, &show)) return;
    QString error;
    if (!m_canvas->captureStage(name, role, decision, show, QByteArray(), &error)) {
        InWindow::warning(this, tr("Capture stage"),
                             error.isEmpty() ? tr("Could not capture this stage.") : error);
        return;
    }
    saveCurrentCanvas();
    m_canvasStatus->setText(show ? tr("Captured stage “%1” — shown in the process view").arg(name)
                                 : tr("Captured stage “%1” — hidden from readers").arg(name));
}

void MainWindow::retainCanvasAlternative()
{
    if (!m_canvas || !m_canvas->hasSelection()) return;
    QString name, status, decision;
    bool show = true;
    if (!promptAlternativeMetadata(this, &name, &status, &decision, &show)) return;
    QString error;
    if (!m_canvas->retainSelectionAlternative(name, status, decision, show, &error)) {
        InWindow::warning(this, tr("Retain alternative"),
                             error.isEmpty() ? tr("Could not retain this selection.") : error);
        return;
    }
    saveCurrentCanvas();
    updateCanvasActions();
    m_canvasStatus->setText(tr("Retained “%1” as %2 — Curate → Compare alternatives to review")
                                .arg(name, CanvasCuration::alternativeStatusName(status).toLower()));
}

void MainWindow::compareCanvasAlternatives()
{
    if (!m_canvas || !m_canvases) return;
    const CanvasWork live = m_canvas->canvas();
    if (live.alternatives.isEmpty()) return; // the menu item is disabled
    AlternativeCompareDialog dialog(live, m_currentCanvasId, m_canvases, QString(), true,
        [this](const QString &id, QString *error) {
            if (!m_canvas) return false;
            const bool ok = m_canvas->promoteAlternative(id, error);
            if (ok) {
                saveCurrentCanvas();
                updateCanvasActions();
            }
            return ok;
        }, this);
    InWindow::exec(dialog);
    updateCanvasActions();
}

void MainWindow::manageCanvasStages()
{
    if (!m_canvas) return;
    StageManagerDialog dialog(m_canvas, [this] { openCanvasHistory(); }, this);
    InWindow::exec(dialog);
    saveCurrentCanvas();
    updateCanvasActions();
}

void MainWindow::openCanvasProcess()
{
    if (!m_canvas || !m_canvases) return;
    flushPendingSave();
    const CanvasWork live = m_canvas->canvas();
    CanvasProcessDialog dialog(live, m_currentCanvasId, m_canvases,
        [this](const QString &path, int page, const QRectF &rect) {
            showSourceExcursion(path, page, rect);
        }, this);
    InWindow::exec(dialog, InWindow::Style::Page);
}
