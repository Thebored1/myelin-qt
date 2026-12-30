#include "windowchrome.h"

#include <QApplication>

#include "theme.h"

#include <QDir>
#include <QEvent>
#include <QFile>
#include <QHBoxLayout>
#include <QMainWindow>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QWindow>

using WindowChrome::Button;

#ifdef Q_OS_MACOS
namespace WindowChromeMac {
void unifyTitleBar(QWidget *window); // windowchrome_mac.mm
}
#endif

WindowButton::WindowButton(Button kind, QWidget *parent)
    : QAbstractButton(parent)
    , m_kind(kind)
{
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::ArrowCursor);
    setToolTip(kind == Button::Minimize ? tr("Minimise")
               : kind == Button::Maximize ? tr("Maximise") : tr("Close"));
}

void WindowButton::setMaximized(bool maximized)
{
    if (maximized == m_maximized) return;
    m_maximized = maximized;
    if (m_kind == Button::Maximize) setToolTip(maximized ? tr("Restore") : tr("Maximise"));
    update();
}

void WindowButton::enterEvent(QEnterEvent *)
{
    m_hover = true;
    update();
}

void WindowButton::leaveEvent(QEvent *)
{
    m_hover = false;
    update();
}

void WindowButton::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = rect();
    if (m_hover || isDown()) {
        p.setPen(Qt::NoPen);
        p.setBrush(m_kind == Button::Close ? Theme::Danger : Theme::ChromeHover);
        p.drawRoundedRect(r.adjusted(4, 4, -4, -4), Theme::RadiusControl, Theme::RadiusControl);
    }
    const QColor ink = (m_hover && m_kind == Button::Close) ? Theme::OnBrand
                       : m_hover ? Theme::ChromeText : Theme::ChromeTextDim;
    p.setPen(QPen(ink, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    const QPointF c = r.center();
    const qreal s = 4.5; // half the glyph size
    switch (m_kind) {
    case Button::Minimize:
        p.drawLine(QPointF(c.x() - s, c.y()), QPointF(c.x() + s, c.y()));
        break;
    case Button::Maximize:
        if (m_maximized) {
            // Restore: two overlapping squares.
            p.drawRect(QRectF(c.x() - s, c.y() - s + 2, 2 * s - 2, 2 * s - 2));
            p.drawPolyline(QPolygonF({QPointF(c.x() - s + 2, c.y() - s + 2), QPointF(c.x() - s + 2, c.y() - s),
                                      QPointF(c.x() + s, c.y() - s), QPointF(c.x() + s, c.y() + s - 2),
                                      QPointF(c.x() + s - 2, c.y() + s - 2)}));
        } else {
            p.drawRect(QRectF(c.x() - s, c.y() - s, 2 * s, 2 * s));
        }
        break;
    case Button::Close:
        p.drawLine(QPointF(c.x() - s, c.y() - s), QPointF(c.x() + s, c.y() + s));
        p.drawLine(QPointF(c.x() + s, c.y() - s), QPointF(c.x() - s, c.y() + s));
        break;
    }
}

// ---- Button order --------------------------------------------------------

namespace {

void appendUnique(QVector<Button> &list, Button b, WindowChrome::ButtonLayout &all)
{
    if (all.left.contains(b) || all.right.contains(b)) return;
    list.append(b);
}

// One side of a layout from a string of per-button codes; unknown codes
// (menu, shade, stick, help, spacers) are skipped.
void parseSide(const QString &codes, const QHash<QString, Button> &map, QVector<Button> &side,
               WindowChrome::ButtonLayout &all, bool perChar)
{
    if (perChar) {
        for (const QChar c : codes) {
            const auto it = map.constFind(QString(c));
            if (it != map.cend()) appendUnique(side, it.value(), all);
        }
    } else {
        for (const QString &name : codes.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            const auto it = map.constFind(name.trimmed());
            if (it != map.cend()) appendUnique(side, it.value(), all);
        }
    }
}

WindowChrome::ButtonLayout fallbackLayout()
{
    return {{}, {Button::Minimize, Button::Maximize, Button::Close}};
}

QString xfceLayout()
{
    // User setting first, then the system default; plain XML reads, once.
    const QString rel = QStringLiteral("xfce4/xfconf/xfce-perchannel-xml/xfwm4.xml");
    QStringList files{QDir::homePath() + QStringLiteral("/.config/") + rel};
    for (const QString &dir : qEnvironmentVariable("XDG_CONFIG_DIRS", QStringLiteral("/etc/xdg"))
                                  .split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        files.append(dir + QLatin1Char('/') + rel);
    }
    static const QRegularExpression property(
        QStringLiteral("name=\"button_layout\"[^>]*value=\"([^\"]*)\""));
    for (const QString &path : files) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QRegularExpressionMatch match = property.match(QString::fromUtf8(file.readAll()));
        if (match.hasMatch()) return match.captured(1);
    }
    return QStringLiteral("O|SHMC"); // xfwm4's default
}

QString gnomeLayout()
{
    QProcess gsettings;
    gsettings.start(QStringLiteral("gsettings"),
                    {QStringLiteral("get"), QStringLiteral("org.gnome.desktop.wm.preferences"),
                     QStringLiteral("button-layout")});
    if (!gsettings.waitForFinished(500) || gsettings.exitCode() != 0) return {};
    QString value = QString::fromUtf8(gsettings.readAllStandardOutput()).trimmed();
    value.remove(QLatin1Char('\''));
    return value;
}

} // namespace

WindowChrome::ButtonLayout WindowChrome::parseXfce(const QString &layout)
{
    // Codes: O menu, T stick, S shade, H hide (minimise), M maximise, C close;
    // '|' is the title, buttons before it sit on the left.
    static const QHash<QString, Button> map{{QStringLiteral("H"), Button::Minimize},
                                            {QStringLiteral("M"), Button::Maximize},
                                            {QStringLiteral("C"), Button::Close}};
    ButtonLayout out;
    const int title = layout.indexOf(QLatin1Char('|'));
    const QString left = title < 0 ? QString() : layout.left(title);
    const QString right = title < 0 ? layout : layout.mid(title + 1);
    parseSide(left, map, out.left, out, true);
    parseSide(right, map, out.right, out, true);
    return out;
}

WindowChrome::ButtonLayout WindowChrome::parseGnome(const QString &layout)
{
    // "appmenu:minimize,maximize,close": left side before ':'.
    static const QHash<QString, Button> map{{QStringLiteral("minimize"), Button::Minimize},
                                            {QStringLiteral("maximize"), Button::Maximize},
                                            {QStringLiteral("close"), Button::Close}};
    ButtonLayout out;
    const int colon = layout.indexOf(QLatin1Char(':'));
    const QString left = colon < 0 ? QString() : layout.left(colon);
    const QString right = colon < 0 ? layout : layout.mid(colon + 1);
    parseSide(left, map, out.left, out, false);
    parseSide(right, map, out.right, out, false);
    return out;
}

WindowChrome::ButtonLayout WindowChrome::parseKde(const QString &left, const QString &right)
{
    // KWin codes: I minimise, A maximise, X close (M menu, S on all desktops,
    // H help, F keep above, B keep below, L shade, N app menu, _ spacer).
    static const QHash<QString, Button> map{{QStringLiteral("I"), Button::Minimize},
                                            {QStringLiteral("A"), Button::Maximize},
                                            {QStringLiteral("X"), Button::Close}};
    ButtonLayout out;
    parseSide(left, map, out.left, out, true);
    parseSide(right, map, out.right, out, true);
    return out;
}

WindowChrome::ButtonLayout WindowChrome::nativeLayout()
{
#if defined(Q_OS_MACOS)
    return {}; // the real traffic lights are used
#elif defined(Q_OS_WIN)
    return fallbackLayout();
#else
    const QString desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP").toUpper();
    ButtonLayout layout;
    if (desktop.contains(QLatin1String("XFCE"))) {
        layout = parseXfce(xfceLayout());
    } else if (desktop.contains(QLatin1String("KDE"))) {
        const QSettings kwin(QDir::homePath() + QStringLiteral("/.config/kwinrc"), QSettings::IniFormat);
        layout = parseKde(kwin.value(QStringLiteral("org.kde.kdecoration2/ButtonsOnLeft"), QStringLiteral("MS")).toString(),
                          kwin.value(QStringLiteral("org.kde.kdecoration2/ButtonsOnRight"), QStringLiteral("HIAX")).toString());
    } else if (desktop.contains(QLatin1String("GNOME")) || desktop.contains(QLatin1String("UNITY"))
               || desktop.contains(QLatin1String("CINNAMON")) || desktop.contains(QLatin1String("MATE"))
               || desktop.contains(QLatin1String("BUDGIE")) || desktop.contains(QLatin1String("PANTHEON"))) {
        const QString value = gnomeLayout();
        layout = value.isEmpty() ? parseGnome(QStringLiteral("appmenu:minimize,maximize,close")) : parseGnome(value);
    } else {
        return fallbackLayout();
    }
    // A layout with no window buttons at all would leave no way to close.
    if (layout.left.isEmpty() && layout.right.isEmpty()) return fallbackLayout();
    return layout;
#endif
}

// ---- Window behaviour -----------------------------------------------------

namespace {

// Drag the bar to move, double-click to maximise/restore. Child widgets that
// take the click (buttons) never reach this filter.
class TitleBarFilter : public QObject
{
public:
    TitleBarFilter(QMainWindow *window, QObject *parent) : QObject(parent), m_window(window) {}

    bool eventFilter(QObject *, QEvent *event) override
    {
        // The window manager takes the pointer once a system move starts, so
        // starting it on press would swallow the second click of a double
        // click (or tap). Start it only when the held pointer moves.
        switch (event->type()) {
        case QEvent::MouseButtonDblClick: {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() != Qt::LeftButton) return false;
            m_pressed = false;
            m_window->isMaximized() ? m_window->showNormal() : m_window->showMaximized();
            return true;
        }
        case QEvent::MouseButtonPress: {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() != Qt::LeftButton) return false;
            m_pressed = true;
            m_pressAt = mouse->globalPosition();
            return true;
        }
        case QEvent::MouseMove: {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (!m_pressed || !(mouse->buttons() & Qt::LeftButton)) return false;
            if ((mouse->globalPosition() - m_pressAt).manhattanLength() < QApplication::startDragDistance()) {
                return true;
            }
            m_pressed = false;
            if (m_window->windowHandle()) m_window->windowHandle()->startSystemMove();
            return true;
        }
        case QEvent::MouseButtonRelease:
            m_pressed = false;
            return false;
        default:
            return false;
        }
    }

private:
    QMainWindow *m_window;
    bool m_pressed = false;
    QPointF m_pressAt;
};

// Invisible strip on a window edge or corner: press to resize there. A few
// static child widgets, so nothing runs per mouse move.
class EdgeGrip : public QWidget
{
public:
    EdgeGrip(Qt::Edges edges, QWidget *parent) : QWidget(parent), m_edges(edges)
    {
        setObjectName(QStringLiteral("EdgeGrip"));
        const bool horizontal = edges & (Qt::LeftEdge | Qt::RightEdge);
        const bool vertical = edges & (Qt::TopEdge | Qt::BottomEdge);
        if (horizontal && vertical) {
            const bool main = (edges == (Qt::TopEdge | Qt::LeftEdge))
                || (edges == (Qt::BottomEdge | Qt::RightEdge));
            setCursor(main ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor);
        } else {
            setCursor(horizontal ? Qt::SizeHorCursor : Qt::SizeVerCursor);
        }
    }
    Qt::Edges edges() const { return m_edges; }

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && window()->windowHandle()) {
            window()->windowHandle()->startSystemResize(m_edges);
        }
    }

private:
    Qt::Edges m_edges;
};

// Keeps the grips on the edges and the maximise glyph in step with the
// window; grips are hidden while maximised.
class WindowFilter : public QObject
{
public:
    WindowFilter(QMainWindow *window, WindowButton *maximize, bool grips)
        : QObject(window), m_window(window), m_maximize(maximize)
    {
        if (grips) {
            for (Qt::Edges e : {Qt::Edges(Qt::LeftEdge), Qt::Edges(Qt::RightEdge), Qt::Edges(Qt::TopEdge),
                                Qt::Edges(Qt::BottomEdge), Qt::TopEdge | Qt::LeftEdge,
                                Qt::TopEdge | Qt::RightEdge, Qt::BottomEdge | Qt::LeftEdge,
                                Qt::BottomEdge | Qt::RightEdge}) {
                m_grips.append(new EdgeGrip(e, window));
            }
        }
        place();
    }

    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::Resize || event->type() == QEvent::WindowStateChange
            || event->type() == QEvent::Show) {
#ifdef Q_OS_MACOS
            if (event->type() == QEvent::Show) WindowChromeMac::unifyTitleBar(m_window);
#endif
            place();
        }
        return false;
    }

private:
    void place()
    {
        const bool maximized = m_window->isMaximized() || m_window->isFullScreen();
        if (m_maximize) m_maximize->setMaximized(maximized);
        const int w = m_window->width();
        const int h = m_window->height();
        const int t = 5;  // edge thickness
        const int k = 12; // corner size
        for (EdgeGrip *grip : std::as_const(m_grips)) {
            const Qt::Edges e = grip->edges();
            QRect r;
            if (e == Qt::LeftEdge) r = QRect(0, k, t, h - 2 * k);
            else if (e == Qt::RightEdge) r = QRect(w - t, k, t, h - 2 * k);
            else if (e == Qt::TopEdge) r = QRect(k, 0, w - 2 * k, t);
            else if (e == Qt::BottomEdge) r = QRect(k, h - t, w - 2 * k, t);
            else if (e == (Qt::TopEdge | Qt::LeftEdge)) r = QRect(0, 0, k, k);
            else if (e == (Qt::TopEdge | Qt::RightEdge)) r = QRect(w - k, 0, k, k);
            else if (e == (Qt::BottomEdge | Qt::LeftEdge)) r = QRect(0, h - k, k, k);
            else r = QRect(w - k, h - k, k, k);
            grip->setGeometry(r);
            grip->setVisible(!maximized);
            grip->raise();
        }
    }

    QMainWindow *m_window;
    WindowButton *m_maximize;
    QVector<EdgeGrip *> m_grips;
};

WindowButton *addButtons(QMainWindow *window, QWidget *bar, QHBoxLayout *layout,
                         const QVector<Button> &buttons, int insertAt)
{
    WindowButton *maximize = nullptr;
    int index = insertAt;
    for (Button kind : buttons) {
        auto *button = new WindowButton(kind, bar);
        switch (kind) {
        case Button::Minimize:
            QObject::connect(button, &QAbstractButton::clicked, window, &QWidget::showMinimized);
            break;
        case Button::Maximize:
            maximize = button;
            QObject::connect(button, &QAbstractButton::clicked, window, [window] {
                window->isMaximized() ? window->showNormal() : window->showMaximized();
            });
            break;
        case Button::Close:
            QObject::connect(button, &QAbstractButton::clicked, window, &QWidget::close);
            break;
        }
        if (insertAt < 0) layout->addWidget(button);
        else layout->insertWidget(index++, button);
    }
    return maximize;
}

} // namespace

void WindowChrome::install(QMainWindow *window, QWidget *titleBar, QHBoxLayout *titleLayout)
{
    titleBar->installEventFilter(new TitleBarFilter(window, titleBar));
#ifdef Q_OS_MACOS
    // Keep the native frame and its traffic lights; the content runs under a
    // transparent title bar (applied once the native window exists). Leave
    // room for the lights on the left.
    titleLayout->insertSpacing(0, 64);
    window->installEventFilter(new WindowFilter(window, nullptr, false));
#else
    window->setWindowFlag(Qt::FramelessWindowHint, true);
    const ButtonLayout layout = nativeLayout();
    WindowButton *maxLeft = nullptr;
    if (!layout.left.isEmpty()) {
        // Buttons first, then the bar's own content.
        const QMargins m = titleLayout->contentsMargins();
        titleLayout->setContentsMargins(4, m.top(), m.right(), m.bottom());
        maxLeft = addButtons(window, titleBar, titleLayout, layout.left, 0);
        titleLayout->insertSpacing(int(layout.left.size()), 10);
    }
    WindowButton *maxRight = nullptr;
    if (!layout.right.isEmpty()) {
        const QMargins m = titleLayout->contentsMargins();
        titleLayout->setContentsMargins(m.left(), m.top(), 4, m.bottom());
        titleLayout->addSpacing(8);
        maxRight = addButtons(window, titleBar, titleLayout, layout.right, -1);
    }
    window->installEventFilter(new WindowFilter(window, maxRight ? maxRight : maxLeft, true));
#endif
}
