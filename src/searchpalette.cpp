#include "searchpalette.h"

#include "paragraphsplit.h"
#include "ocr.h"
#include "theme.h"

#include <QApplication>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QHideEvent>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTextLayout>
#include <QTextOption>
#include <QTimer>
#include <QVBoxLayout>

namespace {

constexpr int kRoleSnippet = Qt::UserRole + 1;
constexpr int kRoleKind = Qt::UserRole + 2;
constexpr int kSemanticDebounceMs = 180;

// Two lines per result: a heading, and the snippet with matched terms bold.
// Painted directly (no rich-text widgets per row) to keep typing cheap.
class HitDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override
    {
        return QSize(option.rect.width(), option.fontMetrics.height() * 3 + 16);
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
                f.setForeground(Theme::Text);
                ranges.append({start, int(text.size()) - start, f});
                start = -1;
                continue;
            }
            text += c;
        }
        QTextLayout firstLine(text, option.font);
        QTextOption wrap;
        wrap.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        firstLine.setTextOption(wrap);
        firstLine.beginLayout();
        QTextLine line = firstLine.createLine();
        if (line.isValid()) {
            line.setLineWidth(width);
        }
        firstLine.endLayout();
        p->setPen(Theme::TextDim);
        const qreal textTop = r.top() + 8 + fm.height();
        if (line.isValid()) {
            firstLine.draw(p, QPointF(x, textTop));
            const int consumed = line.textStart() + line.textLength();
            const QString rest = text.mid(consumed).trimmed();
            if (!rest.isEmpty()) {
                // A separate elided line avoids depending on QTextLayout's
                // multi-line positioning for a two-line row.
                p->drawText(QRectF(x, textTop + fm.height(), width, fm.height()),
                            Qt::AlignLeft | Qt::AlignVCenter,
                            fm.elidedText(rest, Qt::ElideRight, width));
            }
        }
        p->restore();
    }
};

} // namespace

SearchPalette::SearchPalette(SearchIndex *index, ParagraphIndex *paragraphs, QWidget *parent)
    : QFrame(parent)
    , m_index(index)
    , m_paragraphs(paragraphs)
    , m_input(new QLineEdit(this))
    , m_list(new QListWidget(this))
    , m_status(new QLabel(this))
    , m_semanticTimer(new QTimer(this))
{
    setObjectName(QStringLiteral("Pane"));
    setAttribute(Qt::WA_StyledBackground, true);
    setAutoFillBackground(true);
    QPalette pal = palette();
    pal.setColor(QPalette::Window, Theme::Raised);
    setPalette(pal);
    setFrameShape(QFrame::NoFrame);

    m_input->setPlaceholderText(tr("Find a paragraph you vaguely remember…"));
    m_list->setItemDelegate(new HitDelegate(m_list));
    m_list->setUniformItemSizes(true);
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    QPalette listPal = m_list->palette();
    listPal.setColor(QPalette::Base, Theme::Raised); // same shade as the panel
    m_list->setPalette(listPal);
    m_list->viewport()->setPalette(listPal);

    m_status->setWordWrap(true);
    m_status->hide();
    QPalette statusPal = m_status->palette();
    statusPal.setColor(QPalette::WindowText, Theme::TextMuted);
    m_status->setPalette(statusPal);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);
    layout->addWidget(m_input);
    layout->addWidget(m_status);
    layout->addWidget(m_list, 1);

    m_semanticTimer->setSingleShot(true);
    m_semanticTimer->setInterval(kSemanticDebounceMs);
    connect(m_semanticTimer, &QTimer::timeout, this, [this] {
        runSemantic(m_input->text());
    });

    connect(m_input, &QLineEdit::textChanged, this, &SearchPalette::onTextChanged);
    connect(m_list, &QListWidget::itemActivated, this, [this] { activateCurrent(); });
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        if (m_semanticMode && row >= 0 && row < m_paragraphHits.size()) {
            emit paragraphHighlighted(m_paragraphHits.at(row));
        }
    });
    if (m_paragraphs) {
        connect(m_paragraphs, &ParagraphIndex::statusChanged, this,
                [this](ParagraphStatus status, const QString &message, int done, int total) {
                    if (status == ParagraphStatus::Starting || status == ParagraphStatus::Indexing) {
                        QString label = message;
                        if (total > 0) {
                            label += QStringLiteral("  %1/%2").arg(done).arg(total);
                        }
                        if (!m_semanticMode) setStatus(label);
                    } else if (status == ParagraphStatus::Error
                               || status == ParagraphStatus::Unavailable) {
                        if (!message.isEmpty()) {
                            setStatus(message);
                            if (m_semanticStarted && !m_semanticMode && m_ftsReady
                                && m_ftsQuery == m_input->text()) {
                                showHitList(m_ftsHits);
                            }
                        }
                    } else if (status == ParagraphStatus::Ready) {
                        if (m_semanticMode) {
                            setStatus(QString());
                        } else if (m_semanticStarted && m_semanticUnavailable
                                   && !m_semanticPending) {
                            m_semanticTimer->start(0);
                        }
                    }
                });
    }
    m_input->installEventFilter(this);
    m_list->installEventFilter(this);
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

void SearchPalette::hideEvent(QHideEvent *event)
{
    // Escape, click-away or activation: the transient preview should not
    // outlive the picker.
    emit dismissed();
    QFrame::hideEvent(event);
}

void SearchPalette::setTitleResolver(std::function<QString(const QString &)> resolver)
{
    m_titleOf = std::move(resolver);
}

void SearchPalette::setPlacementWidget(QWidget *widget)
{
    m_placementWidget = widget;
}

void SearchPalette::setNoteFilter(const QString &noteId)
{
    m_noteFilter = noteId;
}

void SearchPalette::positionRelativeToHost()
{
    QWidget *host = parentWidget();
    if (!host) {
        return;
    }
    if (m_placementWidget) {
        // Over the note pane: the reader keeps the document visible on the
        // left while arrowing through passages.
        const QPoint origin = m_placementWidget->mapTo(host, QPoint(0, 0));
        const int margin = 24;
        int w = qBound(300, m_placementWidget->width() - 2 * margin, 760);
        int x = origin.x() + (m_placementWidget->width() - w) / 2;
        int y = origin.y() + 18;
        int h = qMin(700, host->height() - y - 24);
        h = qMax(320, h);
        x = qBound(0, x, host->width() - w);
        setGeometry(x, y, w, h);
        return;
    }
    const int w = qMin(680, host->width() - 80);
    const int h = qMin(460, host->height() - 120);
    setGeometry((host->width() - w) / 2, 70, w, h);
}

void SearchPalette::open()
{
    m_citationMode = false;
    m_noteFilter.clear();
    positionRelativeToHost();
    show();
    raise();
    m_input->setFocus();
    m_input->selectAll();
    if (m_input->text().isEmpty()) {
        m_list->clear();
        m_hits.clear();
        m_paragraphHits.clear();
        setStatus(QString());
    } else {
        onTextChanged(m_input->text());
    }
}

void SearchPalette::openCitation(const QString &seed)
{
    m_citationMode = true;
    positionRelativeToHost();
    show();
    raise();
    m_input->setFocus();
    const bool changed = m_input->text() != seed;
    m_input->setText(seed); // triggers onTextChanged when different
    m_input->selectAll();
    if (!changed) {
        onTextChanged(seed);
    }
}


QString SearchPalette::currentQuery() const
{
    return m_input ? m_input->text() : QString();
}

void SearchPalette::runQuery(const QString &text)
{
    // Off the GUI thread; only the latest keystroke's results are shown.
    m_ftsQuery = text;
    m_ftsReady = false;
    m_pending = m_index->searchAsync(text, 40, this,
        [this](quint64 generation, const QVector<SearchIndex::Hit> &hits) {
            if (generation != m_pending) {
                return;
            }
            m_pending = 0;
            m_ftsReady = true;
            m_ftsHits = hits;
            // Paragraph search owns the list while it is working; fall back to
            // text search only when no paragraph index is configured or the
            // model/index is unavailable.
            if (!m_paragraphs || !m_semanticStarted || m_semanticUnavailable) {
                showHitList(hits);
            }
        });
}

void SearchPalette::onTextChanged(const QString &text)
{
    runQuery(text);

    if (!m_paragraphs) {
        return;
    }
    m_semanticStarted = !text.trimmed().isEmpty();
    m_semanticUnavailable = false;
    m_semanticMode = false;
    m_paragraphHits.clear();
    m_hits.clear();
    m_list->clear();
    if (text.trimmed().isEmpty()) {
        m_semanticTimer->stop();
        m_semanticPending = 0;
        setStatus(QString());
        return;
    }
    setStatus(tr("Finding paragraphs…"));
    m_semanticTimer->start();
}

void SearchPalette::runSemantic(const QString &text)
{
    if (!m_paragraphs || text.trimmed().isEmpty() || text != m_input->text()) {
        return;
    }
    m_semanticPending = m_paragraphs->searchAsync(
        text, 10, this,
        [this, text](quint64 generation, const QVector<ParagraphHit> &hits, const QString &error) {
            if (generation != m_semanticPending || text != m_input->text()) {
                return;
            }
            m_semanticPending = 0;
            if (!error.isEmpty()) {
                m_semanticUnavailable = true;
                m_semanticMode = false;
                setStatus(error);
                if (m_ftsReady && m_ftsQuery == text) {
                    showHitList(m_ftsHits);
                }
                return;
            }
            m_semanticUnavailable = false;
            m_semanticMode = true;
            showParagraphList(hits);
            setStatus(hits.isEmpty()
                          ? tr("No matching paragraphs in this note.")
                          : tr("Best %1 paragraph%2 — %3")
                                .arg(hits.size())
                                .arg(hits.size() == 1 ? QString() : QStringLiteral("s"))
                                .arg(m_citationMode ? tr("↑↓ previews, Enter cites")
                                                    : tr("Enter opens the source")));
        }, m_noteFilter);
}

void SearchPalette::setStatus(const QString &text)
{
    m_status->setText(text);
    m_status->setVisible(!text.isEmpty());
}

void SearchPalette::showHitList(const QVector<SearchIndex::Hit> &hits)
{
    const QSignalBlocker blocker(m_list);
    m_semanticMode = false;
    m_hits.clear();
    for (const SearchIndex::Hit &hit : hits) {
        if (!m_noteFilter.isEmpty() && hit.noteId != m_noteFilter) {
            continue;
        }
        if (m_citationMode && hit.kind != SearchIndex::Hit::Page) {
            continue;
        }
        m_hits.append(hit);
    }
    m_paragraphHits.clear();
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
            const bool image = Ocr::isImagePath(hit.path);
            item->setData(kRoleKind, (pdf || image) ? tr("p. %1").arg(hit.page + 1)
                                                    : tr("section %1").arg(hit.page + 1));
        }
        item->setData(kRoleSnippet, hit.snippet);
    }
    if (m_list->count() > 0 && !m_citationMode) {
        m_list->setCurrentRow(0);
    }
    if (m_citationMode) {
        m_list->setCurrentRow(-1);
    }
    m_list->setUpdatesEnabled(true);
}

void SearchPalette::showParagraphList(const QVector<ParagraphHit> &hits)
{
    const QSignalBlocker blocker(m_list);
    m_semanticMode = true;
    m_hits.clear();
    m_paragraphHits = hits;
    m_list->setUpdatesEnabled(false);
    m_list->clear();
    for (const ParagraphHit &hit : std::as_const(m_paragraphHits)) {
        auto *item = new QListWidgetItem(m_list);

        const QString note = m_titleOf ? m_titleOf(hit.noteId) : QString();
        const QString file = QFileInfo(hit.path).fileName();
        item->setText(note.isEmpty() ? file : QStringLiteral("%1 · %2").arg(note, file));
        item->setData(kRoleKind, tr("p. %1").arg(hit.page + 1));
        // The stored text stays byte-exact for offsets; only the display copy
        // drops pdfium's hyphenation marks and collapsed whitespace.
        item->setData(kRoleSnippet, ParagraphSplit::normalizeForEmbedding(hit.text));
    }
    if (m_list->count() > 0 && !m_citationMode) {
        m_list->setCurrentRow(0);
    }
    if (m_citationMode) {
        m_list->setCurrentRow(-1);
    }
    m_list->setUpdatesEnabled(true);
}

void SearchPalette::activateCurrent()
{
    const int row = m_list->currentRow();
    if (row < 0) {
        if (m_citationMode) {
            setStatus(tr("Choose a result with ↑/↓, then press Enter."));
        }
        return;
    }
    if (m_semanticMode) {
        if (row >= m_paragraphHits.size()) {
            return;
        }
        const ParagraphHit hit = m_paragraphHits.at(row);
        hide();
        emit paragraphActivated(hit);
        return;
    }
    if (row >= m_hits.size()) {
        return;
    }
    const SearchIndex::Hit hit = m_hits.at(row);
    hide();
    emit activated(hit);
}

bool SearchPalette::eventFilter(QObject *obj, QEvent *event)
{
    if (obj == parentWidget() && event->type() == QEvent::Resize && isVisible()) {
        positionRelativeToHost();
    }
    if ((obj == m_input || obj == m_list) && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        switch (key->key()) {
        case Qt::Key_Down:
            if (obj == m_input) {
                m_list->setCurrentRow(qMin(m_list->currentRow() + 1, m_list->count() - 1));
                return true;
            }
            break;
        case Qt::Key_Up:
            if (obj == m_input) {
                m_list->setCurrentRow(qMax(m_list->currentRow() - 1, 0));
                return true;
            }
            break;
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