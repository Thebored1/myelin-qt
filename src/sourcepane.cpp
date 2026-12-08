#include "sourcepane.h"

#include <QPdfDocument>
#include <QPdfPageNavigator>
#include <QPdfView>

#include "anchor.h"
#include "pdfselectionview.h"
#include "theme.h"

#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QLabel>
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

int DotBar::indexAt(int x) const
{
    int index = -1;
    if (m_expanded && m_count > 0) {
        const int segment = (width() - 8) / m_count;
        index = segment > 0 ? (x - 4) / segment : -1;
    } else {
        index = (x - 8) / 16;
    }
    return (index >= 0 && index < m_count) ? index : -1;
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
            const QString text = QStringLiteral("%1  %2").arg(i + 1).arg(name);
            painter.setPen(active ? palette().color(QPalette::HighlightedText)
                                   : palette().color(QPalette::Text));
            painter.drawText(rect.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft,
                             metrics.elidedText(text, Qt::ElideRight, rect.width() - 8));
        }
        return;
    }

    for (int i = 0; i < m_count; ++i) {
        const int x = 8 + i * 16;
        const int y = height() / 2;
        const bool active = (i == m_current);

        if (i == m_hovered && i < m_labels.size() && !m_labels.at(i).isEmpty()) {
            const QFontMetrics metrics(font());
            const int width = metrics.horizontalAdvance(m_labels.at(i)) + 24;
            const QRect pill(x - 6, 2, width, height() - 4);
            painter.setPen(QPen(palette().color(QPalette::Highlight), 1));
            painter.setBrush(palette().color(QPalette::Window));
            painter.drawRoundedRect(pill, 8, 8);
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(pill, Qt::AlignVCenter | Qt::AlignLeft,
                             QStringLiteral("%1  %2").arg(i + 1).arg(m_labels.at(i)));
        } else {
            painter.setPen(Qt::NoPen);
            painter.setBrush(active ? palette().color(QPalette::Highlight)
                                     : palette().color(QPalette::Mid));
            const int radius = active ? 5 : 4;
            painter.drawEllipse(QPoint(x, y), radius, radius);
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
            m_statusLabel->setText(tr("Selected on p.%1: “%2”  (Ctrl+C copies, Pin quote anchors)")
                                       .arg(page + 1).arg(text.simplified().left(60)));
        });
    m_pdfView->setPinCallback([this] { pinQuote(); });
    m_pdfView->setPageMode(QPdfView::PageMode::MultiPage);
    m_pdfView->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    mTextView->setOpenExternalLinks(true);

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
    auto *chip = new QLabel(tr("Sources"), header);
    chip->setObjectName(QStringLiteral("TabChip"));
    buttons->addWidget(chip);
    buttons->addStretch(1);
    buttons->addWidget(m_addButton);
    buttons->addWidget(m_removeButton);
    buttons->addWidget(m_pinButton);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 6);
    layout->setSpacing(6);
    layout->addWidget(header);
    auto *statusRow = new QHBoxLayout;
    statusRow->setContentsMargins(8, 0, 8, 0);
    statusRow->addWidget(m_statusLabel);
    layout->addLayout(statusRow);
    layout->addWidget(m_stack, 1);
    m_dots->setContentsMargins(8, 0, 8, 0);
    layout->addWidget(m_dots);

    connect(m_addButton, &QPushButton::clicked, this, &SourcePane::addDocument);
    connect(m_removeButton, &QPushButton::clicked, this, &SourcePane::removeCurrent);
    connect(m_pinButton, &QPushButton::clicked, this, &SourcePane::pinQuote);
    connect(m_dots, &DotBar::clicked, this, &SourcePane::select);

    m_removeButton->hide();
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
    m_pinButton->setVisible(hasDocuments);
    m_dots->setVisible(hasDocuments);
    m_statusLabel->setVisible(hasDocuments);
    if (!hasDocuments) {
        m_statusLabel->clear();
    }

    if (m_index >= 0) {
        select(m_index);
    }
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
    if (path.isEmpty()) {
        return;
    }
    if (!m_paths.contains(path)) {
        m_paths.append(path);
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

    const QString path = m_paths.at(index);
    const QString suffix = QFileInfo(path).suffix().toLower();

    m_pdfQuote.clear();
    m_shaCache.remove(path); // re-hash on open: the file may have changed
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
    auto it = m_shaCache.constFind(path);
    if (it != m_shaCache.constEnd()) {
        return *it;
    }
    const QByteArray sha = AnchorResolver::fileSha256(path);
    m_shaCache.insert(path, sha);
    return sha;
}

void SourcePane::setKnownAnchors(const QVector<Anchor> &anchors)
{
    m_versions.clear();
    m_shaCache.clear();
    for (const Anchor &anchor : anchors) {
        m_versions[anchor.sourceUri][anchor.sourceSha256] = anchor.sourceVersion;
    }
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
    if (QFileInfo(path).suffix().toLower() == QStringLiteral("pdf")) {
        return AnchorResolver::resolvePdf(anchor, m_pdfDocument, currentSha);
    }
    return AnchorResolver::resolve(anchor, mTextView->toPlainText(), currentSha);
}

void SourcePane::pinQuote()
{
    if (m_index < 0 || m_index >= m_paths.size()) {
        return;
    }

    const QString path = m_paths.at(m_index);
    m_shaCache.remove(path);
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

    m_statusLabel->setText(tr("Pinned p.%1 [%2–%3] of %4 v%5")
                               .arg(page + 1).arg(anchor.start).arg(anchor.end)
                               .arg(QFileInfo(path).fileName()).arg(anchor.sourceVersion));
    emit quotePinned(anchor);
}

void SourcePane::showAnchor(const Anchor &anchor, AnchorStatus status, int matchCount)
{
    QColor color;
    switch (status) {
    case AnchorStatus::Exact:
        m_statusLabel->setText(tr("Verified — byte-identical source, characters match at p.%1")
                                   .arg(anchor.page + 1));
        color = Theme::Success; color.setAlpha(120);
        break;
    case AnchorStatus::Relocated:
        m_statusLabel->setText(tr("Relocated — source changed; exact text found at p.%1 [%2–%3]")
                                   .arg(anchor.page + 1).arg(anchor.start).arg(anchor.end));
        color = Theme::Warning; color.setAlpha(130);
        break;
    case AnchorStatus::Ambiguous:
        m_statusLabel->setText(tr("Ambiguous — %1 matching quotes, not re-anchored").arg(matchCount));
        break;
    case AnchorStatus::Broken:
        m_statusLabel->setText(tr("Broken — quote not found in this source: “%1”")
                                   .arg(anchor.text.simplified().left(60)));
        break;
    }
    m_statusLabel->setStyleSheet(status == AnchorStatus::Broken
                                     ? QStringLiteral("color:%1;border-color:%1;").arg(Theme::Danger.name())
                                 : status == AnchorStatus::Ambiguous
                                     ? QStringLiteral("color:%1;").arg(Theme::Warning.name())
                                     : QString());

    const int documentIndex = documentIndexFor(anchor);
    if (documentIndex < 0) {
        m_statusLabel->setText(m_statusLabel->text() + tr("  •  source file is not bound to this note"));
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
