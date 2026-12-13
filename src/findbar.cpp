#include "findbar.h"

#include "theme.h"

#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>

FindBar::FindBar(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TranslucentBackground);
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(8, 6, 6, 6);
    layout->setSpacing(4);
    m_edit = new QLineEdit(this);
    m_edit->setPlaceholderText(tr("Find"));
    m_edit->setClearButtonEnabled(false);
    m_edit->setMinimumWidth(180);
    m_edit->installEventFilter(this);
    m_count = new QLabel(this);
    m_count->setMinimumWidth(m_count->fontMetrics().horizontalAdvance(QStringLiteral("888/888+")) + 6);
    m_count->setAlignment(Qt::AlignCenter);
    QPalette dim = m_count->palette();
    dim.setColor(QPalette::WindowText, Theme::TextDim);
    m_count->setPalette(dim);
    auto button = [this](const QString &text, const QString &tip) {
        auto *b = new QPushButton(text, this);
        b->setObjectName(QStringLiteral("Ghost"));
        b->setToolTip(tip);
        b->setFocusPolicy(Qt::NoFocus);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedWidth(28);
        return b;
    };
    QPushButton *up = button(QStringLiteral("↑"), tr("Previous match (Shift+Enter)"));
    QPushButton *down = button(QStringLiteral("↓"), tr("Next match (Enter)"));
    QPushButton *close = button(QStringLiteral("✕"), tr("Close (Esc)"));
    layout->addWidget(m_edit, 1);
    layout->addWidget(m_count);
    layout->addWidget(up);
    layout->addWidget(down);
    layout->addWidget(close);
    connect(m_edit, &QLineEdit::textChanged, this, &FindBar::queryChanged);
    connect(up, &QPushButton::clicked, this, &FindBar::previous);
    connect(down, &QPushButton::clicked, this, &FindBar::next);
    connect(close, &QPushButton::clicked, this, &FindBar::close);
    parent->installEventFilter(this); // follow the parent's size
    hide();
}

void FindBar::open(const QString &seed)
{
    if (!seed.isEmpty() && !seed.contains(QChar::ParagraphSeparator) && !seed.contains(QLatin1Char('\n'))) {
        m_edit->setText(seed);
    }
    place();
    show();
    raise();
    m_edit->setFocus(Qt::ShortcutFocusReason);
    m_edit->selectAll();
    if (!m_edit->text().isEmpty()) emit queryChanged(m_edit->text());
}

QString FindBar::query() const
{
    return m_edit->text();
}

void FindBar::setCount(int current, int total, bool searching)
{
    if (total < 0 || m_edit->text().isEmpty()) {
        m_count->clear();
    } else if (total == 0) {
        m_count->setText(searching ? QStringLiteral("…") : tr("No results"));
    } else {
        m_count->setText(QStringLiteral("%1/%2%3").arg(current + 1).arg(total)
                             .arg(searching ? QStringLiteral("+") : QString()));
    }
    QPalette pal = m_count->palette();
    pal.setColor(QPalette::WindowText, total == 0 && !searching && !m_edit->text().isEmpty()
                                           ? Theme::Danger : Theme::TextDim);
    m_count->setPalette(pal);
}

void FindBar::close()
{
    hide();
    emit closed();
}

void FindBar::place()
{
    QWidget *host = parentWidget();
    const int width = qMin(420, qMax(260, host->width() - 24));
    resize(width, sizeHint().height());
    move(host->width() - width - 12, 8);
}

bool FindBar::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == parent() && event->type() == QEvent::Resize && isVisible()) {
        place();
    } else if (watched == m_edit && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
            if (key->modifiers() & Qt::ShiftModifier) emit previous();
            else emit next();
            return true;
        }
        if (key->key() == Qt::Key_Escape) {
            close();
            return true;
        }
        if (key->key() == Qt::Key_Down) { emit next(); return true; }
        if (key->key() == Qt::Key_Up) { emit previous(); return true; }
    }
    return QWidget::eventFilter(watched, event);
}

void FindBar::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen); // the raised fill is enough against the pane
    p.setBrush(Theme::Raised);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                      Theme::RadiusCard, Theme::RadiusCard);
}
