// flow <pdf> <seconds>: the real window, a new note with this source, reading view on; reports what ends up on the page
#include "mainwindow.h"
#include "sourcepane.h"
#include "liquidview.h"
#include "formulaindex.h"
#include "formulastore.h"
#include "sourceblock.h"
#include "theme.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QScrollBar>
#include <QTemporaryDir>
int main(int c, char **v)
{
    QTemporaryDir data; qputenv("MYELIN_DISABLE_PARAGRAPH_INDEX", "1"); qputenv("XDG_DATA_HOME", data.path().toUtf8()); qputenv("XDG_CACHE_HOME", data.filePath("cache").toUtf8()); qputenv("HOME", data.path().toUtf8()); qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(c, v); app.setApplicationName("Myelin Notes"); app.setOrganizationName("Myelin"); Theme::apply(app);
    MainWindow w; w.resize(1360, 860); w.show(); w.showNoteScreen(); app.processEvents();
    auto *pane = w.findChild<SourcePane *>(); auto *index = w.findChild<FormulaIndex *>(); auto *blocks = w.findChild<SourceBlockIndex *>(); LiquidView *view = pane->findChild<LiquidView *>();
    if (!index || !blocks || !view) { puts("missing parts"); return 1; }
    QElapsedTimer t; t.start(); bool done = false; int ready = 0;
    QObject::connect(index, &FormulaIndex::unavailable, [](const QString &r) { printf("UNAVAILABLE %s\n", qPrintable(r)); });
    QObject::connect(index, &FormulaIndex::finished, [&](const QString &, const QByteArray &) { done = true; printf("%6.1fs all pages read\n", t.elapsed() / 1000.0); });
    auto report = [&](const char *what) { int crops = 0, withText = 0, prose = 0; for (int i = 0; i < view->blocks().size(); ++i) { const auto &b = view->blocks().at(i); if (b.recipe != "visual") { ++prose; continue; } ++crops; if (view->cropText(i).contains("$$")) ++withText; } const auto p = view->topPosition(); printf("%6.1fs %s: %d prose blocks, %d crops, %d crops with a formula, top page %d y %.0f, flags %d\n", t.elapsed() / 1000.0, what, prose, crops, withText, p.page, p.y, view->formulaFlagCount()); };
    QObject::connect(blocks, &SourceBlockIndex::blocksReady, &w, [&](const QString &, const QByteArray &, const QVector<SourceBlock> &b) { ++ready; printf("%6.1fs layout %d ready (%d blocks)\n", t.elapsed() / 1000.0, ready, int(b.size())); QMetaObject::invokeMethod(&w, [&] { report("shown"); }, Qt::QueuedConnection); });
    QMetaObject::invokeMethod(&w, "createNote", Qt::DirectConnection); app.processEvents(); pane->addDocumentPath(v[1]); pane->setLiquidMode(true);
    bool scrolled = false; qint64 end = -1;
    while (t.elapsed() < atoi(v[2]) * 1000) { app.processEvents(QEventLoop::AllEvents, 50); if (!scrolled && !view->blocks().isEmpty()) { scrolled = true; view->verticalScrollBar()->setValue(view->verticalScrollBar()->maximum() / 3); report("scrolled a third down"); } if (done && end < 0) end = t.elapsed() + 8000; if (end > 0 && t.elapsed() > end) break; }
    report("end"); for (int i = 0; i < view->blocks().size(); ++i) { const auto &b = view->blocks().at(i); if (b.recipe == "visual") printf("  p%d %-8s %s\n", b.page, qPrintable(b.kind), qPrintable(view->cropText(i).replace('\n', ' ').left(110))); }
}
