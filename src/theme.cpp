#include "theme.h"

#include <QApplication>
#include <QFont>
#include <QPalette>
#include <QStyleFactory>

namespace Theme {

QString monoStack()
{
    return QStringLiteral("\"%1\", \"DejaVu Sans Mono\", \"Noto Sans Mono\", monospace")
        .arg(MonoFamily);
}

static QString css(const QColor &c)
{
    return c.alpha() == 255 ? c.name()
                            : QStringLiteral("rgba(%1,%2,%3,%4)")
                                  .arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha());
}

void apply(QApplication &app)
{
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    QFont ui(UiFamily, UiPointSize);
    ui.setStyleStrategy(QFont::PreferAntialias);
    ui.setHintingPreference(QFont::PreferNoHinting);
    app.setFont(ui);

    QPalette p;
    p.setColor(QPalette::Window, Surface);
    p.setColor(QPalette::WindowText, Text);
    p.setColor(QPalette::Base, Surface);
    p.setColor(QPalette::AlternateBase, Raised);
    p.setColor(QPalette::Text, Text);
    p.setColor(QPalette::PlaceholderText, TextMuted);
    p.setColor(QPalette::Button, Raised);
    p.setColor(QPalette::ButtonText, Text);
    p.setColor(QPalette::BrightText, Text);
    p.setColor(QPalette::Highlight, Violet);
    p.setColor(QPalette::HighlightedText, QColor(Qt::white));
    p.setColor(QPalette::Link, Link);
    p.setColor(QPalette::ToolTipBase, Raised);
    p.setColor(QPalette::ToolTipText, Text);
    p.setColor(QPalette::Mid, TextMuted);
    p.setColor(QPalette::Dark, Canvas);
    p.setColor(QPalette::Light, Hover);
    p.setColor(QPalette::Midlight, Border);
    p.setColor(QPalette::Shadow, QColor(0, 0, 0));
    for (auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText}) {
        p.setColor(QPalette::Disabled, role, TextMuted);
    }
    app.setPalette(p);

    const QString sheet = QStringLiteral(R"(
* { outline: none; }
QMainWindow, #Canvas { background: %canvas%; }
QToolTip { background: %raised%; color: %text%; border: 1px solid %borderHi%;
           border-radius: 6px; padding: 4px 8px; }

/* Panes: rounded panels floating on the canvas, like the reference chat panel */
#Pane { background: %surface%; border: 1px solid %border%; border-radius: 10px; }
#PaneHeader { background: transparent; border-bottom: 1px solid %border%; }

/* Top bar */
#TopBar { background: %canvas%; border-bottom: 1px solid %border%; }
#AppMark { color: %brand%; font-size: 15px; }
#AppName { color: %text%; font-weight: 600; }
#MenuLabel { color: %dim%; padding: 0 6px; }

/* Tab chips ("New Chat ×") */
#TabChip { background: %raised%; color: %text%; border: 1px solid %border%;
           border-radius: 6px; padding: 3px 10px; }
#TabChipIdle { background: transparent; color: %muted%; border: none; padding: 4px 6px; }

/* Buttons */
QPushButton { background: %raised%; color: %text%; border: 1px solid %border%;
              border-radius: %rc%px; padding: 5px 12px; }
QPushButton:hover { background: %hover%; border-color: %borderHi%; }
QPushButton:pressed { background: %selected%; }
QPushButton:disabled { color: %muted%; }
QPushButton#Ghost, QToolButton#Ghost { background: transparent; border: none; color: %dim%;
              padding: 4px 8px; border-radius: %rc%px; }
QPushButton#Ghost:hover, QToolButton#Ghost:hover { background: %hover%; color: %text%; }
QPushButton#Accent { background: %violetBg%; color: #e9d8ff; border: 1px solid #5a3f8c;
              border-radius: %rp%px; padding: 3px 12px; font-weight: 500; }
QPushButton#Accent:hover { background: #4a3473; }
QPushButton#Primary { background: %brand%; color: #1a1210; border: none; font-weight: 600; }
QPushButton#Primary:hover { background: #ea8a63; }
QPushButton#Danger:hover { color: %danger%; border-color: %danger%; }

/* Inputs */
QLineEdit { background: %raised%; color: %text%; border: 1px solid %border%;
            border-radius: %rc%px; padding: 6px 10px; selection-background-color: %violet%; }
QLineEdit:focus { border-color: %borderHi%; }
QLineEdit#Title { background: transparent; border: none; padding: 2px 0;
                  font-size: 20px; font-weight: 600; }
QTextEdit, QTextBrowser, QPlainTextEdit { background: %surface%; color: %text%; border: none;
            selection-background-color: rgba(168,107,240,90); selection-color: %text%; }

/* Note list: task-card look */
QListWidget { background: transparent; border: none; padding: 2px; }
QListWidget::item { color: %dim%; padding: 7px 10px; border-radius: %rc%px; margin: 1px 0; }
QListWidget::item:hover { background: %hover%; color: %text%; }
QListWidget::item:selected { background: %selected%; color: %text%; }

/* Labels */
QLabel { color: %text%; background: transparent; }
QLabel#Dim { color: %dim%; }
QLabel#Section { color: %muted%; font-size: 11px; font-weight: 600; letter-spacing: 0.4px; }
QLabel#Card { background: %raised%; border: 1px solid %border%; border-radius: %rk%px;
              padding: 8px 10px; color: %dim%; }
QLabel#Mono, QLabel#StatusMono { font-family: %mono%; color: %dim%; font-size: 11px; }
QLabel#Pill { background: %violetBg%; color: #d9c2ff; border-radius: 4px; padding: 0 5px;
              font-size: 10px; font-weight: 600; }

/* Status bar */
QStatusBar { background: %canvas%; color: %dim%; border-top: 1px solid %border%;
             font-family: %mono%; font-size: 11px; }
QStatusBar::item { border: none; }

/* Splitter: invisible gutter */
QSplitter::handle { background: %canvas%; }
QSplitter::handle:horizontal { width: 6px; }

/* Scrollbars: thin, rounded, no arrows */
QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 2px; }
QScrollBar::handle { background: %borderHi%; border-radius: 3px; min-height: 24px; min-width: 24px; }
QScrollBar::handle:hover { background: #55555d; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }

/* Menus and dialogs */
QMenu { background: %raised%; border: 1px solid %borderHi%; border-radius: 8px; padding: 4px; }
QMenu::item { padding: 6px 18px 6px 12px; border-radius: 5px; color: %text%; }
QMenu::item:selected { background: %hover%; }
QMenu::item:disabled { color: %muted%; }
QMenu::separator { height: 1px; background: %border%; margin: 4px 6px; }
QMessageBox, QInputDialog, QFileDialog { background: %surface%; }
QPdfView { background: %canvas%; border: none; }
)");

    QString resolved = sheet;
    const QList<QPair<QString, QString>> tokens = {
        {QStringLiteral("%canvas%"), css(Canvas)},
        {QStringLiteral("%surface%"), css(Surface)},
        {QStringLiteral("%raised%"), css(Raised)},
        {QStringLiteral("%hover%"), css(Hover)},
        {QStringLiteral("%selected%"), css(Selected)},
        {QStringLiteral("%borderHi%"), css(BorderHi)},
        {QStringLiteral("%border%"), css(Border)},
        {QStringLiteral("%text%"), css(Text)},
        {QStringLiteral("%dim%"), css(TextDim)},
        {QStringLiteral("%muted%"), css(TextMuted)},
        {QStringLiteral("%brand%"), css(Brand)},
        {QStringLiteral("%violetBg%"), css(VioletBg)},
        {QStringLiteral("%violet%"), css(Violet)},
        {QStringLiteral("%danger%"), css(Danger)},
        {QStringLiteral("%mono%"), monoStack()},
        {QStringLiteral("%rc%"), QString::number(RadiusControl)},
        {QStringLiteral("%rp%"), QString::number(RadiusPill)},
        {QStringLiteral("%rk%"), QString::number(RadiusCard)},
    };
    for (const auto &[key, value] : tokens) {
        resolved.replace(key, value);
    }
    app.setStyleSheet(resolved);
}

} // namespace Theme
