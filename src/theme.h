#pragma once

#include <QColor>
#include <QString>

class QApplication;

// Design tokens taken from the reference UI: near-black surfaces separated by
// hairline borders, Inter for UI text, a monospace for code/status, a coral
// brand mark and a violet "AI" accent.
namespace Theme {

// Surfaces (darkest → lightest)
inline const QColor Canvas    {0x17, 0x17, 0x19}; // window chrome / gutters
inline const QColor Surface   {0x1c, 0x1c, 0x1f}; // editor and panes
inline const QColor Raised    {0x23, 0x23, 0x26}; // cards, inputs, tabs
inline const QColor Hover     {0x2b, 0x2b, 0x2f};
inline const QColor Selected  {0x32, 0x32, 0x37};
inline const QColor Border    {0x2e, 0x2e, 0x33};
inline const QColor BorderHi  {0x3d, 0x3d, 0x44};

// Text
inline const QColor Text      {0xe6, 0xe6, 0xe8};
inline const QColor TextDim   {0xa1, 0xa1, 0xa8};
inline const QColor TextMuted {0x6b, 0x6b, 0x73};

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
inline const QString MonoFamily = QStringLiteral("JetBrains Mono");
constexpr int UiPointSize = 10;

// Radii (px)
constexpr int RadiusCard = 8;
constexpr int RadiusControl = 6;
constexpr int RadiusPill = 10;

QString monoStack();
void apply(QApplication &app);

} // namespace Theme
