#include "mainwindow.h"

#include "markdowneditor.h"
#include "activitybar.h"
#include "documentstore.h"
#include "canvasstore.h"
#include "canvaswidget.h"
#include "canvasinspector.h"
#include "canvascuration.h"
#include "sourceexcursion.h"
#include "exporter.h"
#include "findbar.h"
#include "homewidgets.h"
#include "paperfetch.h"
#include "paragraphindex.h"
#include "searchindex.h"
#include "searchpalette.h"
#include "markdownrenderer.h"
#include "note.h"
#include "notestore.h"
#include "sourcepane.h"
#include "theme.h"
#include "windowchrome.h"

#include <QAction>
#include <QResizeEvent>
#include <functional>
#include <QMouseEvent>
#include <QPainter>
#include <QLocale>
#include <QGridLayout>
#include <QScrollArea>
#include <QStackedWidget>
#include <QFrame>
#include <QFontDatabase>
#include <QApplication>
#include <QInputDialog>
#include <QMenu>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QUrlQuery>
#include <QJsonObject>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QImageReader>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QPdfDocument>
#include <QPixmap>
#include <QScreen>
#include <QCloseEvent>
#include <QDir>
#include <QSettings>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QFont>
#include <QKeyEvent>
#include <QKeySequence>
#include <QShowEvent>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>
#include <QVector>

#include <algorithm>

#include "mainwindow_p.h"

using namespace MainWindowDetail;

namespace {
QWidget *makePane(QWidget *parent)
{
    auto *pane = new QWidget(parent);
    pane->setObjectName(QStringLiteral("Pane"));
    pane->setAttribute(Qt::WA_StyledBackground, true);
    Theme::framePane(pane);
    return pane;
}

QWidget *makeHeader(QWidget *parent, QHBoxLayout **layoutOut)
{
    auto *header = new QWidget(parent);
    header->setObjectName(QStringLiteral("PaneHeader"));
    header->setAttribute(Qt::WA_StyledBackground, true);
    header->setFixedHeight(40);
    auto *layout = new QHBoxLayout(header);
    layout->setContentsMargins(8, 6, 8, 6);
    layout->setSpacing(4);
    *layoutOut = layout;
    return header;
}

QPushButton *ghost(const QString &text, QWidget *parent, const QString &tip = {})
{
    auto *button = new QPushButton(text, parent);
    button->setObjectName(QStringLiteral("Ghost"));
    button->setCursor(Qt::PointingHandCursor);
    button->setToolTip(tip);
    return button;
}


} // namespace

void MainWindow::buildUi()
{
    auto *canvas = new QWidget(this);
    canvas->setObjectName(QStringLiteral("Canvas"));
    canvas->setAttribute(Qt::WA_StyledBackground, true);
    Theme::tint(canvas, Theme::ChromeBg);
    auto *canvasLayout = new QVBoxLayout(canvas);
    canvasLayout->setContentsMargins(0, 0, 0, 0);
    canvasLayout->setSpacing(0);

    // Top bar: brand mark, app name, menu-style labels, actions on the right.
    auto *topBar = new QWidget(canvas);
    topBar->setObjectName(QStringLiteral("TopBar"));
    topBar->setAttribute(Qt::WA_StyledBackground, true);
    topBar->setFixedHeight(40);
    auto *top = new QHBoxLayout(topBar);
    top->setContentsMargins(14, 0, 10, 0);
    top->setSpacing(6);
    auto *mark = new QLabel(QStringLiteral("✻"), topBar);
    mark->setObjectName(QStringLiteral("AppMark"));
    auto *name = new QLabel(tr("Myelin"), topBar);
    name->setObjectName(QStringLiteral("AppName"));
    top->addWidget(mark);
    top->addWidget(name);
    top->addSpacing(18);
    m_homeButton = ghost(tr("Home"), topBar, tr("Home: all work (Alt+Home)"));
    top->addWidget(m_homeButton);
    m_compactWorksButton = ghost(tr("☰ Works"), topBar,
                                 tr("Browse works and create new work"));
    m_compactWorksButton->setObjectName(QStringLiteral("CompactWorksButton"));
    m_compactWorksButton->setAccessibleName(tr("Browse works and create new work"));
    m_compactWorksButton->setVisible(false);
    top->addWidget(m_compactWorksButton);
    connect(m_compactWorksButton, &QPushButton::clicked, this, &MainWindow::showCompactWorksMenu);
    m_exportButton = ghost(tr("Export"), topBar, tr("Export the current note or Canvas work (Ctrl+Shift+E)"));
    auto *helpButton = ghost(tr("Help"), topBar, tr("Keyboard shortcuts (F1)"));
    auto *settingsButton = ghost(tr("Settings"), topBar);
    top->addWidget(m_exportButton);
    top->addWidget(settingsButton);
    top->addWidget(helpButton);
    top->addStretch(1);
    m_activity = new ActivityBar(topBar);
    m_activity->setMaximumWidth(340);
    m_activity->setFixedHeight(24);
    top->addWidget(m_activity);
    // The top bar is the window's title bar (VS Code style): window buttons
    // where the OS puts them, native traffic lights on macOS.
    WindowChrome::install(this, topBar, top);
    canvasLayout->addWidget(topBar);

    // Two screens: Home (sidebar and the notes table) and the note screen
    // (sources and editor). Only one is shown, so the hidden one costs
    // nothing to paint. Panels are rounded (Theme::RadiusPane) and float on
    // the frame with 8 px gaps.
    m_screens = new QStackedWidget(canvas);
    // Hidden screens (the canvas header is wide) must not impose the window's
    // minimum width; the visible screen still lays itself out normally.
    m_screens->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    canvasLayout->addWidget(m_screens, 1);

    auto *home = new QWidget(m_screens);
    auto *homeLayout = new QHBoxLayout(home);
    homeLayout->setContentsMargins(0, 0, 8, 8);
    homeLayout->setSpacing(0);

    auto *noteScreen = new QWidget(m_screens);
    auto *noteLayout = new QVBoxLayout(noteScreen);
    noteLayout->setContentsMargins(8, 0, 8, 8);
    auto *splitter = new QSplitter(Qt::Horizontal, noteScreen);
    noteLayout->addWidget(splitter);
    m_splitter = splitter;
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(8); // frame-coloured gaps between the panels
    m_screens->addWidget(home);
    m_screens->addWidget(noteScreen);
    m_homeScreen = home;
    m_noteScreen = noteScreen;

    // New work: a screen of its own, reached from Home, Ctrl+N or the
    // sidebar. One choice per action, centred on the same surface as Home.
    auto *newWorkScreen = new QWidget(m_screens);
    auto *newWorkLayout = new QVBoxLayout(newWorkScreen);
    newWorkLayout->setContentsMargins(8, 0, 8, 8);
    auto *newWorkPane = makePane(newWorkScreen);
    Theme::tint(newWorkPane, Theme::Surface);
    Theme::roundCorners(newWorkPane, Theme::Canvas);
    newWorkLayout->addWidget(newWorkPane);
    auto *newWorkBody = new QVBoxLayout(newWorkPane);
    newWorkBody->setContentsMargins(40, 32, 40, 32);
    newWorkBody->addStretch(1);

    auto *newWorkCard = new QWidget(newWorkPane);
    newWorkCard->setMaximumWidth(620);
    auto *cardLayout = new QVBoxLayout(newWorkCard);
    cardLayout->setContentsMargins(0, 0, 0, 0);
    cardLayout->setSpacing(8);

    auto *newWorkEyebrow = new QLabel(tr("NEW WORK"), newWorkCard);
    newWorkEyebrow->setObjectName(QStringLiteral("Section"));
    cardLayout->addWidget(newWorkEyebrow);
    cardLayout->addSpacing(4);

    auto *newWorkTitle = new QLabel(tr("What do you want to make?"), newWorkCard);
    QFont newWorkTitleFont = newWorkTitle->font();
    newWorkTitleFont.setPixelSize(30);
    newWorkTitle->setFont(newWorkTitleFont);
    cardLayout->addWidget(newWorkTitle);

    auto *newWorkHint = new QLabel(
        tr("A note is where you write. A document is a file you read on its own, "
           "with no note around it."),
        newWorkCard);
    newWorkHint->setWordWrap(true);
    QPalette newWorkHintPalette = newWorkHint->palette();
    newWorkHintPalette.setColor(QPalette::WindowText, Theme::TextDim);
    newWorkHint->setPalette(newWorkHintPalette);
    cardLayout->addWidget(newWorkHint);
    cardLayout->addSpacing(24);

    // Each choice is one large clickable card. Its title, explanation and
    // arrow are painted together, so they cannot overlap or drift apart when
    // the layout is squeezed.
    auto *noteChoice = new ChoiceCard(
        QStringLiteral("✎"), tr("Create note"), tr("Start from a blank page."), true,
        newWorkCard);
    m_newWorkNoteButton = noteChoice;
    cardLayout->addWidget(noteChoice);
    cardLayout->addSpacing(12);

    auto *documentChoice = new ChoiceCard(
        QStringLiteral("▤"), tr("Open document"),
        tr("Bring in a PDF, EPUB, HTML, Markdown, text or image file to read on its own."), false,
        newWorkCard);
    cardLayout->addWidget(documentChoice);
    cardLayout->addSpacing(12);

    auto *canvasChoice = new ChoiceCard(
        QStringLiteral("▦"), tr("Create canvas"),
        tr("Compose text and live source windows on a 1080-wide canvas, "
           "then direct the view path."), false,
        newWorkCard);
    cardLayout->addWidget(canvasChoice);
    cardLayout->addSpacing(24);

    auto *newWorkBack = ghost(tr("← Back to Home"), newWorkCard,
                              tr("Home: all work (Alt+Home)"));
    cardLayout->addWidget(newWorkBack, 0, Qt::AlignLeft);

    newWorkBody->addWidget(newWorkCard, 0, Qt::AlignHCenter);
    newWorkBody->addStretch(1);
    m_screens->addWidget(newWorkScreen);
    m_newWorkScreen = newWorkScreen;

    connect(noteChoice, &QAbstractButton::clicked, this, &MainWindow::createNote);
    connect(documentChoice, &QAbstractButton::clicked, this, &MainWindow::createDocumentFromFile);
    connect(canvasChoice, &QAbstractButton::clicked, this, &MainWindow::createCanvas);
    connect(newWorkBack, &QPushButton::clicked, this, &MainWindow::showHome);

    // Canvas screen: one 1080-wide sheet with live source windows, an ordered
    // view path on the right, and Edit/Read modes on the same widget.
    auto *canvasScreen = new QWidget(m_screens);
    auto *canvasScreenLayout = new QVBoxLayout(canvasScreen);
    canvasScreenLayout->setContentsMargins(8, 0, 8, 8);
    auto *canvasPane = makePane(canvasScreen);
    Theme::tint(canvasPane, Theme::EditorBg);
    Theme::roundCorners(canvasPane, Theme::Canvas);
    canvasScreenLayout->addWidget(canvasPane);
    auto *canvasPaneLayout = new QVBoxLayout(canvasPane);
    canvasPaneLayout->setContentsMargins(0, 0, 0, 0);
    canvasPaneLayout->setSpacing(0);
    QHBoxLayout *canvasHeader = nullptr;
    canvasPaneLayout->addWidget(makeHeader(canvasPane, &canvasHeader));
    m_canvasTitle = new QLineEdit(canvasPane);
    m_canvasTitle->setObjectName(QStringLiteral("Title"));
    m_canvasTitle->setPlaceholderText(tr("Untitled canvas"));
    m_canvasTitle->setFrame(false);
    QFont canvasTitleFont = m_canvasTitle->font();
    canvasTitleFont.setPointSizeF(canvasTitleFont.pointSizeF() + 1);
    m_canvasTitle->setFont(canvasTitleFont);
    canvasHeader->addWidget(m_canvasTitle, 1);
    auto canvasButton = [this, canvasPane](const QString &text, const QString &tip) {
        QPushButton *b = ghost(text, canvasPane, tip);
        b->setFocusPolicy(Qt::NoFocus);
        return b;
    };
    // Header is mode-aware: composing shows Insert / Compose / Curate and the
    // selection actions; reading shows only route navigation and Process.
    auto *insertButton = canvasButton(tr("+ Insert"),
        tr("Add text, a callout label, a vector shape, a structured visual or a live source"));
    auto *curateButton = canvasButton(tr("Curate"),
        tr("Stages and retained alternatives readers can inspect in the process view"));
    m_canvasViewsButton = canvasButton(tr("Views"),
        tr("Show the views list in the left sidebar and drag over the canvas to capture views"));
    m_canvasViewsButton->setCheckable(true);
    m_canvasDrawButton = canvasButton(tr("Draw"),
        tr("Native illustration: draw directly across the whole canvas with pressure-sensitive brushes"));
    m_canvasDrawButton->setCheckable(true);
    auto *addSourceButton = canvasButton(
        tr("+ Source"), tr("Add a PDF, image, survey, measurement or model source"));
    auto *composeButton = canvasButton(tr("Compose"), tr("Group, align, order, distribute or mask"));
    auto *undoButton = canvasButton(QStringLiteral("↶"), tr("Undo canvas edit (Ctrl+Z)"));
    auto *redoButton = canvasButton(QStringLiteral("↷"), tr("Redo canvas edit (Ctrl+Y / Ctrl+Shift+Z)"));
    auto *canvasHistoryButton = canvasButton(tr("History"),
                                             tr("View, restore or delete this canvas's history"));
    m_canvasProcessButton = canvasButton(
        tr("Process"),
        tr("Reader view: curated stages, rejected alternatives and native construction"));
    undoButton->setEnabled(false);
    redoButton->setEnabled(false);
    auto *overviewButton = canvasButton(tr("Overview"), tr("Fit the whole canvas; Esc resumes the route in Read mode"));
    m_canvasRouteButton = canvasButton(tr("Free inspect"), tr("Stop the route and inspect the canvas freely; Return restores your place"));
    m_canvasModeButton = canvasButton(tr("Read"), tr("Switch between composing and directed reading"));
    m_canvasModeButton->setCheckable(true);
    auto headerDivider = [canvasPane] {
        auto *line = new QWidget(canvasPane);
        line->setFixedSize(1, 18);
        line->setAutoFillBackground(true);
        Theme::tint(line, Theme::BorderHi);
        return line;
    };
    QWidget *editDivider = headerDivider();
    QWidget *modeDivider = headerDivider();
    canvasHeader->addWidget(addSourceButton);
    canvasHeader->addWidget(insertButton);
    canvasHeader->addWidget(composeButton);
    canvasHeader->addWidget(curateButton);
    canvasHeader->addWidget(m_canvasViewsButton);
    canvasHeader->addWidget(m_canvasDrawButton);
    canvasHeader->addWidget(editDivider);
    canvasHeader->addWidget(undoButton);
    canvasHeader->addWidget(redoButton);
    canvasHeader->addWidget(canvasHistoryButton);
    canvasHeader->addWidget(overviewButton);
    canvasHeader->addWidget(m_canvasRouteButton);
    canvasHeader->addWidget(m_canvasProcessButton);
    canvasHeader->addWidget(modeDivider);
    canvasHeader->addWidget(m_canvasModeButton);
    m_canvasEditChrome = {addSourceButton, insertButton, composeButton, curateButton,
                          m_canvasViewsButton, m_canvasDrawButton, editDivider, undoButton,
                          redoButton, canvasHistoryButton};
    m_canvasReadChrome = {m_canvasRouteButton, m_canvasProcessButton};
    auto *canvasBody = new QHBoxLayout;
    canvasBody->setContentsMargins(0, 0, 0, 0);
    canvasBody->setSpacing(0);

    // Permanent left rail: selection inspector or views list. Editing and
    // view capture both stay in this one sidebar; no separate right panel.
    auto *selectionSidebar = new QWidget(canvasPane);
    selectionSidebar->setObjectName(QStringLiteral("Pane"));
    selectionSidebar->setAttribute(Qt::WA_StyledBackground, true);
    selectionSidebar->setAccessibleName(tr("Selection inspector and views"));
    selectionSidebar->setFixedWidth(236);
    auto *sidebarHostLayout = new QVBoxLayout(selectionSidebar);
    sidebarHostLayout->setContentsMargins(0, 0, 0, 0);
    sidebarHostLayout->setSpacing(0);
    m_canvasSidebarStack = new QStackedWidget(selectionSidebar);
    sidebarHostLayout->addWidget(m_canvasSidebarStack);

    auto *selectionPage = new QWidget(m_canvasSidebarStack);
    auto *selectionLayout = new QVBoxLayout(selectionPage);
    selectionLayout->setContentsMargins(10, 10, 10, 10);
    selectionLayout->setSpacing(6);
    auto *selectionTitle = new QLabel(tr("SELECTION"), selectionPage);
    selectionTitle->setObjectName(QStringLiteral("Section"));
    selectionLayout->addWidget(selectionTitle);
    m_canvasSelectionHint = new QLabel(tr("Select an object to edit, link or remove it."),
                                       selectionPage);
    m_canvasSelectionHint->setWordWrap(true);
    {
        QPalette hintPal = m_canvasSelectionHint->palette();
        hintPal.setColor(QPalette::WindowText, Theme::TextMuted);
        m_canvasSelectionHint->setPalette(hintPal);
    }
    selectionLayout->addWidget(m_canvasSelectionHint);
    auto *selectionScroll = new QScrollArea(selectionPage);
    selectionScroll->setWidgetResizable(true);
    selectionScroll->setFrameShape(QFrame::NoFrame);
    selectionScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    selectionScroll->setMinimumHeight(160);
    selectionLayout->addWidget(selectionScroll, 1);
    auto *selectionActions = new QHBoxLayout;
    selectionActions->setSpacing(4);
    auto selectionButton = [this, selectionPage](const QString &text, const QString &tip) {
        QPushButton *button = ghost(text, selectionPage, tip);
        button->setFocusPolicy(Qt::NoFocus);
        button->setMinimumHeight(28);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        return button;
    };
    m_canvasLinkButton = selectionButton(tr("Link"), tr("Link the selected decision to an observation it relies on"));
    m_canvasUnlinkButton = selectionButton(tr("Unlink"), tr("Remove support links for the selected object"));
    m_canvasDeleteButton = selectionButton(tr("Delete"), tr("Delete the selected object (Del)"));
    m_canvasLinkButton->setEnabled(false);
    m_canvasUnlinkButton->setEnabled(false);
    m_canvasDeleteButton->setEnabled(false);
    selectionActions->addWidget(m_canvasLinkButton);
    selectionActions->addWidget(m_canvasUnlinkButton);
    selectionActions->addWidget(m_canvasDeleteButton);
    selectionLayout->addLayout(selectionActions);
    m_canvasSidebarStack->addWidget(selectionPage);

    auto *viewsPage = new QWidget(m_canvasSidebarStack);
    auto *viewsLayout = new QVBoxLayout(viewsPage);
    viewsLayout->setContentsMargins(10, 10, 10, 10);
    viewsLayout->setSpacing(6);
    auto *viewsTitle = new QLabel(tr("VIEWS · SCROLL ORDER"), viewsPage);
    viewsTitle->setObjectName(QStringLiteral("Section"));
    viewsLayout->addWidget(viewsTitle);
    auto *viewsHint = new QLabel(
        tr("Drag a rectangle on the canvas to capture each view. Capture stays active "
           "for the next drag. Click a view to fly there; double-click to name it; "
           "right-click to reframe. Click Views again to finish."),
        viewsPage);
    viewsHint->setWordWrap(true);
    QPalette viewsHintPal = viewsHint->palette();
    viewsHintPal.setColor(QPalette::WindowText, Theme::TextMuted);
    viewsHint->setPalette(viewsHintPal);
    viewsLayout->addWidget(viewsHint);
    m_canvasViewsHint = viewsHint;
    m_canvasViews = new QListWidget(viewsPage);
    m_canvasViews->setObjectName(QStringLiteral("CanvasViews"));
    m_canvasViews->setSelectionMode(QAbstractItemView::SingleSelection);
    m_canvasViews->setContextMenuPolicy(Qt::CustomContextMenu);
    m_canvasViews->setEditTriggers(QAbstractItemView::NoEditTriggers);
    viewsLayout->addWidget(m_canvasViews, 1);
    auto *viewButtons = new QHBoxLayout;
    viewButtons->setSpacing(4);
    auto *viewUpButton = canvasButton(tr("↑"), tr("Move the selected view earlier"));
    auto *viewDownButton = canvasButton(tr("↓"), tr("Move the selected view later"));
    auto *removeViewButton = canvasButton(tr("✕"), tr("Remove the selected view"));
    viewButtons->addStretch(1);
    viewButtons->addWidget(viewUpButton);
    viewButtons->addWidget(viewDownButton);
    viewButtons->addWidget(removeViewButton);
    viewsLayout->addLayout(viewButtons);
    m_canvasSidebarStack->addWidget(viewsPage);

    auto *drawPage = new QWidget(m_canvasSidebarStack);
    auto *drawLayout = new QVBoxLayout(drawPage);
    drawLayout->setContentsMargins(10, 10, 10, 10);
    drawLayout->setSpacing(6);
    auto *drawTitle = new QLabel(tr("DRAW · NATIVE ILLUSTRATION"), drawPage);
    drawTitle->setObjectName(QStringLiteral("Section"));
    drawLayout->addWidget(drawTitle);
    auto *drawHint = new QLabel(
        tr("Draw directly across the whole canvas; ink lives on the canvas drawing board, "
           "not in a box. Select an existing drawing panel first to add strokes to that panel. "
           "Shift constrains a straight line."), drawPage);
    drawHint->setWordWrap(true);
    QPalette drawHintPal = drawHint->palette();
    drawHintPal.setColor(QPalette::WindowText, Theme::TextMuted);
    drawHint->setPalette(drawHintPal);
    drawLayout->addWidget(drawHint);
    auto *drawTools = new QHBoxLayout;
    drawTools->setSpacing(4);
    m_canvasBrushButton = canvasButton(tr("Brush"), tr("Draw freehand strokes across the canvas"));
    m_canvasBrushButton->setCheckable(true);
    m_canvasBrushButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_canvasEraserButton = canvasButton(tr("Eraser"), tr("Erase individual strokes under the pointer"));
    m_canvasEraserButton->setCheckable(true);
    m_canvasEraserButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    drawTools->addWidget(m_canvasBrushButton);
    drawTools->addWidget(m_canvasEraserButton);
    drawLayout->addLayout(drawTools);
    m_canvasBrushStyle = new QComboBox(drawPage);
    m_canvasBrushStyle->addItem(tr("Pen · pressure width"), 0);
    m_canvasBrushStyle->addItem(tr("Marker · solid width"), 1);
    m_canvasBrushStyle->addItem(tr("Highlighter · translucent"), 2);
    drawLayout->addWidget(m_canvasBrushStyle);
    auto *colorButton = canvasButton(
        tr("Colour · %1").arg(Theme::AccentInk.name()), tr("Choose the brush colour"));
    colorButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    drawLayout->addWidget(colorButton);
    auto *widthRow = new QHBoxLayout;
    widthRow->setSpacing(6);
    auto *widthLabel = new QLabel(tr("Size"), drawPage);
    QPalette dim = widthLabel->palette();
    dim.setColor(QPalette::WindowText, Theme::TextDim);
    widthLabel->setPalette(dim);
    m_canvasBrushWidth = new QDoubleSpinBox(drawPage);
    m_canvasBrushWidth->setRange(0.5, 64.0);
    m_canvasBrushWidth->setDecimals(1);
    m_canvasBrushWidth->setSingleStep(0.5);
    m_canvasBrushWidth->setSuffix(QStringLiteral(" u"));
    m_canvasBrushWidth->setValue(4.0);
    widthRow->addWidget(widthLabel);
    widthRow->addWidget(m_canvasBrushWidth, 1);
    drawLayout->addLayout(widthRow);
    auto *opacityRow = new QHBoxLayout;
    opacityRow->setSpacing(6);
    auto *opacityLabel = new QLabel(tr("Opacity"), drawPage);
    opacityLabel->setPalette(dim);
    auto *opacitySpin = new QDoubleSpinBox(drawPage);
    opacitySpin->setRange(5.0, 100.0);
    opacitySpin->setDecimals(0);
    opacitySpin->setSingleStep(5.0);
    opacitySpin->setSuffix(QStringLiteral(" %"));
    opacitySpin->setValue(100.0);
    opacityRow->addWidget(opacityLabel);
    opacityRow->addWidget(opacitySpin, 1);
    drawLayout->addLayout(opacityRow);
    auto *pressureRow = new QHBoxLayout;
    pressureRow->setSpacing(6);
    m_canvasPressureBox = new QCheckBox(tr("Pressure"), drawPage);
    m_canvasPressureBox->setChecked(true);
    m_canvasPressureBox->setToolTip(tr("Use tablet pen pressure to vary stroke width (Pen only)"));
    pressureRow->addWidget(m_canvasPressureBox);
    pressureRow->addStretch(1);
    drawLayout->addLayout(pressureRow);
    auto *pressureMinRow = new QHBoxLayout;
    pressureMinRow->setSpacing(6);
    auto *pressureMinLabel = new QLabel(tr("Min width"), drawPage);
    pressureMinLabel->setPalette(dim);
    m_canvasPressureMin = new QDoubleSpinBox(drawPage);
    m_canvasPressureMin->setRange(5.0, 100.0);
    m_canvasPressureMin->setDecimals(0);
    m_canvasPressureMin->setSingleStep(5.0);
    m_canvasPressureMin->setSuffix(QStringLiteral(" %"));
    m_canvasPressureMin->setValue(35.0);
    m_canvasPressureMin->setToolTip(tr("Lightest tablet pressure still draws this fraction of the brush size"));
    pressureMinRow->addWidget(pressureMinLabel);
    pressureMinRow->addWidget(m_canvasPressureMin, 1);
    drawLayout->addLayout(pressureMinRow);
    auto *smoothRow = new QHBoxLayout;
    smoothRow->setSpacing(6);
    auto *smoothLabel = new QLabel(tr("Smoothing"), drawPage);
    smoothLabel->setPalette(dim);
    m_canvasSmoothing = new QDoubleSpinBox(drawPage);
    m_canvasSmoothing->setRange(0.0, 90.0);
    m_canvasSmoothing->setDecimals(0);
    m_canvasSmoothing->setSingleStep(5.0);
    m_canvasSmoothing->setSuffix(QStringLiteral(" %"));
    m_canvasSmoothing->setValue(30.0);
    m_canvasSmoothing->setToolTip(tr("Stabilizer strength: smooths hand jitter by averaging pointer samples"));
    smoothRow->addWidget(smoothLabel);
    smoothRow->addWidget(m_canvasSmoothing, 1);
    drawLayout->addLayout(smoothRow);
    auto *newDrawingButton = canvasButton(
        tr("New drawing panel"), tr("Add an optional rectangular drawing panel; select it to draw inside"));
    newDrawingButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    drawLayout->addWidget(newDrawingButton);
    auto *clearStrokesButton = canvasButton(
        tr("Clear canvas ink"), tr("Clear every stroke on the whole-canvas drawing board"));
    clearStrokesButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    drawLayout->addWidget(clearStrokesButton);
    drawLayout->addStretch(1);
    m_canvasSidebarStack->addWidget(drawPage);
    canvasBody->addWidget(selectionSidebar);

    m_canvas = new CanvasWidget(canvasPane);
    m_canvas->setPressureEnabled(m_canvasPressureBox->isChecked());
    m_canvas->setPressureMin(m_canvasPressureMin->value() / 100.0);
    m_canvas->setSmoothing(m_canvasSmoothing->value() / 100.0);
    m_canvasInspector = new CanvasInspector(selectionScroll);
    m_canvasInspector->setCanvas(m_canvas);
    selectionScroll->setWidget(m_canvasInspector);
    canvasBody->addWidget(m_canvas, 1);
    canvasPaneLayout->addLayout(canvasBody, 1);
    m_canvasStatus = new QLabel(canvasPane);
    m_canvasStatus->setObjectName(QStringLiteral("StatusMono"));
    m_canvasStatus->setContentsMargins(14, 4, 14, 8);
    canvasPaneLayout->addWidget(m_canvasStatus);
    m_screens->addWidget(canvasScreen);
    m_canvasScreen = canvasScreen;

    setupCanvasMenus(insertButton, composeButton, curateButton);
    connect(canvasHistoryButton, &QPushButton::clicked, this, &MainWindow::openCanvasHistory);
    connect(m_canvasProcessButton, &QPushButton::clicked, this, &MainWindow::openCanvasProcess);
    connect(undoButton, &QPushButton::clicked, this, [this] {
        m_canvas->undo();
        m_canvas->setFocus();
    });
    connect(redoButton, &QPushButton::clicked, this, [this] {
        m_canvas->redo();
        m_canvas->setFocus();
    });
    connect(m_canvas, &CanvasWidget::historyChanged, this, [this, undoButton, redoButton] {
        undoButton->setEnabled(m_canvas->canUndo());
        redoButton->setEnabled(m_canvas->canRedo());
    });
    connect(addSourceButton, &QPushButton::clicked, this, &MainWindow::addCanvasSource);
    connect(m_canvasLinkButton, &QPushButton::clicked, this, &MainWindow::linkCanvasObject);
    connect(m_canvasUnlinkButton, &QPushButton::clicked, this, &MainWindow::unlinkCanvasObject);
    connect(m_canvasDeleteButton, &QPushButton::clicked, this, [this] {
        if (m_canvas) m_canvas->removeSelectedObject();
    });
    connect(overviewButton, &QPushButton::clicked, this, [this] { m_canvas->overview(); });
    connect(m_canvasRouteButton, &QPushButton::clicked, this, [this] {
        if (!m_canvas) return;
        if (m_canvas->exploring()) m_canvas->resumeRoute();
        else m_canvas->pauseRoute();
    });
    connect(m_canvasModeButton, &QPushButton::toggled, this, [this](bool read) {
        m_canvas->setMode(read ? CanvasWidget::Mode::Read : CanvasWidget::Mode::Edit);
        m_canvasModeButton->setText(read ? tr("Edit") : tr("Read"));
        updateCanvasModeChrome();
        updateCanvasActions();
        m_canvas->setFocus();
    });
    connect(m_canvasTitle, &QLineEdit::textEdited, this, [this](const QString &text) {
        if (m_canvas) m_canvas->setTitle(text);
        markCanvasDirty();
    });
    connect(m_canvasViewsButton, &QPushButton::toggled, this, [this](bool on) {
        if (!m_canvas) return;
        const bool allowed = on && m_canvas->mode() == CanvasWidget::Mode::Edit;
        if (allowed) {
            if (m_canvasDrawButton && m_canvasDrawButton->isChecked()) {
                QSignalBlocker block(m_canvasDrawButton);
                m_canvasDrawButton->setChecked(false);
            }
            if (m_canvas->tool() != CanvasWidget::Tool::Select) {
                m_canvas->setTool(CanvasWidget::Tool::Select);
            }
        }
        if (m_canvasSidebarStack) m_canvasSidebarStack->setCurrentIndex(allowed ? 1 : 0);
        if (allowed) {
            refreshCanvasViews();
            m_canvas->setViewCaptureEnabled(true);
            m_canvas->setFocus();
        } else {
            m_canvas->setViewCaptureEnabled(false);
            if (on) {
                QSignalBlocker block(m_canvasViewsButton);
                m_canvasViewsButton->setChecked(false);
            }
        }
        updateCanvasActions();
    });
    connect(m_canvas, &CanvasWidget::viewCaptureChanged, this, [this](bool enabled) {
        if (m_canvasViewsButton && m_canvasViewsButton->isChecked() != enabled) {
            QSignalBlocker block(m_canvasViewsButton);
            m_canvasViewsButton->setChecked(enabled);
        }
        if (m_canvasSidebarStack && (!m_canvas || m_canvas->tool() == CanvasWidget::Tool::Select)) {
            m_canvasSidebarStack->setCurrentIndex(enabled ? 1 : 0);
        }
        updateCanvasActions();
    });
    connect(m_canvasDrawButton, &QPushButton::toggled, this, [this](bool on) {
        if (!m_canvas) return;
        const bool allowed = on && m_canvas->mode() == CanvasWidget::Mode::Edit;
        if (allowed) {
            if (m_canvasViewsButton && m_canvasViewsButton->isChecked()) {
                QSignalBlocker block(m_canvasViewsButton);
                m_canvasViewsButton->setChecked(false);
            }
            if (m_canvas->viewCaptureEnabled()) m_canvas->setViewCaptureEnabled(false);
            if (m_canvas->hasSelection()
                && m_canvas->selectedObject().kind != QLatin1String("drawing")) {
                m_canvas->selectObjects({});
            }
            m_canvas->setTool(CanvasWidget::Tool::Draw);
            if (m_canvasSidebarStack) m_canvasSidebarStack->setCurrentIndex(2);
            m_canvas->setFocus();
        } else {
            if (m_canvas->tool() != CanvasWidget::Tool::Select) {
                m_canvas->setTool(CanvasWidget::Tool::Select);
            }
            if (on) {
                QSignalBlocker block(m_canvasDrawButton);
                m_canvasDrawButton->setChecked(false);
            }
        }
        updateCanvasActions();
    });
    connect(m_canvas, &CanvasWidget::toolChanged, this, [this](int tool) {
        const auto active = static_cast<CanvasWidget::Tool>(tool);
        if (m_canvasDrawButton) {
            QSignalBlocker block(m_canvasDrawButton);
            m_canvasDrawButton->setChecked(active != CanvasWidget::Tool::Select);
        }
        if (m_canvasBrushButton) {
            QSignalBlocker block(m_canvasBrushButton);
            m_canvasBrushButton->setChecked(active == CanvasWidget::Tool::Draw);
        }
        if (m_canvasEraserButton) {
            QSignalBlocker block(m_canvasEraserButton);
            m_canvasEraserButton->setChecked(active == CanvasWidget::Tool::Erase);
        }
        if (!m_canvas || !m_canvasSidebarStack) return;
        if (active != CanvasWidget::Tool::Select) {
            m_canvasSidebarStack->setCurrentIndex(2);
        } else if (m_canvasSidebarStack->currentIndex() == 2) {
            m_canvasSidebarStack->setCurrentIndex(m_canvas->viewCaptureEnabled() ? 1 : 0);
        }
        updateCanvasActions();
    });
    connect(m_canvasBrushButton, &QPushButton::clicked, this, [this] {
        if (!m_canvas) return;
        if (m_canvas->tool() != CanvasWidget::Tool::Draw) m_canvas->setTool(CanvasWidget::Tool::Draw);
        else { QSignalBlocker block(m_canvasBrushButton); m_canvasBrushButton->setChecked(true); }
        m_canvas->setFocus();
    });
    connect(m_canvasEraserButton, &QPushButton::clicked, this, [this] {
        if (!m_canvas) return;
        if (m_canvas->tool() != CanvasWidget::Tool::Erase) m_canvas->setTool(CanvasWidget::Tool::Erase);
        else { QSignalBlocker block(m_canvasEraserButton); m_canvasEraserButton->setChecked(true); }
        m_canvas->setFocus();
    });
    connect(m_canvasBrushStyle, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, widthSpin = m_canvasBrushWidth, opacitySpin]() {
        if (!m_canvas) return;
        const int index = m_canvasBrushStyle->currentData().toInt();
        const auto style = index == 1 ? CanvasWidget::BrushStyle::Marker
            : index == 2 ? CanvasWidget::BrushStyle::Highlighter
            : CanvasWidget::BrushStyle::Pen;
        m_canvas->setBrushStyle(style);
        if (style == CanvasWidget::BrushStyle::Pen) {
            m_canvasPressureBox->setEnabled(true);
            m_canvasPressureBox->setChecked(true);
            m_canvas->setPressureEnabled(true);
            widthSpin->setValue(4.0);
            opacitySpin->setValue(100.0);
        } else if (style == CanvasWidget::BrushStyle::Marker) {
            m_canvasPressureBox->setChecked(false);
            m_canvasPressureBox->setEnabled(false);
            m_canvas->setPressureEnabled(false);
            widthSpin->setValue(10.0);
            opacitySpin->setValue(100.0);
        } else {
            m_canvasPressureBox->setChecked(false);
            m_canvasPressureBox->setEnabled(false);
            m_canvas->setPressureEnabled(false);
            widthSpin->setValue(24.0);
            opacitySpin->setValue(35.0);
        }
        m_canvas->setBrush(m_canvas->brushColor(), widthSpin->value(),
                           opacitySpin->value() / 100.0);
        m_canvas->setFocus();
    });
    connect(m_canvasPressureBox, &QCheckBox::toggled, this, [this](bool on) {
        if (m_canvas && m_canvas->brushStyle() == CanvasWidget::BrushStyle::Pen) {
            m_canvas->setPressureEnabled(on);
        }
    });
    connect(m_canvasPressureMin, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [this](double value) {
        if (m_canvas) m_canvas->setPressureMin(value / 100.0);
    });
    connect(m_canvasSmoothing, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [this](double value) {
        if (m_canvas) m_canvas->setSmoothing(value / 100.0);
    });
    connect(colorButton, &QPushButton::clicked, this, [this, colorButton, widthSpin = m_canvasBrushWidth,
                                                           opacitySpin]() {
        if (!m_canvas) return;
        const QColor picked = QColorDialog::getColor(m_canvas->brushColor(), this,
                                                      tr("Brush colour"));
        if (!picked.isValid()) return;
        colorButton->setText(tr("Colour · %1").arg(picked.name()));
        m_canvas->setBrush(picked, widthSpin->value(), opacitySpin->value() / 100.0);
        m_canvas->setFocus();
    });
    connect(m_canvasBrushWidth, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [this, opacitySpin](double value) {
        if (m_canvas) m_canvas->setBrush(m_canvas->brushColor(), value, opacitySpin->value() / 100.0);
    });
    connect(opacitySpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [this](double value) {
        if (m_canvas) m_canvas->setBrush(m_canvas->brushColor(), m_canvas->brushWidth(), value / 100.0);
    });
    connect(newDrawingButton, &QPushButton::clicked, this, [this] {
        if (!m_canvas) return;
        m_canvas->addDrawingObject();
        m_canvas->setFocus();
    });
    connect(clearStrokesButton, &QPushButton::clicked, this, [this] {
        if (!m_canvas) return;
        m_canvas->clearCanvasBoard();
        m_canvas->setFocus();
    });
    connect(removeViewButton, &QPushButton::clicked, this, [this] {
        m_canvas->removeView(m_canvasViews->currentRow());
        refreshCanvasViews();
    });
    connect(viewUpButton, &QPushButton::clicked, this, [this] {
        const int row = m_canvasViews->currentRow();
        if (row <= 0) return;
        m_canvas->moveView(row, row - 1);
        refreshCanvasViews();
        m_canvasViews->setCurrentRow(row - 1);
    });
    connect(viewDownButton, &QPushButton::clicked, this, [this] {
        const int row = m_canvasViews->currentRow();
        if (row < 0 || row + 1 >= m_canvasViews->count()) return;
        m_canvas->moveView(row, row + 1);
        refreshCanvasViews();
        m_canvasViews->setCurrentRow(row + 1);
    });
    // Keyboard navigation flies to the view. Mouse-driven row changes are
    // ignored here: a right-click also makes its row current, and flying
    // there would replace the camera that "Update to current camera" records.
    connect(m_canvasViews, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && m_canvasViews->hasFocus()
            && QGuiApplication::mouseButtons() == Qt::NoButton) {
            m_canvas->goToView(row, true);
        }
    });
    // A left click (itemClicked is left-button only) flies to the view,
    // including the already-current one.
    connect(m_canvasViews, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        const int row = m_canvasViews->row(item);
        if (row >= 0) m_canvas->goToView(row, true);
    });
    connect(m_canvasViews, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        if (m_canvas->mode() == CanvasWidget::Mode::Edit) renameCanvasView(m_canvasViews->row(item));
    });
    connect(m_canvasViews, &QWidget::customContextMenuRequested, this, &MainWindow::showCanvasViewMenu);
    // The list follows the reader along the route (only on view changes,
    // never per scroll step).
    connect(m_canvas, &CanvasWidget::routeViewChanged, this, [this](int index) {
        if (index < 0 || index >= m_canvasViews->count()) return;
        const QSignalBlocker block(m_canvasViews);
        m_canvasViews->setCurrentRow(index);
    });
    connect(m_canvas, &CanvasWidget::edited, this, [this] { markCanvasDirty(); });
    connect(m_canvas, &CanvasWidget::viewsChanged, this, [this] { refreshCanvasViews(); });
    connect(m_canvas, &CanvasWidget::selectionChanged, this, [this] { updateCanvasActions(); });
    connect(m_canvas, &CanvasWidget::exploringChanged, this, [this](bool) { updateCanvasRouteButton(); });
    connect(m_canvas, &CanvasWidget::statusMessage, this, [this](const QString &message) {
        m_canvasStatus->setText(message);
    });
    connect(m_canvas, &CanvasWidget::followSourceRequested, this, &MainWindow::showSourceExcursion);
    connect(m_canvas, &CanvasWidget::evidenceLinkActivated, this, &MainWindow::openCanvasEvidence);
    connect(m_canvas, &CanvasWidget::historyRestored, this, [this] {
        if (!m_canvas || !m_canvasTitle) return;
        const QString title = m_canvas->canvas().title;
        if (m_canvasTitle->text() != title) {
            m_canvasTitle->setText(title);
            m_canvasTitle->setCursorPosition(0);
        }
    });

    // Home sidebar: part of the frame. Workspace card, navigation, notes.
    auto *sidebar = new QWidget(home);
    sidebar->setObjectName(QStringLiteral("HomeSidebar"));
    // 248 px wide, but no width floor: it hides under 900 px (see resizeEvent),
    // and a floor would stop the window snapping narrow.
    sidebar->setMinimumWidth(1);
    sidebar->setMaximumWidth(248);
    sidebar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    auto *sidebarLayout = new QVBoxLayout(sidebar);
    sidebarLayout->setContentsMargins(12, 4, 12, 12);
    sidebarLayout->setSpacing(2);
    sidebarLayout->addSpacing(8);
    m_navHome = new NavItem(QStringLiteral("⌂"), tr("Home"), QString(), sidebar);
    m_navHome->setSelected(true);
    m_navHome->clicked = [this] { setSourceFilter({}); };
    auto *navSearch = new NavItem(QStringLiteral("⌕"), tr("Search"), tr("Ctrl+K"), sidebar);
    auto *navImport = new NavItem(QStringLiteral("↓"), tr("Import media"), QString(), sidebar);
    navImport->setObjectName(QStringLiteral("SidebarImportMedia"));
    navImport->setToolTip(tr("Copy media files into this workspace; originals stay untouched"));
    auto *navNew = new NavItem(QStringLiteral("+"), tr("New work"), tr("Ctrl+N"), sidebar);
    navSearch->clicked = [this] { m_palette->open(); };
    navImport->clicked = [this] { importMedia(); };
    navNew->clicked = [this] { openNewWork(); };
    sidebarLayout->addWidget(m_navHome);
    sidebarLayout->addWidget(navSearch);
    sidebarLayout->addWidget(navImport);
    sidebarLayout->addWidget(navNew);
    sidebarLayout->addSpacing(14);

    // Work list lives in the sidebar; the dropdown filters work by media
    // type instead of putting media tabs across Home's main panel.
    auto *workHeader = new QHBoxLayout;
    workHeader->setContentsMargins(10, 0, 0, 4);
    workHeader->setSpacing(6);
    auto *workSection = new QLabel(tr("WORK"), sidebar);
    workSection->setObjectName(QStringLiteral("Section"));
    m_workFilter = new QComboBox(sidebar);
    m_workFilter->setObjectName(QStringLiteral("WorkFilter"));
    m_workFilter->setAccessibleName(tr("Work filter"));
    m_workFilter->setToolTip(tr("Filter sidebar work by type"));
    m_workFilter->addItem(tr("All work"), 0);
    m_workFilter->addItem(tr("Notes"), 1);
    m_workFilter->addItem(tr("Canvases"), 4);
    m_workFilter->setFixedHeight(26);
    m_workFilter->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    workHeader->addWidget(workSection);
    workHeader->addWidget(m_workFilter, 1);
    sidebarLayout->addLayout(workHeader);

    m_list = new QListWidget(sidebar);
    m_list->setObjectName(QStringLiteral("WorkList"));
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setTextElideMode(Qt::ElideRight);
    m_list->setMouseTracking(true);
    m_list->viewport()->setAttribute(Qt::WA_Hover, true);
    m_list->setItemDelegate(new WorkList::Delegate(m_list));
    m_list->setUniformItemSizes(true);
    {
        QPalette pal = m_list->palette();
        pal.setColor(QPalette::Base, Theme::Canvas);
        m_list->setPalette(pal);
    }
    sidebarLayout->addWidget(m_list, 1);
    homeLayout->addWidget(sidebar);

    // Home panel: breadcrumb, filter tabs, search, actions, the notes table.
    auto *homeMain = makePane(home);
    Theme::tint(homeMain, Theme::Surface);
    Theme::roundCorners(homeMain, Theme::Canvas);
    auto *homeMainLayout = new QVBoxLayout(homeMain);
    homeMainLayout->setContentsMargins(0, 0, 0, 8);
    homeMainLayout->setSpacing(0);
    auto *crumbRow = new QHBoxLayout;
    crumbRow->setContentsMargins(18, 7, 18, 12);
    crumbRow->setSpacing(8);
    auto *crumbRoot = new QLabel(tr("Home"), homeMain);
    {
        QPalette pal = crumbRoot->palette();
        pal.setColor(QPalette::WindowText, Theme::TextMuted);
        crumbRoot->setPalette(pal);
    }
    auto *crumbSep = new QLabel(QStringLiteral("›"), homeMain);
    crumbSep->setPalette(crumbRoot->palette());
    m_crumb = new QLabel(tr("All work"), homeMain);
    crumbRow->addWidget(crumbRoot);
    crumbRow->addWidget(crumbSep);
    crumbRow->addWidget(m_crumb);
    m_sourceFilterClear = ghost(tr("✕ Show all work"), homeMain,
                                tr("Stop filtering Home by this source"));
    m_sourceFilterClear->hide();
    connect(m_sourceFilterClear, &QPushButton::clicked, this, [this] { setSourceFilter({}); });
    crumbRow->addWidget(m_sourceFilterClear);
    crumbRow->addStretch(1);
    // Actions sit on the breadcrumb row and the search on the tabs row, so
    // Home stays narrow enough for the window to snap to a third/half of
    // the screen (window managers refuse to snap a wider window).
    m_deleteButton = ghost(tr("Delete work"), homeMain,
                           tr("Delete the open note, canvas or document (right-click an imported copy to remove it)"));
    crumbRow->addWidget(m_deleteButton);
    m_newButton = new QPushButton(tr("Import media"), homeMain);
    m_newButton->setObjectName(QStringLiteral("Primary"));
    m_newButton->setCursor(Qt::PointingHandCursor);
    m_newButton->setToolTip(tr("Copy media files into this workspace; originals stay untouched"));
    crumbRow->addWidget(m_newButton);
    homeMainLayout->addLayout(crumbRow);
    auto *toolRow = new QHBoxLayout;
    toolRow->setContentsMargins(16, 4, 16, 12);
    toolRow->setSpacing(8);
    // Scope selector: Works (grouped media with their work associations) vs
    // Workspace (individual copied items only). Followed by media-source tabs.
    m_homeScope = new SegmentedTabs({tr("Works"), tr("Workspace")}, homeMain);
    m_homeScope->setObjectName(QStringLiteral("HomeScope"));
    m_homeScope->setAccessibleName(tr("Works or Workspace media view"));
    m_homeScope->setToolTip(tr("Works lists the notes and canvases themselves; "
                                "Workspace lists every copied media item separately"));
    toolRow->addWidget(m_homeScope);
    toolRow->addSpacing(10);
    m_homeTabs = new SegmentedTabs({tr("All"), tr("Docs"), tr("Images"),
                                    tr("PDFs"), tr("Other")}, homeMain);
    m_homeTabs->setObjectName(QStringLiteral("HomeMediaTabs"));
    m_homeTabs->setAccessibleName(tr("Imported media type"));
    toolRow->addWidget(m_homeTabs);
    toolRow->addStretch(1);
    m_search = new QLineEdit(homeMain);
    m_search->setPlaceholderText(tr("Search all media…"));
    m_search->setClearButtonEnabled(true);
    m_search->setMinimumWidth(150);
    m_search->setMaximumWidth(320);
    m_search->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_search->setFixedHeight(32);
    toolRow->addWidget(m_search);
    homeMainLayout->addLayout(toolRow);
    m_homeSearchStatus = new QLabel(homeMain);
    m_homeSearchStatus->setObjectName(QStringLiteral("Section"));
    m_homeSearchStatus->setContentsMargins(20, 0, 20, 4);
    {
        QPalette pal = m_homeSearchStatus->palette();
        pal.setColor(QPalette::WindowText, Theme::TextMuted);
        m_homeSearchStatus->setPalette(pal);
    }
    m_homeSearchStatus->hide();
    homeMainLayout->addWidget(m_homeSearchStatus);
    m_homeSearchResults = new HomeSearchList(homeMain);
    m_homeSearchResults->setMaximumHeight(220);
    m_homeSearchResults->setMinimumHeight(0);
    homeMainLayout->addWidget(m_homeSearchResults);
    // A quiet divider separates search results from the media table below;
    // otherwise the last result reads as another table header.
    m_homeSearchDivider = new QWidget(homeMain);
    m_homeSearchDivider->setObjectName(QStringLiteral("HomeSearchDivider"));
    auto *dividerLayout = new QHBoxLayout(m_homeSearchDivider);
    dividerLayout->setContentsMargins(16, 6, 16, 6);
    dividerLayout->setSpacing(0);
    auto *dividerLine = new QWidget(m_homeSearchDivider);
    dividerLine->setFixedHeight(1);
    dividerLine->setAutoFillBackground(true);
    {
        QPalette pal = dividerLine->palette();
        pal.setColor(QPalette::Window, Theme::Border);
        dividerLine->setPalette(pal);
    }
    dividerLayout->addWidget(dividerLine);
    m_homeSearchDivider->hide();
    homeMainLayout->addWidget(m_homeSearchDivider);
    m_notesTable = new NotesTable(homeMain);
    homeMainLayout->addWidget(m_notesTable, 1);
    auto *statsBar = new QWidget(homeMain);
    statsBar->setObjectName(QStringLiteral("HomeStatsBar"));
    statsBar->setFixedHeight(28);
    auto *statsLayout = new QHBoxLayout(statsBar);
    statsLayout->setContentsMargins(16, 4, 16, 0);
    statsLayout->setSpacing(12);
    m_homeStatsLeft = new QLabel(statsBar);
    m_homeStatsLeft->setObjectName(QStringLiteral("StatusMono"));
    m_homeStatsRight = new QLabel(statsBar);
    m_homeStatsRight->setObjectName(QStringLiteral("StatusMono"));
    m_homeStatsRight->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    statsLayout->addWidget(m_homeStatsLeft, 1);
    statsLayout->addWidget(m_homeStatsRight);
    homeMainLayout->addWidget(statsBar);
    homeLayout->addWidget(homeMain, 1);
    // Narrow window: the sidebar steps aside and the compact Works menu takes
    // over the work list and New work action.
    m_homeSidebar = sidebar;
    home->installEventFilter(this);
    m_notesTable->activated = [this](const QString &id) {
        if (id.startsWith(QStringLiteral("workspace:"))) {
            openWorkspaceItem(id.mid(10));
            showNoteScreen();
            return;
        }
        if (id.startsWith(QStringLiteral("media:"))) {
            const QByteArray sha = QByteArray::fromHex(id.mid(6).toLatin1());
            for (const SourceLibrary::Entry &entry : std::as_const(m_libraryEntries)) {
                if (entry.sha != sha || entry.paths.isEmpty()) continue;
                const QString suffix = entry.suffix.toLower();
                const bool image = suffix == QLatin1String("png") || suffix == QLatin1String("jpg")
                    || suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp")
                    || suffix == QLatin1String("bmp") || suffix == QLatin1String("gif")
                    || suffix == QLatin1String("tif") || suffix == QLatin1String("tiff");
                if (image) {
                    // Image media stays in the app: open its containing Work
                    // (or standalone image document) instead of a modal window.
                    if (!entry.workIds.isEmpty()) {
                        openWork(entry.workIds.first());
                    } else {
                        openWorkspaceItem(entry.paths.first());
                    }
                    showNoteScreen();
                    return;
                }
                showSourceExcursion(entry.paths.first(), 0, QRectF());
                return;
            }
            return;
        }
        openWork(id);
        showNoteScreen();
    };
    m_notesTable->contextRequested = [this](const QString &id, const QPoint &globalPos) {
        showMediaContextMenu(id, globalPos);
    };
    // Sidebar work list is independent: its dropdown only filters the sidebar.
    connect(m_workFilter, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int) { populateWorkList(true); });
    // Main media tabs filter only Home's table/search content, never the sidebar.
    m_homeTabs->changed = [this](int) {
        updateHomeCrumb();
        if (m_search && !m_search->text().trimmed().isEmpty()) rebuildHomeSearchList();
        else rebuildRecent();
    };
    // Works and Workspace list different things: a search belongs to the one
    // it was typed in, so switching starts over.
    m_homeScope->changed = [this](int) {
        updateHomeCrumb();
        if (m_search->text().isEmpty()) {
            rebuildRecent();
            return;
        }
        m_search->clear(); // rebuilds the list through clearHomeSearch()
        m_filterTimer->stop();
    };

    // Sources pane (styles itself as a pane)
    m_sources = new SourcePane(splitter);
    m_sources->setImporter([this](const QString &path) {
        return m_currentId.isEmpty() ? QString() : m_store->importSource(m_currentId, path);
    });
    Theme::framePane(m_sources);
    Theme::tint(m_sources, Theme::SourceBg);
    Theme::roundCorners(m_sources, Theme::Canvas);
    m_sources->hide();

    // Editor pane. Keep it wide enough for the Ctrl+K citation picker to fit
    // inside the note pane even when the source pane is wide.
    auto *editor = makePane(splitter);
    m_editorPane = editor;
    Theme::tint(editor, Theme::EditorBg);
    Theme::roundCorners(editor, Theme::Canvas);
    editor->setMinimumWidth(300); // the toolbar overflows instead of forcing width
    auto *editorLayout = new QVBoxLayout(editor);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->setSpacing(0);
    QHBoxLayout *editorHeader = nullptr;
    editorLayout->addWidget(makeHeader(editor, &editorHeader));
    // The note's title lives in the header bar, where the tab chip was.
    m_title = new QLineEdit(editor);
    m_title->setObjectName(QStringLiteral("Title"));
    m_title->setPlaceholderText(tr("Untitled"));
    QFont titleFont = m_title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1);
    m_title->setFont(titleFont);
    m_title->setFrame(false);
    editorHeader->addWidget(m_title, 1);
    auto *noteHistoryButton = ghost(tr("History"), editor,
                                    tr("View, restore or delete this note's history"));
    noteHistoryButton->setFocusPolicy(Qt::NoFocus);
    editorHeader->addWidget(noteHistoryButton);
    connect(noteHistoryButton, &QPushButton::clicked, this, &MainWindow::openNoteHistory);
    // Shown only while the source pane is hidden (note has no sources).
    auto *addSource = ghost(tr("+ Source"), editor, tr("Attach a PDF, arXiv paper or DOI"));
    editorHeader->addWidget(addSource);
    connect(addSource, &QPushButton::clicked, this, [this, addSource] {
        m_sources->addMenu()->popup(addSource->mapToGlobal(QPoint(0, addSource->height())));
    });
    m_addSourceButton = addSource;
    addSource->hide(); // shown once a note without sources is open

    m_body = new MarkdownEditor(editor);
    m_formatBar = buildFormatBar(editor);
    editorLayout->insertWidget(1, m_formatBar); // right under the header
    m_body->setPlaceholderText(tr("Start writing Markdown…"));
    m_body->setFrameShape(QFrame::NoFrame);
    editorLayout->addWidget(m_body, 1);

    auto *footer = new QHBoxLayout;
    footer->setContentsMargins(14, 6, 14, 10);
    m_status = new QLabel(editor);
    m_status->setObjectName(QStringLiteral("StatusMono"));
    footer->addWidget(m_status);
    footer->addStretch(1);
    auto *autosave = new QLabel(tr("AUTOSAVE"), editor);
    autosave->setObjectName(QStringLiteral("Pill"));
    footer->addWidget(autosave);
    editorLayout->addLayout(footer);

    splitter->addWidget(m_sources);
    splitter->addWidget(editor);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({m_sourcePaneWidth, 900});
    connect(splitter, &QSplitter::splitterMoved, this, [this](int, int) {
        if (m_sources->isVisible() && m_editorPane && m_editorPane->isVisible()) {
            const int width = m_splitter->sizes().value(0);
            if (width > 0) {
                m_sourcePaneWidth = width;
                m_uiStateTimer->start();
            }
        }
    });

    connect(m_homeButton, &QPushButton::clicked, this, &MainWindow::showHome);
    connect(m_exportButton, &QPushButton::clicked, this, &MainWindow::exportWorkspace);
    connect(settingsButton, &QPushButton::clicked, this, &MainWindow::openSettings);
    connect(helpButton, &QPushButton::clicked, this, [this] {
        for (QAction *action : actions()) {
            if (action->shortcut() == QKeySequence(Qt::Key_F1)) {
                action->trigger();
            }
        }
    });

    setCentralWidget(canvas);
    setMinimumSize(766, 586);
    resize(1360, 860);
    // The app opens on Home.
    m_screens->setCurrentWidget(m_homeScreen);
    m_homeButton->setEnabled(false);
}

QWidget *MainWindow::buildFormatBar(QWidget *parent)
{
    // Google Docs-style toolbar. Every button edits the Markdown source the
    // same way typing the symbols would, so both ways of writing coexist.
    auto *bar = new QWidget(parent);
    bar->setObjectName(QStringLiteral("PaneHeader")); // same shade as the header
    bar->setAttribute(Qt::WA_StyledBackground, true);
    auto *rows = new QVBoxLayout(bar);
    rows->setContentsMargins(8, 4, 8, 4);
    rows->setSpacing(2);
    m_formatRow1 = new QWidget(bar);
    m_formatRow2 = new QWidget(bar);
    auto *row = new QHBoxLayout(m_formatRow1);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(2);
    auto *row2 = new QVBoxLayout(m_formatRow2); // overflow lines are added here
    row2->setContentsMargins(0, 0, 0, 0);
    row2->setSpacing(2);
    rows->addWidget(m_formatRow1);
    rows->addWidget(m_formatRow2);
    m_formatRow2->hide();

    m_styleBox = new QComboBox(bar);
    m_styleBox->addItem(tr("Normal text"), 0);
    for (int level = 1; level <= 4; ++level) m_styleBox->addItem(tr("Heading %1").arg(level), level);
    m_styleBox->setToolTip(tr("Paragraph style (Ctrl+Alt+0…4)"));
    m_styleBox->setFocusPolicy(Qt::NoFocus);
    m_styleBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_styleBox->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_styleBox->setMinimumWidth(m_styleBox->fontMetrics().horizontalAdvance(tr("Normal text")) + 44);
    connect(m_styleBox, &QComboBox::activated, this, [this](int index) {
        const int level = m_styleBox->itemData(index).toInt();
        m_body->setBlockStyle(level == 0 ? MarkdownEditor::BlockStyle::Paragraph
                                         : MarkdownEditor::BlockStyle::Heading, level);
        m_body->setFocus();
    });
    row->addWidget(m_styleBox);

    auto separator = [bar, row] {
        // A widget (not layout spacing) so it can move between rows.
        auto *holder = new QWidget(bar);
        holder->setFixedSize(9, 18);
        holder->setProperty("_separator", true);
        // Space only: groups read by the gap, no divider line.
        row->addWidget(holder);
    };

    // key, label, tooltip, shortcut, checkable, font tweak, action
    auto add = [&](const QString &key, const QString &label, const QString &tip,
                   const QKeySequence &shortcut, bool checkable, std::function<void(QFont &)> style,
                   std::function<void()> action) {
        auto *button = new QPushButton(label, bar);
        button->setObjectName(QStringLiteral("Ghost"));
        button->setCheckable(checkable);
        button->setFocusPolicy(Qt::NoFocus); // keep the caret in the note
        button->setCursor(Qt::PointingHandCursor);
        button->setToolTip(shortcut.isEmpty() ? tip
                           : QStringLiteral("%1 (%2)").arg(tip, shortcut.toString(QKeySequence::NativeText)));
        button->setMinimumWidth(30);
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed); // never squash labels
        if (style) {
            QFont f = button->font();
            style(f);
            button->setFont(f);
            button->setProperty("_keepFont", true);
        }
        connect(button, &QPushButton::clicked, this, [this, action] {
            action();
            m_body->setFocus();
            refreshFormatBar();
        });
        if (!shortcut.isEmpty()) {
            auto *act = new QAction(m_body);
            act->setShortcut(shortcut);
            act->setShortcutContext(Qt::WidgetShortcut);
            connect(act, &QAction::triggered, this, [this, action] { action(); refreshFormatBar(); });
            m_body->addAction(act);
        }
        m_formatButtons.insert(key, button);
        row->addWidget(button);
    };
    using I = MarkdownEditor::Inline;
    using B = MarkdownEditor::BlockStyle;
    separator();
    add("bold", QStringLiteral("B"), tr("Bold"), QKeySequence(QStringLiteral("Ctrl+B")), true,
        [](QFont &f) { Q_UNUSED(f); }, [this] { m_body->toggleInline(I::Bold); });
    add("italic", QStringLiteral("I"), tr("Italic"), QKeySequence(QStringLiteral("Ctrl+I")), true,
        [](QFont &f) { f.setItalic(true); },
        [this] { m_body->toggleInline(I::Italic); });
    add("strike", QStringLiteral("S"), tr("Strikethrough"), QKeySequence(QStringLiteral("Alt+Shift+5")), true,
        [](QFont &f) { f.setStrikeOut(true); }, [this] { m_body->toggleInline(I::Strike); });
    add("code", QStringLiteral("</>"), tr("Inline code"), QKeySequence(QStringLiteral("Ctrl+E")), true,
        [](QFont &f) { f.setFamily(Theme::CodeFamily); },
        [this] { m_body->toggleInline(I::Code); });
    add("link", tr("Link"), tr("Insert link"), QKeySequence(QStringLiteral("Ctrl+Shift+K")), false, nullptr, [this] {
        bool ok = false;
        const QString url = QInputDialog::getText(this, tr("Insert link"), tr("URL:"),
                                                  QLineEdit::Normal, QStringLiteral("https://"), &ok).trimmed();
        if (ok && !url.isEmpty()) m_body->insertLink(url);
    });
    separator();
    add("bullet", QStringLiteral("•  List"), tr("Bulleted list"), QKeySequence(QStringLiteral("Ctrl+Shift+8")), true,
        nullptr, [this] { m_body->setBlockStyle(B::Bullet); });
    add("numbered", QStringLiteral("1.  List"), tr("Numbered list"), QKeySequence(QStringLiteral("Ctrl+Shift+7")), true,
        nullptr, [this] { m_body->setBlockStyle(B::Numbered); });
    add("task", QStringLiteral("☐  Tasks"), tr("Checklist"), QKeySequence(QStringLiteral("Ctrl+Shift+9")), true,
        nullptr, [this] { m_body->setBlockStyle(B::Task); });
    add("quote", QStringLiteral("❝  Quote"), tr("Quote"), QKeySequence(QStringLiteral("Ctrl+Shift+.")), true,
        nullptr, [this] { m_body->setBlockStyle(B::Quote); });
    separator();
    add("codeblock", tr("Code block"), tr("Code block"), QKeySequence(QStringLiteral("Ctrl+Alt+C")), false,
        nullptr, [this] { m_body->insertCodeBlock(); });
    add("table", tr("Table"), tr("Insert table (3 columns)"), QKeySequence(), false,
        nullptr, [this] { m_body->insertTable(); });
    add("rule", tr("Divider"), tr("Horizontal line"), QKeySequence(), false,
        nullptr, [this] { m_body->insertHorizontalRule(); });
    // Collect items in order; layoutFormatBar() distributes them.
    for (int i = 0; i < row->count(); ++i) {
        if (QWidget *w = row->itemAt(i)->widget()) m_formatItems.append(w);
    }
    m_formatMore = new QPushButton(QStringLiteral("⋯"), bar);
    m_formatMore->setObjectName(QStringLiteral("Ghost"));
    m_formatMore->setCheckable(true);
    m_formatMore->setFocusPolicy(Qt::NoFocus);
    m_formatMore->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_formatMore->setToolTip(tr("More formatting"));
    connect(m_formatMore, &QPushButton::toggled, this, [this](bool on) {
        m_formatRow2->setVisible(on && m_formatRow2->layout()->count() > 0);
    });
    bar->installEventFilter(this);

    // Paragraph styles by shortcut, as in Google Docs.
    for (int level = 0; level <= 4; ++level) {
        auto *act = new QAction(m_body);
        act->setShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+%1").arg(level)));
        act->setShortcutContext(Qt::WidgetShortcut);
        connect(act, &QAction::triggered, this, [this, level] {
            m_body->setBlockStyle(level == 0 ? MarkdownEditor::BlockStyle::Paragraph
                                             : MarkdownEditor::BlockStyle::Heading, level);
            refreshFormatBar();
        });
        m_body->addAction(act);
    }
    connect(m_body, &MarkdownEditor::formatStateChanged, this, &MainWindow::refreshFormatBar);
    return bar;
}

void MainWindow::layoutFormatBar()
{
    // Runs on resize only. Fill the main row in order; the rest goes behind
    // the "⋯" toggle, wrapped over as many lines as the width needs.
    const int available = m_formatBar->width() - 16;
    if (available == m_formatLaidOutWidth || available <= 0) return;
    m_formatLaidOutWidth = available;

    auto *row1 = static_cast<QHBoxLayout *>(m_formatRow1->layout());
    auto *overflow = static_cast<QVBoxLayout *>(m_formatRow2->layout());
    while (QLayoutItem *item = row1->takeAt(0)) delete item;
    // Old overflow lines: move their items out first, then drop the lines.
    for (QWidget *w : std::as_const(m_formatItems)) w->setParent(m_formatBar);
    m_formatMore->setParent(m_formatBar);
    while (QLayoutItem *item = overflow->takeAt(0)) {
        delete item->widget();
        delete item;
    }

    const int spacing = row1->spacing();
    auto width = [spacing](QWidget *w) { return w->sizeHint().width() + spacing; };
    int total = 0;
    for (QWidget *w : std::as_const(m_formatItems)) total += width(w);
    const bool overflowing = total > available;
    const int budget = overflowing ? available - width(m_formatMore) : available;

    // Split into lines: first line limited by `budget`, the rest by `available`.
    QVector<QVector<QWidget *>> lines(1);
    int used = 0;
    for (QWidget *w : std::as_const(m_formatItems)) {
        const int limit = lines.size() == 1 ? budget : available;
        if (used + width(w) > limit && !lines.last().isEmpty()) {
            lines.append(QVector<QWidget *>());
            used = 0;
        }
        lines.last().append(w);
        used += width(w);
    }
    for (int l = 0; l < lines.size(); ++l) {
        QHBoxLayout *row = row1;
        if (l > 0) {
            auto *line = new QWidget(m_formatRow2);
            row = new QHBoxLayout(line);
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(spacing);
            overflow->addWidget(line);
        }
        for (int i = 0; i < lines[l].size(); ++i) {
            QWidget *w = lines[l][i];
            row->addWidget(w);
            // Separators only between items, never at a line's edge.
            const bool separator = w->property("_separator").toBool();
            w->setVisible(!(separator && (i == 0 || i == lines[l].size() - 1)));
        }
        row->addStretch(1);
    }
    if (overflowing) row1->addWidget(m_formatMore);
    m_formatMore->setVisible(overflowing);
    m_formatRow2->setVisible(overflowing && m_formatMore->isChecked());
}


void MainWindow::refreshFormatBar()
{
    // Runs on every cursor move: reads one line, no source parsing.
    const MarkdownEditor::FormatState st = m_body->formatState();
    using B = MarkdownEditor::BlockStyle;
    auto set = [this](const char *key, bool on) {
        if (QPushButton *b = m_formatButtons.value(QLatin1String(key))) {
            if (b->isChecked() != on) b->setChecked(on);
        }
    };
    set("bold", st.bold);
    set("italic", st.italic);
    set("strike", st.strike);
    set("code", st.code);
    set("bullet", st.block == B::Bullet);
    set("numbered", st.block == B::Numbered);
    set("task", st.block == B::Task);
    set("quote", st.block == B::Quote);
    const int index = st.block == B::Heading ? qBound(0, st.headingLevel, 4) : 0;
    if (m_styleBox->currentIndex() != index) {
        QSignalBlocker block(m_styleBox);
        m_styleBox->setCurrentIndex(index);
    }
}

