#include "searchpalette.h"

#include "theme.h"

#include <QApplication>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QTextLayout>
#include <QVBoxLayout>

namespace {

constexpr int kRoleSnippet = Qt::UserRole + 1;
constexpr int kRoleKind = Qt::UserRole + 2;

// Two lines per result: a heading, and the snippet with matched terms bold.
// Painted directly (no rich-text widgets per row) to keep typing cheap.
class HitDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override
    {
        return QSize(option.rect.width(), option.fontMetrics.height() * 2 + 18);
    }

    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const QRect r = option.rect.adjusted(4, 1, -4, -1);
        p->save();
        if (option.state & QStyle::State_Selected) {
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(Qt::NoPen);
            p->setBrush(Theme::Selected);
            p->drawRoundedRect(QRectF(r), Theme::RadiusControl, Theme::RadiusControl);
        }
        const QFontMetrics fm = option.fontMetrics;
        const int x = r.left() + 12;
        const int width = r.width() - 24;

        QFont headFont = option.font;
        headFont.setWeight(QFont::Medium);
        p->setFont(headFont);
        p->setPen(Theme::Text);
        const QString kind = index.data(kRoleKind).toString();
        const QString head = index.data(Qt::DisplayRole).toString();
        const int kindWidth = fm.horizontalAdvance(kind) + 10;
        p->drawText(QRect(x, r.top() + 6, width - kindWidth, fm.height()), Qt::AlignLeft | Qt::AlignVCenter,
                    QFontMetrics(headFont).elidedText(head, Qt::ElideRight, width - kindWidth));
        p->setFont(option.font);
        p->setPen(Theme::TextMuted);
        p->drawText(QRect(x, r.top() + 6, width, fm.height()), Qt::AlignRight | Qt::AlignVCenter, kind);

        // Snippet: strip the \x02/\x03 markers into bold ranges.
        const QString raw = index.data(kRoleSnippet).toString().simplified();
        QString text;
        QList<QTextLayout::FormatRange> ranges;
        int start = -1;
        for (const QChar c : raw) {
            if (c == QChar(2)) { start = int(text.size()); continue; }
            if (c == QChar(3) && start >= 0) {
                QTextCharFormat f;
                f.setFontWeight(QFont::DemiBold);
                f.setForeground(Theme::Text);
                ranges.append({start, int(text.size()) - start, f});
                start = -1;
                continue;
            }
            text += c;
        }
        const QString shown = fm.elidedText(text, Qt::ElideRight, width);
        QTextLayout layout(shown, option.font);
        layout.setFormats(ranges);
        layout.beginLayout();
        QTextLine line = layout.createLine();
        line.setLineWidth(width);
        layout.endLayout();
        p->setPen(Theme::TextDim);
        layout.draw(p, QPointF(x, r.top() + 8 + fm.height()));
        p->restore();
    }
};

} // namespace

SearchPalette::SearchPalette(SearchIndex *index, QWidget *parent)
    : QFrame(parent)
    , m_index(index)
    , m_input(new QLineEdit(this))
    , m_list(new QListWidget(this))
{
    setObjectName(QStringLiteral("Pane"));
    setAttribute(Qt::WA_StyledBackground, true);
    setAutoFillBackground(true);
    QPalette pal = palette();
    pal.setColor(QPalette::Window, Theme::Raised);
    setPalette(pal);
    setFrameShape(QFrame::NoFrame);

    m_input->setPlaceholderText(tr("Search notes and sources…"));
    m_list->setItemDelegate(new HitDelegate(m_list));
    m_list->setUniformItemSizes(true);
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QPalette listPal = m_list->palette();
    listPal.setColor(QPalette::Base, Theme::Raised); // same shade as the panel
    m_list->setPalette(listPal);
    m_list->viewport()->setPalette(listPal);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);
    layout->addWidget(m_input);
    layout->addWidget(m_list, 1);

    connect(m_input, &QLineEdit::textChanged, this, &SearchPalette::runQuery);
    connect(m_list, &QListWidget::itemActivated, this, [this] { activateCurrent(); });
    m_input->installEventFilter(this);
    parent->installEventFilter(this);
    hide();
}

void SearchPalette::paintEvent(QPaintEvent *event)
{
    QFrame::paintEvent(event);
    QPainter p(this);
    p.setPen(Theme::BorderHi);
    p.drawRect(rect().adjusted(0, 0, -1, -1));
}

void SearchPalette::setTitleResolver(std::function<QString(const QString &)> resolver)
{
    m_titleOf = std::move(resolver);
}

void SearchPalette::reposition()
{
    const QWidget *host = parentWidget();
    const int w = qMin(680, host->width() - 80);
    const int h = qMin(460, host->height() - 120);
    setGeometry((host->width() - w) / 2, 70, w, h);
}

void SearchPalette::open()
{
    reposition();
    show();
    raise();
    m_input->setFocus();
    m_input->selectAll();
    if (!m_input->text().isEmpty()) {
        runQuery(m_input->text()); // index may have changed since last time
    }
}

void SearchPalette::runQuery(const QString &text)
{
    // Off the GUI thread; only the latest keystroke's results are shown.
    m_pending = m_index->searchAsync(text, 40, this, [this](quint64 generation, const QVector<SearchIndex::Hit> &hits) {
        if (generation == m_pending) {
            m_pending = 0;
            showHits(hits);
        }
    });
}

void SearchPalette::showHits(const QVector<SearchIndex::Hit> &hits)
{
    m_hits = hits;
    m_list->setUpdatesEnabled(false);
    m_list->clear();
    for (const SearchIndex::Hit &hit : std::as_const(m_hits)) {
        auto *item = new QListWidgetItem(m_list);
        if (hit.kind == SearchIndex::Hit::Note) {
            item->setText(hit.title.isEmpty() ? tr("Untitled") : hit.title);
            item->setData(kRoleKind, tr("note"));
        } else {
            const QString note = m_titleOf ? m_titleOf(hit.noteId) : QString();
            item->setText(QStringLiteral("%1 · %2").arg(note, QFileInfo(hit.path).fileName()));
            const bool pdf = hit.path.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive);
            item->setData(kRoleKind, pdf ? tr("p. %1").arg(hit.page + 1)
                                         : tr("section %1").arg(hit.page + 1));
        }
        item->setData(kRoleSnippet, hit.snippet);
    }
    if (m_list->count() > 0) {
        m_list->setCurrentRow(0);
    }
    m_list->setUpdatesEnabled(true);
}

void SearchPalette::activateCurrent()
{
    const int row = m_list->currentRow();
    if (row < 0 || row >= m_hits.size()) {
        return;
    }
    const SearchIndex::Hit hit = m_hits.at(row);
    hide();
    emit activated(hit);
}

bool SearchPalette::eventFilter(QObject *obj, QEvent *event)
{
    if (obj == parentWidget() && event->type() == QEvent::Resize && isVisible()) {
        reposition();
    }
    if (obj == m_input && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        switch (key->key()) {
        case Qt::Key_Down:
            m_list->setCurrentRow(qMin(m_list->currentRow() + 1, m_list->count() - 1));
            return true;
        case Qt::Key_Up:
            m_list->setCurrentRow(qMax(m_list->currentRow() - 1, 0));
            return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            activateCurrent();
            return true;
        case Qt::Key_Escape:
            hide();
            return true;
        default:
            break;
        }
    }
    if (obj == m_input && event->type() == QEvent::FocusOut && isVisible()
        && !m_list->hasFocus() && QApplication::focusWidget() != m_list) {
        hide(); // click elsewhere closes it
    }
    return QFrame::eventFilter(obj, event);
}
