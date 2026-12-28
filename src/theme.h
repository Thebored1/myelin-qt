#pragma once

#include <QColor>
#include <QObject>
#include <QString>
#include <QStringList>

class QApplication;
class QWidget;

// Design tokens in two schemes, dark and light, with the same roles: a frame
// (also the sidebar) holding rounded panels; fields and code sit a shade
// darker inside panels. Radii: panels 8, cards and rows 6, controls 4. Neutral
// text, a muted slate blue as the one accent.
//
// The tokens are variables: setScheme() exchanges the whole set and updates
// every open widget. Use them where something is painted; whoever keeps one
// (text formats, cached pictures) refreshes on Notifier::changed. GUI thread
// only.
namespace Theme {

enum class Scheme { Dark, Light };

// Surfaces
extern QColor Canvas;    // frame, gaps, sidebar
extern QColor Surface;   // default card
extern QColor Raised;    // fields, table header, code band: darker than a panel
extern QColor Hover;
extern QColor Selected;
extern QColor Border;    // hairline rule
extern QColor BorderHi;  // stronger rule

// Per-area surfaces: each region gets its own tone so the layout reads at a
// glance. Set once as the pane's palette (children inherit), so painting
// costs nothing extra.
extern QColor ChromeBg;  // top bar
extern QColor SidebarBg; // Home sidebar: part of the frame
extern QColor SourceBg;  // sources panel
extern QColor EditorBg;  // note editor panel
extern QColor HeaderShade; // laid over a pane's header

// Text
extern QColor Text;
extern QColor TextDim;
extern QColor TextMuted;
extern QColor Sand;      // warm grey: the quiet second accent
extern QColor Ink;       // text on warm grey and on accent badges
// Text on the top bar
extern QColor ChromeText;
extern QColor ChromeTextDim;
extern QColor ChromeHover;

// Accents
extern QColor Brand;     // slate blue
extern QColor BrandHi;   // hover
extern QColor BrandDeep; // pressed
extern QColor OnBrand;   // text and marks on the slate blue (and on Danger)
extern QColor OnBrandDim;
extern QColor Violet;    // accent (selection, marks): the slate blue
extern QColor VioletBg;  // accent pill / button fill
extern QColor VioletHi;  // its hover
extern QColor AccentInk; // text on the accent fill
extern QColor Success;
extern QColor Warning;   // as text and lines
extern QColor Mark;      // amber as a fill: highlights, badges
extern QColor Danger;
extern QColor Code;      // literal values in code: warm grey
extern QColor Link;      // slate blue, readable as text

// Small floating labels over a canvas or picture.
QColor chip(int alpha);

// A canvas stores its colours, and its exports do not depend on the reader's
// scheme: new objects get these, whatever the scheme.
inline const QColor DefaultStroke {0xb4, 0xc2, 0xdc};
inline const QColor DefaultFill   {0x2a, 0x32, 0x44};
// How a stored colour is painted: the two defaults follow the scheme, colours
// the author chose stay as they are.
QColor shown(const QColor &stored);

Scheme scheme();
// "dark", "light" or "system"; setPreference stores it and applies it at once.
QString preference();
void setPreference(const QString &value);
void setScheme(Scheme scheme);

// The dark tokens for as long as it lives: exported display lists are painted
// on the reader's dark page.
class ExportColors
{
public:
    ExportColors();
    ~ExportColors();
    ExportColors(const ExportColors &) = delete;
    ExportColors &operator=(const ExportColors &) = delete;

private:
    Scheme m_before;
};

class Notifier : public QObject
{
    Q_OBJECT
public:
    static Notifier *instance();

signals:
    void changed();
};

// Type: Inter for the interface, labels, canvas and liquid sources; Noto Mono
// for note text; JetBrains Mono for code. The two mono faces are bundled; no
// other is named (typeset mathematics has its own).
inline const QString InterfaceFamily = QStringLiteral("Inter");
inline const QString UiFamily = InterfaceFamily;
inline const QString NoteFamily = QStringLiteral("Noto Mono");
inline const QString CodeFamily = QStringLiteral("JetBrains Mono");
constexpr qreal InterfacePointSize = 10;
QStringList noteFamilies(); // {Noto Mono, Inter}: Inter for characters Noto Mono lacks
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


// Draws a pane's rounded 1px border *above* its children and masks the
// corners with the canvas colour, so square child backgrounds (PDF view,
// editor viewport) can never break the outline.
void framePane(QWidget *pane);
// Gives a pane (and everything inside it) its own surface tone.
void tint(QWidget *pane, const QColor &surface);
void apply(QApplication &app);

} // namespace Theme
