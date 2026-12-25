#include "homewidgets.h"

#include "theme.h"

#include <QFileInfo>
#include <QFontMetrics>
#include <QImageReader>
#include <QKeyEvent>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QScrollBar>
#include <QThreadPool>
#include <QStyledItemDelegate>
#include <QTextLayout>
#include <QTextOption>

#include <algorithm>

namespace {
QFont sized(const QWidget *w, int px)
{
    QFont f = w->font();
    f.setPixelSize(px);
    return f;
}

QFont mono(const QWidget *w, int px)
{
    QFont f = w->font();
    f.setPixelSize(px);
    f.setFamilies({Theme::InterfaceMonoFamily});
    return f;
}
} // namespace

// ---------------------------------------------------------------- NavItem

NavItem::NavItem(const QString &glyph, const QString &text, const QString &hint, QWidget *parent)
    : QWidget(parent)
    , m_glyph(glyph)
    , m_text(text)
    , m_hint(hint)
{
    setFixedHeight(34);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
}

void NavItem::setSelected(bool selected)
{
    if (selected == m_selected) return;
    m_selected = selected;
    update();
}

void NavItem::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (m_selected || underMouse()) {
        p.setPen(Qt::NoPen);
        p.setBrush(m_selected ? Theme::Surface : Theme::Hover);
        p.drawRoundedRect(QRectF(rect()), Theme::RadiusCard, Theme::RadiusCard);
    }
    const bool strong = m_selected || underMouse();
    p.setPen(strong ? Theme::Text : Theme::TextDim);
    p.setFont(sized(this, 14));
    p.drawText(QRect(10, 0, 20, height()), Qt::AlignCenter, m_glyph);
    p.setFont(sized(this, 13));
    p.drawText(QRect(38, 0, width() - 46, height()), Qt::AlignLeft | Qt::AlignVCenter, m_text);
    if (!m_hint.isEmpty()) {
        p.setPen(Theme::TextMuted);
        p.setFont(mono(this, 11));
        p.drawText(QRect(0, 0, width() - 10, height()), Qt::AlignRight | Qt::AlignVCenter, m_hint);
    }
}

void NavItem::enterEvent(QEnterEvent *) { update(); }
void NavItem::leaveEvent(QEvent *) { update(); }

void NavItem::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && rect().contains(event->position().toPoint()) && clicked) {
        clicked();
    }
}

// ---------------------------------------------------------------- ChoiceCard

ChoiceCard::ChoiceCard(const QString &glyph, const QString &title, const QString &description,
                       bool primary, QWidget *parent)
    : QPushButton(parent)
    , m_glyph(glyph)
    , m_title(title)
    , m_description(description)
    , m_primary(primary)
{
    setText(title); // accessible name and keyboard mnemonic source
    setAccessibleName(title);
    setAccessibleDescription(description);
    setToolTip(description);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

QSize ChoiceCard::sizeHint() const
{
    return {560, 86};
}

QSize ChoiceCard::minimumSizeHint() const
{
    return {320, 86};
}

void ChoiceCard::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    QColor fill = m_primary ? Theme::Brand : Theme::Raised;
    if (isDown()) {
        fill = m_primary ? Theme::BrandDeep : Theme::Selected;
    } else if (underMouse() || hasFocus()) {
        fill = m_primary ? Theme::BrandHi : Theme::Hover;
    }

    const QRectF body = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(Qt::NoPen);
    p.setBrush(fill);
    p.drawRoundedRect(body, Theme::RadiusCard, Theme::RadiusCard);

    constexpr int tileSize = 38;
    const QRectF tile(16, (height() - tileSize) / 2.0, tileSize, tileSize);
    p.setPen(Qt::NoPen);
    p.setBrush(m_primary ? Theme::BrandDeep : Theme::Surface);
    p.drawRoundedRect(tile, Theme::RadiusControl, Theme::RadiusControl);

    QFont glyphFont = font();
    glyphFont.setPixelSize(18);
    p.setFont(glyphFont);
    p.setPen(m_primary ? Theme::Text : Theme::TextDim);
    p.drawText(tile, Qt::AlignCenter, m_glyph);

    const int textX = int(tile.right()) + 14;
    const int arrowWidth = 22;
    const int textWidth = qMax(40, width() - textX - arrowWidth - 14);

    QFont titleFont = font();
    titleFont.setPixelSize(14);
    p.setFont(titleFont);
    p.setPen(Theme::Text);
    p.drawText(QRect(textX, 15, textWidth, 20), Qt::AlignLeft | Qt::AlignVCenter, m_title);

    QFont descriptionFont = font();
    descriptionFont.setPixelSize(12);
    p.setFont(descriptionFont);
    p.setPen(m_primary ? Theme::AccentInk : Theme::TextMuted);
    p.drawText(QRect(textX, 37, textWidth, height() - 44),
               Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop, m_description);

    QFont arrowFont = font();
    arrowFont.setPixelSize(16);
    p.setFont(arrowFont);
    p.setPen(m_primary ? Theme::Text : Theme::TextMuted);
    p.drawText(QRect(width() - arrowWidth - 10, 0, arrowWidth, height()),
               Qt::AlignCenter, QStringLiteral("→"));
}

void ChoiceCard::enterEvent(QEnterEvent *) { update(); }
void ChoiceCard::leaveEvent(QEvent *) { update(); }

void ChoiceCard::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        click();
        event->accept();
        return;
    }
    QPushButton::keyPressEvent(event);
}

// ---------------------------------------------------------------- SegmentedTabs

SegmentedTabs::SegmentedTabs(const QStringList &labels, QWidget *parent)
    : QWidget(parent)
    , m_labels(labels)
{
    setFixedHeight(32);
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QSize SegmentedTabs::sizeHint() const
{
    const QFontMetrics fm(sized(this, 13));
    int width = 4;
    for (const QString &label : m_labels) width += fm.horizontalAdvance(label) + 28;
    return {width, 32};
}

QRectF SegmentedTabs::segment(int index) const
{
    const QFontMetrics fm(sized(this, 13));
    qreal x = 3;
    for (int i = 0; i < m_labels.size(); ++i) {
        const qreal w = fm.horizontalAdvance(m_labels.at(i)) + 28;
        if (i == index) return QRectF(x, 3, w - 2, height() - 6);
        x += w;
    }
    return {};
}

int SegmentedTabs::segmentAt(const QPointF &point) const
{
    for (int i = 0; i < m_labels.size(); ++i) {
        if (segment(i).contains(point)) return i;
    }
    return -1;
}

void SegmentedTabs::setCurrent(int index)
{
    if (index == m_current || index < 0 || index >= m_labels.size()) return;
    m_current = index;
    update();
    if (changed) changed(index);
}

void SegmentedTabs::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::Raised);
    p.drawRoundedRect(QRectF(rect()), Theme::RadiusControl, Theme::RadiusControl);
    p.setFont(sized(this, 13));
    for (int i = 0; i < m_labels.size(); ++i) {
        const QRectF r = segment(i);
        if (i == m_current || i == m_hover) {
            p.setPen(Qt::NoPen);
            p.setBrush(i == m_current ? Theme::Selected : Theme::Hover);
            p.drawRoundedRect(r, Theme::RadiusControl, Theme::RadiusControl);
        }
        p.setPen(i == m_current ? Theme::Text : Theme::TextDim);
        p.drawText(r, Qt::AlignCenter, m_labels.at(i));
    }
}

void SegmentedTabs::mouseMoveEvent(QMouseEvent *event)
{
    const int hover = segmentAt(event->position());
    if (hover != m_hover) {
        m_hover = hover;
        update();
    }
}

void SegmentedTabs::leaveEvent(QEvent *)
{
    m_hover = -1;
    update();
}

void SegmentedTabs::mousePressEvent(QMouseEvent *event)
{
    const int index = segmentAt(event->position());
    if (index >= 0) setCurrent(index);
}

// ---------------------------------------------------------------- NotesTable

NotesTable::NotesTable(QWidget *parent)
    : QAbstractScrollArea(parent)
{
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    viewport()->setMouseTracking(true);
    viewport()->setAutoFillBackground(false);
    viewport()->setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    verticalScrollBar()->setSingleStep(kRow / 2);
}

NotesTable::GridMetrics NotesTable::gridMetrics(int w) const
{
    GridMetrics g;
    const int avail = qMax(180, w - 2 * g.pad);
    int cols = qMax(1, (avail + g.gap) / (220 + g.gap));
    if (w >= 480) cols = qMax(2, cols);
    g.cols = cols;
    g.cardW = qMax(140, (avail - (cols - 1) * g.gap) / cols);
    g.thumbH = qBound(132, qRound(g.cardW * 0.78), 224);
    g.footerH = 50;
    g.cardH = g.thumbH + g.footerH;
    return g;
}

void NotesTable::setViewMode(ViewMode mode)
{
    if (m_viewMode == mode) return;
    m_viewMode = mode;
    m_hover = -1;
    m_headerHover = -1;
    updateScroll();
    viewport()->update();
}

void NotesTable::ensureFocusVisible()
{
    if (m_focus < 0 || m_focus >= m_rows.size()) return;
    const int bar = verticalScrollBar()->value();
    if (m_viewMode == ViewMode::Grid) {
        const GridMetrics g = gridMetrics(viewport()->width());
        const int rowIdx = m_focus / g.cols;
        const int top = g.topPad + rowIdx * (g.cardH + g.gap);
        const int bottom = top + g.cardH;
        if (top < bar) verticalScrollBar()->setValue(top);
        else if (bottom > bar + viewport()->height())
            verticalScrollBar()->setValue(bottom - viewport()->height() + g.bottomPad);
        return;
    }
    const int top = m_rowTops.value(m_focus);
    const int height = m_rowTops.value(m_focus + 1) - top;
    if (top < bar) verticalScrollBar()->setValue(top);
    else if (top + height > bar + viewport()->height() - kHeader)
        verticalScrollBar()->setValue(top + height - viewport()->height() + kHeader);
}

NotesTable::Columns NotesTable::columns(int w) const
{
    Columns c;
    const int pad = 16;
    c.showModified = w >= 640;
    c.showPreview = w >= 460;
    c.modifiedW = c.showModified ? 150 : 0;
    c.sourcesW = m_showCountColumn ? 64 : 0;
    c.kindW = 62;
    c.xKind = pad + 10;
    c.xModified = w - pad - c.modifiedW;
    c.xSources = c.xModified - c.sourcesW;
    c.xNote = c.xKind + c.kindW + 8;
    c.noteW = c.showPreview
        ? qBound(140, (c.xSources - c.xNote) * 2 / 5, 360)
        : c.xSources - c.xNote;
    c.xPreview = c.xNote + c.noteW;
    c.previewW = c.showPreview ? qMax(0, c.xSources - c.xPreview - 16) : 0;
    return c;
}

void NotesTable::applySort()
{
    std::sort(m_rows.begin(), m_rows.end(), [this](const Row &a, const Row &b) {
        int cmp = 0;
        switch (m_sortColumn) {
        case KindColumn: {
            const auto rank = [](const Row &row) {
                return row.canvas ? 2 : (row.document ? 1 : 0);
            };
            cmp = rank(a) - rank(b);
            break;
        }
        case ItemColumn:
            cmp = QString::compare(a.title, b.title, Qt::CaseInsensitive);
            break;
        case PreviewColumn:
            cmp = QString::compare(a.preview, b.preview, Qt::CaseInsensitive);
            break;
        case SourcesColumn:
            cmp = a.sources - b.sources;
            break;
        case ModifiedColumn:
            cmp = a.modified == b.modified ? 0 : (a.modified < b.modified ? -1 : 1);
            break;
        }
        if (cmp == 0) cmp = QString::compare(a.title, b.title, Qt::CaseInsensitive);
        if (cmp == 0) cmp = QString::compare(a.id, b.id, Qt::CaseInsensitive);
        return m_sortAscending ? cmp < 0 : cmp > 0;
    });
    recalcRowTops();
}

void NotesTable::recalcRowTops()
{
    m_rowTops.resize(m_rows.size() + 1);
    m_rowTops[0] = 0;
    for (int i = 0; i < m_rows.size(); ++i) {
        m_rowTops[i + 1] = m_rowTops[i]
            + (m_rows.at(i).thumbnail.isEmpty() ? kRow : kMediaRow);
    }
}

void NotesTable::requestThumbnail(const QString &path)
{
    if (path.isEmpty() || m_thumbPending.contains(path)) return;
    if (m_thumbnails.contains(path)) return;
    m_thumbPending.insert(path);
    QPointer<NotesTable> self(this);
    QThreadPool::globalInstance()->start([self, path] {
        QImage image;
        QImageReader reader(path);
        reader.setAutoTransform(true);
        const QSize original = reader.size();
        if (original.isValid() && original.width() > 0 && original.height() > 0) {
            // Decode at grid-card resolution so both table thumbnails and
            // are.na-style image cards stay crisp without decoding full files.
            const QSize scaled = original.scaled(QSize(560, 440), Qt::KeepAspectRatio);
            reader.setScaledSize(scaled.expandedTo(QSize(1, 1)));
            image = reader.read();
        }
        if (!self) return;
        QMetaObject::invokeMethod(self.data(), [self, path, image] {
            if (!self) return;
            self->m_thumbPending.remove(path);
            self->m_thumbnails.insert(path, image);
            if (self->m_thumbnails.size() > 256) {
                for (auto it = self->m_thumbnails.begin(); it != self->m_thumbnails.end();) {
                    if (it.key() != path) it = self->m_thumbnails.erase(it);
                    else ++it;
                    if (self->m_thumbnails.size() <= 192) break;
                }
            }
            self->viewport()->update();
        }, Qt::QueuedConnection);
    });
}

void NotesTable::sortBy(SortColumn column)
{
    const QString focusId = m_focus >= 0 && m_focus < m_rows.size()
        ? m_rows.at(m_focus).id : m_currentId;
    if (column == m_sortColumn) {
        m_sortAscending = !m_sortAscending;
    } else {
        m_sortColumn = column;
        m_sortAscending = column == KindColumn || column == ItemColumn
            || column == PreviewColumn;
    }
    applySort();
    m_focus = -1;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).id == focusId) {
            m_focus = i;
            break;
        }
    }
    viewport()->update();
}

void NotesTable::setRows(const QVector<Row> &rows)
{
    m_rows = rows;
    applySort();
    m_hover = -1;
    m_headerHover = -1;
    m_focus = -1;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).id == m_currentId) m_focus = i;
    }
    updateScroll();
    viewport()->update();
}

void NotesTable::setCurrentId(const QString &id)
{
    if (id == m_currentId) return;
    m_currentId = id;
    m_focus = -1;
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).id == id) m_focus = i;
    }
    viewport()->update();
}

void NotesTable::setEmptyText(const QString &text)
{
    if (text == m_emptyText) return;
    m_emptyText = text;
    viewport()->update();
}

void NotesTable::setCountColumn(const QString &header, bool visible)
{
    if (m_countHeader == header && m_showCountColumn == visible) return;
    m_countHeader = header;
    m_showCountColumn = visible;
    if (!visible && m_sortColumn == SourcesColumn) {
        m_sortColumn = ModifiedColumn;
        m_sortAscending = false;
        applySort();
        updateScroll();
    }
    viewport()->update();
}

void NotesTable::updateScroll()
{
    if (m_viewMode == ViewMode::Grid) {
        const GridMetrics g = gridMetrics(viewport()->width());
        const int totalRows = (int(m_rows.size()) + g.cols - 1) / g.cols;
        const int content = totalRows == 0
            ? 0
            : g.topPad + totalRows * g.cardH + (totalRows - 1) * g.gap + g.bottomPad;
        verticalScrollBar()->setRange(0, qMax(0, content - viewport()->height()));
        verticalScrollBar()->setPageStep(viewport()->height());
        return;
    }
    const int rowsHeight = m_rowTops.isEmpty() ? 0 : m_rowTops.last();
    const int content = kHeader + rowsHeight + 8;
    verticalScrollBar()->setRange(0, qMax(0, content - viewport()->height()));
    verticalScrollBar()->setPageStep(viewport()->height());
}

void NotesTable::resizeEvent(QResizeEvent *event)
{
    QAbstractScrollArea::resizeEvent(event);
    updateScroll();
}

int NotesTable::rowAt(const QPoint &point) const
{
    if (m_viewMode == ViewMode::Grid) {
        if (m_rows.isEmpty()) return -1;
        const GridMetrics g = gridMetrics(viewport()->width());
        const int x = point.x() - g.pad;
        const int y = point.y() + verticalScrollBar()->value() - g.topPad;
        if (x < 0 || y < 0) return -1;
        const int stepX = g.cardW + g.gap;
        const int stepY = g.cardH + g.gap;
        const int col = x / stepX;
        const int rowIdx = y / stepY;
        if (col < 0 || col >= g.cols) return -1;
        if ((x % stepX) >= g.cardW || (y % stepY) >= g.cardH) return -1;
        const int index = rowIdx * g.cols + col;
        return index >= 0 && index < m_rows.size() ? index : -1;
    }
    const int y = point.y() + verticalScrollBar()->value() - kHeader;
    if (point.y() < kHeader || y < 0 || m_rowTops.isEmpty()) return -1;
    auto it = std::upper_bound(m_rowTops.cbegin(), m_rowTops.cend(), y);
    const int row = int(it - m_rowTops.cbegin()) - 1;
    if (row < 0 || row >= m_rows.size()) return -1;
    return row;
}

int NotesTable::headerAt(const QPoint &point) const
{
    if (m_viewMode == ViewMode::Grid) return -1;
    if (point.y() < 0 || point.y() >= kHeader) return -1;
    const Columns c = columns(viewport()->width());
    const int x = point.x();
    if (x >= c.xKind && x < c.xKind + c.kindW) return KindColumn;
    if (x >= c.xNote && x < c.xNote + c.noteW) return ItemColumn;
    if (c.showPreview && x >= c.xPreview && x < c.xPreview + c.previewW) return PreviewColumn;
    if (m_showCountColumn && x >= c.xSources && x < c.xSources + c.sourcesW) return SourcesColumn;
    if (c.showModified && x >= c.xModified && x < c.xModified + c.modifiedW) return ModifiedColumn;
    return -1;
}

void NotesTable::paintEvent(QPaintEvent *)
{
    QPainter p(viewport());
    p.setRenderHint(QPainter::Antialiasing);
    const int w = viewport()->width();
    const int scroll = verticalScrollBar()->value();
    const QFont regular = sized(this, 13);
    const QFont small = sized(this, 12);
    const QFont monoSmall = mono(this, 12);
    const QFontMetrics fmRegular(regular);
    const QFontMetrics fmSmall(small);

    if (m_viewMode == ViewMode::Grid) {
        if (m_rows.isEmpty()) {
            p.setFont(regular);
            p.setPen(Theme::TextMuted);
            const QString empty = m_emptyText.isEmpty() ? tr("No images here yet.") : m_emptyText;
            p.drawText(viewport()->rect().adjusted(24, 0, -24, 0),
                       Qt::AlignCenter | Qt::TextWordWrap, empty);
            return;
        }
        const GridMetrics g = gridMetrics(w);
        const int stepY = g.cardH + g.gap;
        const int totalRows = (int(m_rows.size()) + g.cols - 1) / g.cols;
        const int firstRow = qMax(0, (scroll - g.topPad) / stepY);
        const int lastRow = qMin(totalRows - 1, (scroll + viewport()->height() - g.topPad) / stepY);
        for (int r = firstRow; r <= lastRow; ++r) {
            const int cardY = g.topPad + r * stepY - scroll;
            for (int col = 0; col < g.cols; ++col) {
                const int i = r * g.cols + col;
                if (i >= m_rows.size()) break;
                const Row &row = m_rows.at(i);
                const int cardX = g.pad + col * (g.cardW + g.gap);
                const QRectF card(cardX, cardY, g.cardW, g.cardH);
                const bool current = row.id == m_currentId;
                const bool hot = i == m_hover || (i == m_focus && hasFocus());
                p.setPen(QPen(current || hot ? Theme::BorderHi : Theme::Border, 1));
                p.setBrush(current ? Theme::Selected : hot ? Theme::Hover : Theme::Raised);
                p.drawRoundedRect(card, Theme::RadiusCard, Theme::RadiusCard);

                const QRectF frame(card.left() + 8, card.top() + 8,
                                   card.width() - 16, g.thumbH - 12);
                QPainterPath clip;
                clip.addRoundedRect(frame, Theme::RadiusControl, Theme::RadiusControl);
                p.save();
                p.setClipPath(clip);
                p.fillRect(frame, Theme::Canvas);
                const QString imgPath = row.thumbnail;
                if (!imgPath.isEmpty()) {
                    const auto cached = m_thumbnails.constFind(imgPath);
                    const bool loaded = cached != m_thumbnails.constEnd()
                        && !cached.value().isNull();
                    if (!loaded) requestThumbnail(imgPath);
                    if (loaded) {
                        // Fit whole image inside the block frame like an are.na card.
                        const QSizeF srcSize(cached.value().size());
                        const qreal scale = qMin(frame.width() / qMax<qreal>(1, srcSize.width()),
                                                 frame.height() / qMax<qreal>(1, srcSize.height()));
                        const QSizeF drawn(srcSize.width() * scale, srcSize.height() * scale);
                        const QRectF dest(frame.left() + (frame.width() - drawn.width()) / 2.0,
                                          frame.top() + (frame.height() - drawn.height()) / 2.0,
                                          drawn.width(), drawn.height());
                        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                        p.drawImage(dest, cached.value());
                    }
                }
                p.restore();

                const int textX = int(card.left()) + 10;
                const int textW = int(card.width()) - 20;
                const int titleY = int(frame.bottom()) + 6;
                p.setFont(regular);
                p.setPen(Theme::Text);
                p.drawText(QRect(textX, titleY, textW, 20),
                           Qt::AlignLeft | Qt::AlignVCenter,
                           fmRegular.elidedText(row.title, Qt::ElideRight, textW));

                const QString metaRight = row.sources > 0
                    ? QString::number(row.sources)
                    : QLocale().toString(row.modified, QStringLiteral("MMM d"));
                p.setFont(monoSmall);
                const int rightW = QFontMetrics(monoSmall).horizontalAdvance(metaRight) + 8;
                p.setPen(Theme::TextMuted);
                p.drawText(QRect(textX + textW - rightW, titleY + 20, rightW, 18),
                           Qt::AlignRight | Qt::AlignVCenter, metaRight);

                const QString metaLeft = !row.preview.isEmpty() ? row.preview : row.kindTag;
                p.setFont(small);
                p.setPen(Theme::TextDim);
                p.drawText(QRect(textX, titleY + 20, qMax(20, textW - rightW - 4), 18),
                           Qt::AlignLeft | Qt::AlignVCenter,
                           fmSmall.elidedText(metaLeft, Qt::ElideRight, qMax(20, textW - rightW - 4)));
            }
        }
        return;
    }

    const int pad = 16;
    const Columns c = columns(w);

    if (!m_rowTops.isEmpty()) {
        auto firstIt = std::upper_bound(m_rowTops.cbegin(), m_rowTops.cend(), scroll);
        int first = qMax(0, int(firstIt - m_rowTops.cbegin()) - 1);
        for (int i = first; i < m_rows.size(); ++i) {
            const int rowOffset = m_rowTops.at(i);
            const int rowH = m_rowTops.at(i + 1) - rowOffset;
            const int y = kHeader + rowOffset - scroll;
            if (y >= viewport()->height()) break;
            if (y + rowH < kHeader) continue;
            const Row &row = m_rows.at(i);
            const QRectF band(pad, y + 2, w - 2 * pad, rowH - 4);
            const bool current = row.id == m_currentId;
            if (i == m_hover || current || (i == m_focus && hasFocus())) {
                p.setPen(Qt::NoPen);
                p.setBrush(current ? Theme::Selected : Theme::Hover);
                p.drawRoundedRect(band, Theme::RadiusCard, Theme::RadiusCard);
            }
            p.setFont(monoSmall);
            p.setPen(Theme::TextMuted);
            const QString kind = !row.kindTag.isEmpty() ? row.kindTag
                : row.canvas ? tr("CANVAS") : row.document ? tr("DOC") : tr("NOTE");
            p.drawText(QRect(c.xKind, y, c.kindW, rowH), Qt::AlignLeft | Qt::AlignVCenter, kind);
            p.setFont(regular);
            p.setPen(Theme::Text);
            p.drawText(QRect(c.xNote, y, c.noteW - 16, rowH),
                       Qt::AlignLeft | Qt::AlignVCenter,
                       fmRegular.elidedText(row.title, Qt::ElideRight, c.noteW - 16));
            if (c.showPreview) {
                int previewX = c.xPreview;
                int previewW = c.previewW;
                if (!row.thumbnail.isEmpty() && previewW >= 80) {
                    const int thumbW = qMin(132, previewW - 24);
                    const int thumbH = 84;
                    const QRectF thumbRect(previewX, y + (rowH - thumbH) / 2.0,
                                           thumbW, thumbH);
                    const auto cached = m_thumbnails.constFind(row.thumbnail);
                    const bool loaded = cached != m_thumbnails.constEnd()
                        && !cached.value().isNull();
                    if (!loaded) requestThumbnail(row.thumbnail);
                    QPainterPath clip;
                    clip.addRoundedRect(thumbRect, Theme::RadiusCard, Theme::RadiusCard);
                    p.save();
                    p.setClipPath(clip);
                    if (loaded) {
                        const QSizeF srcSize(cached.value().size());
                        const qreal cover = qMax(thumbRect.width() / qMax<qreal>(1, srcSize.width()),
                                                 thumbRect.height() / qMax<qreal>(1, srcSize.height()));
                        const QRectF source((srcSize.width() - thumbRect.width() / cover) / 2.0,
                                            (srcSize.height() - thumbRect.height() / cover) / 2.0,
                                            thumbRect.width() / cover, thumbRect.height() / cover);
                        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                        p.drawImage(thumbRect, cached.value(), source);
                    } else {
                        p.fillRect(thumbRect, Theme::Raised);
                    }
                    p.restore();
                    p.setPen(QPen(Theme::Border, 1));
                    p.setBrush(Qt::NoBrush);
                    p.drawRoundedRect(thumbRect, Theme::RadiusCard, Theme::RadiusCard);
                    previewX = int(thumbRect.right()) + 10;
                    previewW = c.previewW - (previewX - c.xPreview);
                }
                if (previewW > 20) {
                    p.setFont(regular);
                    p.setPen(Theme::TextDim);
                    p.drawText(QRect(previewX, y, previewW, rowH),
                               Qt::AlignLeft | Qt::AlignVCenter,
                               fmRegular.elidedText(row.preview, Qt::ElideRight, previewW));
                }
            }
            if (m_showCountColumn) {
                p.setFont(monoSmall);
                p.setPen(row.sources > 0 ? Theme::TextDim : Theme::TextMuted);
                p.drawText(QRect(c.xSources, y, c.sourcesW, rowH), Qt::AlignLeft | Qt::AlignVCenter,
                           row.sources > 0 ? QString::number(row.sources) : QStringLiteral("—"));
            }
            if (c.showModified) {
                p.setPen(Theme::TextDim);
                p.drawText(QRect(c.xModified, y, c.modifiedW, rowH),
                           Qt::AlignLeft | Qt::AlignVCenter,
                           fmSmall.elidedText(QLocale().toString(row.modified, QStringLiteral("MMMM d, yyyy")),
                                              Qt::ElideRight, c.modifiedW));
            }
        }
    }

    // Header last: rows scroll under it. Click a label to sort; the active
    // column shows an arrow and the others stay quiet.
    p.fillRect(QRect(0, 0, w, kHeader), palette().color(QPalette::Window));
    const QFontMetrics fmMono(monoSmall);
    auto drawHeader = [&](SortColumn column, const QString &label, int x, int width) {
        if (column == m_headerHover && column != m_sortColumn) {
            p.fillRect(QRect(x, 0, width, kHeader), Theme::Hover);
        }
        p.setFont(monoSmall);
        p.setPen(column == m_sortColumn ? Theme::Text
                                        : column == m_headerHover ? Theme::TextDim
                                                                  : Theme::TextMuted);
        p.drawText(QRect(x, 0, width, kHeader), Qt::AlignLeft | Qt::AlignVCenter, label);
        if (column == m_sortColumn) {
            const int arrowX = x + fmMono.horizontalAdvance(label) + 6;
            p.setPen(Theme::TextMuted);
            p.drawText(QRect(arrowX, 0, qMax(0, width - (arrowX - x)), kHeader),
                       Qt::AlignLeft | Qt::AlignVCenter,
                       m_sortAscending ? QStringLiteral("↑") : QStringLiteral("↓"));
        }
    };
    drawHeader(KindColumn, tr("Kind"), c.xKind, c.kindW);
    drawHeader(ItemColumn, tr("Item"), c.xNote, c.noteW);
    if (c.showPreview) drawHeader(PreviewColumn, tr("Preview"), c.xPreview, c.previewW);
    if (m_showCountColumn) drawHeader(SourcesColumn, m_countHeader, c.xSources, c.sourcesW);
    if (c.showModified) drawHeader(ModifiedColumn, tr("Modified"), c.xModified, c.modifiedW);
    if (m_rows.isEmpty()) {
        p.setFont(regular);
        p.setPen(Theme::TextMuted);
        const QString empty = m_emptyText.isEmpty()
            ? tr("No imported media here yet.") : m_emptyText;
        p.drawText(QRect(24, kHeader, qMax(0, w - 48), qMax(80, viewport()->height() - kHeader)),
                   Qt::AlignCenter | Qt::TextWordWrap, empty);
    }
}

void NotesTable::mouseMoveEvent(QMouseEvent *event)
{
    const QPoint pos = event->position().toPoint();
    const int header = headerAt(pos);
    const int hover = header < 0 ? rowAt(pos) : -1;
    if (header != m_headerHover || hover != m_hover) {
        m_headerHover = header;
        m_hover = hover;
        viewport()->update();
    }
}

void NotesTable::leaveEvent(QEvent *)
{
    if (m_hover >= 0 || m_headerHover >= 0) {
        m_hover = -1;
        m_headerHover = -1;
        viewport()->update();
    }
}

void NotesTable::mouseReleaseEvent(QMouseEvent *event)
{
    const QPoint pos = event->position().toPoint();
    if (event->button() == Qt::RightButton) {
        const int row = rowAt(pos);
        if (row >= 0 && contextRequested) {
            contextRequested(m_rows.at(row).id, viewport()->mapToGlobal(pos));
        }
        return;
    }
    if (event->button() != Qt::LeftButton) return;
    const int header = headerAt(pos);
    if (header >= 0) {
        sortBy(SortColumn(header));
        return;
    }
    const int row = rowAt(pos);
    if (row >= 0 && activated) activated(m_rows.at(row).id);
}

void NotesTable::keyPressEvent(QKeyEvent *event)
{
    if (m_rows.isEmpty()) {
        QAbstractScrollArea::keyPressEvent(event);
        return;
    }
    if (m_viewMode == ViewMode::Grid) {
        const GridMetrics g = gridMetrics(viewport()->width());
        int delta = 0;
        if (event->key() == Qt::Key_Right) delta = 1;
        else if (event->key() == Qt::Key_Left) delta = -1;
        else if (event->key() == Qt::Key_Down) delta = g.cols;
        else if (event->key() == Qt::Key_Up) delta = -g.cols;
        if (delta != 0) {
            const int base = m_focus < 0 ? 0 : m_focus;
            m_focus = qBound(0, base + delta, int(m_rows.size()) - 1);
            ensureFocusVisible();
            viewport()->update();
            return;
        }
    } else if (event->key() == Qt::Key_Down || event->key() == Qt::Key_Up) {
        m_focus = qBound(0, m_focus + (event->key() == Qt::Key_Down ? 1 : -1), int(m_rows.size()) - 1);
        ensureFocusVisible();
        viewport()->update();
        return;
    }
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) && m_focus >= 0 && activated) {
        activated(m_rows.at(m_focus).id);
        return;
    }
    QAbstractScrollArea::keyPressEvent(event);
}

// ---------------------------------------------------------------- HomeSearchList

namespace {
bool isSearchImagePath(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("png") || suffix == QLatin1String("jpg")
        || suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp")
        || suffix == QLatin1String("bmp") || suffix == QLatin1String("gif")
        || suffix == QLatin1String("tif") || suffix == QLatin1String("tiff");
}

class HomeSearchDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override
    {
        return QSize(option.rect.width(), qMax(66, option.fontMetrics.height() * 3 + 18));
    }

    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const QRect r = option.rect.adjusted(6, 2, -6, -2);
        p->save();
        if (option.state & QStyle::State_Selected) {
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(Qt::NoPen);
            p->setBrush(Theme::Selected);
            p->drawRoundedRect(QRectF(r), Theme::RadiusControl, Theme::RadiusControl);
        }
        const QFontMetrics fm = option.fontMetrics;
        int x = r.left() + 12;
        int width = r.width() - 24;
        const QString path = index.data(HomeSearch::PathRole).toString();
        if (isSearchImagePath(path)) {
            const int thumbW = 76;
            const int thumbH = qMax(36, r.height() - 10);
            const QRectF frame(r.left() + 10, r.top() + (r.height() - thumbH) / 2.0, thumbW, thumbH);
            QPainterPath clip;
            clip.addRoundedRect(frame, Theme::RadiusControl, Theme::RadiusControl);
            p->save();
            p->setRenderHint(QPainter::Antialiasing);
            p->setClipPath(clip);
            p->fillRect(frame, Theme::Canvas);
            if (auto *list = dynamic_cast<HomeSearchList *>(parent())) {
                const QImage thumb = list->thumbnailFor(path);
                if (!thumb.isNull()) {
                    const QSizeF srcSize(thumb.size());
                    const qreal scale = qMin(frame.width() / qMax<qreal>(1, srcSize.width()),
                                             frame.height() / qMax<qreal>(1, srcSize.height()));
                    const QSizeF drawn(srcSize.width() * scale, srcSize.height() * scale);
                    const QRectF dest(frame.left() + (frame.width() - drawn.width()) / 2.0,
                                      frame.top() + (frame.height() - drawn.height()) / 2.0,
                                      drawn.width(), drawn.height());
                    p->setRenderHint(QPainter::SmoothPixmapTransform, true);
                    p->drawImage(dest, thumb);
                }
            }
            p->restore();
            p->setPen(QPen(Theme::Border, 1));
            p->setBrush(Qt::NoBrush);
            p->drawRoundedRect(frame, Theme::RadiusControl, Theme::RadiusControl);
            x = int(frame.right()) + 12;
            width = qMax(40, r.right() - 12 - x);
        }
        const QString kind = index.data(HomeSearch::KindRole).toString();
        const QString head = index.data(Qt::DisplayRole).toString();
        p->setFont(option.font);
        p->setPen(Theme::Text);
        const int kindWidth = fm.horizontalAdvance(kind) + 12;
        p->drawText(QRect(x, r.top() + 6, width - kindWidth, fm.height()),
                    Qt::AlignLeft | Qt::AlignVCenter,
                    fm.elidedText(head, Qt::ElideRight, qMax(40, width - kindWidth)));
        p->setPen(Theme::TextMuted);
        p->drawText(QRect(x, r.top() + 6, width, fm.height()),
                    Qt::AlignRight | Qt::AlignVCenter, kind);
        QString raw = index.data(HomeSearch::SnippetRole).toString().simplified();
        raw.remove(QChar(2));
        raw.remove(QChar(3));
        p->setPen(Theme::TextDim);
        p->drawText(QRect(x, r.top() + 8 + fm.height(), width, fm.height() * 2),
                    Qt::AlignLeft | Qt::AlignTop,
                    fm.elidedText(raw, Qt::ElideRight, width));
        p->restore();
    }
};
} // namespace

HomeSearchList::HomeSearchList(QWidget *parent)
    : QListWidget(parent)
{
    setObjectName(QStringLiteral("HomeSearchResults"));
    setItemDelegate(new HomeSearchDelegate(this));
    setUniformItemSizes(true);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSelectionMode(QAbstractItemView::SingleSelection);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    QPalette pal = palette();
    pal.setColor(QPalette::Base, Theme::Surface);
    pal.setColor(QPalette::Window, Theme::Surface);
    setPalette(pal);
    viewport()->setPalette(pal);
    hide();
}

QImage HomeSearchList::thumbnailFor(const QString &path)
{
    if (path.isEmpty()) return {};
    const auto cached = m_thumbnails.constFind(path);
    if (cached != m_thumbnails.constEnd()) return cached.value();
    requestThumbnail(path);
    return {};
}

void HomeSearchList::requestThumbnail(const QString &path)
{
    if (path.isEmpty() || m_thumbPending.contains(path) || m_thumbnails.contains(path)) return;
    m_thumbPending.insert(path);
    QPointer<HomeSearchList> self(this);
    QThreadPool::globalInstance()->start([self, path] {
        QImage image;
        QImageReader reader(path);
        reader.setAutoTransform(true);
        const QSize original = reader.size();
        if (original.isValid() && original.width() > 0 && original.height() > 0) {
            const QSize scaled = original.scaled(QSize(240, 180), Qt::KeepAspectRatio);
            reader.setScaledSize(scaled.expandedTo(QSize(1, 1)));
            image = reader.read();
        }
        if (!self) return;
        QMetaObject::invokeMethod(self.data(), [self, path, image] {
            if (!self) return;
            self->m_thumbPending.remove(path);
            self->m_thumbnails.insert(path, image);
            if (self->m_thumbnails.size() > 256) {
                for (auto it = self->m_thumbnails.begin(); it != self->m_thumbnails.end();) {
                    if (it.key() != path) it = self->m_thumbnails.erase(it);
                    else ++it;
                    if (self->m_thumbnails.size() <= 192) break;
                }
            }
            self->viewport()->update();
        }, Qt::QueuedConnection);
    });
}

void HomeSearchList::setSearchItems(const QVector<HomeSearch::Item> &items)
{
    clear();
    for (const HomeSearch::Item &entry : items) {
        auto *item = new QListWidgetItem(this);
        item->setText(entry.title);
        item->setData(HomeSearch::WorkIdRole, entry.workId);
        item->setData(HomeSearch::PathRole, entry.path);
        item->setData(HomeSearch::PageRole, entry.page);
        item->setData(HomeSearch::StartRole, entry.start);
        item->setData(HomeSearch::EndRole, entry.end);
        item->setData(HomeSearch::SemanticRole, entry.semantic);
        item->setData(HomeSearch::DerivedRole, entry.ocrDerived);
        item->setData(HomeSearch::QueryRole, entry.query);
        item->setData(HomeSearch::KindRole, entry.kind);
        item->setData(HomeSearch::SnippetRole, entry.snippet);
    }
    setVisible(!items.isEmpty());
}


// ---------------------------------------------------------------- WorkList
namespace WorkList {
void Delegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                     const QModelIndex &index) const
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    const QRect r = option.rect.adjusted(0, 1, 0, -1);
    const bool selected = option.state & QStyle::State_Selected;
    const bool hover = option.state & QStyle::State_MouseOver;
    if (selected || hover) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(selected ? Theme::Selected : Theme::Hover);
        painter->drawRoundedRect(QRectF(r), Theme::RadiusControl, Theme::RadiusControl);
    }
    QFont tagFont(Theme::InterfaceMonoFamily);
    tagFont.setPixelSize(8);
    tagFont.setBold(true);
    painter->setFont(tagFont);
    painter->setPen(selected ? Theme::AccentInk : Theme::TextMuted);
    const QRect tagRect(r.left() + 5, r.top() + 3, 42, r.height() - 6);
    painter->drawText(tagRect, Qt::AlignCenter, index.data(KindRole).toString());
    QFont titleFont = option.font;
    titleFont.setPixelSize(13);
    painter->setFont(titleFont);
    painter->setPen(selected || hover ? Theme::Text : Theme::TextDim);
    const QRect titleRect(tagRect.right() + 7, r.top(),
                          qMax(20, r.right() - tagRect.right() - 9), r.height());
    painter->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter,
                      QFontMetrics(titleFont).elidedText(
                          index.data(Qt::DisplayRole).toString(), Qt::ElideRight,
                          titleRect.width()));
    painter->restore();
}

QSize Delegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const
{
    return QSize(option.rect.width(), 34);
}
} // namespace WorkList
