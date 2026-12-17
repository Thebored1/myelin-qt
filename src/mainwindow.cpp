#include "mainwindow.h"

#include "markdowneditor.h"
#include "activitybar.h"
#include "documentstore.h"
#include "canvasstore.h"
#include "canvaswidget.h"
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

namespace {
constexpr int kAutoSaveDelayMs = 500;
constexpr int kPreviewLength = 200;
constexpr int kFilterDelayMs = 80;
constexpr int kAnchorWindowMargin = 64; // max "](anchor:" + 32-char id + ")"

// Counts anchor link tokens whose "](anchor:" starts in [from, to).
void countAnchorTokens(const QString &body, int from, int to, QHash<QString, int> &counts,
                       int delta)
{
    static const QString link = QStringLiteral("](anchor:");
    from = qBound(0, from, int(body.size()));
    to = qBound(from, to, int(body.size()));
    for (qsizetype at = body.indexOf(link, from); at >= 0 && at < to;
         at = body.indexOf(link, at + 1)) {
        qsizetype i = at + link.size();
        const qsizetype idFrom = i;
        while (i < body.size() && Note::isAnchorIdChar(body.at(i)) && i - idFrom < 32) ++i;
        if (i > idFrom && i < body.size() && body.at(i) == QLatin1Char(')')) {
            const QString id = body.mid(idFrom, i - idFrom);
            const int value = counts.value(id, 0) + delta;
            if (value <= 0) counts.remove(id);
            else counts.insert(id, value);
        }
    }
}
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_store(new NoteStore(this))
    , m_documents(new DocumentStore(this))
    , m_canvases(new CanvasStore(this))
    , m_saveTimer(new QTimer(this))
{
    setWindowTitle(tr("Myelin Notes"));
    resize(1080, 680);

    m_saveTimer->setSingleShot(true);
    m_saveTimer->setInterval(kAutoSaveDelayMs);
    m_canvasSaveTimer = new QTimer(this);
    m_canvasSaveTimer->setSingleShot(true);
    m_canvasSaveTimer->setInterval(kAutoSaveDelayMs);
    connect(m_canvasSaveTimer, &QTimer::timeout, this, &MainWindow::saveCurrentCanvas);
    m_filterTimer = new QTimer(this);
    m_filterTimer->setSingleShot(true);
    m_filterTimer->setInterval(kFilterDelayMs);
    m_sourcePaneWidth = qBound(160, QSettings().value(QStringLiteral("ui/sourcePaneWidth"), 440).toInt(), 1200);
    m_useGpuModel = QSettings().value(QStringLiteral("model/device"), QStringLiteral("gpu")).toString()
        != QLatin1String("cpu");
    m_uiStateTimer = new QTimer(this);
    m_uiStateTimer->setSingleShot(true);
    m_uiStateTimer->setInterval(400);
    connect(m_uiStateTimer, &QTimer::timeout, this, &MainWindow::saveUiState);

    qApp->installEventFilter(this);

    // Search index lives next to the notes folder; built in the background.
    m_index = new SearchIndex(QFileInfo(m_store->notesDirectory()).dir()
                                  .filePath(QStringLiteral("search.sqlite")), this);
    // Paragraph vectors live next to the FTS index. The worker starts the
    // local model only when there is a source to index or a query to embed.
    // Benchmarks and headless tests can opt out: starting a 379 MB model on
    // every MainWindow would otherwise contaminate unrelated measurements.
    if (!qEnvironmentVariableIsSet("MYELIN_DISABLE_PARAGRAPH_INDEX")) {
        m_paragraphs = new ParagraphIndex(QFileInfo(m_store->notesDirectory()).dir()
                                              .filePath(QStringLiteral("semantic.sqlite")),
                                          m_useGpuModel, this);
    }

    // One-time upgrade of older notes: numbered anchor links (anchor:N)
    // become stable IDs (anchor:ID). Bookkeeping, so `modified` is kept.
    {
        const QVector<Note> notes = m_store->notes();
        for (Note note : notes) {
            if (Note::migrateToAnchorIds(note)) m_store->save(note, false);
        }
    }

    buildUi();
    connectSignals();
    // The app opens on Home: populate the lists but do not load any work's
    // sources until the user opens it (or a note is created/restored).
    populateWorkList(true);
    updateEditorState();
    rebuildRecent();

    // Catch up the index: notes are cheap; sources skip unless size/mtime changed.
    for (const Note &note : m_store->notes()) {
        m_index->indexNote(note.id, note.title, note.body);
        for (const QString &path : note.documents) {
            m_index->indexSource(note.id, path);
            if (m_paragraphs) {
                m_paragraphs->indexSource(note.id, path);
            }
        }
    }
    for (const SourceDocument &document : m_documents->documents()) {
        m_index->indexSource(document.id, document.path);
        if (m_paragraphs) {
            m_paragraphs->indexSource(document.id, document.path);
        }
    }
    m_currentSource = m_sources->currentIndex();

    // Superseded blocks no anchor points at are dead weight; the worker
    // queues this behind the open note's request, so it never delays it.
    QSet<QByteArray> referencedBlocks;
    for (const Note &note : m_store->notes()) {
        for (const Anchor &anchor : note.anchors) {
            if (!anchor.blockId.isEmpty()) referencedBlocks.insert(anchor.blockId);
        }
    }
    m_sources->pruneBlocks(referencedBlocks);
    requestBlockAssignments();
    pruneOrphanedContent(); // background: drop blocks/marks of removed work

    statusBar()->hide();
}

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
    m_exportButton = ghost(tr("Export"), topBar, tr("Export note with anchors (Ctrl+Shift+E)"));
    auto *helpButton = ghost(tr("Help"), topBar, tr("Keyboard shortcuts (F1)"));
    auto *settingsButton = ghost(tr("Settings"), topBar);
    top->addWidget(m_exportButton);
    top->addWidget(settingsButton);
    top->addWidget(helpButton);
    top->addStretch(1);
    // The top bar is the window's title bar (VS Code style): window buttons
    // where the OS puts them, native traffic lights on macOS.
    WindowChrome::install(this, topBar, top);
    canvasLayout->addWidget(topBar);

    // Two screens: Home (sidebar and the notes table) and the note screen
    // (sources and editor). Only one is shown, so the hidden one costs
    // nothing to paint. Panels are rounded (Theme::RadiusPane) and float on
    // the frame with 8 px gaps.
    m_screens = new QStackedWidget(canvas);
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
        tr("Bring in a PDF, EPUB, HTML, Markdown or text file to read on its own."), false,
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
    auto *addTextButton = canvasButton(tr("+ Text"), tr("Add a placed text block"));
    auto *addSourceButton = canvasButton(
        tr("+ Source"), tr("Add a PDF, image, survey, measurement or model source"));
    m_canvasEditButton = canvasButton(tr("Edit"), tr("Edit the selected object"));
    m_canvasDeleteButton = canvasButton(tr("Delete"), tr("Delete the selected object"));
    m_canvasLinkButton = canvasButton(tr("Link"), tr("Link the selected decision to an observation it relies on"));
    m_canvasUnlinkButton = canvasButton(tr("Unlink"), tr("Remove observation links for the selected object"));
    auto *overviewButton = canvasButton(tr("Overview"), tr("Fit the whole canvas; Esc resumes the route in Read mode"));
    m_canvasRouteButton = canvasButton(tr("Free inspect"), tr("Stop the route and inspect the canvas freely; Return restores your place"));
    m_canvasModeButton = canvasButton(tr("Read"), tr("Switch between composing and directed reading"));
    m_canvasModeButton->setCheckable(true);
    canvasHeader->addWidget(addTextButton);
    canvasHeader->addWidget(addSourceButton);
    canvasHeader->addWidget(m_canvasEditButton);
    canvasHeader->addWidget(m_canvasDeleteButton);
    canvasHeader->addWidget(m_canvasLinkButton);
    canvasHeader->addWidget(m_canvasUnlinkButton);
    canvasHeader->addSpacing(6);
    canvasHeader->addWidget(overviewButton);
    canvasHeader->addWidget(m_canvasRouteButton);
    canvasHeader->addWidget(m_canvasModeButton);
    auto *canvasBody = new QHBoxLayout;
    canvasBody->setContentsMargins(0, 0, 0, 0);
    canvasBody->setSpacing(0);
    m_canvas = new CanvasWidget(canvasPane);
    canvasBody->addWidget(m_canvas, 1);
    auto *viewsPanel = new QWidget(canvasPane);
    viewsPanel->setFixedWidth(220);
    viewsPanel->setObjectName(QStringLiteral("Pane"));
    viewsPanel->setAttribute(Qt::WA_StyledBackground, true);
    auto *viewsLayout = new QVBoxLayout(viewsPanel);
    viewsLayout->setContentsMargins(10, 10, 10, 10);
    viewsLayout->setSpacing(6);
    auto *viewsTitle = new QLabel(tr("VIEWS · SCROLL ORDER"), viewsPanel);
    viewsTitle->setObjectName(QStringLiteral("Section"));
    viewsLayout->addWidget(viewsTitle);
    auto *viewsHint = new QLabel(
        tr("Each view is a camera position over the same canvas. "
           "Scrolling in Read moves the canvas between them; nothing is copied."),
        viewsPanel);
    viewsHint->setWordWrap(true);
    QPalette viewsHintPal = viewsHint->palette();
    viewsHintPal.setColor(QPalette::WindowText, Theme::TextMuted);
    viewsHint->setPalette(viewsHintPal);
    viewsLayout->addWidget(viewsHint);
    m_canvasViews = new QListWidget(viewsPanel);
    m_canvasViews->setObjectName(QStringLiteral("CanvasViews"));
    m_canvasViews->setSelectionMode(QAbstractItemView::SingleSelection);
    viewsLayout->addWidget(m_canvasViews, 1);
    auto *viewButtons = new QHBoxLayout;
    viewButtons->setSpacing(4);
    auto *addViewButton = canvasButton(tr("Add view"), tr("Record the current camera as the next view"));
    auto *viewUpButton = canvasButton(tr("↑"), tr("Move the selected view earlier"));
    auto *viewDownButton = canvasButton(tr("↓"), tr("Move the selected view later"));
    auto *removeViewButton = canvasButton(tr("✕"), tr("Remove the selected view"));
    viewButtons->addWidget(addViewButton);
    viewButtons->addWidget(viewUpButton);
    viewButtons->addWidget(viewDownButton);
    viewButtons->addWidget(removeViewButton);
    viewsLayout->addLayout(viewButtons);
    canvasBody->addWidget(viewsPanel);
    canvasPaneLayout->addLayout(canvasBody, 1);
    m_canvasStatus = new QLabel(canvasPane);
    m_canvasStatus->setObjectName(QStringLiteral("StatusMono"));
    m_canvasStatus->setContentsMargins(14, 4, 14, 8);
    canvasPaneLayout->addWidget(m_canvasStatus);
    m_screens->addWidget(canvasScreen);
    m_canvasScreen = canvasScreen;

    connect(addTextButton, &QPushButton::clicked, this, [this] {
        m_canvas->addTextObject();
        m_canvas->setFocus();
    });
    connect(addSourceButton, &QPushButton::clicked, this, &MainWindow::addCanvasSource);
    connect(m_canvasEditButton, &QPushButton::clicked, this, &MainWindow::editCanvasObject);
    connect(m_canvasDeleteButton, &QPushButton::clicked, this, [this] {
        m_canvas->removeSelectedObject();
    });
    connect(m_canvasLinkButton, &QPushButton::clicked, this, &MainWindow::linkCanvasObject);
    connect(m_canvasUnlinkButton, &QPushButton::clicked, this, &MainWindow::unlinkCanvasObject);
    connect(overviewButton, &QPushButton::clicked, this, [this] { m_canvas->overview(); });
    connect(m_canvasRouteButton, &QPushButton::clicked, this, [this] {
        if (!m_canvas) return;
        if (m_canvas->exploring()) m_canvas->resumeRoute();
        else m_canvas->pauseRoute();
    });
    connect(m_canvasModeButton, &QPushButton::toggled, this, [this](bool read) {
        m_canvas->setMode(read ? CanvasWidget::Mode::Read : CanvasWidget::Mode::Edit);
        m_canvasModeButton->setText(read ? tr("Edit") : tr("Read"));
        updateCanvasActions();
        m_canvas->setFocus();
    });
    connect(m_canvasTitle, &QLineEdit::textEdited, this, [this] { markCanvasDirty(); });
    connect(addViewButton, &QPushButton::clicked, this, [this] {
        m_canvas->addView();
        refreshCanvasViews();
        m_canvasViews->setCurrentRow(int(m_canvas->views().size()) - 1);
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
    connect(m_canvasViews, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && m_canvasViews->hasFocus()) m_canvas->goToView(row, true);
    });
    connect(m_canvas, &CanvasWidget::edited, this, [this] { markCanvasDirty(); });
    connect(m_canvas, &CanvasWidget::viewsChanged, this, [this] { refreshCanvasViews(); });
    connect(m_canvas, &CanvasWidget::selectionChanged, this, [this] { updateCanvasActions(); });
    connect(m_canvas, &CanvasWidget::exploringChanged, this, [this](bool) { updateCanvasRouteButton(); });
    connect(m_canvas, &CanvasWidget::statusMessage, this, [this](const QString &message) {
        m_canvasStatus->setText(message);
    });
    connect(m_canvas, &CanvasWidget::followSourceRequested, this, &MainWindow::showSourceExcursion);

    // Home sidebar: part of the frame. Workspace card, navigation, notes.
    auto *sidebar = new QWidget(home);
    // 248 px wide, but no width floor: it hides under 900 px (see
    // eventFilter), and a floor would stop the window snapping narrow.
    sidebar->setMinimumWidth(1);
    sidebar->setMaximumWidth(248);
    sidebar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    auto *sidebarLayout = new QVBoxLayout(sidebar);
    sidebarLayout->setContentsMargins(12, 4, 12, 12);
    sidebarLayout->setSpacing(2);
    m_workspaceCard = new WorkspaceCard(sidebar);
    sidebarLayout->addWidget(m_workspaceCard);
    sidebarLayout->addSpacing(14);
    m_navHome = new NavItem(QStringLiteral("⌂"), tr("Home"), QString(), sidebar);
    m_navHome->setSelected(true);
    auto *navSearch = new NavItem(QStringLiteral("⌕"), tr("Search"), tr("Ctrl+K"), sidebar);
    auto *navNew = new NavItem(QStringLiteral("+"), tr("New work"), tr("Ctrl+N"), sidebar);
    navSearch->clicked = [this] { m_palette->open(); };
    navNew->clicked = [this] { openNewWork(); };
    sidebarLayout->addWidget(m_navHome);
    sidebarLayout->addWidget(navSearch);
    sidebarLayout->addWidget(navNew);
    sidebarLayout->addSpacing(18);
    auto *section = new QLabel(tr("RECENTS"), sidebar);
    section->setObjectName(QStringLiteral("Section"));
    section->setContentsMargins(10, 0, 0, 6);
    sidebarLayout->addWidget(section);
    m_list = new QListWidget(sidebar);
    m_list->setObjectName(QStringLiteral("WorkList"));
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setTextElideMode(Qt::ElideRight);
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
    crumbRow->addStretch(1);
    // Actions sit on the breadcrumb row and the search on the tabs row, so
    // Home stays narrow enough for the window to snap to a third/half of
    // the screen (window managers refuse to snap a wider window).
    m_deleteButton = ghost(tr("Delete"), homeMain, tr("Delete the selected work"));
    crumbRow->addWidget(m_deleteButton);
    m_newButton = new QPushButton(tr("+ New work"), homeMain);
    m_newButton->setObjectName(QStringLiteral("Primary"));
    m_newButton->setCursor(Qt::PointingHandCursor);
    m_newButton->setToolTip(tr("New work (Ctrl+N)"));
    crumbRow->addWidget(m_newButton);
    homeMainLayout->addLayout(crumbRow);
    auto *toolRow = new QHBoxLayout;
    toolRow->setContentsMargins(16, 4, 16, 12);
    toolRow->setSpacing(8);
    m_homeTabs = new SegmentedTabs({tr("All"), tr("Notes"), tr("Documents"), tr("Canvases")},
                                   homeMain);
    toolRow->addWidget(m_homeTabs);
    toolRow->addStretch(1);
    m_search = new QLineEdit(homeMain);
    m_search->setPlaceholderText(tr("Search work…"));
    m_search->setClearButtonEnabled(true);
    m_search->setMinimumWidth(110);
    m_search->setMaximumWidth(240);
    m_search->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_search->setFixedHeight(32);
    toolRow->addWidget(m_search);
    homeMainLayout->addLayout(toolRow);
    m_notesTable = new NotesTable(homeMain);
    homeMainLayout->addWidget(m_notesTable, 1);
    homeLayout->addWidget(homeMain, 1);
    // Narrow window: the sidebar steps aside (the table lists every note).
    m_homeSidebar = sidebar;
    home->installEventFilter(this);
    m_notesTable->activated = [this](const QString &id) {
        openWork(id);
        showNoteScreen();
    };
    m_homeTabs->changed = [this](int index) {
        static const char *names[] = {"All work", "Notes", "Documents", "Canvases"};
        m_crumb->setText(tr(names[qBound(0, index, 3)]));
        rebuildRecent();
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
    m_activity = new ActivityBar(editor);
    footer->addWidget(m_activity);
    footer->addSpacing(10);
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
    resize(1360, 860);
    // The app opens on Home.
    m_screens->setCurrentWidget(m_homeScreen);
    m_homeButton->setEnabled(false);
}

void MainWindow::connectSignals()
{
    connect(m_search, &QLineEdit::textChanged, this, [this] { m_filterTimer->start(); });
    connect(m_filterTimer, &QTimer::timeout, this, &MainWindow::applyWorkFilter);
    connect(m_list, &QListWidget::currentRowChanged, this, [this] { onSelectionChanged(); });
    // Picking a note on Home opens it on the note screen.
    connect(m_list, &QListWidget::itemClicked, this, [this] {
        onSelectionChanged();
        showNoteScreen();
    });
    connect(m_list, &QListWidget::itemActivated, this, [this] {
        onSelectionChanged();
        showNoteScreen();
    });
    connect(m_newButton, &QPushButton::clicked, this, &MainWindow::openNewWork);
    connect(m_documents, &DocumentStore::documentsChanged, this, [this] {
        refreshList();
        if (m_screens->currentWidget() == m_homeScreen) rebuildRecent();
    });
    connect(m_canvases, &CanvasStore::canvasesChanged, this, [this] {
        refreshList();
        if (m_screens->currentWidget() == m_homeScreen) rebuildRecent();
    });
    connect(m_canvases, &CanvasStore::canvasSaved, this, [this](const QString &id) {
        m_filterCacheValid = false;
        const CanvasWork *saved = m_canvases->canvas(id);
        if (!saved) return;
        for (int row = 0; row < m_list->count(); ++row) {
            QListWidgetItem *item = m_list->item(row);
            if (item->data(Qt::UserRole).toString() != id) continue;
            item->setText(saved->displayTitle());
            item->setToolTip(tr("Canvas · %1 objects · %2 views")
                                 .arg(saved->objects.size()).arg(saved->views.size()));
            break;
        }
    });
    connect(m_deleteButton, &QPushButton::clicked, this, &MainWindow::deleteCurrentNote);
    connect(m_title, &QLineEdit::textEdited, this, &MainWindow::onEditorChanged);
    connect(m_body, &MarkdownEditor::sourceChanged, this, &MainWindow::onEditorChanged);
    connect(m_body, &MarkdownEditor::sourceEdited, this, &MainWindow::onEditorSourceEdited);
    connect(m_saveTimer, &QTimer::timeout, this, &MainWindow::flushPendingSave);
    connect(m_store, &NoteStore::notesChanged, this, &MainWindow::refreshList);
    connect(m_store, &NoteStore::notesChanged, this, [this] {
        if (m_screens->currentWidget() == m_homeScreen) rebuildRecent();
    });
    connect(m_sources, &SourcePane::documentsChanged, this, &MainWindow::onDocumentsChanged);
    connect(m_sources, &SourcePane::currentChanged, this, &MainWindow::onSourceChanged);
    connect(m_sources, &SourcePane::quotesPinned, this, &MainWindow::onQuotesPinned);
    connect(m_sources, &SourcePane::blocksAssigned, this, &MainWindow::onBlocksAssigned);
    // Background work shows in the footer so slow (CPU-only) runs never
    // look stuck. Keys are per source so parallel files show separately.
    connect(m_sources, &SourcePane::blockProgress, this,
            [this](const QString &path, int done, int total) {
                m_activity->setJob(QStringLiteral("blocks:") + path,
                                   tr("Parsing %1").arg(QFileInfo(path).fileName()), done, total);
            });
    connect(m_sources, &SourcePane::blockWorkFinished, this, [this](const QString &path) {
        m_activity->finishJob(QStringLiteral("blocks:") + path);
    });
    connect(m_index, &SearchIndex::sourceProgress, this,
            [this](const QString &path, int done, int total) {
                m_activity->setJob(QStringLiteral("fts:") + path,
                                   tr("Indexing %1").arg(QFileInfo(path).fileName()), done, total);
            });
    connect(m_index, &SearchIndex::sourceFinished, this, [this](const QString &path) {
        m_activity->finishJob(QStringLiteral("fts:") + path);
    });
    if (m_paragraphs) {
        connect(m_paragraphs, &ParagraphIndex::statusChanged, this,
                [this](ParagraphStatus status, const QString &message, int done, int total) {
                    const QString key = QStringLiteral("semantic");
                    if (status == ParagraphStatus::Starting || status == ParagraphStatus::Indexing) {
                        QString label = message;
                        if (label.endsWith(QStringLiteral("…"))) label.chop(1);
                        m_activity->setJob(key, label, done, total);
                    } else {
                        m_activity->finishJob(key);
                    }
                });
    }
    connect(m_sources, &SourcePane::documentBlocksReady, this, [this](const QByteArray &sha) {
        if (m_unassignedShas.contains(sha)) requestBlockAssignments(sha);
    });
    connect(m_sources, &SourcePane::sourceInfoRequested, this, &MainWindow::editSourceInfo);
    connect(m_sources, &SourcePane::addArxivRequested, this, &MainWindow::addSourceByArxiv);
    connect(m_sources, &SourcePane::addDoiRequested, this, &MainWindow::addSourceByDoi);
    connect(m_sources, &SourcePane::hasDocumentsChanged, this, [this](bool has) {
        m_addSourceButton->setVisible(!has && !m_currentId.isEmpty());
        if (has) {
            applySourcePaneWidth();
        }
    });
    connect(m_body, &QTextEdit::cursorPositionChanged, this, &MainWindow::onCursorAnchor);
    connect(m_store, &NoteStore::noteSaved, this, &MainWindow::onNoteSaved);

    auto *newAction = new QAction(this);
    newAction->setShortcut(QKeySequence::New);
    newAction->setShortcutContext(Qt::WindowShortcut);
    connect(newAction, &QAction::triggered, this, &MainWindow::openNewWork);
    addAction(newAction);

    auto *homeAction = new QAction(this);
    homeAction->setShortcut(QKeySequence(QStringLiteral("Alt+Home")));
    homeAction->setShortcutContext(Qt::WindowShortcut);
    connect(homeAction, &QAction::triggered, this, &MainWindow::showHome);
    addAction(homeAction);

    auto *saveAction = new QAction(this);
    saveAction->setShortcut(QKeySequence::Save);
    saveAction->setShortcutContext(Qt::WindowShortcut);
    connect(saveAction, &QAction::triggered, this, &MainWindow::flushPendingSave);
    addAction(saveAction);

    // The note list filter (Ctrl+F is find in the note or source).
    auto *filterAction = new QAction(this);
    filterAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+F")));
    filterAction->setShortcutContext(Qt::WindowShortcut);
    connect(filterAction, &QAction::triggered, this, [this] {
        m_search->setFocus();
        m_search->selectAll();
    });
    addAction(filterAction);

    m_palette = new SearchPalette(m_index, m_paragraphs, this);
    m_palette->setPlacementWidget(m_body);
    m_palette->setTitleResolver([this](const QString &id) {
        if (const Note *note = m_store->note(id)) return note->displayTitle();
        if (const SourceDocument *document = m_documents->document(id)) {
            return document->displayTitle();
        }
        return QString();
    });
    connect(m_palette, &SearchPalette::activated, this, [this](const SearchIndex::Hit &hit) {
        openSearchResult(hit.noteId, hit.path, hit.page);
    });
    connect(m_palette, &SearchPalette::paragraphActivated, this,
            [this](const ParagraphHit &hit) {
                if (m_palette->citationMode()) {
                    insertCitation(hit);
                } else {
                    openParagraph(hit);
                }
            });
    connect(m_palette, &SearchPalette::paragraphHighlighted, this,
            [this](const ParagraphHit &hit) { previewParagraph(hit); });
    connect(m_palette, &SearchPalette::dismissed, this, [this] {
        m_sources->clearParagraphHighlight();
    });
    auto *searchAction = new QAction(this);
    searchAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+K")));
    searchAction->setShortcutContext(Qt::WindowShortcut);
    connect(searchAction, &QAction::triggered, this, &MainWindow::openSearchForCursor);
    addAction(searchAction);

    // Ctrl+F: find in whichever side has focus, the note or the source.
    m_noteFind = new FindBar(m_body);
    m_sourceFind = new FindBar(m_sources->findHost());
    connect(m_noteFind, &FindBar::queryChanged, this, [this](const QString &query) {
        const QPair<int, int> r = m_body->findStep(query, 0);
        m_noteFind->setCount(r.first, query.isEmpty() ? -1 : r.second);
    });
    auto noteStep = [this](int direction) {
        const QPair<int, int> r = m_body->findStep(m_noteFind->query(), direction);
        m_noteFind->setCount(r.first, m_noteFind->query().isEmpty() ? -1 : r.second);
    };
    connect(m_noteFind, &FindBar::next, this, [noteStep] { noteStep(1); });
    connect(m_noteFind, &FindBar::previous, this, [noteStep] { noteStep(-1); });
    connect(m_noteFind, &FindBar::closed, this, [this] {
        m_body->clearFind();
        m_body->setFocus();
    });
    connect(m_sourceFind, &FindBar::queryChanged, this,
            [this](const QString &query) { m_sources->find(query, 0); });
    connect(m_sourceFind, &FindBar::next, this, [this] { m_sources->find(m_sourceFind->query(), 1); });
    connect(m_sourceFind, &FindBar::previous, this, [this] { m_sources->find(m_sourceFind->query(), -1); });
    connect(m_sourceFind, &FindBar::closed, this, [this] {
        m_sources->clearFind();
        m_sources->setFocus();
    });
    connect(m_sources, &SourcePane::findCount, m_sourceFind, &FindBar::setCount);
    connect(m_sources, &SourcePane::findRequested, this,
            [this] { m_sourceFind->open(m_sources->selectedTextForFind()); });
    connect(m_sources, &SourcePane::currentChanged, this, [this] {
        // Another source: the same query, searched there.
        if (m_sourceFind->isVisible()) m_sources->find(m_sourceFind->query(), 0);
    });
    auto *findAction = new QAction(this);
    findAction->setShortcut(QKeySequence::Find);
    findAction->setShortcutContext(Qt::WindowShortcut);
    connect(findAction, &QAction::triggered, this, [this] {
        QWidget *focus = QApplication::focusWidget();
        const bool inSource = focus && (focus == m_sources || m_sources->isAncestorOf(focus));
        if (inSource) {
            m_sourceFind->open(m_sources->selectedTextForFind());
        } else {
            m_noteFind->open(m_body->textCursor().selectedText());
        }
    });
    addAction(findAction);

    auto *helpAction = new QAction(this);
    helpAction->setShortcut(QKeySequence(Qt::Key_F1));
    helpAction->setShortcutContext(Qt::WindowShortcut);
    auto *exportAction = new QAction(this);
    exportAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+E")));
    exportAction->setShortcutContext(Qt::WindowShortcut);
    connect(exportAction, &QAction::triggered, this, &MainWindow::exportWorkspace);
    addAction(exportAction);

    connect(helpAction, &QAction::triggered, this, [this] {
        QMessageBox::information(this, tr("Keyboard shortcuts"),
            tr("Editing\n"
               "  Backspace / Delete  Delete selection or previous/next character\n"
               "  Enter               New line\n"
               "  Tab                 Insert a tab\n"
               "  Ctrl+A              Select all\n"
               "  Ctrl+C / X / V      Copy / cut / paste\n"
               "  Ctrl+Z              Undo\n"
               "  Ctrl+Y, Ctrl+Shift+Z Redo\n"
               "  Arrows, Home/End    Move cursor (hold Shift to select)\n"
               "\nNotes\n"
               "  Ctrl+N              New work\n"
               "  Alt+Home            Home: all work and recents\n"
               "  Ctrl+S              Save now (also autosaves after 500 ms)\n"
               "  Ctrl+F              Find in the note or source (whichever has focus)\n"
               "                      (Enter / Shift+Enter: next / previous)\n"
               "  Ctrl+Shift+F        Filter the work list\n"
               "  Ctrl+1..9          Show source N (press again to return)\n"
               "  Hold Ctrl           Expand source names at bottom\n"
               "  Ctrl+K             Find/cite the paragraph at the cursor\n"
               "                      (↑↓ previews in the PDF, Enter cites)\n"
               "  Ctrl+Shift+E       Export note with anchors\n"
               "\nFormatting (toolbar, or type the Markdown)\n"
               "  Ctrl+B / Ctrl+I    Bold / italic\n"
               "  Alt+Shift+5        Strikethrough\n"
               "  Ctrl+E             Inline code\n"
               "  Ctrl+Shift+K       Link\n"
               "  Ctrl+Alt+0…4       Normal text / Heading 1–4\n"
               "  Ctrl+Shift+8/7/9   Bullets / numbers / checklist\n"
               "  Ctrl+Shift+.       Quote\n"
               "  Ctrl+Alt+C         Code block\n"
               "  F1                  This help\n"
               "\nOffline paragraph model\n"
               "  Harrier-OSS-v1-0.6B Q4_K_M (MIT), served locally by llama-server.\n"
               "  SHA-256 is pinned in resources/harrier-model.json; the licence\n"
               "  notices are in LICENSE-THIRD-PARTY. Nothing leaves this computer."));
    });
    addAction(helpAction);
}

void MainWindow::ensureFilterCache()
{
    const QString filter = m_search->text().trimmed();
    if (m_filterCacheValid && m_filterCacheText == filter) return;
    m_filterCacheValid = true;
    m_filterCacheText = filter;
    m_filterMatchedNotes.clear();
    m_filterMatchedDocs.clear();
    m_filterMatchedCanvases.clear();
    if (filter.isEmpty()) return;
    for (const Note &note : m_store->notes()) {
        if (note.title.contains(filter, Qt::CaseInsensitive)
            || note.body.contains(filter, Qt::CaseInsensitive)) {
            m_filterMatchedNotes.insert(note.id);
        }
    }
    for (const SourceDocument &document : m_documents->documents()) {
        if (document.title.contains(filter, Qt::CaseInsensitive)
            || QFileInfo(document.path).fileName().contains(filter, Qt::CaseInsensitive)) {
            m_filterMatchedDocs.insert(document.id);
        }
    }
    for (const CanvasWork &canvas : m_canvases->canvases()) {
        bool match = canvas.title.contains(filter, Qt::CaseInsensitive);
        if (!match) {
            for (const CanvasObject &object : canvas.objects) {
                if (object.kind == QLatin1String("text")
                    && object.text.contains(filter, Qt::CaseInsensitive)) {
                    match = true;
                    break;
                }
            }
        }
        if (match) m_filterMatchedCanvases.insert(canvas.id);
    }
}

QString MainWindow::populateWorkList(bool selectCurrent)
{
    const QString preferredId = !m_currentCanvasId.isEmpty() ? m_currentCanvasId
        : !m_currentDocumentId.isEmpty() ? m_currentDocumentId : m_currentId;
    const QString filter = m_search->text().trimmed();
    ensureFilterCache();

    struct Entry
    {
        QString id;
        QString title;
        QString tooltip;
        QString kind;
        QDateTime modified;
    };
    QVector<Entry> entries;
    entries.reserve(m_store->notes().size() + m_documents->documents().size()
                    + m_canvases->canvases().size());
    for (const Note &note : m_store->notes()) {
        if (!filter.isEmpty() && !m_filterMatchedNotes.contains(note.id)) continue;
        entries.append({note.id, note.displayTitle(), note.body.left(kPreviewLength),
                        QStringLiteral("note"), note.modified});
    }
    for (const SourceDocument &document : m_documents->documents()) {
        if (!filter.isEmpty() && !m_filterMatchedDocs.contains(document.id)) continue;
        const QString name = QFileInfo(document.path).fileName();
        entries.append({document.id, document.displayTitle(),
                        tr("Document · %1").arg(name), QStringLiteral("document"),
                        document.modified});
    }
    for (const CanvasWork &canvas : m_canvases->canvases()) {
        if (!filter.isEmpty() && !m_filterMatchedCanvases.contains(canvas.id)) continue;
        entries.append({canvas.id, canvas.displayTitle(),
                        tr("Canvas · %1 objects · %2 views").arg(canvas.objects.size())
                            .arg(canvas.views.size()),
                        QStringLiteral("canvas"), canvas.modified});
    }
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        return a.modified > b.modified;
    });

    m_list->blockSignals(true);
    m_list->clear();
    for (const Entry &entry : std::as_const(entries)) {
        auto *item = new QListWidgetItem(entry.title, m_list);
        item->setData(Qt::UserRole, entry.id);
        item->setData(Qt::UserRole + 1, entry.kind);
        item->setToolTip(entry.tooltip);
    }
    int preferredRow = -1;
    for (int row = 0; row < m_list->count(); ++row) {
        if (m_list->item(row)->data(Qt::UserRole).toString() == preferredId) {
            preferredRow = row;
            break;
        }
    }
    if (selectCurrent) {
        m_list->setCurrentRow(preferredRow);
        m_list->blockSignals(false);
        return {};
    }
    m_list->blockSignals(false);

    if (preferredRow >= 0) return preferredId;
    if (m_list->count() > 0) {
        return m_list->item(0)->data(Qt::UserRole).toString();
    }
    return {};
}

void MainWindow::refreshList()
{
    flushPendingSave();
    m_filterCacheValid = false;
    openWork(populateWorkList(false));
    updateEditorState();
}

void MainWindow::applyWorkFilter()
{
    populateWorkList(true);
    if (m_screens->currentWidget() == m_homeScreen) rebuildRecent();
}

void MainWindow::refreshReferencedAnchors(const Note &note, const QString &body)
{
    m_referenceBody = body;
    m_anchorRefCounts.clear();
    countAnchorTokens(body, 0, int(body.size()) + 1, m_anchorRefCounts, 1);
    m_anchorCountsValid = true;
    QVector<bool> referenced(note.anchors.size(), false);
    for (int k = 0; k < note.anchors.size(); ++k) {
        const QString &id = note.anchors.at(k).id;
        referenced[k] = !id.isEmpty() && m_anchorRefCounts.value(id, 0) > 0;
    }
    m_sources->setReferencedAnchors(referenced);
}

void MainWindow::onEditorSourceEdited(int start, int removed, int added)
{
    if (m_loading || m_currentId.isEmpty()) return;
    const Note *note = m_store->note(m_currentId);
    if (!note) return;
    const QString body = m_body->markdownSource();
    if (!m_anchorCountsValid || start < 0 || removed < 0 || added < 0
        || start > m_referenceBody.size() || start + removed > m_referenceBody.size()
        || body.size() != m_referenceBody.size() - removed + added) {
        refreshReferencedAnchors(*note, body);
        return;
    }
    // Only link tokens starting near the edit can have appeared, changed or
    // vanished. (A token is at most "](anchor:" + 32-char id + ")" = 42 chars.)
    const int from = qMax(0, start - kAnchorWindowMargin);
    countAnchorTokens(m_referenceBody, from, start + removed, m_anchorRefCounts, -1);
    countAnchorTokens(body, from, start + added, m_anchorRefCounts, 1);
    m_referenceBody = body;
    QVector<bool> referenced(note->anchors.size(), false);
    for (int k = 0; k < note->anchors.size(); ++k) {
        const QString &id = note->anchors.at(k).id;
        referenced[k] = !id.isEmpty() && m_anchorRefCounts.value(id, 0) > 0;
    }
    m_sources->setReferencedAnchors(referenced);
}

void MainWindow::pruneOrphanedContent()
{
    QVector<QString> liveSources;
    QVector<QByteArray> keepDocs;
    for (const Note &note : m_store->notes()) {
        for (const QString &path : note.documents) liveSources.append(path);
        for (const Anchor &anchor : note.anchors) {
            if (anchor.sourceSha256.size() == 32) keepDocs.append(anchor.sourceSha256);
        }
    }
    for (const SourceDocument &document : m_documents->documents()) {
        liveSources.append(document.path);
    }
    m_sources->pruneOrphanedContent(liveSources, keepDocs);
}

void MainWindow::onSelectionChanged()
{
    const QListWidgetItem *item = m_list->currentItem();
    if (!item) {
        openWork(QString());
        return;
    }
    const QString kind = item->data(Qt::UserRole + 1).toString();
    const QString id = item->data(Qt::UserRole).toString();
    if (kind == QLatin1String("canvas")) {
        switchToCanvas(id);
    } else if (kind == QLatin1String("document")) {
        openDocument(id);
    } else {
        switchToNote(id);
    }
}

void MainWindow::switchToNote(const QString &id)
{
    if (id != m_currentId || !m_currentDocumentId.isEmpty() || !m_currentCanvasId.isEmpty()) {
        flushPendingSave();
        saveSourcePaneWidth(); // the work being left keeps its own width
        m_currentDocumentId.clear();
        m_currentCanvasId.clear();
        m_canvasDirty = false;
        m_currentId = id;
        loadSourcePaneWidth();
        if (m_editorPane) m_editorPane->show();
        loadNoteIntoEditor(id);
    }

    selectWorkInList(id);
}

void MainWindow::loadNoteIntoEditor(const QString &id)
{
    m_loading = true;
    if (const Note *existing = m_store->note(id)) {
        // Older notes point at the user's original files: take private
        // copies once. Same bytes, so every anchor's hash still matches.
        bool migrated = false;
        Note copy = *existing;
        for (QString &path : copy.documents) {
            if (m_store->ownsSource(id, path)) {
                continue;
            }
            const QString imported = m_store->importSource(id, path);
            if (imported.isEmpty()) {
                continue; // original missing; leave it to show as broken
            }
            for (Anchor &anchor : copy.anchors) {
                if (anchor.sourceUri == path) {
                    anchor.sourceUri = imported;
                }
            }
            if (copy.sourceInfo.contains(path)) {
                copy.sourceInfo.insert(imported, copy.sourceInfo.take(path));
            }
            path = imported;
            migrated = true;
        }
        if (Note::migrateToAnchorIds(copy)) {
            migrated = true;
        }
        if (migrated) {
            m_store->save(copy);
        }
        const Note *note = m_store->note(id);
        m_title->setText(note->title);
        m_title->setCursorPosition(0); // show the start of long titles
        m_body->setMarkdownSource(note->body);
        m_referenceBody = note->body;
        m_anchorRefCounts.clear();
        m_anchorCountsValid = false;
        if (m_noteFind && m_noteFind->isVisible()) {
            m_noteFind->setCount(-1, -1); // the query stays; Enter finds in this note
        }
        m_status->setText(tr("Saved %1").arg(note->modified.time().toString(QStringLiteral("HH:mm:ss"))));
        // The note's text paints first; its sources (PDF parse, page layout,
        // first page render: 10-100 ms) load right after that frame. The
        // queued call lands behind the pending repaint, so a tap shows the
        // note at once, and a newer switch cancels a stale load.
        const quint64 serial = ++m_sourceLoadSerial;
        m_sourcesPending = true;
        m_pendingSourceNote = id;
        QMetaObject::invokeMethod(this, [this, serial] {
            if (serial == m_sourceLoadSerial) loadPendingSources();
        }, Qt::QueuedConnection);
    } else {
        ++m_sourceLoadSerial;
        m_sourcesPending = false;
        m_title->clear();
        m_sources->loadNoteDocuments({}, false);
        m_body->setMarkdownSource(QString());
        m_referenceBody.clear();
        m_anchorRefCounts.clear();
        m_anchorCountsValid = false;
        m_status->clear();
    }
    m_loading = false;
    updateEditorState();
}

void MainWindow::showHome()
{
    flushPendingSave();
    saveSourcePaneWidth();
    rebuildRecent();
    m_screens->setCurrentWidget(m_homeScreen);
    m_homeButton->setEnabled(false);
    m_notesTable->setFocus();
}

void MainWindow::showNoteScreen()
{
    if (!m_currentCanvasId.isEmpty() && m_canvasScreen) {
        m_screens->setCurrentWidget(m_canvasScreen);
        m_homeButton->setEnabled(true);
        m_canvas->setFocus();
        return;
    }
    if (m_screens->currentWidget() == m_noteScreen) return;
    m_screens->setCurrentWidget(m_noteScreen);
    m_homeButton->setEnabled(true);
    applySourcePaneWidth();
    if (!m_currentDocumentId.isEmpty()) {
        m_sources->setFocus();
        return;
    }
    if (!m_title->hasFocus()) m_body->setFocus();
}

void MainWindow::rebuildRecent()
{
    // Home's table: filtered by the tab and the search, newest first. Built
    // only while Home is shown (or about to be); rows are plain data.
    const QString filter = m_search->text().trimmed();
    const int tab = m_homeTabs->current(); // 0 all, 1 notes, 2 documents, 3 canvases
    ensureFilterCache();
    QVector<NotesTable::Row> rows;
    rows.reserve(m_store->notes().size() + m_documents->documents().size()
                 + m_canvases->canvases().size());
    static const QRegularExpression markup(QStringLiteral("[#*_`>\\[\\]]|\\(anchor:[a-z0-9]+\\)"));
    int noteCount = 0;
    int documentCount = 0;
    int canvasCount = 0;
    for (const Note &note : m_store->notes()) {
        ++noteCount;
        if (tab != 0 && tab != 1) continue;
        if (!filter.isEmpty() && !m_filterMatchedNotes.contains(note.id)) continue;
        QString preview = note.body.left(240);
        preview.replace(QLatin1Char('\n'), QLatin1Char(' '));
        rows.append({note.id, note.displayTitle(), preview.remove(markup).simplified(),
                     int(note.documents.size()), note.modified, false, false});
    }
    for (const SourceDocument &document : m_documents->documents()) {
        ++documentCount;
        if (tab != 0 && tab != 2) continue;
        if (!filter.isEmpty() && !m_filterMatchedDocs.contains(document.id)) continue;
        const QString name = QFileInfo(document.path).fileName();
        rows.append({document.id, document.displayTitle(), name, 1,
                     document.modified, true, false});
    }
    for (const CanvasWork &canvas : m_canvases->canvases()) {
        ++canvasCount;
        if (tab != 0 && tab != 3) continue;
        if (!filter.isEmpty() && !m_filterMatchedCanvases.contains(canvas.id)) continue;
        int sourceObjects = 0;
        QStringList textPreview;
        for (const CanvasObject &object : canvas.objects) {
            if (object.kind == QLatin1String("source")) ++sourceObjects;
            else if (!object.text.trimmed().isEmpty() && textPreview.size() < 3) {
                textPreview.append(object.text.simplified().left(50));
            }
        }
        const QString preview = textPreview.isEmpty()
            ? tr("%1 objects · %2 views").arg(canvas.objects.size()).arg(canvas.views.size())
            : textPreview.join(QStringLiteral(" · "));
        rows.append({canvas.id, canvas.displayTitle(), preview, sourceObjects,
                     canvas.modified, false, true});
    }
    std::sort(rows.begin(), rows.end(), [](const NotesTable::Row &a, const NotesTable::Row &b) {
        return a.modified > b.modified;
    });
    m_notesTable->setRows(rows);
    const QString currentId = !m_currentCanvasId.isEmpty() ? m_currentCanvasId
        : !m_currentDocumentId.isEmpty() ? m_currentDocumentId : m_currentId;
    m_notesTable->setCurrentId(currentId);
    QString subtitle = noteCount == 1 ? tr("1 note") : tr("%1 notes").arg(noteCount);
    if (documentCount > 0) subtitle += tr(" · %1 docs").arg(documentCount);
    if (canvasCount > 0) subtitle += tr(" · %1 canvases").arg(canvasCount);
    m_workspaceCard->setSubtitle(subtitle);
}

void MainWindow::loadPendingSources()
{
    // Runs after the switched-to note has painted, or at once when a search
    // result must show a source of a note that was just opened.
    if (!m_sourcesPending) return;
    m_sourcesPending = false;
    const Note *note = m_store->note(m_pendingSourceNote);
    if (!note) return;
    m_sources->setKnownAnchors(note->anchors);
    refreshReferencedAnchors(*note,
        m_currentId == note->id ? m_body->markdownSource() : note->body);
    pushSourceLabels(*note);
    m_sources->loadNoteDocuments(note->documents, true);
    // An anchor under the opening cursor could not be shown before its
    // source was loaded.
    m_lastCursorAnchor.clear();
    onCursorAnchor();
}

void MainWindow::updateEditorState()
{
    const bool hasNote = !m_currentId.isEmpty() && m_store->note(m_currentId) != nullptr;
    const bool hasDocument = !m_currentDocumentId.isEmpty()
        && m_documents->document(m_currentDocumentId) != nullptr;
    const bool hasCanvas = !m_currentCanvasId.isEmpty()
        && m_canvases->canvas(m_currentCanvasId) != nullptr;
    m_title->setEnabled(hasNote);
    m_body->setEnabled(hasNote);
    if (m_canvasTitle) m_canvasTitle->setEnabled(hasCanvas);
    if (m_formatBar) m_formatBar->setEnabled(hasNote);
    m_deleteButton->setEnabled(hasNote || hasDocument || hasCanvas);
    if (m_exportButton) m_exportButton->setEnabled(hasNote);
    updateCanvasActions();

    if (hasNote) {
        m_title->setPlaceholderText(tr("Title"));
        m_body->setPlaceholderText(tr("Start writing Markdown…"));
    } else {
        m_title->setPlaceholderText(tr("No note selected"));
        m_body->setPlaceholderText(tr("Create a note to start writing"));
    }
}

void MainWindow::onEditorChanged()
{
    if (m_loading || m_currentId.isEmpty()) {
        return;
    }
    m_status->setText(tr("Unsaved changes…"));
    m_saveTimer->start();
}

void MainWindow::saveCurrentEditor()
{
    m_saveTimer->stop();

    if (m_currentId.isEmpty()) {
        return;
    }
    const Note *existing = m_store->note(m_currentId);
    if (!existing) {
        return;
    }

    const QString title = m_title->text();
    const QString body = m_body->markdownSource();
    if (existing->title == title && existing->body == body) {
        m_status->setText(tr("Saved %1").arg(existing->modified.time().toString(QStringLiteral("HH:mm:ss"))));
        return;
    }

    Note note = *existing;
    note.title = title;
    note.body = body;
    if (m_store->save(note)) {
        m_status->setText(tr("Saved %1").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))));
    } else {
        m_status->setText(tr("Could not save the note"));
    }
}

void MainWindow::flushPendingSave()
{
    // A single-shot timer is already inactive when timeout() is emitted, so
    // do not gate this on isActive(). Both save methods are no-ops when
    // nothing changed or the other work kind is active.
    saveCurrentEditor();
    saveCurrentCanvas();
}

void MainWindow::onNoteSaved(const QString &id)
{
    m_filterCacheValid = false;
    if (const Note *note = m_store->note(id)) {
        m_index->indexNote(id, note->title, note->body); // queued to the worker
    }
    for (int row = 0; row < m_list->count(); ++row) {
        QListWidgetItem *item = m_list->item(row);
        if (item->data(Qt::UserRole).toString() != id) {
            continue;
        }
        if (const Note *note = m_store->note(id)) {
            item->setText(note->displayTitle());
            item->setToolTip(note->body.left(kPreviewLength));
        }
        break;
    }
}

void MainWindow::openNewWork()
{
    showNewWorkScreen();
}

void MainWindow::showNewWorkScreen()
{
    flushPendingSave();
    saveSourcePaneWidth();
    m_screens->setCurrentWidget(m_newWorkScreen);
    m_homeButton->setEnabled(true);
    // Enter after Ctrl+N makes a note, the primary action.
    m_newWorkNoteButton->setFocus();
}

void MainWindow::createDocumentFromFile()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open document"), QString(),
        tr("Documents (*.pdf *.epub *.html *.htm *.txt *.md);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    QString error;
    const SourceDocument document = m_documents->createFromFile(path, &error);
    if (document.id.isEmpty()) {
        QMessageBox::warning(this, tr("Open document"),
                             error.isEmpty() ? tr("The document could not be opened.") : error);
        return;
    }
    m_index->indexSource(document.id, document.path);
    if (m_paragraphs) {
        m_paragraphs->indexSource(document.id, document.path);
    }
    openDocument(document.id);
    showNoteScreen();
    m_sources->setFocus();
}

void MainWindow::createNote()
{
    flushPendingSave();
    if (!m_search->text().isEmpty()) {
        m_search->clear();
    }

    const Note note = m_store->createNote();
    switchToNote(note.id);
    showNoteScreen();
    m_title->setFocus();
    m_title->selectAll();
}

void MainWindow::createCanvas()
{
    flushPendingSave();
    if (!m_search->text().isEmpty()) {
        m_search->clear();
    }
    const CanvasWork canvas = m_canvases->createCanvas();
    switchToCanvas(canvas.id);
    showNoteScreen(); // redirects to the canvas screen
    m_canvasTitle->setFocus();
    m_canvasTitle->selectAll();
}

void MainWindow::switchToCanvas(const QString &id)
{
    const CanvasWork *stored = m_canvases->canvas(id);
    if (!stored) return;
    if (id == m_currentCanvasId) {
        m_screens->setCurrentWidget(m_canvasScreen);
        m_homeButton->setEnabled(true);
        updateEditorState();
        selectWorkInList(id);
        m_canvas->setFocus();
        return;
    }
    flushPendingSave();
    saveSourcePaneWidth();
    ++m_sourceLoadSerial;
    m_sourcesPending = false;
    m_pendingSourceNote.clear();

    m_loading = true;
    m_currentId.clear();
    m_currentDocumentId.clear();
    m_currentCanvasId = id;
    m_canvas->setCanvas(*stored);
    m_canvas->setMode(CanvasWidget::Mode::Edit);
    {
        QSignalBlocker block(m_canvasModeButton);
        m_canvasModeButton->setChecked(false);
        m_canvasModeButton->setText(tr("Read"));
    }
    m_canvasTitle->setText(stored->title);
    m_canvasTitle->setCursorPosition(0);
    m_canvasStatus->setText(tr("Saved %1").arg(
        stored->modified.time().toString(QStringLiteral("HH:mm:ss"))));
    refreshCanvasViews();
    m_canvasSaveTimer->stop();
    m_canvasDirty = false;
    m_loading = false;
    m_screens->setCurrentWidget(m_canvasScreen);
    m_homeButton->setEnabled(true);
    updateEditorState();
    selectWorkInList(id);
    m_canvas->setFocus();
}

void MainWindow::markCanvasDirty()
{
    if (m_loading || m_currentCanvasId.isEmpty()) return;
    m_canvasDirty = true;
    m_canvasSaveTimer->start();
    if (m_canvasStatus) m_canvasStatus->setText(tr("Unsaved changes…"));
}

void MainWindow::saveCurrentCanvas()
{
    if (m_canvasSaveTimer) m_canvasSaveTimer->stop();
    if (m_currentCanvasId.isEmpty() || !m_canvas || !m_canvasDirty) return;
    if (!m_canvases->canvas(m_currentCanvasId)) return;
    CanvasWork canvas = m_canvas->canvas();
    canvas.title = m_canvasTitle ? m_canvasTitle->text() : canvas.title;
    if (m_canvases->save(canvas)) {
        m_canvasDirty = false;
        if (m_canvasStatus) {
            m_canvasStatus->setText(tr("Saved %1").arg(
                QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))));
        }
    } else if (m_canvasStatus) {
        m_canvasStatus->setText(tr("Could not save the canvas"));
    }
}

void MainWindow::refreshCanvasViews()
{
    if (!m_canvasViews || !m_canvas) return;
    const int oldRow = m_canvasViews->currentRow();
    const QSignalBlocker block(m_canvasViews);
    m_canvasViews->clear();
    const QVector<CanvasView> &views = m_canvas->views();
    for (int i = 0; i < views.size(); ++i) {
        const CanvasView &view = views.at(i);
        auto *item = new QListWidgetItem(
            tr("%1 · (%2, %3) · %4×")
                .arg(i + 1)
                .arg(qRound(view.centerX))
                .arg(qRound(view.centerY))
                .arg(view.zoom, 0, 'f', 2),
            m_canvasViews);
        item->setToolTip(tr("Camera position %1 — drag to reorder with ↑ / ↓").arg(i + 1));
        if (i == int(m_canvas->routePosition() + 0.5)) m_canvasViews->setCurrentRow(i);
    }
    if (m_canvasViews->currentRow() < 0 && m_canvasViews->count() > 0) {
        m_canvasViews->setCurrentRow(qBound(0, oldRow, m_canvasViews->count() - 1));
    }
}

void MainWindow::updateCanvasActions()
{
    const bool editable = m_canvas && m_canvas->hasSelection()
        && m_canvas->mode() == CanvasWidget::Mode::Edit;
    if (m_canvasEditButton) m_canvasEditButton->setEnabled(editable);
    if (m_canvasDeleteButton) m_canvasDeleteButton->setEnabled(editable);
    if (m_canvasLinkButton) {
        m_canvasLinkButton->setEnabled(editable && m_canvas->selectedCanLink());
    }
    if (m_canvasUnlinkButton) {
        m_canvasUnlinkButton->setEnabled(editable && m_canvas->selectedHasLinks());
    }
    updateCanvasRouteButton();
}

void MainWindow::updateCanvasRouteButton()
{
    if (!m_canvasRouteButton || !m_canvas) return;
    const bool read = m_canvas->mode() == CanvasWidget::Mode::Read;
    m_canvasRouteButton->setEnabled(read);
    if (!read) {
        m_canvasRouteButton->setText(tr("Free inspect"));
        m_canvasRouteButton->setToolTip(
            tr("In Read mode, stop following the route and inspect freely"));
        return;
    }
    const bool exploring = m_canvas->exploring();
    m_canvasRouteButton->setText(exploring ? tr("Return to route") : tr("Free inspect"));
    m_canvasRouteButton->setToolTip(
        exploring ? tr("Return to your route position without losing your place (Esc)")
                  : tr("Stop the route and inspect freely; wheel pans and Ctrl+wheel zooms"));
}

void MainWindow::linkCanvasObject()
{
    if (!m_canvas || !m_canvas->hasSelection()) return;
    const CanvasObject selected = m_canvas->selectedObject();
    const bool selectedIsDecision = selected.kind == QLatin1String("text");
    if (!selectedIsDecision && selected.kind != QLatin1String("source")) return;
    QVector<const CanvasObject *> candidates;
    for (const CanvasObject &object : m_canvas->canvas().objects) {
        if (object.id == selected.id) continue;
        if (selectedIsDecision && object.kind == QLatin1String("source")) {
            candidates.append(&object);
        } else if (!selectedIsDecision && object.kind == QLatin1String("text")) {
            candidates.append(&object);
        }
    }
    if (candidates.isEmpty()) {
        QMessageBox::information(this, tr("Support link"),
            tr("Add a text decision or a source object to the canvas first, then link them."));
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Link observation to decision"));
    auto *root = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    root->addLayout(form);
    auto *counterpart = new QComboBox(&dialog);
    for (const CanvasObject *object : candidates) {
        QString label;
        if (object->kind == QLatin1String("source")) {
            label = tr("Observation · %1 (p.%2)")
                .arg(QFileInfo(object->sourcePath).fileName())
                .arg(object->page + 1);
        } else {
            label = tr("Decision · %1").arg(object->text.simplified().left(56));
        }
        counterpart->addItem(label, object->id);
    }
    auto *labelEdit = new QLineEdit(QStringLiteral("supports"), &dialog);
    auto *hint = new QLabel(
        tr("The arrow points from the observation toward the decision it supports. "
           "In Read mode, clicking a linked object frames the exact pair."), &dialog);
    hint->setWordWrap(true);
    form->addRow(selectedIsDecision ? tr("Supported by") : tr("Supports decision"), counterpart);
    form->addRow(tr("Relation label"), labelEdit);
    form->addRow(QString(), hint);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    const QString chosen = counterpart->currentData().toString();
    const bool ok = selectedIsDecision
        ? m_canvas->addSupportLink(selected.id, chosen, labelEdit->text())
        : m_canvas->addSupportLink(chosen, selected.id, labelEdit->text());
    if (!ok) {
        QMessageBox::information(this, tr("Support link"),
                                 tr("That link already exists or could not be created."));
        return;
    }
    updateCanvasActions();
    m_canvasStatus->setText(tr("Linked observation to decision"));
    m_canvas->setFocus();
}

void MainWindow::unlinkCanvasObject()
{
    if (!m_canvas || !m_canvas->selectedHasLinks()) return;
    const int removed = m_canvas->removeLinksForSelected();
    updateCanvasActions();
    if (removed > 0) m_canvasStatus->setText(tr("Removed %n support link(s)", nullptr, removed));
    m_canvas->setFocus();
}

void MainWindow::addCanvasSource()
{
    if (m_currentCanvasId.isEmpty() || !m_canvas) return;
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Add source to canvas"), QString(),
        tr("Sources (*.pdf *.png *.jpg *.jpeg *.webp *.bmp *.gif);;"
           "PDF (*.pdf);;Images (*.png *.jpg *.jpeg *.webp *.bmp *.gif);;All files (*)"));
    if (path.isEmpty()) return;
    const QString copy = m_canvases->importSource(m_currentCanvasId, path);
    if (copy.isEmpty()) {
        QMessageBox::warning(this, tr("Add source"),
                             tr("Could not copy the source into the canvas."));
        return;
    }
    if (!m_canvas->addSourceObject(copy)) {
        QFile::setPermissions(copy, QFile::permissions(copy) | QFileDevice::WriteOwner);
        QFile::remove(copy);
    } else {
        m_canvas->setFocus();
    }
}

void MainWindow::editCanvasObject()
{
    if (!m_canvas || !m_canvas->hasSelection()) return;
    CanvasObject object = m_canvas->selectedObject();
    QDialog dialog(this);
    dialog.setWindowTitle(object.kind == QLatin1String("text") ? tr("Edit text")
                                                               : tr("Edit source region"));
    auto *root = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    root->addLayout(form);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (object.kind == QLatin1String("text")) {
        auto *text = new QPlainTextEdit(object.text, &dialog);
        text->setMinimumHeight(140);
        text->setMinimumWidth(360);
        auto *fontSize = new QDoubleSpinBox(&dialog);
        fontSize->setRange(8, 240);
        fontSize->setDecimals(1);
        fontSize->setSuffix(QStringLiteral(" u"));
        fontSize->setValue(object.fontSize);
        auto *bold = new QCheckBox(tr("Bold"), &dialog);
        bold->setChecked(object.bold);
        auto *italic = new QCheckBox(tr("Italic"), &dialog);
        italic->setChecked(object.italic);
        auto *align = new QComboBox(&dialog);
        align->addItem(tr("Left"), 0);
        align->addItem(tr("Center"), 1);
        align->addItem(tr("Right"), 2);
        align->setCurrentIndex(qBound(0, object.align, 2));
        form->addRow(tr("Text"), text);
        form->addRow(tr("Font size"), fontSize);
        form->addRow(QString(), bold);
        form->addRow(QString(), italic);
        form->addRow(tr("Alignment"), align);
        if (dialog.exec() != QDialog::Accepted) return;
        object.text = text->toPlainText();
        object.fontSize = fontSize->value();
        object.bold = bold->isChecked();
        object.italic = italic->isChecked();
        object.align = align->currentData().toInt();
        m_canvas->updateSelectedObject(object);
        return;
    }

    auto *pathLabel = new QLabel(QFileInfo(object.sourcePath).fileName(), &dialog);
    auto *page = new QSpinBox(&dialog);
    const int pageCount = qMax(1, m_canvas->sourcePageCount(object.sourcePath));
    page->setRange(1, pageCount);
    page->setValue(qBound(0, object.page, pageCount - 1) + 1);
    auto *cropX = new QDoubleSpinBox(&dialog);
    auto *cropY = new QDoubleSpinBox(&dialog);
    auto *cropW = new QDoubleSpinBox(&dialog);
    auto *cropH = new QDoubleSpinBox(&dialog);
    for (QDoubleSpinBox *spin : {cropX, cropY, cropW, cropH}) {
        spin->setRange(-100000, 100000);
        spin->setDecimals(2);
        spin->setSingleStep(8);
    }
    if (!object.sourceRect.isEmpty()) {
        cropX->setValue(object.sourceRect.x());
        cropY->setValue(object.sourceRect.y());
        cropW->setValue(object.sourceRect.width());
        cropH->setValue(object.sourceRect.height());
    }
    const QString sourceSuffix = QFileInfo(object.sourcePath).suffix().toLower();
    const bool renderedSource = sourceSuffix == QLatin1String("pdf")
        || sourceSuffix == QLatin1String("png") || sourceSuffix == QLatin1String("jpg")
        || sourceSuffix == QLatin1String("jpeg") || sourceSuffix == QLatin1String("webp")
        || sourceSuffix == QLatin1String("bmp") || sourceSuffix == QLatin1String("gif");
    auto *hint = new QLabel(
        renderedSource
            ? tr("Crop in source units: PDF points for a PDF, pixels for an image. "
                 "Leave width and height zero to show the whole source.")
            : tr("External source: the original opens in its system application for "
                 "inspection; the canvas keeps this live card in place."), &dialog);
    hint->setWordWrap(true);
    if (!renderedSource) {
        page->setEnabled(false);
        cropX->setEnabled(false);
        cropY->setEnabled(false);
        cropW->setEnabled(false);
        cropH->setEnabled(false);
    }
    form->addRow(tr("Source"), pathLabel);
    form->addRow(tr("Page"), page);
    auto *cropRow = new QHBoxLayout;
    cropRow->addWidget(new QLabel(QStringLiteral("X"), &dialog));
    cropRow->addWidget(cropX);
    cropRow->addWidget(new QLabel(QStringLiteral("Y"), &dialog));
    cropRow->addWidget(cropY);
    cropRow->addWidget(new QLabel(QStringLiteral("W"), &dialog));
    cropRow->addWidget(cropW);
    cropRow->addWidget(new QLabel(QStringLiteral("H"), &dialog));
    cropRow->addWidget(cropH);
    form->addRow(tr("Crop"), cropRow);
    form->addRow(QString(), hint);
    if (dialog.exec() != QDialog::Accepted) return;
    object.page = page->value() - 1;
    if (cropW->value() <= 0 || cropH->value() <= 0) {
        object.sourceRect = QRectF();
    } else {
        object.sourceRect = QRectF(cropX->value(), cropY->value(),
                                   cropW->value(), cropH->value());
    }
    m_canvas->updateSelectedObject(object);
}

void MainWindow::showSourceExcursion(const QString &path, int page, const QRectF &sourceRect)
{
    if (path.isEmpty()) return;
    QImage image;
    QSizeF extent;
    const QString suffix = QFileInfo(path).suffix().toLower();
    const bool isImage = suffix == QLatin1String("png") || suffix == QLatin1String("jpg")
        || suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp")
        || suffix == QLatin1String("bmp") || suffix == QLatin1String("gif");
    if (isImage) {
        QImageReader reader(path);
        reader.setAutoTransform(true);
        image = reader.read(); // native full resolution
        extent = QSizeF(image.size());
    } else if (suffix == QLatin1String("pdf")) {
        QPdfDocument document;
        if (document.load(path) == QPdfDocument::Error::None && document.pageCount() > 0) {
            page = qBound(0, page, document.pageCount() - 1);
            const QSizeF points = document.pagePointSize(page);
            extent = points;
            // High-resolution page raster for inspection; the original file
            // can also be opened in its own application.
            qreal scale = 3.0;
            const qreal largest = qMax(points.width(), points.height()) * scale;
            if (largest > 4096.0) scale *= 4096.0 / largest;
            const QSize target(qMax(1, qRound(points.width() * scale)),
                               qMax(1, qRound(points.height() * scale)));
            QPdfDocumentRenderOptions options;
            options.setScaledSize(target);
            image = document.render(page, target, options);
        }
    }
    SourceExcursionDialog dialog(path, image, extent,
                                 extent.isEmpty() ? QRectF() : sourceRect, this);
    dialog.exec();
}

void MainWindow::openWork(const QString &id)
{
    if (id.isEmpty()) {
        switchToNote(QString());
        return;
    }
    if (m_canvases->canvas(id)) {
        switchToCanvas(id);
    } else if (m_documents->document(id)) {
        openDocument(id);
    } else {
        switchToNote(id);
    }
}

void MainWindow::selectWorkInList(const QString &id)
{
    m_list->blockSignals(true);
    int row = -1;
    for (int i = 0; i < m_list->count(); ++i) {
        if (m_list->item(i)->data(Qt::UserRole).toString() == id) {
            row = i;
            break;
        }
    }
    m_list->setCurrentRow(row);
    m_list->blockSignals(false);
}

void MainWindow::openDocument(const QString &id, bool deferSources)
{
    const SourceDocument *document = m_documents->document(id);
    if (!document) {
        return;
    }
    if (id == m_currentDocumentId) {
        const QString path = document->path;
        if (!deferSources && !m_sources->documents().contains(path)) {
            ++m_sourceLoadSerial; // cancel a queued deferred load
            m_sources->loadNoteDocuments({path}, false);
            m_currentSource = m_sources->currentIndex();
        }
        selectWorkInList(id);
        return;
    }

    flushPendingSave();
    saveSourcePaneWidth(); // the work being left keeps its own width
    ++m_sourceLoadSerial;
    m_sourcesPending = false;
    m_pendingSourceNote.clear();

    m_loading = true;
    m_currentId.clear();
    m_currentDocumentId = id;
    m_currentCanvasId.clear();
    m_canvasDirty = false;
    m_canvasSaveTimer->stop();
    loadSourcePaneWidth();
    if (m_editorPane) m_editorPane->hide();
    m_title->clear();
    m_body->setMarkdownSource(QString());
    m_lastCursorAnchor.clear();

    m_sources->setKnownAnchors({});
    m_sources->setReferencedAnchors({});
    QHash<QString, QString> titles;
    titles.insert(document->path, document->displayTitle());
    m_sources->setSourceTitles(titles);
    QHash<QString, QString> labels;
    labels.insert(document->path, tr("Document"));
    m_sources->setSourceLabels(labels);
    m_referenceBody.clear();
    m_anchorRefCounts.clear();
    m_anchorCountsValid = false;
    const QString documentPath = document->path;
    m_currentSource = -1;
    m_loading = false;
    if (deferSources) {
        // Like a note switch: show the document pane first, then load/parse
        // the source on the next event-loop pass.
        const quint64 serial = ++m_sourceLoadSerial;
        QMetaObject::invokeMethod(this, [this, serial, documentPath] {
            if (serial != m_sourceLoadSerial) return;
            m_sources->loadNoteDocuments({documentPath}, false);
            m_currentSource = m_sources->currentIndex();
        }, Qt::QueuedConnection);
    } else {
        m_sources->loadNoteDocuments({documentPath}, false);
        m_currentSource = m_sources->currentIndex();
    }

    m_previousSource = -1;
    updateEditorState();
    selectWorkInList(id);
}

void MainWindow::deleteCurrentNote()
{
    if (!m_currentCanvasId.isEmpty()) {
        const CanvasWork *canvas = m_canvases->canvas(m_currentCanvasId);
        if (!canvas) return;
        const auto answer = QMessageBox::question(
            this,
            tr("Delete canvas"),
            tr("Delete the canvas “%1”? This cannot be undone.").arg(canvas->displayTitle()),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (answer != QMessageBox::Yes) return;
        const QString id = m_currentCanvasId;
        m_canvasSaveTimer->stop();
        m_canvasDirty = false;
        m_currentCanvasId.clear();
        if (m_canvases->remove(id)) {
            showHome();
        } else {
            m_currentCanvasId = id;
            QMessageBox::warning(this, tr("Delete canvas"),
                                 tr("The canvas could not be deleted."));
        }
        return;
    }
    if (!m_currentDocumentId.isEmpty()) {
        const SourceDocument *document = m_documents->document(m_currentDocumentId);
        if (!document) {
            return;
        }
        const auto answer = QMessageBox::question(
            this,
            tr("Delete document"),
            tr("Delete the document “%1”? This cannot be undone.").arg(document->displayTitle()),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (answer != QMessageBox::Yes) {
            return;
        }
        const QString id = m_currentDocumentId;
        m_currentDocumentId.clear();
        if (m_documents->remove(id)) {
            m_index->removeNote(id);
            if (m_paragraphs) {
                m_paragraphs->removeNote(id);
            }
            pruneOrphanedContent();
            showHome();
        } else {
            m_currentDocumentId = id;
            QMessageBox::warning(this, tr("Delete document"),
                                 tr("The document could not be deleted."));
        }
        return;
    }

    if (m_currentId.isEmpty()) {
        return;
    }
    const Note *note = m_store->note(m_currentId);
    if (!note) {
        return;
    }

    const auto answer = QMessageBox::question(
        this,
        tr("Delete note"),
        tr("Delete “%1”? This cannot be undone.").arg(note->displayTitle()),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }

    const QString id = m_currentId;
    m_saveTimer->stop();
    m_currentId.clear();
    if (m_store->remove(id)) {
        m_index->removeNote(id);
        if (m_paragraphs) {
            m_paragraphs->removeNote(id);
        }
        pruneOrphanedContent();
    } else {
        m_currentId = id;
        loadNoteIntoEditor(id);
        QMessageBox::warning(this, tr("Delete note"), tr("The note could not be deleted."));
    }
}

void MainWindow::onDocumentsChanged(const QVector<QString> &paths)
{
    if (m_currentId.isEmpty()) {
        return;
    }
    flushPendingSave();
    const Note *current = m_store->note(m_currentId);
    if (!current) {
        return;
    }
    Note note = *current;
    bool removedAny = false;
    for (const QString &old : std::as_const(note.documents)) {
        if (paths.contains(old)) continue;
        removedAny = true;
        if (!m_store->ownsSource(m_currentId, old)) continue;
        const bool referenced = std::any_of(note.anchors.cbegin(), note.anchors.cend(),
            [&old](const Anchor &a) { return a.sourceUri == old; });
        if (!referenced) {
            QFile::setPermissions(old, QFile::permissions(old) | QFileDevice::WriteOwner);
            QFile::remove(old); // the note's own copy, nothing else uses it
        }
    }
    // Newly attached: guess the paper's identity once (file name + first page
    // text). Not on any hot path: runs only when a file is attached.
    for (const QString &path : paths) {
        if (note.sourceInfo.contains(path)) {
            continue;
        }
        QString firstPage;
        if (path.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
            QPdfDocument doc;
            if (doc.load(path) == QPdfDocument::Error::None && doc.pageCount() > 0) {
                firstPage = doc.getAllText(0).text();
            }
        }
        note.sourceInfo.insert(path, SourceInfo::detect(QFileInfo(path).fileName(), firstPage));
    }
    for (auto it = note.sourceInfo.begin(); it != note.sourceInfo.end();) {
        it = paths.contains(it.key()) ? std::next(it) : note.sourceInfo.erase(it);
    }
    for (const QString &old : std::as_const(current->documents)) {
        if (!paths.contains(old)) {
            m_index->removeSource(m_currentId, old);
            if (m_paragraphs) {
                m_paragraphs->removeSource(m_currentId, old);
            }
        }
    }
    for (const QString &path : paths) {
        if (!current->documents.contains(path)) {
            m_index->indexSource(m_currentId, path);
            if (m_paragraphs) {
                m_paragraphs->indexSource(m_currentId, path);
            }
        }
    }
    note.documents = paths;
    m_store->save(note);
    pushSourceLabels(note);
    if (removedAny) pruneOrphanedContent();
}

void MainWindow::pushSourceLabels(const Note &note)
{
    QHash<QString, QString> labels;
    for (auto it = note.sourceInfo.cbegin(); it != note.sourceInfo.cend(); ++it) {
        const SourceInfo &info = it.value();
        QString label = info.kind == QLatin1String("doi") ? tr("DOI %1").arg(info.id)
                      : info.kind == QLatin1String("arxiv") ? tr("arXiv %1").arg(info.id)
                      : tr("Local file");
        if (!info.title.isEmpty()) {
            label += QStringLiteral("\n") + info.title;
        }
        if (info.isPaper()) {
            label += QStringLiteral("\n") + SourceInfo::licenceName(info.licence);
            if (!info.licence.isEmpty()) {
                label += info.licenceSource == QLatin1String("user") ? tr(" (set by you)")
                                                                     : tr(" (per OpenAlex, for this copy)");
            }
            label += info.bundleAllowed() ? tr(" — bundled on export with attribution")
                                          : tr(" — linked on export, not bundled");
        }
        if (!info.copyVersion.isEmpty()) {
            label += tr("\nThis file is the %1").arg(SourceInfo::versionName(info.copyVersion));
        }
        if (!info.downloadedFrom.isEmpty()) {
            label += tr("\nDownloaded from %1").arg(QUrl(info.downloadedFrom).host());
        }
        labels.insert(it.key(), label);
    }
    m_sources->setSourceLabels(labels);
    QHash<QString, QString> titles;
    for (auto it = note.sourceInfo.cbegin(); it != note.sourceInfo.cend(); ++it) {
        if (!it.value().title.isEmpty()) titles.insert(it.key(), it.value().title);
    }
    m_sources->setSourceTitles(titles);
}

void MainWindow::attachIdentified(const QString &noteId, const QString &path,
                                  const SourceInfo &info)
{
    const Note *current = m_store->note(noteId);
    if (!current) {
        return;
    }
    Note note = *current;
    note.sourceInfo.insert(path, info); // set first: attaching won't re-guess it
    m_store->save(note);
    if (noteId == m_currentId) {
        m_sources->addDocumentPath(path);
        pushSourceLabels(*m_store->note(noteId));
    } else {
        // User switched notes during a download: attach to the right note.
        Note again = *m_store->note(noteId);
        if (!again.documents.contains(path)) {
            again.documents.append(path);
            m_store->save(again);
            m_index->indexSource(noteId, path);
            if (m_paragraphs) {
                m_paragraphs->indexSource(noteId, path);
            }
        }
    }
}

void MainWindow::updateSourceInfo(const QString &noteId, const QString &path,
                                  const std::function<void(SourceInfo &)> &change)
{
    const Note *current = m_store->note(noteId);
    if (!current || !current->sourceInfo.contains(path)) {
        return;
    }
    Note note = *current;
    change(note.sourceInfo[path]);
    m_store->save(note);
    if (noteId == m_currentId) {
        pushSourceLabels(note);
    }
}

QString MainWindow::sourcePathFor(const QString &noteId, const QString &name) const
{
    QDir dir(m_store->sourcesDirectory(noteId));
    dir.mkpath(QStringLiteral("."));
    QString safe = name;
    safe.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_"));
    return dir.filePath(safe + QStringLiteral(".pdf"));
}

namespace {
// Accepts "2301.01234v2", "arXiv:2301.01234", "https://arxiv.org/abs/…",
// and old-style "hep-th/9901001". Returns empty if it isn't an arXiv ID.
QString normaliseArxiv(QString input)
{
    static const QRegularExpression id(QStringLiteral(
        "(?:arxiv\\.org/(?:abs|pdf)/|arXiv:)?(\\d{4}\\.\\d{4,5}(?:v\\d+)?|[a-z\\-]+(?:\\.[A-Z]{2})?/\\d{7}(?:v\\d+)?)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = id.match(input.trimmed());
    return m.hasMatch() ? m.captured(1) : QString();
}

QString normaliseDoi(QString input)
{
    static const QRegularExpression doi(QStringLiteral("(10\\.\\d{4,9}/\\S+)"));
    const QRegularExpressionMatch m = doi.match(input.trimmed());
    return m.hasMatch() ? m.captured(1) : QString();
}

int versionRank(const QString &version)
{
    return version == QLatin1String("publishedVersion") ? 0
         : version == QLatin1String("acceptedVersion") ? 1 : 2;
}
} // namespace

void MainWindow::addSourceByArxiv()
{
    if (m_currentId.isEmpty()) {
        return;
    }
    bool ok = false;
    const QString input = QInputDialog::getText(this, tr("Add arXiv paper"),
        tr("arXiv ID or URL (include the version, e.g. 2301.01234v2, to pin an exact file):"),
        QLineEdit::Normal, QString(), &ok);
    if (!ok) {
        return;
    }
    const QString id = normaliseArxiv(input);
    if (id.isEmpty()) {
        QMessageBox::warning(this, tr("Add arXiv paper"), tr("That doesn't look like an arXiv ID."));
        return;
    }
    if (!m_fetcher) m_fetcher = new PaperFetcher(this);
    m_status->setText(tr("Downloading arXiv %1…").arg(id));
    const QString noteId = m_currentId;
    const QString url = QStringLiteral("https://arxiv.org/pdf/") + id;
    const QString path = sourcePathFor(noteId, id);
    m_fetcher->downloadPdf(QUrl(url), path, [this, id, noteId, url, path](bool ok, const QString &error) {
        if (!ok) {
            m_status->setText(tr("arXiv download failed"));
            QMessageBox::warning(this, tr("Add arXiv paper"),
                                 tr("Could not download arXiv %1: %2").arg(id, error));
            return;
        }
        SourceInfo info;
        info.kind = QStringLiteral("arxiv");
        info.id = id;
        info.downloadedFrom = url;
        attachIdentified(noteId, path, info);
        m_status->setText(tr("Added arXiv %1").arg(id));

        // Title/authors for attribution, and the licence of the arXiv copy
        // (the arXiv location only; a journal version's licence doesn't apply).
        QString base = id;
        base.remove(QRegularExpression(QStringLiteral("v\\d+$")));
        m_fetcher->lookupDoi(QStringLiteral("10.48550/arXiv.") + base,
                             [this, noteId, path](const PaperFetcher::Work &work, const QString &) {
            updateSourceInfo(noteId, path, [&work](SourceInfo &info) {
                info.title = work.title;
                info.authors = work.authors;
                for (const auto &loc : work.locations) {
                    const bool arxivCopy = loc.pdfUrl.contains(QLatin1String("arxiv.org"))
                        || loc.landingUrl.contains(QLatin1String("arxiv.org"));
                    if (arxivCopy && !loc.licence.isEmpty() && info.licenceSource != QLatin1String("user")) {
                        info.licence = loc.licence;
                        info.licenceSource = QStringLiteral("openalex");
                        break;
                    }
                }
            });
        });
    });
}

void MainWindow::addSourceByDoi()
{
    if (m_currentId.isEmpty()) {
        return;
    }
    bool ok = false;
    const QString input = QInputDialog::getText(this, tr("Add paper by DOI"),
        tr("DOI or doi.org link (e.g. 10.1371/journal.pone.0000308):"),
        QLineEdit::Normal, QString(), &ok);
    if (!ok) {
        return;
    }
    const QString doi = normaliseDoi(input);
    if (doi.isEmpty()) {
        QMessageBox::warning(this, tr("Add paper by DOI"), tr("That doesn't look like a DOI."));
        return;
    }
    if (!m_fetcher) m_fetcher = new PaperFetcher(this);
    m_status->setText(tr("Looking up %1 on OpenAlex…").arg(doi));
    const QString noteId = m_currentId;
    m_fetcher->lookupDoi(doi, [this, doi, noteId](const PaperFetcher::Work &work, const QString &error) {
        SourceInfo fallback;
        fallback.kind = QStringLiteral("doi");
        fallback.id = doi;
        fallback.title = work.title;
        fallback.authors = work.authors;
        if (!error.isEmpty()) {
            attachOwnCopy(noteId, fallback, tr("OpenAlex lookup failed: %1.").arg(error));
            return;
        }
        // Licence is checked per location, against the very copy that would be
        // downloaded: a CC BY preprint does not make a publisher PDF open.
        QVector<SourceInfo> candidates;
        for (const auto &loc : work.locations) {
            if (loc.pdfUrl.isEmpty() || !SourceInfo::licenceAllowsBundling(loc.licence)) {
                continue;
            }
            SourceInfo info = fallback;
            info.licence = loc.licence;
            info.licenceSource = QStringLiteral("openalex");
            info.downloadedFrom = loc.pdfUrl;
            info.copyVersion = loc.version;
            candidates.append(info);
        }
        std::stable_sort(candidates.begin(), candidates.end(), [&work](const SourceInfo &a, const SourceInfo &b) {
            auto rankOf = [&work](const SourceInfo &i) {
                for (const auto &loc : work.locations) {
                    if (loc.pdfUrl == i.downloadedFrom) return versionRank(loc.version);
                }
                return 3;
            };
            return rankOf(a) < rankOf(b);
        });
        if (candidates.isEmpty()) {
            attachOwnCopy(noteId, fallback,
                          work.isOa ? tr("OpenAlex lists it as open access, but has no openly "
                                         "licensed PDF it can download.")
                                    : tr("OpenAlex lists it as closed access."));
            return;
        }
        tryOpenCopies(noteId, candidates, fallback);
    });
}

void MainWindow::tryOpenCopies(const QString &noteId, QVector<SourceInfo> candidates,
                               const SourceInfo &fallback)
{
    if (candidates.isEmpty()) {
        attachOwnCopy(noteId, fallback,
                      tr("Openly licensed copies are listed, but none of their hosts returned a "
                         "PDF (some block automated downloads)."));
        return;
    }
    const SourceInfo next = candidates.takeFirst();
    m_status->setText(tr("Downloading open copy from %1…").arg(QUrl(next.downloadedFrom).host()));
    const QString path = sourcePathFor(noteId, next.id);
    m_fetcher->downloadPdf(QUrl(next.downloadedFrom), path,
                           [this, noteId, next, candidates, fallback, path](bool ok, const QString &) {
        if (!ok) {
            tryOpenCopies(noteId, candidates, fallback); // next location
            return;
        }
        attachIdentified(noteId, path, next);
        m_status->setText(tr("Added %1 (%2, %3, from %4)")
                              .arg(next.id, SourceInfo::versionName(next.copyVersion),
                                   SourceInfo::licenceName(next.licence),
                                   QUrl(next.downloadedFrom).host()));
    });
}

void MainWindow::attachOwnCopy(const QString &noteId, const SourceInfo &info, const QString &why)
{
    m_status->setText(tr("No downloadable open copy"));
    if (noteId != m_currentId) {
        return; // user moved on; don't pop a file dialog for another note
    }
    QMessageBox::information(this, tr("Add paper by DOI"),
                             tr("%1\n\nChoose your own copy of %2. It stays private to this note; "
                                "on export the paper is linked by DOI, not bundled.")
                                 .arg(why, info.id));
    const QString file = QFileDialog::getOpenFileName(
        this, tr("Choose your copy of %1").arg(info.id), QString(), tr("PDF (*.pdf);;All files (*)"));
    if (file.isEmpty()) {
        return;
    }
    const QString copy = m_store->importSource(noteId, file);
    if (copy.isEmpty()) {
        QMessageBox::warning(this, tr("Add paper by DOI"), tr("Could not copy the file into the note."));
        return;
    }
    // Your copy may be any version, so no licence is assumed for it.
    SourceInfo own = info;
    own.licence.clear();
    own.licenceSource.clear();
    own.downloadedFrom.clear();
    own.copyVersion.clear();
    attachIdentified(noteId, copy, own);
}

void MainWindow::editSourceInfo(const QString &path)
{
    if (!m_currentId.isEmpty()) flushPendingSave();
    const Note *current = m_currentId.isEmpty() ? nullptr : m_store->note(m_currentId);
    if (!current) {
        return;
    }
    const SourceInfo info = current->sourceInfo.value(path);

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Source identity and licence"));
    auto *form = new QFormLayout(&dialog);
    auto *kind = new QComboBox(&dialog);
    kind->addItem(tr("Local file (your own; bundled)"), QStringLiteral("local_file"));
    kind->addItem(tr("DOI"), QStringLiteral("doi"));
    kind->addItem(tr("arXiv"), QStringLiteral("arxiv"));
    kind->setCurrentIndex(qMax(0, kind->findData(info.kind)));
    auto *id = new QLineEdit(info.id, &dialog);
    id->setPlaceholderText(tr("10.1145/3313831.3376231  or  2301.01234v2"));
    auto *title = new QLineEdit(info.title, &dialog);
    auto *authors = new QLineEdit(info.authors.join(QStringLiteral("; ")), &dialog);
    authors->setPlaceholderText(tr("Separate authors with ;"));

    // A specific licence, not a yes/no: the export prints a legal notice.
    auto *licence = new QComboBox(&dialog);
    licence->addItem(tr("Unknown / not open (link only)"), QString());
    for (const char *l : {"cc-by-4.0", "cc-by-sa-4.0", "cc-by-3.0", "cc-by-sa-3.0", "cc0",
                          "public-domain", "cc-by-nc-4.0", "cc-by-nd-4.0", "cc-by-nc-nd-4.0"}) {
        licence->addItem(SourceInfo::licenceName(QLatin1String(l)), QLatin1String(l));
    }
    if (!info.licence.isEmpty() && licence->findData(info.licence) < 0) {
        licence->addItem(SourceInfo::licenceName(info.licence), info.licence);
    }
    licence->setCurrentIndex(qMax(0, licence->findData(info.licence)));
    auto *hint = new QLabel(&dialog);
    hint->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(tr("Kind"), kind);
    form->addRow(tr("Identifier"), id);
    form->addRow(tr("Title"), title);
    form->addRow(tr("Authors"), authors);
    form->addRow(tr("Licence of this file"), licence);
    form->addRow(hint);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto sync = [kind, id, licence, hint] {
        const bool paper = kind->currentData().toString() != QLatin1String("local_file");
        id->setEnabled(paper);
        licence->setEnabled(paper);
        const QString l = licence->currentData().toString();
        hint->setText(!paper ? tr("Your own file: bundled with the export.")
            : SourceInfo::licenceAllowsBundling(l)
                ? tr("Bundled unmodified as a separate file, with attribution (title, authors, "
                     "link, licence) printed on the published page.")
                : tr("Linked by identifier only; the file is never published. The hash describes "
                     "your copy, not the publisher's."));
    };
    connect(kind, &QComboBox::currentIndexChanged, &dialog, sync);
    connect(licence, &QComboBox::currentIndexChanged, &dialog, sync);
    sync();
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    Note updated = *current;
    SourceInfo next = info; // keeps download origin
    next.kind = kind->currentData().toString();
    const bool paper = next.kind != QLatin1String("local_file");
    next.id = paper ? id->text().trimmed() : QString();
    next.title = title->text().trimmed();
    next.authors.clear();
    for (const QString &a : authors->text().split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        next.authors.append(a.trimmed());
    }
    const QString picked = paper ? licence->currentData().toString() : QString();
    if (picked != info.licence) {
        next.licence = picked;
        next.licenceSource = picked.isEmpty() ? QString() : QStringLiteral("user");
    }
    updated.sourceInfo.insert(path, next);
    m_store->save(updated);
    pushSourceLabels(updated);
}

void MainWindow::openSearchResult(const QString &noteId, const QString &path, int page)
{
    const bool isDocument = m_documents->document(noteId) != nullptr;
    if (!isDocument && !m_store->note(noteId)) {
        return;
    }
    if (!m_search->text().isEmpty()) {
        m_search->clear(); // the work list filter might hide the result
    }
    if (isDocument) {
        openDocument(noteId, false);
    } else {
        switchToNote(noteId);
        loadPendingSources(); // the hit's source must be loaded before it is shown
    }
    showNoteScreen();
    if (!path.isEmpty()) {
        const int index = static_cast<int>(m_sources->documents().indexOf(path));
        if (index >= 0) {
            m_sources->select(index);
            m_sources->jumpToPage(page);
        }
    } else if (!isDocument) {
        m_body->setFocus();
    }
}

void MainWindow::openParagraph(const ParagraphHit &hit)
{
    const bool isDocument = m_documents->document(hit.noteId) != nullptr;
    if (!isDocument && !m_store->note(hit.noteId)) {
        return;
    }
    if (!m_search->text().isEmpty()) {
        m_search->clear();
    }
    if (isDocument) {
        openDocument(hit.noteId, false);
    } else {
        switchToNote(hit.noteId);
        loadPendingSources(); // the hit's source must be loaded before it is shown
    }
    showNoteScreen();
    m_sources->showParagraph(hit.path, hit.page, hit.start, hit.end);
    m_sources->setFocus();
}

void MainWindow::openSearchForCursor()
{
    QWidget *focus = QApplication::focusWidget();
    const bool inEditor = m_body->hasFocus() || (focus && m_body->isAncestorOf(focus));

    if (inEditor && !m_currentId.isEmpty()) {
        const QString seed = m_body->sentenceAtCursor();
        if (!seed.isEmpty()) {
            // Citation picker: search only this note's sources, preview the
            // hit live, and insert the link at the unchanged editor cursor.
            m_palette->setNoteFilter(m_currentId);
            m_palette->openCitation(seed);
            return;
        }
    }
    m_palette->open();
}

void MainWindow::previewParagraph(const ParagraphHit &hit)
{
    const bool currentNote = hit.noteId == m_currentId && m_store->note(hit.noteId);
    const bool currentDocument = hit.noteId == m_currentDocumentId
        && m_documents->document(hit.noteId);
    if (!currentNote && !currentDocument) {
        return;
    }
    // No switchToNote, no focus change: the editor caret stays exactly where
    // it was while the PDF follows the highlighted result.
    m_sources->showParagraph(hit.path, hit.page, hit.start, hit.end);
}

void MainWindow::insertCitation(const ParagraphHit &hit)
{
    if (hit.noteId != m_currentId || !m_store->note(m_currentId)) {
        return;
    }
    const Anchor anchor = m_sources->anchorForSpan(hit.path, hit.page, hit.start, hit.end);
    if (anchor.text.trimmed().isEmpty()) {
        m_status->setText(tr("Could not read that paragraph from the source."));
        return;
    }

    Note note = *m_store->note(m_currentId);
    note.title = m_title->text();
    Anchor cited = anchor;
    cited.id = Note::newAnchorId(note.anchors);
    note.anchors.append(cited);
    // The palette never moved the editor cursor, so this lands at the spot
    // Ctrl+K was pressed on.
    m_body->insertMarkdownAtCursor(Note::anchorLink(cited.id, cited.text));
    note.body = m_body->markdownSource();
    note.modified = QDateTime::currentDateTime();
    m_store->save(note);
    m_body->setFocus();
    m_sources->setKnownAnchors(note.anchors);
    refreshReferencedAnchors(note, note.body);
    m_status->setText(tr("Quote inserted at the cursor"));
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

void MainWindow::requestBlockAssignments(const QByteArray &onlySha)
{
    QVector<BlockAssignment> requests;
    if (onlySha.isEmpty()) m_unassignedShas.clear();
    for (const Note &note : m_store->notes()) {
        for (int i = 0; i < note.anchors.size(); ++i) {
            const Anchor &anchor = note.anchors.at(i);
            if (!anchor.blockId.isEmpty() || anchor.sourceSha256.size() != 32) continue;
            if (!onlySha.isEmpty() && anchor.sourceSha256 != onlySha) continue;
            m_unassignedShas.insert(anchor.sourceSha256);
            BlockAssignment request;
            request.noteId = note.id;
            request.index = i;
            request.docSha = anchor.sourceSha256;
            request.page = anchor.page;
            request.start = int(anchor.start);
            request.end = int(anchor.end);
            request.text = anchor.text;
            requests.append(request);
        }
    }
    if (!requests.isEmpty()) m_sources->assignBlocks(requests);
}

void MainWindow::onBlocksAssigned(const QVector<BlockAssignment> &assigned)
{
    QHash<QString, QVector<BlockAssignment>> byNote;
    for (const BlockAssignment &a : assigned) byNote[a.noteId].append(a);
    int linked = 0;
    for (auto it = byNote.cbegin(); it != byNote.cend(); ++it) {
        if (it.key() == m_currentId) flushPendingSave(); // keep typed edits
        const Note *stored = m_store->note(it.key());
        if (!stored) continue;
        Note note = *stored;
        int changed = 0;
        for (const BlockAssignment &a : it.value()) {
            if (a.index < 0 || a.index >= note.anchors.size()) continue;
            Anchor &anchor = note.anchors[a.index];
            // Only the anchor the request was made for, still unassigned.
            if (!anchor.blockId.isEmpty() || anchor.sourceSha256 != a.docSha
                || int(anchor.page) != a.page || int(anchor.start) != a.start
                || int(anchor.end) != a.end || anchor.text != a.text) {
                continue;
            }
            anchor.blockId = a.blockId;
            anchor.blockStart = quint32(a.blockStart);
            anchor.blockEnd = quint32(a.blockEnd);
            ++changed;
        }
        if (changed == 0 || !m_store->save(note, false)) continue;
        linked += changed;
        if (note.id == m_currentId) m_sources->setKnownAnchors(note.anchors);
    }
    if (linked > 0) {
        m_status->setText(tr("Linked %n older quote(s) to their source blocks", nullptr, linked));
    }
}

bool MainWindow::migrateAnchorInNote(const QString &noteId, int index,
                                         const QVector<Anchor> &children)
{
    if (noteId == m_currentId) flushPendingSave(); // keep typed edits
    const Note *current = m_store->note(noteId);
    if (!current || children.isEmpty() || index < 0 || index >= current->anchors.size()) {
        return false;
    }
    // The pieces keep the anchor's ID, so the link in the body (anchor:ID)
    // still names the whole quote: the note's text never changes here.
    Note note = *current;
    const QString id = note.anchors.at(index).id;
    note.anchors.removeAt(index);
    for (int i = 0; i < children.size(); ++i) {
        Anchor child = children.at(i);
        child.id = id;
        note.anchors.insert(index + i, child);
    }
    if (!m_store->save(note, false)) {
        return false;
    }
    if (noteId == m_currentId) {
        m_sources->setKnownAnchors(note.anchors);
        refreshReferencedAnchors(note, note.body);
    }
    return true;
}

void MainWindow::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Settings"));
    auto *form = new QFormLayout(&dialog);
    auto *device = new QComboBox(&dialog);
    device->addItem(tr("GPU (fastest)"), QStringLiteral("gpu"));
    device->addItem(tr("CPU (works without a GPU)"), QStringLiteral("cpu"));
    device->setCurrentIndex(m_useGpuModel ? 0 : 1);
    auto *deviceHint = new QLabel(tr("The local paragraph model uses this device. Measured here: "
                                     "GPU indexes a 198-paragraph paper in ~4.8 s, CPU in ~25 s; "
                                     "searches are ~11 ms vs ~130 ms. A running model server "
                                     "restarts on the next search."), &dialog);
    deviceHint->setWordWrap(true);

    auto *key = new QLineEdit(PaperFetcher::apiKey(), &dialog);
    key->setPlaceholderText(tr("optional"));
    key->setEchoMode(QLineEdit::PasswordEchoOnEdit);
    auto *hint = new QLabel(tr("Paper lookups use OpenAlex without an account. If you hit rate "
                               "limits (common on shared university networks), paste a free "
                               "OpenAlex API key here. It is stored only on this computer."), &dialog);
    hint->setWordWrap(true);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(tr("Paragraph model device"), device);
    form->addRow(deviceHint);
    form->addRow(tr("OpenAlex API key"), key);
    form->addRow(hint);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() == QDialog::Accepted) {
        PaperFetcher::setApiKey(key->text());
        const bool useGpu = device->currentData().toString() != QLatin1String("cpu");
        QSettings().setValue(QStringLiteral("model/device"),
                             useGpu ? QStringLiteral("gpu") : QStringLiteral("cpu"));
        if (useGpu != m_useGpuModel) {
            m_useGpuModel = useGpu;
            if (m_paragraphs) {
                m_paragraphs->setUseGpu(useGpu);
            }
        }
    }
}

void MainWindow::onQuotesPinned(const QVector<Anchor> &anchors)
{
    if (m_currentId.isEmpty() || anchors.isEmpty()) {
        return;
    }
    // Save any pending title/body edits before appending the quote; otherwise
    // setMarkdownSource() below would roll them back.
    flushPendingSave();
    const Note *current = m_store->note(m_currentId);
    if (!current) {
        return;
    }

    // One pin is one quote: its pieces (one per source block) share one ID
    // and one link.
    Note note = *current;
    const QString id = Note::newAnchorId(note.anchors);
    QStringList quote;
    for (Anchor anchor : anchors) {
        anchor.id = id;
        note.anchors.append(anchor);
        quote.append(anchor.text);
    }
    note.body += QStringLiteral("\n%1\n").arg(Note::anchorLink(id, quote.join(QLatin1Char(' '))));
    m_loading = true;
    m_store->save(note);
    m_body->setMarkdownSource(note.body);
    m_loading = false;
    m_referenceBody = note.body;
    m_anchorRefCounts.clear();
    m_anchorCountsValid = false;
    m_sources->setKnownAnchors(note.anchors);
    refreshReferencedAnchors(note, note.body);
    m_status->setText(tr("Quote pinned at the end of the note"));
}

void MainWindow::onCursorAnchor()
{
    if (m_sourcesPending) {
        return; // runs again once the note's sources are loaded
    }
    const QString line = m_body->currentLineSource();

    static const QRegularExpression anchorToken(QStringLiteral("\\]\\(anchor:([a-z][a-z0-9]*)\\)"));
    const QRegularExpressionMatch anchorMatch = anchorToken.match(line);
    if (!anchorMatch.hasMatch()) {
        m_lastCursorAnchor.clear();
    }
    if (anchorMatch.hasMatch() && !m_currentId.isEmpty()) {
        // Resolve once per anchor line, not on every cursor move within it.
        const QString id = anchorMatch.captured(1);
        const QString key = m_currentId + QLatin1Char('#') + id;
        if (key == m_lastCursorAnchor) {
            return;
        }
        m_lastCursorAnchor = key;
        // Lazily move pieces whose block retired onto the active blocks.
        // Children keep the ID, so nothing in the body changes.
        const Note *note = m_store->note(m_currentId);
        if (!note) return;
        QVector<int> pieces = Note::anchorIndices(note->anchors, id);
        for (int k = int(pieces.size()) - 1; k >= 0; --k) {
            const SourceBlockRules::AnchorMigration migration =
                m_sources->migrateAnchorToActive(note->anchors.at(pieces.at(k)));
            if (migration.ok && !migration.children.isEmpty()) {
                migrateAnchorInNote(m_currentId, pieces.at(k), migration.children);
                note = m_store->note(m_currentId);
                if (!note) return;
            }
        }
        pieces = Note::anchorIndices(note->anchors, id);
        if (pieces.isEmpty()) return;
        const ResolveResult result = m_sources->resolveAnchor(note->anchors.at(pieces.first()));
        m_sources->showAnchor(result.anchor, result.status, result.matchCount);
        return;
    }
    static const QRegularExpression anchor(
        QStringLiteral("\\[\\[doc:(\\d+)(?:#p(\\d+))?\\]\\]"));
    const QRegularExpressionMatch match = anchor.match(line);
    if (!match.hasMatch()) {
        return;
    }

    const int index = match.captured(1).toInt() - 1;
    if (index < 0 || index >= m_sources->documents().size()) {
        return;
    }
    m_sources->select(index);
    if (match.hasCaptured(2)) {
        m_sources->jumpToPage(match.captured(2).toInt() - 1);
    }
}

void MainWindow::onSourceChanged(int index)
{
    if (index == m_currentSource) {
        return;
    }
    m_previousSource = m_currentSource;
    m_currentSource = index;
}

bool MainWindow::eventFilter(QObject *obj, QEvent *event)
{
    if (obj == m_homeScreen && event->type() == QEvent::Resize && m_homeSidebar) {
        // Hide the sidebar under 900 px so Home (and the window) can be
        // narrow; the notes table still lists every note.
        const bool wide = static_cast<QResizeEvent *>(event)->size().width() >= 900;
        if (wide != m_homeSidebar->isVisible()) {
            m_homeSidebar->setVisible(wide);
            // Without the sidebar the panel keeps an 8 px frame gap on the left.
            m_homeScreen->layout()->setContentsMargins(wide ? 0 : 8, 0, 8, 8);
        }
    }
    if (obj == m_formatBar && event->type() == QEvent::Resize) {
        layoutFormatBar();
        return false;
    }
    if (event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Control) {
            m_sources->setSourcesExpanded(true);
        }
        if ((key->modifiers() & Qt::ControlModifier)
            && key->key() >= Qt::Key_0 && key->key() <= Qt::Key_9) {
            const int number = key->key() - Qt::Key_0;
            if (number >= 1 && number <= m_sources->documents().size()) {
                const int target = number - 1;
                const int current = m_sources->currentIndex();
                if (current == target && m_previousSource >= 0 && m_previousSource != target) {
                    const int revert = m_previousSource;
                    QSignalBlocker blocker(m_sources);
                    m_sources->select(revert);
                    m_currentSource = revert;
                    m_previousSource = target;
                } else {
                    m_currentSource = current;
                    m_sources->select(target);
                }
                return true;
            }
        }
    } else if (event->type() == QEvent::KeyRelease) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Control) {
            m_sources->setSourcesExpanded(false);
        }
    } else if (event->type() == QEvent::MouseButtonPress) {
        QWidget *clicked = qobject_cast<QWidget *>(obj);
        if (!clicked && obj) {
            clicked = qobject_cast<QWidget *>(obj->parent());
        }
        if (m_palette && m_palette->isVisible() && clicked
            && clicked != m_palette && !m_palette->isAncestorOf(clicked)) {
            m_palette->hide();
        }
        m_sources->clearTransientHighlightUnlessInside(clicked);
    }
    return QMainWindow::eventFilter(obj, event);
}


void MainWindow::exportWorkspace()
{
    const Note *note = m_currentId.isEmpty() ? nullptr : m_store->note(m_currentId);
    if (!note) {
        return;
    }

    const QString directory = QFileDialog::getExistingDirectory(
        this, tr("Export workspace with anchors"));
    if (directory.isEmpty()) {
        return;
    }

    QString error;
    const QString blockStore = QFileInfo(m_store->notesDirectory()).dir()
                                   .filePath(QStringLiteral("sourceblocks.sqlite"));
    if (!exportNote(*note, directory, blockStore, &error)) {
        QMessageBox::warning(this, tr("Export"), error);
        return;
    }
    QMessageBox::information(this, tr("Export"),
                             tr("Exported to %1. Papers are linked by DOI/arXiv; only files "
                                "whose licence allows it were bundled.").arg(directory));
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    flushPendingSave();
    saveUiState();
    QMainWindow::closeEvent(event);
}

void MainWindow::showEvent(QShowEvent *event)
{
    QMainWindow::showEvent(event);
    applySourcePaneWidth();
}

void MainWindow::applySourcePaneWidth()
{
    if (!m_splitter || !m_sources->isVisible()) {
        return;
    }
    const int total = m_splitter->width();
    if (total <= 0) {
        // Called before the first layout (a note can load in the constructor);
        // retry once the window has a real width.
        QTimer::singleShot(0, this, &MainWindow::applySourcePaneWidth);
        return;
    }
    const int width = qBound(160, m_sourcePaneWidth, qMax(160, total - 280));
    const int editor = qMax(280, total - width);
    m_splitter->setSizes({width, editor});
}

QString MainWindow::currentWorkKey() const
{
    if (!m_currentCanvasId.isEmpty()) {
        return QStringLiteral("canvas/") + m_currentCanvasId;
    }
    if (!m_currentDocumentId.isEmpty()) {
        return QStringLiteral("document/") + m_currentDocumentId;
    }
    if (!m_currentId.isEmpty()) {
        return QStringLiteral("note/") + m_currentId;
    }
    return {};
}

void MainWindow::loadSourcePaneWidth()
{
    const QString key = currentWorkKey();
    int width = 0;
    if (!key.isEmpty()) {
        width = QSettings().value(QStringLiteral("workview/") + key
                                      + QStringLiteral("/sourcePaneWidth"), 0).toInt();
    }
    if (width <= 0) {
        // A work opened for the first time starts from the last width the
        // user chose, then keeps its own from then on.
        width = QSettings().value(QStringLiteral("ui/sourcePaneWidth"), 440).toInt();
    }
    m_sourcePaneWidth = qBound(160, width, 1200);
    applySourcePaneWidth();
}

void MainWindow::saveSourcePaneWidth()
{
    const QString key = currentWorkKey();
    if (key.isEmpty() || !m_splitter) return;
    if (m_sources->isVisible() && m_editorPane && m_editorPane->isVisible()) {
        const int width = m_splitter->sizes().value(0);
        if (width > 0) m_sourcePaneWidth = width;
    }
    QSettings settings;
    settings.setValue(QStringLiteral("workview/") + key + QStringLiteral("/sourcePaneWidth"),
                      m_sourcePaneWidth);
    settings.setValue(QStringLiteral("ui/sourcePaneWidth"), m_sourcePaneWidth);
}

void MainWindow::saveUiState()
{
    saveSourcePaneWidth();
}