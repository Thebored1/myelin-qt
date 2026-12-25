// laycov <pdf> <boxes.tsv>: page areas before and after the detector's displays are known
#include "formulastore.h"
#include "sourceblock.h"
#include "ocr.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QMap>
int main(int c, char **v)
{
    QApplication app(c, v); app.setApplicationName("Myelin Notes"); app.setOrganizationName("Myelin");
    if (!FormulaStore::defaultPath().contains("sandbox")) { puts("refusing: not the sandbox"); return 1; }
    QFile::remove(FormulaStore::defaultPath());
    const QString pdf = QFile::symLinkTarget(v[1]).isEmpty() ? QString(v[1]) : QFile::symLinkTarget(v[1]);
    QFile f(pdf); f.open(QIODevice::ReadOnly); const QByteArray sha = QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256);
    QMap<int, QVector<FormulaRecord>> R; QFile t(v[2]); t.open(QIODevice::ReadOnly);
    for (const QByteArray &l : t.readAll().split('\n')) { const auto p = l.split('\t'); if (p.size() < 5 || !p[0].endsWith("_d")) continue; FormulaRecord r; r.page = p[0].left(3).toInt() - 1; r.kind = "display"; r.latexA = r.latexB = "x"; r.box = QRectF(QPointF(p[1].toDouble(), p[2].toDouble()), QPointF(p[3].toDouble(), p[4].toDouble())); r.index = R[r.page].size(); R[r.page].append(r); }
    auto run = [&](const char *name) {
        QElapsedTimer clock; clock.start(); QString error; bool pending = false; const auto blocks = SourceBlockExtractor::extract(pdf, sha, {}, &error, &pending); const qint64 ms = clock.elapsed();
        QMap<QString, int> where; qsizetype chars = 0; QMap<QString,int> kinds; for (const auto &b : blocks) { if (b.recipe == "ocr") chars += b.text.simplified().size(); ++kinds[b.recipe + "/" + b.kind]; }
        QStringList lost;
        for (auto it = R.cbegin(); it != R.cend(); ++it) for (const auto &r : it.value()) { QString k = "nothing"; for (const auto &b : blocks) { if (b.page != r.page || !b.box.adjusted(-2, -2, 2, 2).contains(r.box.center())) continue; if (b.recipe == "visual") { k = "crop:" + b.kind; break; } k = "prose:" + b.kind; } ++where[k]; if (!k.startsWith("crop") && lost.size() < 25) lost << QString("%1_%2 %3").arg(r.page + 1).arg(int(r.box.top())).arg(k); }
        printf("%s: %lld ms, blocks %d, prose characters %lld%s\n", name, ms, int(blocks.size()), qlonglong(chars), pending ? " PENDING" : ""); for (auto it = where.cbegin(); it != where.cend(); ++it) printf("   %s %d\n", qPrintable(it.key()), it.value()); for (auto it = kinds.cbegin(); it != kinds.cend(); ++it) printf("      [%s %d]\n", qPrintable(it.key()), it.value()); if (lost.size() < 25) puts(qPrintable(lost.join(", ")));
    };
    run("before");
    { FormulaStore s(FormulaStore::defaultPath()); QString e; if (!s.open(&e)) { puts(qPrintable(e)); return 2; } for (auto it = R.cbegin(); it != R.cend(); ++it) s.storePage(sha, it.key(), FormulaModels::recipe(), it.value()); }
    run("after");
}
