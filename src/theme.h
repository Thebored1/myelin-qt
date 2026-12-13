#pragma once

#include <QColor>
#include <QString>

class QApplication;
class QWidget;

// Design tokens: three neutral tones. Pure black frame and top bar, a grey
// notes pane, and a middle tone for the editor and source cards; neutral
// white/grey text, a muted slate blue as the one accent.
namespace Theme {

// Surfaces
inline const QColor Canvas    {0x00, 0x00, 0x00}; // pure black: frame / gaps between cards
inline const QColor Surface   {0x14, 0x14, 0x14}; // default card
inline const QColor Raised    {0x26, 0x26, 0x26}; // inputs, table header, code band
inline const QColor Hover     {0x2a, 0x2a, 0x2a};
inline const QColor Selected  {0x30, 0x30, 0x30};
inline const QColor Border    {0x26, 0x26, 0x26}; // hairline rule
inline const QColor BorderHi  {0x3a, 0x3a, 0x3a}; // stronger rule

// Per-area surfaces: each region gets its own tone so the layout reads at a
// glance. Set once as the pane's palette (children inherit), so painting
// costs nothing extra.
inline const QColor ChromeBg  {0x00, 0x00, 0x00}; // top bar
inline const QColor SidebarBg {0x1d, 0x1d, 0x1d}; // notes list: the grey
inline const QColor SourceBg  {0x14, 0x14, 0x14}; // sources: the middle tone
inline const QColor EditorBg  {0x14, 0x14, 0x14}; // note editor: the middle tone

// Text
inline const QColor Text      {0xf5, 0xf5, 0xf5}; // near white
inline const QColor TextDim   {0xa3, 0xa3, 0xa3};
inline const QColor TextMuted {0x73, 0x73, 0x73};
inline const QColor Sand      {0xad, 0xad, 0xa3}; // warm grey: the quiet second accent
inline const QColor Ink       {0x00, 0x00, 0x00}; // text on warm grey
// Text on the top bar
inline const QColor ChromeText    {0xf5, 0xf5, 0xf5};
inline const QColor ChromeTextDim {0xa3, 0xa3, 0xa3};
inline const QColor ChromeHover   {0x1d, 0x1d, 0x1d};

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
