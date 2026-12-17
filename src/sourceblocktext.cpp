#include "sourceblock.h"

#include <QFile>
#include <QFileInfo>

#include <zlib.h>

namespace {

QStringList epubEntries(const QByteArray &data)
{
    if (data.size() < 22) return {};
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
    if (eocd < 0) return {};
    auto u16 = [&data](int at) {
        return quint16(static_cast<unsigned char>(data.at(at)))
             | (quint16(static_cast<unsigned char>(data.at(at + 1))) << 8);
    };
    auto u32 = [&data](int at) {
        return quint32(static_cast<unsigned char>(data.at(at)))
             | (quint32(static_cast<unsigned char>(data.at(at + 1))) << 8)
             | (quint32(static_cast<unsigned char>(data.at(at + 2))) << 16)
             | (quint32(static_cast<unsigned char>(data.at(at + 3))) << 24);
    };
    const int count = u16(eocd + 10);
    int offset = int(u32(eocd + 16));
    QStringList names;
    for (int i = 0; i < count && offset >= 0 && offset + 46 <= data.size(); ++i) {
        if (u32(offset) != 0x02014b50u) break;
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
            names.append(QStringLiteral("%1|%2|%3|%4").arg(localOffset, 10, 10, QLatin1Char('0'))
                             .arg(method).arg(compressedSize).arg(name));
        }
        offset += 46 + nameLength + extraLength + commentLength;
    }
    std::sort(names.begin(), names.end());
    return names;
}

QString readEpubEntry(const QByteArray &data, const QString &spec)
{
    const QStringList parts = spec.split(QLatin1Char('|'));
    if (parts.size() != 4) return {};
    const int local = parts.at(0).toInt();
    if (local < 0 || local + 30 > data.size()) return {};
    auto u16 = [&data](int at) {
        return quint16(static_cast<unsigned char>(data.at(at)))
             | (quint16(static_cast<unsigned char>(data.at(at + 1))) << 8);
    };
    auto u32 = [&data](int at) {
        return quint32(static_cast<unsigned char>(data.at(at)))
             | (quint32(static_cast<unsigned char>(data.at(at + 1))) << 8)
             | (quint32(static_cast<unsigned char>(data.at(at + 2))) << 16)
             | (quint32(static_cast<unsigned char>(data.at(at + 3))) << 24);
    };
    if (u32(local) != 0x04034b50u) return {};
    const quint16 method = u16(local + 8);
    const quint32 compressedSize = u32(local + 18);
    const quint16 nameLength = u16(local + 26);
    const quint16 extraLength = u16(local + 28);
    const int start = local + 30 + nameLength + extraLength;
    const QByteArray compressed = data.mid(start, qsizetype(compressedSize));
    QByteArray html;
    if (method == 0) {
        html = compressed;
    } else if (method == 8) {
        html.resize(qsizetype(u32(local + 22) ? u32(local + 22) : compressedSize * 4));
        z_stream stream {};
        if (inflateInit2(&stream, -MAX_WBITS) == Z_OK) {
            stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(compressed.constData()));
            stream.avail_in = uInt(compressed.size());
            stream.next_out = reinterpret_cast<Bytef *>(html.data());
            stream.avail_out = uInt(html.size());
            if (inflate(&stream, Z_FINISH) == Z_STREAM_END) {
                html.resize(qsizetype(stream.total_out));
            } else {
                html.clear();
            }
            inflateEnd(&stream);
        }
    }
    return QString::fromUtf8(html);
}
} // namespace

QString SourceBlockExtractor::sourceContent(const QString &path, bool *plain)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (plain) *plain = false;
    if (suffix == QLatin1String("epub")) {
        // Read the archive once; per-chapter reads used to re-open and
        // re-read the whole file for every entry (O(entries x size)).
        QFile archive(path);
        if (!archive.open(QIODevice::ReadOnly)) return QString();
        const QByteArray data = archive.readAll();
        QString html;
        for (const QString &entry : epubEntries(data)) {
            html += readEpubEntry(data, entry);
        }
        return html;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QString();
    }
    QString text = QString::fromUtf8(file.readAll());
    if (suffix == QLatin1String("html") || suffix == QLatin1String("htm")) {
        return text;
    }
    // Plain text (txt, md, anything else): CRLF normalised so offsets are
    // the same in the view, the blocks and every anchor.
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    if (plain) *plain = true;
    return text;
}
