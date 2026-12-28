#include "sourcelibrary.h"

#include "anchor.h"
#include "theme.h"

#include <QFileInfo>
#include <QFontMetrics>
#include <QHash>
#include <QListWidget>
#include <QPainter>
#include <QSignalBlocker>

#include <algorithm>

namespace SourceLibrary {

QByteArray signature(const QVector<Use> &uses)
{
    // Paths are private copies (stable per work); titles change the display.
    QByteArray key;
    key.reserve(uses.size() * 96);
    for (const Use &use : uses) {
        key += use.workId.toUtf8();
        key += '\x1f';
        key += use.path.toUtf8();
        key += '\x1f';
        key += use.workTitle.toUtf8();
        key += '\x1f';
        key += use.label.toUtf8();
        key += '\x1e';
    }
    return key;
}

QVector<Entry> build(const QVector<Use> &uses, const std::atomic<bool> *cancelled)
{
    QHash<QByteArray, int> bySha;
    QVector<Entry> entries;
    // Hash each distinct path once even if several uses share it.
    QHash<QString, QByteArray> shaForPath;
    for (const Use &use : uses) {
        if (cancelled && cancelled->load()) return {};
        if (use.path.isEmpty()) continue;
        auto known = shaForPath.constFind(use.path);
        QByteArray sha;
        if (known != shaForPath.constEnd()) {
            sha = *known;
        } else {
            sha = AnchorResolver::cachedFileSha256(use.path); // stat + cache hit
            shaForPath.insert(use.path, sha);
        }
        if (sha.isEmpty()) continue; // missing / unreadable copy
        const QFileInfo fileInfo(use.path);
        int index = bySha.value(sha, -1);
        if (index < 0) {
            index = int(entries.size());
            bySha.insert(sha, index);
            Entry entry;
            entry.sha = sha;
            entry.suffix = fileInfo.suffix().toLower();
            entries.append(entry);
        }
        Entry &entry = entries[index];
        const QDateTime modified = fileInfo.lastModified();
        if (modified.isValid()
            && (!entry.modified.isValid() || modified > entry.modified)) {
            entry.modified = modified;
        }
        if (!entry.paths.contains(use.path)) entry.paths.append(use.path);
        if (use.kind != WorkKind::Document && !use.workId.isEmpty()
            && !entry.workIds.contains(use.workId)) {
            entry.workIds.append(use.workId);
            entry.workTitles.append(use.workTitle);
        }
        // Prefer a real title (paper metadata / document title) over a
        // file name; the first one seen wins so the name is stable.
        if (entry.name.isEmpty() && !use.label.trimmed().isEmpty()) entry.name = use.label.simplified();
    }
    for (Entry &entry : entries) {
        if (entry.name.isEmpty() && !entry.paths.isEmpty()) {
            entry.name = QFileInfo(entry.paths.first()).completeBaseName();
        }
    }
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        if (a.workIds.size() != b.workIds.size()) return a.workIds.size() > b.workIds.size();
        const int byName = a.name.compare(b.name, Qt::CaseInsensitive);
        if (byName != 0) return byName < 0;
        return a.sha < b.sha; // deterministic order for equal names
    });
    return entries;
}

namespace {

QString kindTag(const QString &suffix)
{
    if (suffix == QLatin1String("pdf")) return QStringLiteral("PDF");
    if (suffix == QLatin1String("png") || suffix == QLatin1String("jpg")
        || suffix == QLatin1String("jpeg") || suffix == QLatin1String("gif")
        || suffix == QLatin1String("webp") || suffix == QLatin1String("bmp")
        || suffix == QLatin1String("tif") || suffix == QLatin1String("tiff")) {
        return QStringLiteral("IMG");
    }
    if (suffix == QLatin1String("epub")) return QStringLiteral("EPUB");
    if (suffix == QLatin1String("html") || suffix == QLatin1String("htm")) return QStringLiteral("HTML");
    if (suffix == QLatin1String("txt") || suffix == QLatin1String("md")) return QStringLiteral("TXT");
    return suffix.isEmpty() ? QStringLiteral("FILE") : suffix.left(4).toUpper();
}

} // namespace

void populate(QListWidget *list, const QVector<Entry> &entries, const QByteArray &selectedSha)
{
    const QSignalBlocker block(list);
    list->setUpdatesEnabled(false);
    list->clear();
    for (const Entry &entry : entries) {
        auto *item = new QListWidgetItem(entry.name, list);
        item->setData(ShaRole, entry.sha);
        item->setData(CountRole, int(entry.workIds.size()));
        item->setData(KindRole, kindTag(entry.suffix));
        QStringList usedBy;
        for (int i = 0; i < entry.workTitles.size() && i < 8; ++i) {
            usedBy.append(QStringLiteral("  · ") + entry.workTitles.at(i));
        }
        if (entry.workTitles.size() > 8) {
            usedBy.append(QObject::tr("  · and %1 more").arg(entry.workTitles.size() - 8));
        }
        item->setToolTip(QObject::tr("%1\nUsed by %n work(s):", nullptr, int(entry.workIds.size()))
                             .arg(entry.name)
                         + QLatin1Char('\n') + usedBy.join(QLatin1Char('\n'))
                         + QObject::tr("\n\nSHA-256 %1…").arg(QString::fromLatin1(entry.sha.toHex().left(12))));
        if (!selectedSha.isEmpty() && entry.sha == selectedSha) list->setCurrentItem(item);
    }
    list->setUpdatesEnabled(true);
}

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
        painter->setBrush(selected ? Theme::Surface : Theme::Hover);
        painter->drawRoundedRect(QRectF(r), Theme::RadiusCard, Theme::RadiusCard);
    }
    // Kind tag (PDF / IMG / …) small, beside the name.
    QFont kindFont(Theme::InterfaceFamily);
    kindFont.setPixelSize(9);
    painter->setFont(kindFont);
    painter->setPen(Theme::TextMuted);
    const QRect tagRect(r.left() + 6, r.top(), 30, r.height());
    painter->drawText(tagRect, Qt::AlignCenter, index.data(KindRole).toString());
    // Count of works on the right.
    const int count = index.data(CountRole).toInt();
    QFont countFont(Theme::InterfaceFamily);
    countFont.setPixelSize(11);
    painter->setFont(countFont);
    const QString countText = QString::number(count);
    const int countWidth = QFontMetrics(countFont).horizontalAdvance(countText);
    const QRect countRect(r.right() - 10 - countWidth, r.top(), countWidth, r.height());
    painter->drawText(countRect, Qt::AlignRight | Qt::AlignVCenter, countText);
    // Name, elided between the tag and the count.
    QFont nameFont = option.font;
    nameFont.setPixelSize(13);
    painter->setFont(nameFont);
    painter->setPen(selected || hover ? Theme::Text : Theme::TextDim);
    const QRect nameRect(tagRect.right() + 6, r.top(), countRect.left() - tagRect.right() - 14,
                         r.height());
    const QString name = QFontMetrics(nameFont).elidedText(index.data(Qt::DisplayRole).toString(),
                                                           Qt::ElideRight, nameRect.width());
    painter->drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter, name);
    painter->restore();
}

QSize Delegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const
{
    return QSize(option.rect.width(), 30);
}

} // namespace SourceLibrary
