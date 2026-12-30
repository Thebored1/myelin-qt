#include "inwindow.h"

#include "theme.h"
#include "toolbar.h"
#include "windowchrome.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QEventLoop>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QShortcut>
#include <QVBoxLayout>

namespace {

constexpr int kMargin = 16; // least room around a card

// The card a panel sits on.
class Card : public QWidget
{
public:
    using QWidget::QWidget;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Theme::BorderHi);
        painter.setBrush(palette().window());
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                                Theme::RadiusPane, Theme::RadiusPane);
    }
};

// Covers the window under the top bar and holds one dialog.
class Layer : public QWidget
{
public:
    static QVector<Layer *> stack;

    Layer(QWidget *host, QDialog *dialog, InWindow::Style style)
        // SubWindow keeps Tab inside the layer.
        : QWidget(host, Qt::SubWindow)
        , m_host(host)
        , m_dialog(dialog)
        , m_style(style)
        , m_focusBefore(host->focusWidget())
        , m_topBar(host->findChild<QWidget *>(QStringLiteral("TopBar")))
    {
        setObjectName(QStringLiteral("InWindowLayer"));
        setFocusPolicy(Qt::StrongFocus);
        const QPointer<QWidget> wanted = dialog->focusWidget();
        const bool sized = dialog->testAttribute(Qt::WA_Resized);
        if (!sized) dialog->adjustSize();
        m_size = dialog->size();
        // The dialog places itself on screen otherwise.
        dialog->setAttribute(Qt::WA_Moved);

        if (style == InWindow::Style::Page) {
            setAutoFillBackground(true);
            dialog->setParent(this, Qt::Widget);
        } else {
            m_card = new Card(this);
            auto *column = new QVBoxLayout(m_card);
            column->setContentsMargins(1, 1, 1, 1);
            column->setSpacing(0);
            auto *header = new QHBoxLayout;
            header->setContentsMargins(9, 8, 8, 0);
            auto *title = new QLabel(dialog->windowTitle(), m_card);
            title->setObjectName(QStringLiteral("InWindowTitle"));
            title->setTextFormat(Qt::PlainText);
            // A long file name must not widen the card.
            title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            QFont bold = title->font();
            bold.setBold(true);
            title->setFont(bold);
            header->addWidget(title, 1);
            auto *close = ToolBar::button(QStringLiteral("close"), QObject::tr("Close (Esc)"), m_card);
            close->setObjectName(QStringLiteral("InWindowClose"));
            close->setFocusPolicy(Qt::NoFocus);
            close->setAutoDefault(false);
            connect(close, &QPushButton::clicked, dialog, &QWidget::close);
            header->addWidget(close);
            column->addLayout(header);
            m_headerHeight = header->sizeHint().height() + 2;
            dialog->setParent(m_card, Qt::Widget);
            column->addWidget(dialog, 1);
        }
        if (style == InWindow::Style::Page) {
            auto *back = new QShortcut(QKeySequence::Back, this);
            connect(back, &QShortcut::activated, dialog, &QDialog::reject);
        }

        holdShortcuts();
        stack.append(this);
        host->installEventFilter(this);
        if (m_topBar) {
            for (QAbstractButton *button : m_topBar->findChildren<QAbstractButton *>()) {
                if (!qobject_cast<WindowButton *>(button)) button->installEventFilter(this);
            }
        }
        connect(dialog, &QDialog::finished, this, &Layer::finish);
        connect(qApp, &QApplication::focusChanged, this, &Layer::keepFocus);

        place();
        show();
        raise();
        // Resizing at the window's edges still works.
        for (QWidget *grip : host->findChildren<QWidget *>(QStringLiteral("EdgeGrip"),
                                                          Qt::FindDirectChildrenOnly)) {
            grip->raise();
        }
        dialog->show();
        place(); // a message box takes its size when shown
        if (wanted) wanted->setFocus();
        else if (!focusInside()) focusFirst();
    }

    ~Layer() override { finish(); }

    QDialog *dialog() const { return m_dialog; }

    // Gives the window back; the layer itself goes later, because this runs
    // inside the dialog's own code.
    void finish()
    {
        if (m_finished) return;
        m_finished = true;
        stack.removeOne(this);
        disconnect(qApp, nullptr, this, nullptr);
        const bool hadFocus = focusInside();
        hide();
        for (const Held &held : std::as_const(m_held)) {
            if (held.action) held.action->setShortcuts(held.keys);
            if (held.shortcut) held.shortcut->setKeys(held.keys);
        }
        m_held.clear();
        if ((hadFocus || !m_host->focusWidget()) && m_focusBefore && m_focusBefore->isVisible()) {
            m_focusBefore->setFocus();
        }
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        if (m_style == InWindow::Style::Panel) QPainter(this).fillRect(rect(), QColor(0, 0, 0, 120));
    }

    // Nothing reaches the work underneath.
    void mousePressEvent(QMouseEvent *event) override { event->accept(); }
    void mouseReleaseEvent(QMouseEvent *event) override { event->accept(); }
    void mouseMoveEvent(QMouseEvent *event) override { event->accept(); }
    void mouseDoubleClickEvent(QMouseEvent *event) override { event->accept(); }
    void wheelEvent(QWheelEvent *event) override { event->accept(); }
    void contextMenuEvent(QContextMenuEvent *event) override { event->accept(); }
    void keyReleaseEvent(QKeyEvent *event) override { event->accept(); }
    void keyPressEvent(QKeyEvent *event) override
    {
        event->accept();
        if (event->key() == Qt::Key_Escape && m_dialog) m_dialog->close();
    }

    bool eventFilter(QObject *object, QEvent *event) override
    {
        if (m_finished) return false;
        if (object == m_host) {
            if (event->type() == QEvent::Resize) {
                place();
            } else if (event->type() == QEvent::Close) {
                dismissAll();
            }
            return false;
        }
        // A top bar button.
        if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick
            || event->type() == QEvent::KeyPress) {
            for (const Layer *layer : std::as_const(stack)) {
                if (layer->m_style == InWindow::Style::Panel) return true;
            }
            dismissAll();
        }
        return false;
    }

private:
    struct Held
    {
        QPointer<QAction> action;
        QPointer<QShortcut> shortcut;
        QList<QKeySequence> keys;
    };

    static void dismissAll()
    {
        while (!stack.isEmpty()) {
            Layer *top = stack.last();
            if (top->m_dialog) top->m_dialog->reject();
            top->finish();
        }
    }

    bool focusInside() const
    {
        const QWidget *focus = m_host->focusWidget();
        return focus && (focus == this || isAncestorOf(focus));
    }

    void focusFirst()
    {
        // The default button of a question, else the first field.
        for (QPushButton *button : m_dialog->findChildren<QPushButton *>()) {
            if (button->isDefault() && button->isEnabled() && qobject_cast<QMessageBox *>(m_dialog)) {
                button->setFocus();
                return;
            }
        }
        m_dialog->setFocus();
        if (m_style == InWindow::Style::Panel) focusNextPrevChild(true);
    }

    // Work in the background may ask for focus; it waits for the layer.
    void keepFocus(QWidget *, QWidget *now)
    {
        if (!now || m_finished || stack.isEmpty() || stack.last() != this) return;
        if (now->window() != m_host || now == this || isAncestorOf(now)) return;
        m_focusBefore = now;
        if (m_dialog) m_dialog->setFocus();
    }

    // The window's shortcuts belong to the work underneath: with the dialog in
    // the same window they would run, or clash with the dialog's own.
    void holdShortcuts()
    {
        const auto windowWide = [](Qt::ShortcutContext context) {
            return context == Qt::WindowShortcut || context == Qt::ApplicationShortcut;
        };
        for (QAction *action : m_host->findChildren<QAction *>()) {
            if (!windowWide(action->shortcutContext()) || action->shortcut().isEmpty() || inside(action)) continue;
            m_held.append({action, nullptr, action->shortcuts()});
            action->setShortcuts(QList<QKeySequence>());
        }
        for (QShortcut *shortcut : m_host->findChildren<QShortcut *>()) {
            if (!windowWide(shortcut->context()) || shortcut->key().isEmpty() || inside(shortcut)) continue;
            m_held.append({nullptr, shortcut, shortcut->keys()});
            shortcut->setKeys(QList<QKeySequence>());
        }
    }

    bool inside(const QObject *object) const
    {
        for (; object; object = object->parent()) {
            if (object == this) return true;
        }
        return false;
    }

    void place()
    {
        const int top = m_topBar && m_topBar->isVisibleTo(m_host)
            ? m_topBar->mapTo(m_host, QPoint(0, m_topBar->height())).y() : 0;
        setGeometry(0, top, m_host->width(), qMax(0, m_host->height() - top));
        if (!m_dialog) return;
        if (!m_card) {
            m_dialog->setGeometry(rect());
            return;
        }
        const QSize wanted = m_size.expandedTo(m_dialog->minimumSize()).boundedTo(m_dialog->maximumSize())
            + QSize(2, m_headerHeight);
        const QSize size = wanted.boundedTo(this->size() - QSize(2 * kMargin, 2 * kMargin));
        m_card->setGeometry(QRect(QPoint((width() - size.width()) / 2, (height() - size.height()) / 2), size));
    }

    QWidget *m_host;
    QPointer<QDialog> m_dialog;
    InWindow::Style m_style;
    QPointer<QWidget> m_focusBefore;
    QPointer<QWidget> m_topBar;
    QWidget *m_card = nullptr;
    QSize m_size;
    int m_headerHeight = 0;
    QVector<Held> m_held;
    bool m_finished = false;
};

QVector<Layer *> Layer::stack;

Layer *embed(QDialog *dialog, InWindow::Style style)
{
    QWidget *parent = dialog->parentWidget();
    if (!parent) return nullptr; // nowhere to put it
    // Drawn by us, not by the desktop.
    if (auto *box = qobject_cast<QMessageBox *>(dialog)) box->setOption(QMessageBox::Option::DontUseNativeDialog);
    return new Layer(parent->window(), dialog, style);
}

} // namespace

int InWindow::exec(QDialog &dialog, Style style)
{
    const QPointer<QWidget> parent = dialog.parentWidget();
    const Qt::WindowFlags flags = dialog.windowFlags();
    const QPointer<Layer> layer = embed(&dialog, style);
    if (!layer) return dialog.exec();
    const QPointer<QDialog> guard = &dialog;
    if (dialog.isVisibleTo(dialog.parentWidget())) {
        QEventLoop loop;
        QObject::connect(&dialog, &QDialog::finished, &loop, &QEventLoop::quit);
        loop.exec(QEventLoop::DialogExec);
    }
    if (!guard) return QDialog::Rejected;
    // The dialog is the caller's: hand it back before the layer goes.
    dialog.setParent(parent, flags);
    delete layer;
    return dialog.result();
}

void InWindow::open(QDialog *dialog, Style style)
{
    Layer *layer = embed(dialog, style);
    if (!layer) {
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->open();
        return;
    }
    // The dialog goes with its layer.
    dialog->setAttribute(Qt::WA_DeleteOnClose, false);
    QObject::connect(dialog, &QDialog::finished, layer, &QObject::deleteLater);
}

bool InWindow::isOpen()
{
    return !Layer::stack.isEmpty();
}

namespace {
QMessageBox::StandardButton ask(QMessageBox::Icon icon, QWidget *parent, const QString &title,
                                const QString &text, QMessageBox::StandardButtons buttons,
                                QMessageBox::StandardButton defaultButton)
{
    QMessageBox box(icon, title, text, buttons, parent);
    box.setDefaultButton(defaultButton);
    return QMessageBox::StandardButton(InWindow::exec(box));
}
} // namespace

void InWindow::information(QWidget *parent, const QString &title, const QString &text)
{
    ask(QMessageBox::Information, parent, title, text, QMessageBox::Ok, QMessageBox::Ok);
}

void InWindow::warning(QWidget *parent, const QString &title, const QString &text)
{
    ask(QMessageBox::Warning, parent, title, text, QMessageBox::Ok, QMessageBox::Ok);
}

QMessageBox::StandardButton InWindow::question(QWidget *parent, const QString &title, const QString &text,
                                               QMessageBox::StandardButtons buttons,
                                               QMessageBox::StandardButton defaultButton)
{
    return ask(QMessageBox::Question, parent, title, text, buttons, defaultButton);
}

QString InWindow::getText(QWidget *parent, const QString &title, const QString &label,
                          QLineEdit::EchoMode echo, const QString &text, bool *ok)
{
    QInputDialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.setLabelText(label);
    dialog.setTextEchoMode(echo);
    dialog.setTextValue(text);
    const bool accepted = exec(dialog) == QDialog::Accepted;
    if (ok) *ok = accepted;
    return accepted ? dialog.textValue() : QString();
}
