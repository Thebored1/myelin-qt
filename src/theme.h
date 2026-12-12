#pragma once

#include <QColor>
#include <QString>

class QApplication;
class QWidget;

// Design tokens: graphite cards floating on a near-black frame, cream text,
// a muted slate blue as the one accent and warm grey as the quiet second.
// Each pane keeps its own shade.
namespace Theme {

// Surfaces
inline const QColor Canvas    {0x11, 0x11, 0x14}; // frame / gaps between cards
inline const QColor Surface   {0x1e, 0x1e, 0x21}; // default card
inline const QColor Raised    {0x29, 0x29, 0x2d}; // inputs, table header, code band
inline const QColor Hover     {0x2f, 0x2f, 0x34};
inline const QColor Selected  {0x38, 0x3a, 0x42};
inline const QColor Border    {0x2e, 0x2e, 0x33}; // hairline rule
inline const QColor BorderHi  {0x4a, 0x4a, 0x52}; // stronger rule

// Per-area surfaces: each region gets its own tone so the layout reads at a
// glance. Set once as the pane's palette (children inherit), so painting
// costs nothing extra.
inline const QColor ChromeBg  {0x11, 0x11, 0x14}; // top bar
inline const QColor SidebarBg {0x1a, 0x1a, 0x1d}; // notes list: darkest card
inline const QColor SourceBg  {0x1d, 0x1d, 0x20}; // sources
inline const QColor EditorBg  {0x21, 0x21, 0x24}; // note editor: lightest card

// Text
inline const QColor Text      {0xf2, 0xef, 0xe6}; // cream
inline const QColor TextDim   {0xb7, 0xb6, 0xb0};
inline const QColor TextMuted {0x7c, 0x7c, 0x82};
inline const QColor Sand      {0xad, 0xad, 0xa3}; // warm grey: the quiet second accent
inline const QColor Ink       {0x11, 0x11, 0x14}; // text on warm grey
// Text on the top bar
inline const QColor ChromeText    {0xf2, 0xef, 0xe6};
inline const QColor ChromeTextDim {0xa8, 0xa7, 0xa2};
inline const QColor ChromeHover   {0x24, 0x24, 0x28};

// Accents
inline const QColor Brand     {0x51, 0x64, 0x8a}; // slate blue
inline const QColor BrandHi   {0x5e, 0x73, 0x9c}; // hover
inline const QColor BrandDeep {0x46, 0x57, 0x7a}; // pressed
inline const QColor Violet    {0x51, 0x64, 0x8a}; // accent (selection, marks): the slate blue
inline const QColor VioletBg  {0x2a, 0x32, 0x44}; // accent pill / button fill
inline const QColor AccentInk {0xb4, 0xc2, 0xdc}; // text on the accent fill
inline const QColor Success   {0x7f, 0xb6, 0x8e};
inline const QColor Warning   {0xd9, 0xb5, 0x62};
inline const QColor Danger    {0xe0, 0x73, 0x6a};
inline const QColor Code      {0xc9, 0xc7, 0xba}; // literal values in code: warm grey
inline const QColor Link      {0x93, 0xa9, 0xd2}; // slate blue, lifted to read on graphite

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
