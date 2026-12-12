#pragma once

#include <QAbstractButton>
#include <QVector>

class QHBoxLayout;
class QMainWindow;

// Our own title bar, the way VS Code does it: the system bar is hidden and
// the app's top bar takes its place, with the window buttons where the OS
// puts them.
//  - macOS: the real traffic lights stay (the title bar is made transparent
//    and the content extends under it); the bar leaves room on the left.
//  - Windows: minimise, maximise, close on the right.
//  - Linux: the desktop's own button order (XFCE, KDE, GNOME settings),
//    read once at startup.
// Moving and resizing go through the window manager (startSystemMove /
// startSystemResize), so snapping and tiling keep working.
namespace WindowChrome {

enum class Button { Minimize, Maximize, Close };
struct ButtonLayout
{
    QVector<Button> left;
    QVector<Button> right;
};

// The platform's button order. Exposed for tests.
ButtonLayout nativeLayout();
// Parsers for the Linux desktop settings formats. Exposed for tests.
ButtonLayout parseXfce(const QString &layout);   // "O|SHMC"
ButtonLayout parseGnome(const QString &layout);  // "appmenu:minimize,maximize,close"
ButtonLayout parseKde(const QString &left, const QString &right); // "MS", "HIAX"

// Makes `window` use `titleBar` as its title bar and adds the window
// buttons to `titleLayout`. Call once, before the window is shown.
void install(QMainWindow *window, QWidget *titleBar, QHBoxLayout *titleLayout);

} // namespace WindowChrome

class WindowButton : public QAbstractButton
{
    Q_OBJECT
public:
    WindowButton(WindowChrome::Button kind, QWidget *parent);
    void setMaximized(bool maximized);
    QSize sizeHint() const override { return {40, 30}; }

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    WindowChrome::Button m_kind;
    bool m_maximized = false;
    bool m_hover = false;
};
