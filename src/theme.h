#pragma once

#include <QColor>
#include <QString>

class QApplication;
class QWidget;

// Design tokens taken from the reference UI: near-black surfaces separated by
// hairline borders, Inter for UI text, a monospace for code/status, a coral
// brand mark and a violet "AI" accent.
namespace Theme {

// Surfaces (darkest → lightest)
inline const QColor Canvas    {0x16, 0x16, 0x16}; // window chrome / gutters
inline const QColor Surface   {0x1e, 0x1e, 0x1e}; // editor and panes
inline const QColor Raised    {0x26, 0x26, 0x26}; // cards, inputs, tabs
inline const QColor Hover     {0x2c, 0x2c, 0x2c};
inline const QColor Selected  {0x33, 0x33, 0x33};
inline const QColor Border    {0x30, 0x30, 0x30};
inline const QColor BorderHi  {0x3c, 0x3c, 0x3c};

// Per-area surfaces: each region gets its own tone so the layout reads at a
// glance. Set once as the pane's palette (children inherit), so painting
// costs nothing extra.
inline const QColor ChromeBg  {0x13, 0x13, 0x14}; // top bar, gutters
inline const QColor SidebarBg {0x18, 0x18, 0x1a}; // notes list
inline const QColor SourceBg  {0x1a, 0x1d, 0x22}; // sources: cool slate
inline const QColor EditorBg  {0x21, 0x20, 0x1f}; // note editor: warm, lightest

// Text
inline const QColor Text      {0xe5, 0xe5, 0xe5};
inline const QColor TextDim   {0xa3, 0xa3, 0xa3};
inline const QColor TextMuted {0x73, 0x73, 0x73};

// Accents
inline const QColor Brand     {0xe0, 0x7a, 0x52}; // coral mark
inline const QColor Violet    {0xa8, 0x6b, 0xf0}; // "Edit in AI" pill
inline const QColor VioletBg  {0x3b, 0x2a, 0x5c};
inline const QColor Success   {0x4a, 0xc2, 0x6b};
inline const QColor Warning   {0xe5, 0xb5, 0x3e};
inline const QColor Danger    {0xef, 0x5b, 0x5b};
inline const QColor Code      {0xe8, 0x9a, 0x6a}; // literal values in code
inline const QColor Link      {0xc7, 0x92, 0xea};

// Type
inline const QString UiFamily   = QStringLiteral("Inter");
// Reading measure for prose (notes and liquid sources), in pixels.
inline constexpr qreal ReadingColumnPx = 720;
inline const QString MonoFamily = QStringLiteral("JetBrains Mono");
constexpr int UiPixelSize = 13;
constexpr int UiPointSize = 10; // editor body base

// Radii (px)
constexpr int RadiusPane = 10;
constexpr int RadiusCard = 8;
constexpr int RadiusControl = 6;
constexpr int RadiusPill = 999;

QString monoStack();

// Draws a pane's rounded 1px border *above* its children and masks the
// corners with the canvas colour, so square child backgrounds (PDF view,
// editor viewport) can never break the outline.
void framePane(QWidget *pane);
// Gives a pane (and everything inside it) its own surface tone.
void tint(QWidget *pane, const QColor &surface);
void apply(QApplication &app);

} // namespace Theme
