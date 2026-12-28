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
#include <QSettings>
#include <QStyleHints>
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

QColor Canvas(0x12, 0x12, 0x12);
QColor Surface(0x1a, 0x1a, 0x1a);
QColor Raised(0x14, 0x14, 0x14);
QColor Hover(0x1f, 0x1f, 0x1f);
QColor Selected(0x24, 0x24, 0x24);
QColor Border(0x21, 0x21, 0x21);
QColor BorderHi(0x33, 0x33, 0x33);
QColor ChromeBg(0x12, 0x12, 0x12);
QColor SidebarBg(0x12, 0x12, 0x12);
QColor SourceBg(0x1a, 0x1a, 0x1a);
QColor EditorBg(0x1a, 0x1a, 0x1a);
QColor Text(0xf5, 0xf5, 0xf5);
QColor TextDim(0xa3, 0xa3, 0xa3);
QColor TextMuted(0x73, 0x73, 0x73);
QColor Sand(0xad, 0xad, 0xa3);
QColor Ink(0x12, 0x12, 0x12);
QColor ChromeText(0xf5, 0xf5, 0xf5);
QColor ChromeTextDim(0xa3, 0xa3, 0xa3);
QColor ChromeHover(0x1f, 0x1f, 0x1f);
QColor Brand(0x51, 0x64, 0x8a);
QColor BrandHi(0x5e, 0x73, 0x9c);
QColor BrandDeep(0x46, 0x57, 0x7a);
QColor OnBrand(0xf6, 0xf6, 0xf6);
QColor OnBrandDim(0xb4, 0xc2, 0xdd);
QColor Violet(0x51, 0x64, 0x8a);
QColor VioletBg(0x2a, 0x32, 0x44);
QColor VioletHi(0x34, 0x40, 0x5a);
QColor AccentInk(0xb4, 0xc2, 0xdc);
QColor Success(0x7f, 0xb6, 0x8e);
QColor Warning(0xd9, 0xb5, 0x62);
QColor Mark(0xd9, 0xb5, 0x62);
QColor Danger(0xe0, 0x73, 0x6a);
QColor Code(0xc9, 0xc7, 0xba);
QColor Link(0x93, 0xa9, 0xd2);
QColor HeaderShade(0, 0, 0, 40);

namespace {

struct Token { QColor *color; QRgb dark; QRgb light; };
const Token kTokens[] = {
    {&Canvas, 0x121212, 0xececef},
    {&Surface, 0x1a1a1a, 0xfcfcfd},
    {&Raised, 0x141414, 0xf2f2f5},
    {&Hover, 0x1f1f1f, 0xe2e3e8},
    {&Selected, 0x242424, 0xd6d9e2},
    {&Border, 0x212121, 0xdfe0e5},
    {&BorderHi, 0x333333, 0xc2c4cd},
    {&ChromeBg, 0x121212, 0xececef},
    {&SidebarBg, 0x121212, 0xececef},
    {&SourceBg, 0x1a1a1a, 0xfcfcfd},
    {&EditorBg, 0x1a1a1a, 0xfcfcfd},
    {&Text, 0xf5f5f5, 0x1b1c1f},
    {&TextDim, 0xa3a3a3, 0x53555d},
    {&TextMuted, 0x737373, 0x6f727b},
    {&Sand, 0xadada3, 0x6b6a62},
    {&Ink, 0x121212, 0xfefefe},
    {&ChromeText, 0xf5f5f5, 0x1b1c1f},
    {&ChromeTextDim, 0xa3a3a3, 0x53555d},
    {&ChromeHover, 0x1f1f1f, 0xe2e3e8},
    {&Brand, 0x51648a, 0x4b6296},
    {&BrandHi, 0x5e739c, 0x5a72a8},
    {&BrandDeep, 0x46577a, 0x3e5384},
    {&OnBrand, 0xf6f6f6, 0xffffff},
    {&OnBrandDim, 0xb4c2dd, 0xd5def0},
    {&Violet, 0x51648a, 0x4b6296},
    {&VioletBg, 0x2a3244, 0xdde4f2},
    {&VioletHi, 0x34405a, 0xcdd8ec},
    {&AccentInk, 0xb4c2dc, 0x34497a},
    {&Success, 0x7fb68e, 0x2f7d4a},
    {&Warning, 0xd9b562, 0x8f640a},
    {&Mark, 0xd9b562, 0xf0b83c},
    {&Danger, 0xe0736a, 0xc0392f},
    {&Code, 0xc9c7ba, 0x5a5747},
    {&Link, 0x93a9d2, 0x3559a8},
};

Scheme g_scheme = Scheme::Dark;

void loadTokens(Scheme scheme)
{
    g_scheme = scheme;
    for (const Token &token : kTokens) {
        *token.color = QColor::fromRgb(scheme == Scheme::Dark ? token.dark : token.light);
    }
    HeaderShade = QColor(0, 0, 0, scheme == Scheme::Dark ? 40 : 9);
}

// The colour that has the role `color` had in the other scheme; any colour
// that is not a token stays. Tokens equal in one scheme must be equal in the
// other, or a change there and back would not end where it began; Ink and Mark
// share a dark value with others and are never put in a palette.
QColor translated(const QColor &color, Scheme from)
{
    const QRgb rgb = color.rgb() & 0xffffff;
    for (const Token &token : kTokens) {
        if ((from == Scheme::Dark ? token.dark : token.light) != rgb) continue;
        QColor out = QColor::fromRgb(from == Scheme::Dark ? token.light : token.dark);
        out.setAlpha(color.alpha());
        return out;
    }
    return color;
}

} // namespace

QColor chip(int alpha)
{
    QColor color = g_scheme == Scheme::Dark ? QColor(20, 20, 20) : QColor(255, 255, 255);
    color.setAlpha(alpha);
    return color;
}

QColor shown(const QColor &stored)
{
    if (g_scheme == Scheme::Dark) return stored;
    for (const auto &[canonical, token] : {std::pair(DefaultStroke, AccentInk), std::pair(DefaultFill, VioletBg)}) {
        if (stored.rgb() != canonical.rgb()) continue;
        QColor color = token;
        color.setAlpha(stored.alpha());
        return color;
    }
    return stored;
}

Scheme scheme()
{
    return g_scheme;
}

ExportColors::ExportColors() : m_before(g_scheme)
{
    if (m_before != Scheme::Dark) loadTokens(Scheme::Dark);
}

ExportColors::~ExportColors()
{
    if (m_before != Scheme::Dark) loadTokens(m_before);
}

Notifier *Notifier::instance()
{
    static Notifier *notifier = new Notifier; // lives as long as the process
    return notifier;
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
    void translate(Scheme from)
    {
        m_outside = translated(m_outside, from);
        update();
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
    return {NoteFamily, InterfaceFamily};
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
    TabChip, TabChipIdle, Section, Card, StatusText, Pill, AppMark, AppName // labels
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
        {QStringLiteral("StatusText"), StatusText},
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
            p.fillRect(w->rect(), HeaderShade);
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
            if (role == Primary) text = OnBrand;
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
            case TabChip: label->setContentsMargins(4, 3, 4, 3); break;
            case TabChipIdle: text = TextMuted;
                              label->setContentsMargins(6, 3, 6, 3); break;
            case Section: text = TextMuted; font.setPixelSize(11);
                          font.setLetterSpacing(QFont::AbsoluteSpacing, 0.6); break; // small caps label
            case Card: text = TextDim; label->setContentsMargins(6, 4, 6, 4); break;
            case StatusText: text = TextDim; font.setPixelSize(11); break;
            case Pill: text = AccentInk; font.setPixelSize(10);
                       label->setContentsMargins(5, 1, 5, 1);
                       label->installEventFilter(decorator()); break;
            case AppMark: text = Brand; break;
            case AppName: break;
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
            fill = (enabled && hover) ? VioletHi : VioletBg;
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

namespace {

QPalette appPalette()
{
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
    p.setColor(QPalette::HighlightedText, OnBrand);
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
    return p;
}

Scheme wantedScheme()
{
    const QString wanted = preference();
    if (wanted == QLatin1String("light")) return Scheme::Light;
    if (wanted == QLatin1String("system")) {
        return QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Light ? Scheme::Light
                                                                                     : Scheme::Dark;
    }
    return Scheme::Dark;
}

} // namespace

QString preference()
{
    return QSettings().value(QStringLiteral("ui/theme"), QStringLiteral("dark")).toString();
}

void setPreference(const QString &value)
{
    QSettings().setValue(QStringLiteral("ui/theme"), value);
    setScheme(wantedScheme());
}

void setScheme(Scheme scheme)
{
    if (scheme == g_scheme) return;
    const Scheme before = g_scheme;
    loadTokens(scheme);
    QApplication::setPalette(appPalette());
    // Widgets with colours of their own (pane tones, dim labels, buttons):
    // each token becomes the same token of the new scheme.
    const QWidgetList widgets = QApplication::allWidgets();
    for (QWidget *w : widgets) {
        if (auto *cap = dynamic_cast<CornerCap *>(w)) cap->translate(before);
        if (w->testAttribute(Qt::WA_SetPalette)) {
            QPalette palette = w->palette();
            bool changed = false;
            for (int g = 0; g < QPalette::NColorGroups; ++g) {
                for (int c = 0; c < QPalette::NColorRoles; ++c) {
                    const auto group = QPalette::ColorGroup(g);
                    const auto role = QPalette::ColorRole(c);
                    if (!palette.isBrushSet(group, role)) continue;
                    const QColor old = palette.color(group, role);
                    const QColor now = translated(old, before);
                    if (now == old) continue;
                    palette.setColor(group, role, now);
                    changed = true;
                }
            }
            if (changed) w->setPalette(palette);
        }
        w->update();
    }
    emit Notifier::instance()->changed();
}

void apply(QApplication &app)
{
    app.setStyle(new Style); // the app takes ownership

    // Note text and code are bundled so they look the same everywhere. Inter,
    // the interface face, is expected from the system.
    static const bool loaded = [] {
        for (const char *file : {"NotoMono-Regular", "NotoMono-Bold", "JetBrainsMono-Regular", "JetBrainsMono-Italic",
                                 "JetBrainsMono-Bold"}) {
            QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/%1.ttf").arg(QLatin1String(file)));
        }
        return true;
    }();
    Q_UNUSED(loaded);
    QFont interfaceFont(InterfaceFamily);
    interfaceFont.setPointSizeF(InterfacePointSize);
    app.setFont(interfaceFont);

    loadTokens(wantedScheme());
    app.setPalette(appPalette());
    // "Match system" follows the desktop while the app runs.
    QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, Notifier::instance(), [] {
        setScheme(wantedScheme());
    });
}

} // namespace Theme
