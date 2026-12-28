#pragma once

#include <QIcon>
#include <QString>
#include <QStringList>
#include <QVector>

class QPainter;
class QPushButton;
class QWidget;

// The one look of every tool row (note, source, canvas, find bar): one icon
// set, one button size, one spacing. Icons are drawn as lines of one weight on
// a 16-unit grid and take their colour from the theme when painted; characters
// used as icons would come from whatever fonts the system falls back to.
namespace ToolBar {

inline constexpr int ButtonWidth = 32;
inline constexpr int NarrowWidth = 24; // a narrow pane, before hiding any
inline constexpr int ButtonHeight = 28;
inline constexpr int IconSize = 18;

QIcon icon(const QString &name);
// The same drawing in a colour of the caller's, for painted widgets.
void paintIcon(QPainter *painter, const QRectF &rect, const QString &name, const QColor &ink);
QStringList iconNames();
// A square of the current mark colour, as big as the icons.
QIcon swatch(const QColor &color);

// `tip` is also what a screen reader says.
QPushButton *button(const QString &icon, const QString &tip, QWidget *parent, bool checkable = false);
// The "…" toggle that opens the lines of tools that did not fit.
QPushButton *moreButton(const QString &tip, QWidget *parent);
// Space between two groups; no divider line.
QWidget *gap(QWidget *parent);

// Fills `rowWidget` with as many of `items` as `available` allows and wraps the
// rest over lines in `overflowWidget`, behind `more`. Spare room sets the
// groups further apart. Runs on resize only (`cachedWidth`).
void layoutRow(QWidget *host, QWidget *rowWidget, QWidget *overflowWidget, QPushButton *more,
               const QVector<QWidget *> &items, int &cachedWidth, int available);

} // namespace ToolBar
