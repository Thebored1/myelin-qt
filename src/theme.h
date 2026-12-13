#pragma once

#include <QColor>
#include <QString>
#include <QStringList>

class QApplication;
class QWidget;

// Design tokens: a dark frame (#121212, also the sidebar) holding lighter
// rounded panels (#1a1a1a); fields and code sit darker inside panels.
// Radii: panels 10, cards and rows 8, controls 6. Neutral text, a muted
// slate blue as the one accent.
namespace Theme {

// Surfaces
inline const QColor Canvas    {0x12, 0x12, 0x12}; // frame, gaps, sidebar
inline const QColor Surface   {0x1a, 0x1a, 0x1a}; // default card
inline const QColor Raised    {0x14, 0x14, 0x14}; // fields, table header, code band: darker than a panel
inline const QColor Hover     {0x1f, 0x1f, 0x1f};
inline const QColor Selected  {0x24, 0x24, 0x24};
inline const QColor Border    {0x21, 0x21, 0x21}; // hairline rule
inline const QColor BorderHi  {0x33, 0x33, 0x33}; // stronger rule

// Per-area surfaces: each region gets its own tone so the layout reads at a
// glance. Set once as the pane's palette (children inherit), so painting
// costs nothing extra.
inline const QColor ChromeBg  {0x12, 0x12, 0x12}; // top bar
inline const QColor SidebarBg {0x12, 0x12, 0x12}; // Home sidebar: part of the frame
inline const QColor SourceBg  {0x1a, 0x1a, 0x1a}; // sources panel
inline const QColor EditorBg  {0x1a, 0x1a, 0x1a}; // note editor panel

// Text
inline const QColor Text      {0xf5, 0xf5, 0xf5}; // near white
inline const QColor TextDim   {0xa3, 0xa3, 0xa3};
inline const QColor TextMuted {0x73, 0x73, 0x73};
inline const QColor Sand      {0xad, 0xad, 0xa3}; // warm grey: the quiet second accent
inline const QColor Ink       {0x12, 0x12, 0x12}; // text on warm grey
// Text on the top bar
inline const QColor ChromeText    {0xf5, 0xf5, 0xf5};
inline const QColor ChromeTextDim {0xa3, 0xa3, 0xa3};
inline const QColor ChromeHover   {0x1f, 0x1f, 0x1f};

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

// Type: one interface/reading face and one code face, nowhere else.
// Inter is the interface and note body; JetBrains Mono is code and monospace
// labels. Liquid sources use the same two faces.
inline const QString InterfaceFamily = QStringLiteral("Inter");
inline const QString UiFamily = InterfaceFamily;
inline const QString NoteFamily = InterfaceFamily;
// Noto Mono is reserved for small interface chrome: section labels, tabs,
// table headers, status and shortcut hints. Code uses JetBrains Mono.
inline const QString InterfaceMonoFamily = QStringLiteral("Noto Mono");
inline const QString CodeFamily = QStringLiteral("JetBrains Mono");
inline const QString MonoFamily = InterfaceMonoFamily;
constexpr qreal InterfacePointSize = 10;
QStringList noteFamilies(); // {Inter}
constexpr qreal NotePointSize = 11.5;
// Reading measure for prose (notes and liquid sources), in pixels.
inline constexpr qreal ReadingColumnPx = 720;
constexpr int UiPixelSize = 13;
constexpr int UiPointSize = 10; // editor body base

// Radii (px)
constexpr int RadiusPane = 8;
constexpr int RadiusCard = 6;
constexpr int RadiusControl = 4;
constexpr int RadiusPill = 4;

// Round a panel's corners (radius RadiusPane): four tiny antialiased caps
// in the frame colour sit over the corners, above whatever the panel's
// children paint. No masks (jagged) and no per-paint clipping.
void roundCorners(QWidget *panel, const QColor &outside, int radius = RadiusPane);

QString monoStack();

// Draws a pane's rounded 1px border *above* its children and masks the
// corners with the canvas colour, so square child backgrounds (PDF view,
// editor viewport) can never break the outline.
void framePane(QWidget *pane);
// Gives a pane (and everything inside it) its own surface tone.
void tint(QWidget *pane, const QColor &surface);
void apply(QApplication &app);

} // namespace Theme
