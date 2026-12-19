#include "sourceblock.h"

#include <QCryptographicHash>
#include <algorithm>

namespace {

void appendU32(QByteArray &out, quint32 value)
{
    out.append(char(value >> 24));
    out.append(char(value >> 16));
    out.append(char(value >> 8));
    out.append(char(value));
}

void appendI32(QByteArray &out, qint32 value)
{
    appendU32(out, static_cast<quint32>(value));
}

} // namespace

QString SourceBlockRules::normalizeForId(const QString &text)
{
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.remove(QChar(0xFFFE));
    normalized.remove(QChar(0x00AD));
    normalized = normalized.normalized(QString::NormalizationForm_C);
    return normalized.simplified();
}

QByteArray SourceBlockRules::makeTextId(const QByteArray &docSha, int page,
                                        const QRectF &box, const QString &text,
                                        quint32 version)
{
    QByteArray canonical = QByteArrayLiteral("myelin.block.text");
    appendU32(canonical, version);
    canonical.append(docSha);
    appendU32(canonical, quint32(page));
    appendI32(canonical, qRound(box.x() * 100.0));
    appendI32(canonical, qRound(box.y() * 100.0));
    appendI32(canonical, qRound(box.width() * 100.0));
    appendI32(canonical, qRound(box.height() * 100.0));
    const QByteArray normalized = normalizeForId(text).toUtf8();
    appendU32(canonical, quint32(normalized.size()));
    canonical.append(normalized);
    return QCryptographicHash::hash(canonical, QCryptographicHash::Sha256);
}

QByteArray SourceBlockRules::makeOcrId(const QByteArray &docSha, int page,
                                       const QRectF &box, const QString &text,
                                       quint32 version)
{
    QByteArray canonical = QByteArrayLiteral("myelin.block.ocr");
    appendU32(canonical, version);
    canonical.append(docSha);
    appendU32(canonical, quint32(page));
    appendI32(canonical, qRound(box.x() * 100.0));
    appendI32(canonical, qRound(box.y() * 100.0));
    appendI32(canonical, qRound(box.width() * 100.0));
    appendI32(canonical, qRound(box.height() * 100.0));
    const QByteArray normalized = normalizeForId(text).toUtf8();
    appendU32(canonical, quint32(normalized.size()));
    canonical.append(normalized);
    return QCryptographicHash::hash(canonical, QCryptographicHash::Sha256);
}

QByteArray SourceBlockRules::makeVisualId(const QByteArray &docSha, int page,
                                          const QRectF &box, const QByteArray &fingerprint,
                                          quint32 version)
{
    QByteArray canonical = QByteArrayLiteral("myelin.block.visual");
    appendU32(canonical, version);
    canonical.append(docSha);
    appendU32(canonical, quint32(page));
    appendI32(canonical, qRound(box.x() * 100.0));
    appendI32(canonical, qRound(box.y() * 100.0));
    appendI32(canonical, qRound(box.width() * 100.0));
    appendI32(canonical, qRound(box.height() * 100.0));
    appendU32(canonical, quint32(fingerprint.size()));
    canonical.append(fingerprint);
    return QCryptographicHash::hash(canonical, QCryptographicHash::Sha256);
}

namespace SourceBlockRules {

AnchorMigration migrateAnchorToBlocks(const Anchor &anchor, const QVector<SourceBlock> &activeBlocks)
{
    // Same bytes (the caller checks the hash), so the page offsets are exact
    // coordinates. Nothing is searched: the span is cut at block boundaries,
    // and every piece must equal the quote's characters at the same place
    // (block coordinates and page coordinates agree on the text, or there is
    // no migration). The gaps between blocks may only be whitespace.
    AnchorMigration result;
    const int start = int(anchor.start);
    const int end = int(anchor.end);
    if (anchor.text.isEmpty() || end - start != anchor.text.size()) {
        return result;
    }
    QVector<const SourceBlock *> blocks;
    for (const SourceBlock &block : activeBlocks) {
        if (SourceBlockRules::isTextRecipe(block.recipe) && block.page == anchor.page
            && block.textStart < end && block.textEnd > start) {
            blocks.append(&block);
        }
    }
    std::sort(blocks.begin(), blocks.end(), [](const SourceBlock *a, const SourceBlock *b) {
        return a->textStart < b->textStart;
    });
    QVector<bool> covered(anchor.text.size(), false);
    QVector<Anchor> children;
    for (const SourceBlock *block : std::as_const(blocks)) {
        int s = qMax(start, block->textStart);
        int e = qMin(end, block->textEnd);
        // Whitespace at a cut belongs to no quote fragment.
        while (s < e && anchor.text.at(s - start).isSpace()) ++s;
        while (e > s && anchor.text.at(e - 1 - start).isSpace()) --e;
        if (e <= s) continue;
        const QStringView piece = QStringView(anchor.text).mid(s - start, e - s);
        if (QStringView(block->text).mid(s - block->textStart, e - s) != piece) {
            return result; // the block's text there is not the quote
        }
        for (int k = s; k < e; ++k) covered[k - start] = true;
        Anchor child = anchor;
        child.blockId = block->id;
        child.blockStart = quint32(s - block->textStart);
        child.blockEnd = quint32(e - block->textStart);
        child.text = piece.toString();
        child.start = quint32(s);
        child.end = quint32(e);
        children.append(child);
    }
    for (int k = 0; k < covered.size(); ++k) {
        if (!covered.at(k) && !anchor.text.at(k).isSpace()) {
            return result; // part of the quote lies in no active text block
        }
    }
    if (children.isEmpty()) {
        return result;
    }
    result.children = children;
    result.ok = true;
    return result;
}

} // namespace SourceBlockRules
