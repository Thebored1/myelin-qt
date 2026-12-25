#include "theme.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QEvent>
#include <QFont>
#include <QFontDatabase>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QProxyStyle>
#include <QPushButton>
#include <QScrollBar>
#include <QStyleFactory>
#include <QStyleOption>
#include <QWidget>

// Theme without Qt stylesheets. A stylesheet makes Qt route every widget
// through QStyleSheetStyle, which re-matches CSS rules and re-builds render
// rules on every paint. Here the look comes from a QPalette plus a thin
// QProxyStyle over Fusion that branches on a role resolved once in polish().

namespace Theme {

QString monoStack()
{
    return MonoFamily; // small interface chrome, not code
}

void framePane(QWidget *)
{
    // Flat layout: panes are separated by 1px splitter lines, not boxed.
}

namespace {
class CornerCap : public QWidget
{
public:
    CornerCap(QWidget *panel, Qt::Corner corner, const QColor &outside, int radius)
        : QWidget(panel), m_corner(corner), m_outside(outside), m_radius(radius)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TranslucentBackground);
        resize(radius, radius);
    }
    void place()
    {
        const QWidget *panel = parentWidget();
        const int x = (m_corner == Qt::TopRightCorner || m_corner == Qt::BottomRightCorner)
            ? panel->width() - m_radius : 0;
        const int y = (m_corner == Qt::BottomLeftCorner || m_corner == Qt::BottomRightCorner)
            ? panel->height() - m_radius : 0;
        move(x, y);
        raise();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const qreal r = m_radius;
        // The arc's centre is the cap's inner corner.
        const QPointF centre((m_corner == Qt::TopLeftCorner || m_corner == Qt::BottomLeftCorner) ? r : 0,
                             (m_corner == Qt::TopLeftCorner || m_corner == Qt::TopRightCorner) ? r : 0);
        QPainterPath outside;
        outside.addRect(QRectF(0, 0, r, r));
        QPainterPath round;
        round.addEllipse(centre, r, r);
        p.fillPath(outside.subtracted(round), m_outside);
    }

private:
    Qt::Corner m_corner;
    QColor m_outside;
    int m_radius;
};

class CornerKeeper : public QObject
{
public:
    using QObject::QObject;
    QVector<CornerCap *> caps;
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show
            || event->type() == QEvent::ChildAdded) {
            for (CornerCap *cap : std::as_const(caps)) cap->place();
        }
        return QObject::eventFilter(watched, event);
    }
};
} // namespace

void roundCorners(QWidget *panel, const QColor &outside, int radius)
{
    auto *keeper = new CornerKeeper(panel);
    for (Qt::Corner corner : {Qt::TopLeftCorner, Qt::TopRightCorner, Qt::BottomLeftCorner,
                              Qt::BottomRightCorner}) {
        keeper->caps.append(new CornerCap(panel, corner, outside, radius));
    }
    panel->installEventFilter(keeper);
}

QStringList noteFamilies()
{
    return {NoteFamily};
}

void tint(QWidget *pane, const QColor &surface)
{
    QPalette pal = pane->palette();
    pal.setColor(QPalette::Window, surface);
    pal.setColor(QPalette::Base, surface);
    pane->setPalette(pal);
}

namespace {

enum Role : int {
    None = 0,
    Ghost, Primary, Accent, SourceTab, SourceTabActive, // buttons
    Title,                                              // line edit
    TopBar, PaneHeader, Pane, CanvasRole,               // containers
    TabChip, TabChipIdle, Section, Card, StatusMono, Pill, AppMark, AppName // labels
};

const char *kRole = "_themeRole";

Role roleFor(const QString &name)
{
    static const QHash<QString, Role> roles = {
        {QStringLiteral("Ghost"), Ghost}, {QStringLiteral("SourceBackButton"), Ghost},
        {QStringLiteral("Primary"), Primary},
        {QStringLiteral("Accent"), Accent}, {QStringLiteral("SourceTab"), SourceTab},
        {QStringLiteral("SourceTabActive"), SourceTabActive}, {QStringLiteral("Title"), Title},
        {QStringLiteral("TopBar"), TopBar}, {QStringLiteral("PaneHeader"), PaneHeader},
        {QStringLiteral("Pane"), Pane}, {QStringLiteral("Canvas"), CanvasRole},
        {QStringLiteral("TabChip"), TabChip}, {QStringLiteral("TabChipIdle"), TabChipIdle},
        {QStringLiteral("Section"), Section}, {QStringLiteral("Card"), Card},
        {QStringLiteral("StatusMono"), StatusMono}, {QStringLiteral("Mono"), StatusMono},
        {QStringLiteral("Pill"), Pill}, {QStringLiteral("AppMark"), AppMark},
        {QStringLiteral("AppName"), AppName},
    };
    return roles.value(name, None);
}

inline Role roleOf(const QWidget *w)
{
    return w ? static_cast<Role>(w->property(kRole).toInt()) : None;
}

// Paints the few things a plain QWidget/QLabel can't: bottom hairlines and
// rounded pill backgrounds. Runs before the widget's own paint; returns false.
class Decorator : public QObject
{
public:
    using QObject::QObject;
    bool eventFilter(QObject *obj, QEvent *event) override
    {
        if (event->type() != QEvent::Paint) {
            return false;
        }
        auto *w = static_cast<QWidget *>(obj);
        QPainter p(w);
        switch (roleOf(w)) {
        case PaneHeader:
            // A shade under its pane; no rule: tone differences separate areas.
            p.fillRect(w->rect(), QColor(0, 0, 0, 40));
            break;
        case TopBar:
            break;
        case Pill:
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);
            p.setBrush(VioletBg);
            p.drawRoundedRect(QRectF(w->rect()), RadiusControl, RadiusControl);
            break;
        default:
            break;
        }
        return false;
    }
};

class Style : public QProxyStyle
{
public:
    Style() : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))) {}

    // Widgets on the charcoal top bar take light text. Checked once, at
    // polish time.
    static bool onChrome(const QWidget *w)
    {
        for (const QWidget *p = w; p; p = p->parentWidget()) {
            if (p->objectName() == QLatin1String("TopBar")) return true;
        }
        return false;
    }

    void polish(QWidget *w) override
    {
        QProxyStyle::polish(w);
        const Role role = roleFor(w->objectName());
        w->setProperty(kRole, int(role));
        const bool chrome = onChrome(w);
        if (chrome) w->setProperty("_chrome", true);

        if (auto *button = qobject_cast<QPushButton *>(w)) {
            button->setAttribute(Qt::WA_Hover, true);
            QPalette pal = button->palette();
            QFont font = button->font();
            QColor text = chrome ? ChromeText : Text;
            if (role == Ghost) text = chrome ? ChromeTextDim : TextDim;
            if (role == SourceTab) text = TextMuted;
            if (role == Primary) { text = Text; }
            if (role == Accent) text = AccentInk;
            pal.setColor(QPalette::ButtonText, text);
            pal.setColor(QPalette::Disabled, QPalette::ButtonText, TextMuted);
            button->setPalette(pal);
            if (!button->property("_keepFont").toBool()) { // toolbar B / I / S keep their look
                button->setFont(font);
            }
            return;
        }
        if (auto *edit = qobject_cast<QLineEdit *>(w)) {
            edit->setAttribute(Qt::WA_Hover, true);
            edit->setTextMargins(role == Title ? QMargins(0, 2, 0, 2) : QMargins(6, 3, 6, 3));
            return;
        }
        if (auto *list = qobject_cast<QAbstractItemView *>(w)) {
            list->viewport()->setAttribute(Qt::WA_Hover, true);
            list->setMouseTracking(true);
            return;
        }
        if (auto *label = qobject_cast<QLabel *>(w)) {
            QPalette pal = label->palette();
            QFont font = label->font();
            QColor text = chrome ? ChromeText : Text;
            switch (role) {
            case TabChip: font.setFamily(monoStack()); label->setContentsMargins(4, 3, 4, 3); break;
            case TabChipIdle: text = TextMuted; font.setFamily(monoStack());
                              label->setContentsMargins(6, 3, 6, 3); break;
            case Section: text = TextMuted; font.setFamily(monoStack()); font.setPixelSize(11);
                          font.setLetterSpacing(QFont::AbsoluteSpacing, 0.6); break; // mono caps label
            case Card: text = TextDim; label->setContentsMargins(6, 4, 6, 4); break;
            case StatusMono: text = TextDim; font.setFamily(monoStack()); font.setPixelSize(11); break;
            case Pill: text = AccentInk; font.setFamily(monoStack()); font.setPixelSize(10);
                       label->setContentsMargins(5, 1, 5, 1);
                       label->installEventFilter(decorator()); break;
            case AppMark: text = Brand; break;
            case AppName: font.setFamily(monoStack()); break;
            default:
                if (!chrome) return; // plain label: inherit app palette/font
                break;
            }
            pal.setColor(QPalette::WindowText, text);
            label->setPalette(pal);
            label->setFont(font);
            return;
        }
        if (role == TopBar || role == PaneHeader) {
            w->installEventFilter(decorator());
        }
        if (role == TopBar || role == PaneHeader || role == Pane || role == CanvasRole) {
            w->setAutoFillBackground(true); // palette Window = Surface
        }
    }

    void drawPrimitive(PrimitiveElement pe, const QStyleOption *opt, QPainter *p,
                       const QWidget *w) const override
    {
        switch (pe) {
        case PE_PanelButtonCommand:
        case PE_PanelButtonBevel:
            drawButton(opt, p, roleOf(w), w && w->property("_chrome").toBool());
            return;
        case PE_FrameFocusRect:
            return; // no dotted focus rectangles
        case PE_PanelLineEdit:
            if (roleOf(w) == Title) {
                return;
            }
            p->save();
            p->setRenderHint(QPainter::Antialiasing);
            // Fill only; a focused field gets a soft outline, never a rule.
            p->setPen((opt->state & State_HasFocus) ? QPen(BorderHi, 1) : QPen(Qt::NoPen));
            p->setBrush(Raised);
            p->drawRoundedRect(QRectF(opt->rect).adjusted(0.5, 0.5, -0.5, -0.5),
                               RadiusControl, RadiusControl);
            p->restore();
            return;
        case PE_FrameLineEdit:
            return; // drawn with the panel
        case PE_PanelItemViewItem:
            if (opt->state & (State_Selected | State_MouseOver)) {
                p->save();
                p->setRenderHint(QPainter::Antialiasing);
                p->setPen(Qt::NoPen);
                p->setBrush((opt->state & State_Selected) ? Selected : Hover);
                p->drawRoundedRect(QRectF(opt->rect).adjusted(0, 1, 0, -1),
                                   RadiusCard, RadiusCard);
                p->restore();
            }
            return;
        case PE_Frame:
        case PE_FrameStatusBarItem:
            return; // flat: no frames around views
        default:
            QProxyStyle::drawPrimitive(pe, opt, p, w);
        }
    }

    void drawControl(ControlElement ce, const QStyleOption *opt, QPainter *p,
                     const QWidget *w) const override
    {
        switch (ce) {
        case CE_Splitter:
            p->fillRect(opt->rect, Canvas); // near-black gap between cards
            return;
        case CE_ItemViewItem:
            if (const auto *item = qstyleoption_cast<const QStyleOptionViewItem *>(opt)) {
                QStyleOptionViewItem o(*item);
                drawPrimitive(PE_PanelItemViewItem, &o, p, w);
                const bool strong = o.state & (State_Selected | State_MouseOver);
                p->setPen(strong ? Text : TextDim);
                p->setFont(o.font);
                const QRect textRect = o.rect.adjusted(10, 0, -10, 0);
                p->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft,
                            o.fontMetrics.elidedText(o.text, Qt::ElideRight, textRect.width()));
                return;
            }
            break;
        case CE_ShapedFrame:
            return; // QFrame borders around text/list views
        default:
            break;
        }
        QProxyStyle::drawControl(ce, opt, p, w);
    }

    QSize sizeFromContents(ContentsType ct, const QStyleOption *opt, const QSize &size,
                           const QWidget *w) const override
    {
        QSize s = QProxyStyle::sizeFromContents(ct, opt, size, w);
        if (ct == CT_ItemViewItem) {
            s.setHeight(qMax(s.height(), opt->fontMetrics.height() + 14));
        } else if (ct == CT_PushButton) {
            const Role role = roleOf(w);
            const int padX = (role == Ghost || role == SourceTab || role == SourceTabActive) ? 16 : 24;
            s = QSize(size.width() + padX, qMax(size.height() + 10, 26));
        } else if (ct == CT_LineEdit && roleOf(w) != Title) {
            s.setHeight(qMax(s.height(), opt->fontMetrics.height() + 14));
        }
        return s;
    }

    int pixelMetric(PixelMetric pm, const QStyleOption *opt, const QWidget *w) const override
    {
        switch (pm) {
        case PM_ScrollBarExtent: return 10;
        case PM_ScrollBarSliderMin: return 24;
        case PM_SplitterWidth: return 1;
        case PM_DefaultFrameWidth: return 0;
        case PM_ButtonShiftHorizontal:
        case PM_ButtonShiftVertical: return 0;
        default: return QProxyStyle::pixelMetric(pm, opt, w);
        }
    }

    int styleHint(StyleHint sh, const QStyleOption *opt, const QWidget *w,
                  QStyleHintReturn *ret) const override
    {
        if (sh == SH_ScrollBar_Transient) return 0;
        if (sh == SH_ItemView_ShowDecorationSelected) return 1;
        return QProxyStyle::styleHint(sh, opt, w, ret);
    }

    // Thin scrollbars: no arrow buttons, transparent groove, rounded handle.
    QRect subControlRect(ComplexControl cc, const QStyleOptionComplex *opt, SubControl sc,
                         const QWidget *w) const override
    {
        if (cc == CC_ScrollBar) {
            if (const auto *sb = qstyleoption_cast<const QStyleOptionSlider *>(opt)) {
                const QRect r = sb->rect;
                const bool horizontal = sb->orientation == Qt::Horizontal;
                const int length = horizontal ? r.width() : r.height();
                const int range = sb->maximum - sb->minimum;
                int slider = range > 0 ? qMax(24, int(qint64(length) * sb->pageStep
                                                      / (range + sb->pageStep)))
                                       : length;
                slider = qMin(slider, length);
                const int pos = sliderPositionFromValue(sb->minimum, sb->maximum,
                                                        sb->sliderPosition, length - slider,
                                                        sb->upsideDown);
                switch (sc) {
                case SC_ScrollBarGroove: return r;
                case SC_ScrollBarSlider:
                    return horizontal ? QRect(r.x() + pos, r.y(), slider, r.height())
                                      : QRect(r.x(), r.y() + pos, r.width(), slider);
                case SC_ScrollBarSubPage:
                    return horizontal ? QRect(r.x(), r.y(), pos, r.height())
                                      : QRect(r.x(), r.y(), r.width(), pos);
                case SC_ScrollBarAddPage:
                    return horizontal ? QRect(r.x() + pos + slider, r.y(), length - pos - slider, r.height())
                                      : QRect(r.x(), r.y() + pos + slider, r.width(), length - pos - slider);
                default: return {};
                }
            }
        }
        return QProxyStyle::subControlRect(cc, opt, sc, w);
    }

    SubControl hitTestComplexControl(ComplexControl cc, const QStyleOptionComplex *opt,
                                     const QPoint &pt, const QWidget *w) const override
    {
        if (cc == CC_ScrollBar) {
            for (SubControl sc : {SC_ScrollBarSlider, SC_ScrollBarSubPage, SC_ScrollBarAddPage}) {
                if (subControlRect(cc, opt, sc, w).contains(pt)) return sc;
            }
            return SC_None;
        }
        return QProxyStyle::hitTestComplexControl(cc, opt, pt, w);
    }

    void drawComplexControl(ComplexControl cc, const QStyleOptionComplex *opt, QPainter *p,
                            const QWidget *w) const override
    {
        if (cc == CC_ScrollBar) {
            const QRect slider = subControlRect(cc, opt, SC_ScrollBarSlider, w).adjusted(2, 2, -2, -2);
            if (slider.isValid()) {
                const bool hot = (opt->state & State_MouseOver)
                    && (opt->activeSubControls & SC_ScrollBarSlider);
                p->save();
                p->setRenderHint(QPainter::Antialiasing);
                p->setPen(Qt::NoPen);
                p->setBrush(hot ? TextMuted : BorderHi);
                p->drawRoundedRect(QRectF(slider), 2, 2);
                p->restore();
            }
            return;
        }
        QProxyStyle::drawComplexControl(cc, opt, p, w);
    }

private:
    static Decorator *decorator()
    {
        static Decorator *instance = new Decorator(qApp);
        return instance;
    }

    static void drawButton(const QStyleOption *opt, QPainter *p, Role role, bool chrome)
    {
        const bool hover = opt->state & State_MouseOver;
        const bool down = opt->state & (State_Sunken | State_On);
        const bool enabled = opt->state & State_Enabled;
        QColor fill;
        QColor border;
        int radius = RadiusControl;
        switch (role) {
        case Ghost:
        case SourceTab:
            if (enabled && (hover || down)) fill = chrome ? ChromeHover : Hover;
            break;
        case SourceTabActive:
            break;
        case Primary:
            fill = down ? BrandDeep : (enabled && hover) ? BrandHi : Brand;
            break;
        case Accent:
            fill = (enabled && hover) ? QColor(0x34, 0x40, 0x5a) : VioletBg;
            radius = RadiusControl;
            break;
        default:
            fill = down ? Selected : (enabled && hover) ? Hover : Raised;
            break;
        }
        if (!fill.isValid() && !border.isValid()) {
            return;
        }
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(border.isValid() ? QPen(border, 1) : Qt::NoPen);
        p->setBrush(fill.isValid() ? QBrush(fill) : Qt::NoBrush);
        p->drawRoundedRect(QRectF(opt->rect).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
        p->restore();
    }
};

} // namespace

void apply(QApplication &app)
{
    app.setStyle(new Style); // the app takes ownership

    // The code face is bundled so literal values look the same everywhere.
    // Inter is the one interface/reading face; it is expected from the system.
    static const bool loaded = [] {
        for (const char *file : {"NotoMono-Regular", "JetBrainsMono-Regular", "JetBrainsMono-Italic",
                                 "JetBrainsMono-Bold"}) {
            QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/%1.ttf").arg(QLatin1String(file)));
        }
        return true;
    }();
    Q_UNUSED(loaded);
    QFont interfaceFont(InterfaceFamily);
    interfaceFont.setPointSizeF(InterfacePointSize);
    app.setFont(interfaceFont);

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
    p.setColor(QPalette::HighlightedText, Text); // near white on slate blue
    p.setColor(QPalette::Link, Link);
    p.setColor(QPalette::ToolTipBase, Raised);
    p.setColor(QPalette::ToolTipText, Text);
    p.setColor(QPalette::Mid, TextMuted);
    p.setColor(QPalette::Dark, Theme::Canvas);
    p.setColor(QPalette::Light, Hover);
    p.setColor(QPalette::Midlight, Border);
    p.setColor(QPalette::Shadow, QColor(0, 0, 0));
    for (auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText}) {
        p.setColor(QPalette::Disabled, role, TextMuted);
    }
    app.setPalette(p);
}

} // namespace Theme
