#include "sourcepane.h"

#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QPdfView>

#include "anchor.h"
#include "pdfselectionview.h"
#include "theme.h"

#include <QFileDialog>
#include <QDateTime>
#include <QFileInfo>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPdfSelection>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QStackedWidget>
#include <QTextBrowser>
#include <QVBoxLayout>

#include <zlib.h>

#include <algorithm>

namespace {

QStringList epubHtmlFiles(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QByteArray data = file.readAll();
    if (data.size() < 22) {
        return {};
    }

    int eocd = -1;
    for (int i = data.size() - 22; i >= 0; --i) {
        if (static_cast<unsigned char>(data.at(i)) == 0x50
            && static_cast<unsigned char>(data.at(i + 1)) == 0x4b
            && static_cast<unsigned char>(data.at(i + 2)) == 0x05
            && static_cast<unsigned char>(data.at(i + 3)) == 0x06) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) {
        return {};
    }

    auto u16 = [&data](int at) {
        return static_cast<quint16>(static_cast<unsigned char>(data.at(at)))
             | (static_cast<quint16>(static_cast<unsigned char>(data.at(at + 1))) << 8);
    };
    auto u32 = [&data](int at) {
        return static_cast<quint32>(static_cast<unsigned char>(data.at(at)))
             | (static_cast<quint32>(static_cast<unsigned char>(data.at(at + 1))) << 8)
             | (static_cast<quint32>(static_cast<unsigned char>(data.at(at + 2))) << 16)
             | (static_cast<quint32>(static_cast<unsigned char>(data.at(at + 3))) << 24);
    };

    const int count = u16(eocd + 10);
    int offset = static_cast<int>(u32(eocd + 16));
    QStringList names;

    for (int i = 0; i < count && offset >= 0 && offset + 46 <= data.size(); ++i) {
        if (u32(offset) != 0x02014b50u) {
            break;
        }
        const quint16 method = u16(offset + 10);
        const quint32 compressedSize = u32(offset + 20);
        const quint16 nameLength = u16(offset + 28);
        const quint16 extraLength = u16(offset + 30);
        const quint16 commentLength = u16(offset + 32);
        const quint32 localOffset = u32(offset + 42);
        const QString name = QString::fromUtf8(data.constData() + offset + 46, nameLength);

        const QString lower = name.toLower();
        if ((lower.endsWith(QStringLiteral(".xhtml")) || lower.endsWith(QStringLiteral(".html")))
            && !lower.startsWith(QStringLiteral("meta-inf/"))) {
            names.append(QStringLiteral("%1|%2|%3|%4")
                             .arg(localOffset)
                             .arg(method)
                             .arg(compressedSize)
                             .arg(name));
        }
        offset += 46 + nameLength + extraLength + commentLength;
    }

    std::sort(names.begin(), names.end());
    return names;
}

QString readZipEntry(const QString &path, const QString &spec)
{
    const QStringList parts = spec.split(QLatin1Char('|'));
    if (parts.size() != 4) {
        return {};
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QByteArray data = file.readAll();
    const int local = parts.at(0).toInt();
    if (local < 0 || local + 30 > data.size()) {
        return {};
    }

    auto u16 = [&data](int at) {
        return static_cast<quint16>(static_cast<unsigned char>(data.at(at)))
             | (static_cast<quint16>(static_cast<unsigned char>(data.at(at + 1))) << 8);
    };
    auto u32 = [&data](int at) {
        return static_cast<quint32>(static_cast<unsigned char>(data.at(at)))
             | (static_cast<quint32>(static_cast<unsigned char>(data.at(at + 1))) << 8)
             | (static_cast<quint32>(static_cast<unsigned char>(data.at(at + 2))) << 16)
             | (static_cast<quint32>(static_cast<unsigned char>(data.at(at + 3))) << 24);
    };

    if (u32(local) != 0x04034b50u) {
        return {};
    }
    const quint16 method = u16(local + 8);
    const quint32 compressedSize = u32(local + 18);
    const quint16 nameLength = u16(local + 26);
    const quint16 extraLength = u16(local + 28);
    const int start = local + 30 + nameLength + extraLength;
    const QByteArray compressed = data.mid(start, static_cast<qsizetype>(compressedSize));

    QByteArray html;
    if (method == 0) {
        html = compressed;
    } else if (method == 8) {
        html.resize(static_cast<qsizetype>(u32(local + 22) ? u32(local + 22) : compressedSize * 4));
        z_stream stream {};
        if (inflateInit2(&stream, -MAX_WBITS) == Z_OK) {
            stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(compressed.constData()));
            stream.avail_in = static_cast<uInt>(compressed.size());
            stream.next_out = reinterpret_cast<Bytef *>(html.data());
            stream.avail_out = static_cast<uInt>(html.size());
            if (inflate(&stream, Z_FINISH) == Z_STREAM_END) {
                html.resize(static_cast<qsizetype>(stream.total_out));
            } else {
                html.clear();
            }
            inflateEnd(&stream);
        }
    }
    return QString::fromUtf8(html);
}

} // namespace

DotBar::DotBar(QWidget *parent)
    : QWidget(parent)
{
    setFixedHeight(22);
    setMouseTracking(true);
}

void DotBar::setCount(int count)
{
    m_count = qMax(0, count);
    if (m_current >= m_count) {
        m_current = m_count - 1;
    }
    update();
}

void DotBar::setCurrent(int index)
{
    m_current = index;
    update();
}

void DotBar::setLabels(const QVector<QString> &labels)
{
    m_labels = labels;
    update();
}

void DotBar::setExpanded(bool expanded)
{
    if (m_expanded == expanded) {
        return;
    }
    m_expanded = expanded;
    update();
}

// Horizontal extent of each dot; the hovered one widens into a labelled pill
// and the dots after it move right instead of being drawn over.
static QVector<QPair<int, int>> dotSpans(const DotBar *bar, int count, int hovered,
                                          const QVector<QString> &labels)
{
    QVector<QPair<int, int>> spans;
    const QFontMetrics metrics(bar->font());
    int x = 4;
    for (int i = 0; i < count; ++i) {
        int width = 12;
        if (i == hovered && i < labels.size() && !labels.at(i).isEmpty()) {
            width = metrics.horizontalAdvance(QStringLiteral("%1  %2").arg(i + 1).arg(labels.at(i))) + 20;
        }
        spans.append({x, width});
        x += width + 4;
    }
    return spans;
}

int DotBar::indexAt(int x) const
{
    if (m_expanded && m_count > 0) {
        const int segment = (width() - 8) / m_count;
        const int index = segment > 0 ? (x - 4) / segment : -1;
        return (index >= 0 && index < m_count) ? index : -1;
    }
    const auto spans = dotSpans(this, m_count, m_hovered, m_labels);
    for (int i = 0; i < spans.size(); ++i) {
        if (x >= spans[i].first - 2 && x < spans[i].first + spans[i].second + 2) {
            return i;
        }
    }
    return -1;
}

void DotBar::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    if (m_expanded && m_count > 0) {
        const int segment = qMax(24, (width() - 8) / m_count);
        const QFontMetrics metrics(font());
        for (int i = 0; i < m_count; ++i) {
            const QRect rect(4 + i * segment, 2, segment - 3, height() - 4);
            const bool active = (i == m_current);
            painter.setPen(QPen(active ? palette().color(QPalette::Highlight)
                                       : palette().color(QPalette::Mid), 1));
            painter.setBrush(active ? palette().color(QPalette::Highlight)
                                     : palette().color(QPalette::Window));
            painter.drawRoundedRect(rect, 6, 6);
            const QString name = i < m_labels.size() ? m_labels.at(i) : QString();
            painter.setPen(active ? palette().color(QPalette::HighlightedText)
                                   : palette().color(QPalette::Text));
            painter.drawText(rect.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft,
                             metrics.elidedText(QStringLiteral("%1  %2").arg(i + 1).arg(name),
                                                Qt::ElideRight, rect.width() - 8));
        }
        return;
    }

    const auto spans = dotSpans(this, m_count, m_hovered, m_labels);
    const int y = height() / 2;
    for (int i = 0; i < m_count; ++i) {
        const auto [x, w] = spans.at(i);
        const bool active = (i == m_current);
        if (w > 12) {
            const QRect pill(x, 2, w, height() - 4);
            painter.setPen(QPen(palette().color(QPalette::Highlight), 1));
            painter.setBrush(palette().color(QPalette::Window));
            painter.drawRoundedRect(pill, pill.height() / 2.0, pill.height() / 2.0);
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(pill.adjusted(10, 0, -6, 0), Qt::AlignVCenter | Qt::AlignLeft,
                             QStringLiteral("%1  %2").arg(i + 1).arg(m_labels.at(i)));
        } else {
            painter.setPen(Qt::NoPen);
            painter.setBrush(active ? palette().color(QPalette::Highlight)
                                     : palette().color(QPalette::Mid));
            const int radius = active ? 5 : 4;
            painter.drawEllipse(QPoint(x + 6, y), radius, radius);
        }
    }
}

void DotBar::mousePressEvent(QMouseEvent *event)
{
    const int index = indexAt(static_cast<int>(event->position().x()));
    if (index >= 0) {
        emit clicked(index);
    }
}

void DotBar::mouseMoveEvent(QMouseEvent *event)
{
    const int index = indexAt(static_cast<int>(event->position().x()));
    if (index != m_hovered) {
        m_hovered = index;
        update();
    }
}

void DotBar::leaveEvent(QEvent *)
{
    if (m_hovered >= 0) {
        m_hovered = -1;
        update();
    }
}

SourcePane::SourcePane(QWidget *parent)
    : QWidget(parent)
    , m_pdfDocument(new QPdfDocument(this))
    , m_pdfView(new PdfSelectionView(this))
    , mTextView(new QTextBrowser(this))
    , m_stack(new QStackedWidget(this))
    , m_dots(new DotBar(this))
    , m_addButton(new QPushButton(QStringLiteral("+ Source"), this))
    , m_removeButton(new QPushButton(QStringLiteral("Remove"), this))
    , m_pinButton(new QPushButton(QStringLiteral("Pin quote"), this))
    , m_statusLabel(new QLabel(this))
{
    setObjectName(QStringLiteral("Pane"));
    setAttribute(Qt::WA_StyledBackground, true);
    m_addButton->setObjectName(QStringLiteral("Ghost"));
    m_removeButton->setObjectName(QStringLiteral("Ghost"));
    m_pinButton->setObjectName(QStringLiteral("Accent"));
    m_pinButton->setText(QStringLiteral("✦ Pin quote"));
    for (QPushButton *b : {m_addButton, m_removeButton, m_pinButton}) {
        b->setCursor(Qt::PointingHandCursor);
    }
    m_statusLabel->setObjectName(QStringLiteral("Card"));
    m_pdfView->setDocument(m_pdfDocument);
    m_pdfView->setSelectionCallback(
        [this](const QString &text, int start, int end, int page) {
            m_pdfQuote = text;
            m_pdfQuoteStart = start;
            m_pdfQuoteEnd = end;
            m_pdfQuotePage = page;
        });
    m_pdfView->setPinCallback([this] { pinQuote(); });
    m_pdfView->setPageMode(QPdfView::PageMode::MultiPage);
    m_pdfView->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    mTextView->setOpenExternalLinks(true);
    mTextView->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(mTextView, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        QMenu *menu = mTextView->createStandardContextMenu(pos);
        QAction *pin = menu->addAction(tr("Pin quote as anchor"));
        pin->setEnabled(mTextView->textCursor().hasSelection());
        if (menu->exec(mTextView->viewport()->mapToGlobal(pos)) == pin) {
            pinQuote();
        }
        delete menu;
    });

    m_stack->addWidget(m_pdfView);
    m_stack->addWidget(mTextView);

    m_removeButton->setToolTip(QStringLiteral("Remove the current source"));
    m_pinButton->setToolTip(QStringLiteral("Create an anchor from the exact quote"));
    m_statusLabel->setWordWrap(true);

    auto *header = new QWidget(this);
    header->setObjectName(QStringLiteral("PaneHeader"));
    header->setAttribute(Qt::WA_StyledBackground, true);
    header->setFixedHeight(40);
    auto *buttons = new QHBoxLayout(header);
    buttons->setContentsMargins(8, 6, 8, 6);
    buttons->setSpacing(4);
    // One tab per attached document, like the reference's chat tabs.
    m_tabs = new QHBoxLayout;
    m_tabs->setContentsMargins(0, 0, 0, 0);
    m_tabs->setSpacing(2);
    buttons->addLayout(m_tabs);
    buttons->addStretch(1);
    buttons->addWidget(m_addButton);
    buttons->addWidget(m_removeButton);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 8);
    layout->setSpacing(6);
    layout->addWidget(header);
    auto *statusRow = new QHBoxLayout;
    statusRow->setContentsMargins(8, 0, 8, 0);
    statusRow->addWidget(m_statusLabel);
    layout->addLayout(statusRow);
    layout->addWidget(m_stack, 1);
    m_dots->setContentsMargins(8, 0, 8, 0);
    layout->addWidget(m_dots);

    auto *addMenu = new QMenu(m_addButton);
    addMenu->addAction(tr("From file…"), this, &SourcePane::addDocument);
    addMenu->addAction(tr("By arXiv ID…"), this, &SourcePane::addArxivRequested);
    addMenu->addAction(tr("By DOI…"), this, &SourcePane::addDoiRequested);
    connect(m_addButton, &QPushButton::clicked, this, [this, addMenu] {
        addMenu->popup(m_addButton->mapToGlobal(QPoint(0, m_addButton->height())));
    });
    connect(m_removeButton, &QPushButton::clicked, this, &SourcePane::removeCurrent);
    connect(m_pinButton, &QPushButton::clicked, this, &SourcePane::pinQuote);
    connect(m_dots, &DotBar::clicked, this, &SourcePane::select);

    m_removeButton->hide();
}

void SourcePane::clearView()
{
    m_pageTexts.clear();
    m_pdfDocument->close();
    mTextView->clear();
    m_pdfQuote.clear();
    m_statusLabel->clear();
    m_statusLabel->hide();
    {
        QPalette pal = m_statusLabel->palette();
        pal.setColor(QPalette::WindowText, Theme::TextDim);
        m_statusLabel->setPalette(pal);
    }
}

void SourcePane::loadNoteDocuments(const QVector<QString> &paths, bool hasNote)
{
    m_hasNote = hasNote;
    m_index = -1;
    clearView();
    setDocuments(paths);
}

void SourcePane::rebuildTabs()
{
    while (QLayoutItem *item = m_tabs->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    if (m_paths.isEmpty()) {
        auto *empty = new QLabel(m_hasNote ? tr("No sources") : tr("Sources"), this);
        empty->setObjectName(QStringLiteral("TabChipIdle"));
        m_tabs->addWidget(empty);
        return;
    }
    const QFontMetrics metrics(font());
    for (int i = 0; i < m_paths.size(); ++i) {
        const QString name = QFileInfo(m_paths.at(i)).fileName();
        auto *tab = new QPushButton(metrics.elidedText(name, Qt::ElideMiddle, 140), this);
        tab->setObjectName(i == m_index ? QStringLiteral("SourceTabActive")
                                        : QStringLiteral("SourceTab"));
        const QString label = m_sourceLabels.value(m_paths.at(i), tr("Local file"));
        tab->setToolTip(tr("%1\n%2  (Ctrl+%3)\nRight-click to set DOI / arXiv ID")
                            .arg(label, QFileInfo(m_paths.at(i)).fileName()).arg(i + 1));
        tab->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(tab, &QWidget::customContextMenuRequested, this, [this, i, tab](const QPoint &pos) {
            QMenu menu(tab);
            QAction *info = menu.addAction(tr("Paper identifier and licence…"));
            if (menu.exec(tab->mapToGlobal(pos)) == info && i < m_paths.size()) {
                emit sourceInfoRequested(m_paths.at(i));
            }
        });
        tab->setCursor(Qt::PointingHandCursor);
        connect(tab, &QPushButton::clicked, this, [this, i] { select(i); });
        m_tabs->addWidget(tab);
    }
}

void SourcePane::setDocuments(const QVector<QString> &paths)
{
    m_paths = paths;
    m_dots->setCount(paths.size());

    QVector<QString> labels;
    for (const QString &path : paths) {
        labels.append(QFileInfo(path).fileName());
    }
    m_dots->setLabels(labels);

    if (m_index >= paths.size()) {
        m_index = paths.size() - 1;
    }
    if (m_index < 0 && !paths.isEmpty()) {
        m_index = 0;
    }

    const bool hasDocuments = !paths.isEmpty();
    setVisible(true);
    m_addButton->setVisible(true);
    m_removeButton->setVisible(hasDocuments);
    m_pinButton->hide(); // pinning lives in the PDF's right-click menu
    m_dots->setVisible(hasDocuments);
    m_statusLabel->setVisible(hasDocuments && !m_statusLabel->text().isEmpty());
    if (!hasDocuments) {
        m_statusLabel->clear();
    }

    m_addButton->setEnabled(m_hasNote);
    m_addButton->setToolTip(m_hasNote ? tr("Attach a source to this note")
                                      : tr("Create or select a note first"));
    if (m_index >= 0) {
        select(m_index);
    } else {
        clearView();
    }
    rebuildTabs();
}

QVector<QString> SourcePane::documents() const
{
    return m_paths;
}

int SourcePane::currentIndex() const
{
    return m_index;
}

void SourcePane::addDocument()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        tr("Add source document"),
        QString(),
        tr("Documents (*.pdf *.epub *.html *.htm *.txt *.md);;All files (*)"));
    if (!path.isEmpty()) {
        addDocumentPath(path);
    }
}

void SourcePane::addDocumentPath(const QString &path)
{
    if (path.isEmpty() || !m_hasNote) {
        return;
    }
    const QString copy = m_importer ? m_importer(path) : path;
    if (copy.isEmpty()) {
        QMessageBox::warning(this, tr("Add source"), tr("Could not copy the file into the note."));
        return;
    }
    // Same bytes already attached (e.g. picked twice): just show it.
    const QByteArray sha = AnchorResolver::fileSha256(copy);
    for (int i = 0; i < m_paths.size(); ++i) {
        if (m_paths.at(i) == copy || shaFor(m_paths.at(i)) == sha) {
            if (m_paths.at(i) != copy) {
                QFile::setPermissions(copy, QFile::permissions(copy) | QFileDevice::WriteOwner);
                QFile::remove(copy);
            }
            select(i);
            return;
        }
    }
    {
        m_paths.append(copy);
        m_index = m_paths.size() - 1;
        emit documentsChanged(m_paths);
        setDocuments(m_paths);
    }
}

void SourcePane::removeCurrent()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    m_paths.removeAt(m_index);
    m_index = m_paths.isEmpty() ? -1 : qMin(m_index, m_paths.size() - 1);
    emit documentsChanged(m_paths);
    setDocuments(m_paths);
}

void SourcePane::select(int index)
{
    if (index < 0 || index >= m_paths.size()) {
        return;
    }
    const bool changed = (index != m_index);
    m_index = index;
    m_dots->setCurrent(index);
    if (changed) {
        rebuildTabs();
    }

    const QString path = m_paths.at(index);
    const QString suffix = QFileInfo(path).suffix().toLower();

    m_pdfQuote.clear();
    m_pageTexts.clear();
    if (suffix == QStringLiteral("pdf")) {
        m_pdfDocument->load(path);
        if (QPdfPageNavigator *navigator = m_pdfView->pageNavigator()) {
            navigator->jump(0, QPointF());
        }
        m_stack->setCurrentWidget(m_pdfView);
    } else {
        m_pdfDocument->load(QString());
        QString html;
        if (suffix == QStringLiteral("epub")) {
            const QStringList entries = epubHtmlFiles(path);
            for (const QString &entry : entries) {
                html += readZipEntry(path, entry);
            }
        } else {
            QFile file(path);
            if (file.open(QIODevice::ReadOnly)) {
                const QString text = QString::fromUtf8(file.readAll());
                if (suffix == QStringLiteral("md")) {
                    html = QStringLiteral("<pre>%1</pre>").arg(text.toHtmlEscaped());
                } else {
                    html = text;
                }
            }
        }
        mTextView->setHtml(html);
        m_stack->setCurrentWidget(mTextView);
    }

    refreshMarks();
    if (changed) {
        emit currentChanged(index);
    }
}

void SourcePane::jumpToPage(int page)
{
    if (m_index < 0 || m_index >= m_paths.size()
        || QFileInfo(m_paths.at(m_index)).suffix().toLower() != QStringLiteral("pdf")) {
        return;
    }
    QPdfPageNavigator *navigator = m_pdfView->pageNavigator();
    if (navigator && page >= 0 && page < m_pdfDocument->pageCount()) {
        navigator->jump(page, QPointF());
    }
}

void SourcePane::setSourcesExpanded(bool expanded)
{
    m_dots->setExpanded(expanded && !m_paths.isEmpty());
}
QByteArray SourcePane::shaFor(const QString &path)
{
    // Hashing reads the whole file, so cache it for the process lifetime,
    // keyed on size + mtime: a changed file is re-hashed, an unchanged one
    // never is. (Note copies are read-only, so they practically never change.)
    struct Entry { qint64 size; QDateTime modified; QByteArray sha; };
    static QHash<QString, Entry> cache;
    const QFileInfo info(path);
    auto it = cache.constFind(path);
    if (it != cache.constEnd() && it->size == info.size()
        && it->modified == info.lastModified()) {
        return it->sha;
    }
    const QByteArray sha = AnchorResolver::fileSha256(path);
    cache.insert(path, {info.size(), info.lastModified(), sha});
    return sha;
}

const QVector<QString> &SourcePane::pageTexts()
{
    if (m_pageTexts.isEmpty() && m_pdfDocument->status() == QPdfDocument::Status::Ready) {
        for (int page = 0; page < m_pdfDocument->pageCount(); ++page) {
            m_pageTexts.append(m_pdfDocument->getAllText(page).text());
        }
    }
    return m_pageTexts;
}

ResolveResult SourcePane::resolveLoaded(const Anchor &anchor, const QByteArray &sha)
{
    const bool isPdf = m_index >= 0
        && QFileInfo(m_paths.at(m_index)).suffix().toLower() == QStringLiteral("pdf");
    if (!isPdf) {
        return AnchorResolver::resolve(anchor, mTextView->toPlainText(), sha);
    }
    // Fast path without extracting any text: same bytes, so only the one
    // page the offsets point into is needed to confirm the characters.
    if (anchor.sourceSha256 == sha && anchor.page < m_pdfDocument->pageCount()) {
        const QString text = m_pageTexts.isEmpty()
            ? m_pdfDocument->getAllText(anchor.page).text() : m_pageTexts.at(anchor.page);
        if (text.mid(anchor.start, anchor.end - anchor.start) == anchor.text) {
            ResolveResult result;
            result.anchor = anchor;
            result.status = AnchorStatus::Exact;
            result.matchCount = 1;
            return result;
        }
    }
    return AnchorResolver::resolvePages(anchor, pageTexts(), sha);
}

void SourcePane::setImporter(std::function<QString(const QString &)> importer)
{
    m_importer = std::move(importer);
}

void SourcePane::refreshMarks()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }
    const QString path = m_paths.at(m_index);
    const QByteArray sha = shaFor(path);
    const bool isPdf = QFileInfo(path).suffix().toLower() == QStringLiteral("pdf");
    QColor color(255, 214, 64, 170); // highlighter yellow

    QVector<PdfSelectionView::Mark> marks;
    QList<QTextEdit::ExtraSelection> extras;
    for (qsizetype i = 0; i < m_anchors.size(); ++i) {
        const Anchor &anchor = m_anchors.at(i);
        if (!m_referenced.value(i, false) || documentIndexFor(anchor) != m_index) {
            continue;
        }
        Anchor placed = anchor;
        if (anchor.sourceSha256 != sha) {
            // Source changed: only mark what the ladder can place exactly.
            const ResolveResult result = resolveLoaded(anchor, sha);
            if (result.status != AnchorStatus::Exact && result.status != AnchorStatus::Relocated) {
                continue;
            }
            placed = result.anchor;
        }
        const int length = static_cast<int>(placed.end - placed.start);
        if (isPdf) {
            marks.append({placed.page, static_cast<int>(placed.start), length, color});
        } else {
            QTextEdit::ExtraSelection extra;
            extra.cursor = QTextCursor(mTextView->document());
            const int last = mTextView->document()->characterCount() - 1;
            extra.cursor.setPosition(qMin(static_cast<int>(placed.start), last));
            extra.cursor.setPosition(qMin(static_cast<int>(placed.end), last), QTextCursor::KeepAnchor);
            extra.format.setBackground(color);
            extras.append(extra);
        }
    }
    if (isPdf) {
        m_pdfView->setMarks(marks);
    } else {
        mTextView->setExtraSelections(extras);
    }
}

void SourcePane::setSourceLabels(const QHash<QString, QString> &labels)
{
    if (labels != m_sourceLabels) {
        m_sourceLabels = labels;
        rebuildTabs();
    }
}

void SourcePane::setReferencedAnchors(const QVector<bool> &referenced)
{
    if (referenced == m_referenced) {
        return; // typing that doesn't touch a token costs nothing here
    }
    m_referenced = referenced;
    refreshMarks();
}

void SourcePane::setKnownAnchors(const QVector<Anchor> &anchors)
{
    m_anchors = anchors;
    m_versions.clear();
    for (const Anchor &anchor : anchors) {
        m_versions[anchor.sourceUri][anchor.sourceSha256] = anchor.sourceVersion;
    }
    refreshMarks();
}

quint32 SourcePane::versionFor(const QString &uri, const QByteArray &sha)
{
    QHash<QByteArray, quint32> &known = m_versions[uri];
    if (known.contains(sha)) {
        return known.value(sha);
    }
    quint32 highest = 0;
    for (quint32 version : std::as_const(known)) {
        highest = qMax(highest, version);
    }
    known.insert(sha, highest + 1);
    return highest + 1;
}

int SourcePane::documentIndexFor(const Anchor &anchor)
{
    // Identity first: the bytes the anchor was made against.
    for (int i = 0; i < m_paths.size(); ++i) {
        if (shaFor(m_paths.at(i)) == anchor.sourceSha256) {
            return i;
        }
    }
    // Otherwise the locator hint: the same file, possibly edited since.
    if (!anchor.sourceUri.isEmpty()) {
        for (int i = 0; i < m_paths.size(); ++i) {
            if (m_paths.at(i) == anchor.sourceUri) {
                return i;
            }
        }
    }
    return -1;
}

ResolveResult SourcePane::resolveAnchor(const Anchor &anchor)
{
    ResolveResult result;
    result.anchor = anchor;
    result.status = AnchorStatus::Broken;

    const int documentIndex = documentIndexFor(anchor);
    if (documentIndex < 0) {
        return result;
    }
    // Resolve against the anchor's own document, not whatever is on screen.
    if (documentIndex != m_index) {
        select(documentIndex);
    }
    const QString path = m_paths.at(documentIndex);
    const QByteArray currentSha = shaFor(path);
    return resolveLoaded(anchor, currentSha);
}

void SourcePane::pinQuote()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }

    const QString path = m_paths.at(m_index);
    const QByteArray sha = shaFor(path);
    if (sha.isEmpty()) {
        QMessageBox::warning(this, tr("Pin quote"), tr("The source file could not be read."));
        return;
    }

    const bool isPdf = QFileInfo(path).suffix().toLower() == QStringLiteral("pdf");
    int page = 0;
    int start = -1;
    int end = -1;
    QString pageText;
    if (isPdf) {
        if (m_pdfQuote.isEmpty()) {
            QMessageBox::information(this, tr("Pin quote"),
                                     tr("Drag over text in the PDF to select the exact quote."));
            return;
        }
        // Page-local QPdfSelection indices: no text search, no guessing.
        page = m_pdfQuotePage;
        start = m_pdfQuoteStart;
        end = m_pdfQuoteEnd;
        pageText = m_pdfDocument->getAllText(page).text();
    } else {
        const QTextCursor cursor = mTextView->textCursor();
        if (!cursor.hasSelection()) {
            QMessageBox::information(this, tr("Pin quote"),
                                     tr("Select the exact quote in the source first."));
            return;
        }
        pageText = mTextView->toPlainText();
        start = cursor.selectionStart();
        end = cursor.selectionEnd();
    }

    // Text is sliced from the source by offsets, never typed or generated.
    const Anchor anchor = AnchorResolver::make(pageText, page, start, end, sha,
                                               versionFor(path, sha), path);
    if (anchor.text.trimmed().isEmpty()) {
        QMessageBox::warning(this, tr("Pin quote"), tr("The selection is empty."));
        return;
    }

    m_statusLabel->show(), m_statusLabel->setText(tr("Pinned p.%1 [%2–%3] of %4 v%5")
                               .arg(page + 1).arg(anchor.start).arg(anchor.end)
                               .arg(QFileInfo(path).fileName()).arg(anchor.sourceVersion));
    emit quotePinned(anchor);
}

void SourcePane::showAnchor(const Anchor &anchor, AnchorStatus status, int matchCount)
{
    QColor color;
    switch (status) {
    case AnchorStatus::Exact:
        m_statusLabel->show(), m_statusLabel->setText(tr("Verified — byte-identical source, characters match at p.%1")
                                   .arg(anchor.page + 1));
        color = Theme::Success; color.setAlpha(120);
        break;
    case AnchorStatus::Relocated:
        m_statusLabel->show(), m_statusLabel->setText(tr("Relocated — source changed; exact text found at p.%1 [%2–%3]")
                                   .arg(anchor.page + 1).arg(anchor.start).arg(anchor.end));
        color = Theme::Warning; color.setAlpha(130);
        break;
    case AnchorStatus::Ambiguous:
        m_statusLabel->show(), m_statusLabel->setText(tr("Ambiguous — %1 matching quotes, not re-anchored").arg(matchCount));
        break;
    case AnchorStatus::Broken:
        m_statusLabel->show(), m_statusLabel->setText(tr("Broken — quote not found in this source: “%1”")
                                   .arg(anchor.text.simplified().left(60)));
        break;
    }
    {
        // Status colour via palette (no stylesheet): red broken, amber ambiguous.
        QPalette pal = m_statusLabel->palette();
        pal.setColor(QPalette::WindowText,
                     status == AnchorStatus::Broken ? Theme::Danger
                     : status == AnchorStatus::Ambiguous ? Theme::Warning
                     : Theme::TextDim);
        m_statusLabel->setPalette(pal);
    }

    const int documentIndex = documentIndexFor(anchor);
    if (documentIndex < 0) {
        m_statusLabel->show(), m_statusLabel->setText(m_statusLabel->text() + tr("  •  source file is not bound to this note"));
        return;
    }
    if (documentIndex != m_index) {
        select(documentIndex);
    }
    const bool placeable = status == AnchorStatus::Exact || status == AnchorStatus::Relocated;

    if (QFileInfo(m_paths.at(documentIndex)).suffix().toLower() == QStringLiteral("pdf")) {
        QPdfPageNavigator *navigator = m_pdfView->pageNavigator();
        if (!placeable) {
            m_pdfView->clearHighlight();
            return;
        }
        const int length = static_cast<int>(anchor.end - anchor.start);
        m_pdfView->setHighlight(anchor.page, static_cast<int>(anchor.start), length, color);
        const QPdfSelection selection = m_pdfDocument->getSelectionAtIndex(
            anchor.page, static_cast<int>(anchor.start), length);
        if (navigator) {
            const QPointF location = selection.boundingRectangle().isEmpty()
                ? QPointF() : selection.boundingRectangle().topLeft() - QPointF(0, 40);
            navigator->jump(anchor.page, location);
        }
    } else if (placeable) {
        const int last = mTextView->document()->characterCount() - 1;
        QTextCursor cursor(mTextView->document());
        cursor.setPosition(qMin(static_cast<int>(anchor.start), last));
        cursor.setPosition(qMin(static_cast<int>(anchor.end), last), QTextCursor::KeepAnchor);
        mTextView->setTextCursor(cursor);
        mTextView->ensureCursorVisible();
    }
}
