#include <QRawFont>
#include "markdowneditor.h"
#include "theme.h"
#include "windowchrome.h"
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QMainWindow>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextLayout>
#include <QTextTable>
#include <QTextFrame>
#include <QTest>
#include <QWheelEvent>
#include <cstdio>
using I=MarkdownEditor::Inline; using B=MarkdownEditor::BlockStyle;
// Toolbar / shortcut formatting: every action must produce exactly the
// Markdown a person would type.
static int fails=0;
static MarkdownEditor *E;
static void setup(const QString&src){ E->setMarkdownSource(src); QApplication::processEvents(); }
// select text `what` (occurrence) on the line containing it; empty `what` = caret at index `caretIn`
static void select(const QString &line, int a, int b){ QTextCursor c(E->document());
 for(QTextBlock bl=E->document()->begin(); bl.isValid(); bl=bl.next()) if(bl.text().contains(line)){ c=QTextCursor(bl); break; }
 E->setTextCursor(c); QApplication::processEvents(); // makes the line raw
 for(QTextBlock bl=E->document()->begin(); bl.isValid(); bl=bl.next()) if(bl.text().contains(line)){ QTextCursor s(bl); s.setPosition(bl.position()+a); s.setPosition(bl.position()+b,QTextCursor::KeepAnchor); E->setTextCursor(s); break; }
 QApplication::processEvents(); }
// Everything the layout depends on, one line per block: text, block and
// char formats, and the table a block sits in.
static QMap<int,QVariant> props(const QTextFormat&f){ auto m=f.properties(); m.remove(QTextFormat::ObjectIndex); return m; } // object numbers are internal ids
static QString dumpDocument(){ QStringList out; int i=0;
 for(QTextBlock bl=E->document()->begin(); bl.isValid(); bl=bl.next(), ++i){
   QString line; QDebug d(&line); d.nospace();
   d<<i<<" "<<bl.text()<<" B"<<props(bl.blockFormat())<<" C"<<props(bl.charFormat());
   for(auto it=bl.begin(); !it.atEnd(); ++it) d<<" F"<<it.fragment().length()<<props(it.fragment().charFormat());
   if(QTextTable*t=QTextCursor(bl).currentTable()){ const QTextTableCell c=t->cellAt(QTextCursor(bl)); d<<" T"<<c.row()<<c.column()<<props(t->format())<<props(c.format()); }
   out<<line; }
 return out.join('\n'); }
static void check(const char*name,const QString&expect){ const QString got=E->markdownSource(); bool ok=got==expect; if(!ok) fails++;
 printf("%s %-34s %s\n", ok?"ok  ":"FAIL", name, ok?"":qPrintable(QString("\n      got:    %1\n      expect: %2").arg(QString(got).replace('\n',"\\n"), QString(expect).replace('\n',"\\n")))); }
int main(int c,char**v){qputenv("QT_QPA_PLATFORM","offscreen");QApplication a(c,v);Theme::apply(a); MarkdownEditor e; E=&e; e.resize(700,500); e.show();
 setup("hello world"); select("hello",8,8); e.toggleInline(I::Bold); check("bold word at caret","hello **world**");
 auto st=e.formatState(); printf("%s state shows bold inside\n", st.bold?"ok  ":"FAIL"); if(!st.bold) fails++;
 e.toggleInline(I::Bold); check("bold again removes it","hello world");
 setup("hello world"); select("hello",0,5); e.toggleInline(I::Italic); check("italic selection","*hello* world");
 e.toggleInline(I::Bold); check("bold on top of italic","***hello*** world");
 e.toggleInline(I::Italic); check("remove italic keeps bold","**hello** world");
 setup("hello world"); select("hello",6,11); e.toggleInline(I::Strike); check("strike","hello ~~world~~");
 setup("call foo now"); select("call",5,8); e.toggleInline(I::Code); check("inline code","call `foo` now");
 setup("x **bold** y"); select("bold",2,10); e.toggleInline(I::Bold); check("selection incl. markers unwraps","x bold y");
 setup("- item one"); select("item",2,10); e.toggleInline(I::Bold); check("bold skips list marker","- **item one**");
 setup("Title"); select("Title",2,2); e.setBlockStyle(B::Heading,2); check("heading 2","## Title");
 e.setBlockStyle(B::Heading,2); check("heading 2 again -> text","Title");
 setup("## Title"); select("Title",4,4); e.setBlockStyle(B::Heading,1); check("h2 -> h1","# Title");
 setup("a\nb\nc"); { QTextCursor cur(e.document()); e.setTextCursor(cur); QApplication::processEvents(); QTextCursor s(e.document()); s.setPosition(0); s.movePosition(QTextCursor::End,QTextCursor::KeepAnchor); e.setTextCursor(s); QApplication::processEvents(); }
 e.setBlockStyle(B::Bullet); check("bullets on 3 lines","- a\n- b\n- c");
 { QTextCursor s(e.document()); s.setPosition(0); s.movePosition(QTextCursor::End,QTextCursor::KeepAnchor); e.setTextCursor(s); QApplication::processEvents(); }
 e.setBlockStyle(B::Numbered); check("bullets -> numbered","1. a\n2. b\n3. c");
 { QTextCursor s(e.document()); s.setPosition(0); s.movePosition(QTextCursor::End,QTextCursor::KeepAnchor); e.setTextCursor(s); QApplication::processEvents(); }
 e.setBlockStyle(B::Numbered); check("numbered again -> text","a\nb\nc");
 setup("buy milk"); select("buy",0,0); e.setBlockStyle(B::Task); check("checklist","- [ ] buy milk");
 setup("wise words"); select("wise",0,0); e.setBlockStyle(B::Quote); check("quote","> wise words");
 setup("see docs here"); select("see",4,8); e.insertLink("https://x.org"); check("link from selection","see [docs](https://x.org) here");
 setup("x = 1"); select("x =",0,0); e.insertCodeBlock(); check("code block around line","```\nx = 1\n```");
 setup("intro"); select("intro",5,5); e.insertTable(1,2); check("table after line","intro\n\n| Column 1 | Column 2 |\n|---|---|\n|  |  |");
 setup("intro"); select("intro",5,5); e.insertHorizontalRule(); check("divider","intro\n\n---\n");
 setup("hello world"); select("hello",8,8); e.toggleInline(I::Bold); QTest::keyClick(&e,Qt::Key_Z,Qt::ControlModifier); a.processEvents(); check("undo reverts bold","hello world");
 { // Editing a code fence must not change any line's height or font.
   const QString src="intro\n\n```r\nlibrary(lme4)\n# random intercept\nm1 <- lmer(Reaction ~ Days)\n```\n\noutro";
   setup(src); select("intro",0,0);
   const qreal outside=e.document()->size().height();
   select("library",3,3);
   const qreal inside=e.document()->size().height();
   bool hashVisible=false, sameFont=true; QString family;
   for(QTextBlock bl=e.document()->begin(); bl.isValid(); bl=bl.next()){
     if(bl.text().contains("random")){ QTextCursor cc(bl); cc.setPosition(bl.position()+1); hashVisible=cc.charFormat().foreground().color().alpha()>0 && cc.charFormat().fontPointSize()!=1; }
     if(bl.text().contains("library")||bl.text().contains("lmer")){ QTextCursor cc(bl); cc.setPosition(bl.position()+1); const QString f=cc.charFormat().fontFamilies().toStringList().value(0); if(family.isEmpty()) family=f; else if(f!=family) sameFont=false; } }
   const bool ok=qAbs(outside-inside)<0.5 && hashVisible && sameFont && !family.isEmpty();
   if(!ok) fails++;
   printf("%s fence edit keeps layout (%.1f vs %.1f, # visible %d, mono %d)\n", ok?"ok  ":"FAIL", outside, inside, hashVisible, sameFont&&!family.isEmpty()); }
 { // No block changes height when the caret enters it.
   const QString src="# Heading one\n\nSome *body* text with **bold**.\n\n## Heading two\n\n- item a\n- item b\n  - nested\n\n1. first\n2. second\n\n- [ ] task\n\n> quoted line\n\n    indented code\n\n```\ncode # x\n```\n\nlast";
   setup(src); { QTextCursor cc(e.document()); cc.movePosition(QTextCursor::End); e.setTextCursor(cc); a.processEvents(); }
   const QStringList probes{"Heading one","body","Heading two","item a","nested","first","task","quoted","indented","code # x","last"};
   QVector<qreal> heights; for(const QString&pr:probes){ select(pr,1,1); heights.append(e.document()->size().height()); }
   bool same=true; QString detail; for(int i=0;i<heights.size();++i){ if(qAbs(heights[i]-heights[0])>0.5) same=false; detail+=QString("%1=%2 ").arg(probes[i]).arg(heights[i]); }
   if(!same) fails++;
   printf("%s every block keeps its height while edited%s%s\n", same?"ok  ":"FAIL", same?"":": ", same?"":qPrintable(detail)); }
 { // The prose measure is a fixed pixel width shared with the liquid view,
   // independent of the desktop font. Notes are Noto Mono, with a bold of its
   // own (Qt never thickens a fixed-width face), and code is JetBrains Mono.
   setup("intro"); e.resize(900,500); a.processEvents();
   bool measureOk=qAbs(e.readingColumnWidth()-Theme::ReadingColumnPx)<0.5
       && QFontInfo(e.font()).family()==QLatin1String("Noto Mono");
   QFont bold=e.font(); bold.setBold(true);
   const bool facesOk=QRawFont::fromFont(bold).weight()>=QFont::Bold
       && QRawFont::fromFont(bold).familyName()==QLatin1String("Noto Mono")
       && QFontInfo(QFont(Theme::CodeFamily)).family()==QLatin1String("JetBrains Mono");
   if(!facesOk) fails++;
   printf("%s notes have a real bold and code its own face\n", facesOk?"ok  ":"FAIL");
   if(!measureOk) fails++;
   printf("%s prose measure is %.0f px in Noto Mono (%.1f)\n",
          measureOk?"ok  ":"FAIL", Theme::ReadingColumnPx, e.readingColumnWidth()); }
 { // Prose wraps inside the measure; on a narrow pane it wraps to the pane.
   setup("intro\n\n"+QString("word ").repeated(400)); e.resize(900,500); a.processEvents();
   auto paraLines=[&](){ for(QTextBlock b=e.document()->begin();b.isValid();b=b.next()) if(b.text().contains("word word word")) return b; return QTextBlock(); };
   QTextBlock para=paraLines(); qreal widest=0;
   if(para.isValid()) for(int i=0;i<para.layout()->lineCount();++i) widest=qMax(widest,para.layout()->lineAt(i).naturalTextWidth());
   const bool wrapped=para.isValid() && para.layout()->lineCount()>1 && widest<=e.readingColumnWidth()+1;
   e.resize(320,500); a.processEvents(); para=paraLines(); qreal narrowWidest=0;
   if(para.isValid()) for(int i=0;i<para.layout()->lineCount();++i) narrowWidest=qMax(narrowWidest,para.layout()->lineAt(i).naturalTextWidth());
   const bool narrow=para.isValid() && narrowWidest<=e.viewport()->width()-47;
   e.resize(900,500); a.processEvents();
   const bool ok=wrapped && narrow;
   if(!ok) fails++;
   printf("%s prose wraps at 70ch, narrows to the pane (%.1f / %.1f)\n",
          ok?"ok  ":"FAIL", widest, narrowWidest); }
 { // A long fenced line, a wide table and indented code do not wrap; each
   // scrolls horizontally in its own block.
   const QString fenced="FENCED_TOKEN_"+QString("x").repeated(240);
   const QString indented="INDENTED_TOKEN_"+QString("y").repeated(240);
   const QString wide=QString("WIDE_CELL ").repeated(28);
   // Eight wrapping columns: even at their minimum width they overflow a
   // 700 px pane, so this table must scroll; its cells wrap, not stretch.
   QString header="|", rule="|", row="|";
   for(int c=0;c<8;++c){ header+=" "+wide+" |"; rule+="---|"; row+=" x |"; }
   const QString src="intro\n\n```cpp\n"+fenced+"\n```\n\n"+header+"\n"+rule+"\n"+row+"\n\n    "+indented+"\n\nafter";
   setup(src); e.resize(700,700); a.processEvents();
   QTextTable *code=nullptr,*table=nullptr,*indent=nullptr;
   for(QTextBlock b=e.document()->begin();b.isValid();b=b.next()){
     QTextTable*t=QTextCursor(b).currentTable(); if(!t) continue;
     if(b.text().contains("FENCED_TOKEN")) code=t;
     if(b.text().contains("INDENTED_TOKEN")) indent=t;
     if(b.text().contains("WIDE_CELL")) table=t;
   }
   auto noWrap=[&](QTextTable*t,const QString&token){ if(!t) return false; for(QTextBlock b=e.document()->begin();b.isValid();b=b.next()) if(b.text().contains(token) && QTextCursor(b).currentTable()==t) return b.layout() && b.layout()->lineCount()==1; return false; };
   bool wideEnough = code && table && indent
       && e.document()->documentLayout()->frameBoundingRect(code).width()>e.viewport()->width()-48
       && e.document()->documentLayout()->frameBoundingRect(indent).width()>e.viewport()->width()-48;
   auto wraps=[&](QTextTable*t,const QString&token){ if(!t) return false; for(QTextBlock b=e.document()->begin();b.isValid();b=b.next()) if(b.text().contains(token) && QTextCursor(b).currentTable()==t) return b.layout() && b.layout()->lineCount()>1; return false; };
   bool noWrapOk=noWrap(code,"FENCED_TOKEN") && noWrap(indent,"INDENTED_TOKEN") && wraps(table,"WIDE_CELL");
   auto scroll=[&](QTextTable*t){ if(!t) return false; QTextCursor c=t->cellAt(0,0).firstCursorPosition(); QRect cr=e.cursorRect(c); QPoint at=cr.topLeft()+QPoint(70,4); const qreal before=t->format().leftMargin(); QWheelEvent ev(QPointF(at),e.viewport()->mapToGlobal(at),QPoint(),QPoint(0,-120),Qt::NoButton,Qt::ShiftModifier,Qt::NoScrollPhase,false); QApplication::sendEvent(e.viewport(),&ev); a.processEvents(); return t->format().leftMargin()<before-0.5; };
   const bool codeScroll=scroll(code), tableScroll=scroll(table);
   bool clickOk=true;
   auto click=[&](QTextTable*t,int dy){ if(!t) return false; QTextCursor c=t->cellAt(0,0).firstCursorPosition(); QRect cr=e.cursorRect(c); QPoint at=cr.topLeft()+QPoint(70,dy); QMouseEvent press(QEvent::MouseButtonPress,at,e.viewport()->mapToGlobal(at),Qt::LeftButton,Qt::LeftButton,{}); QApplication::sendEvent(e.viewport(),&press); QMouseEvent rel(QEvent::MouseButtonRelease,at,e.viewport()->mapToGlobal(at),Qt::LeftButton,Qt::NoButton,{}); QApplication::sendEvent(e.viewport(),&rel); a.processEvents(); return e.textCursor().currentTable()!=nullptr; };
   clickOk = click(table,4);
   clickOk = clickOk && (click(code,20) || e.textCursor().block().text().contains("FENCED_TOKEN"));
   const bool ok=wideEnough && noWrapOk && codeScroll && tableScroll && clickOk;
   if(!ok) fails++;
   printf("%s code stays unwrapped, table cells wrap, both scroll when too wide (%d/%d/%d/%d/%d)\n",ok?"ok  ":"FAIL",wideEnough,noWrapOk,codeScroll,tableScroll,clickOk); }
 { // A click lands in the cell under the pointer, before and after the
   // table is scrolled sideways (the scroll is a layout margin, so Qt's own
   // hit test already sees it; it must not be corrected twice).
   QString header="|", rule="|", row1="|";
   for(int c=0;c<8;++c){ header+=QString(" H%1 %2 |").arg(c).arg(QString("head ").repeated(12)); rule+="---|"; row1+=QString(" C%1 |").arg(c); }
   setup("intro\n\n"+header+"\n"+rule+"\n"+row1+"\n\nafter"); e.resize(900,600); a.processEvents();
   QTextTable *t=nullptr;
   for(QTextBlock b=e.document()->begin();b.isValid();b=b.next()) if(QTextCursor(b).currentTable()){ t=QTextCursor(b).currentTable(); break; }
   auto clickCell=[&](int col){ QTextCursor c=t->cellAt(1,col).firstCursorPosition(); QPoint at=e.cursorRect(c).center()+QPoint(2,0);
     QMouseEvent press(QEvent::MouseButtonPress,at,e.viewport()->mapToGlobal(at),Qt::LeftButton,Qt::LeftButton,{}); QApplication::sendEvent(e.viewport(),&press);
     QMouseEvent rel(QEvent::MouseButtonRelease,at,e.viewport()->mapToGlobal(at),Qt::LeftButton,Qt::NoButton,{}); QApplication::sendEvent(e.viewport(),&rel); a.processEvents();
     QTextTable *ct=e.textCursor().currentTable(); return ct ? ct->cellAt(e.textCursor()).column() : -1; };
   int got0=-9,got1=-9,got2=-9; bool scrolled=false;
   if(t){ got0=clickCell(0); got1=clickCell(1);
     QPoint at=e.cursorRect(t->cellAt(1,0).firstCursorPosition()).center();
     for(int k=0;k<8;++k){ QWheelEvent ev(QPointF(at),e.viewport()->mapToGlobal(at),QPoint(),QPoint(0,-120),Qt::NoButton,Qt::ShiftModifier,Qt::NoScrollPhase,false); QApplication::sendEvent(e.viewport(),&ev); }
     a.processEvents(); scrolled=t->format().leftMargin()<-400; got2=clickCell(2); }
   const bool ok=t && got0==0 && got1==1 && got2==2 && scrolled;
   if(!ok) fails++;
   printf("%s clicks land in the cell under the pointer (%d %d %d, scrolled %d)\n",ok?"ok  ":"FAIL",got0,got1,got2,scrolled); }
 { // Vertical scrolling over a table moves the page, never the table;
   // a horizontal swipe moves the table.
   QString header="|", rule="|", row1="|";
   for(int c=0;c<8;++c){ header+=QString(" H%1 %2 |").arg(c).arg(QString("head ").repeated(12)); rule+="---|"; row1+=QString(" C%1 |").arg(c); }
   QString src="intro\n\n"+header+"\n"+rule+"\n"+row1+"\n\n"; for(int i=0;i<80;++i) src+=QString("line %1\n\n").arg(i);
   setup(src); e.resize(900,400); a.processEvents();
   QTextTable *t=nullptr;
   for(QTextBlock b=e.document()->begin();b.isValid();b=b.next()) if(QTextCursor(b).currentTable()){ t=QTextCursor(b).currentTable(); break; }
   bool ok=false;
   if(t){ QPoint at=e.cursorRect(t->cellAt(1,0).firstCursorPosition()).center();
     const qreal m0=t->format().leftMargin(); const int v0=e.verticalScrollBar()->value();
     auto wheel=[&](QPoint pixels, QPoint angle){ QWheelEvent ev(QPointF(at),e.viewport()->mapToGlobal(at),pixels,angle,Qt::NoButton,{},Qt::NoScrollPhase,false); QApplication::sendEvent(e.viewport(),&ev); a.processEvents(); };
     wheel(QPoint(0,-40),QPoint(0,-120));          // trackpad / wheel down
     const bool pageMoved=e.verticalScrollBar()->value()>v0, tableStill=qAbs(t->format().leftMargin()-m0)<0.5;
     at=e.cursorRect(t->cellAt(1,0).firstCursorPosition()).center(); // page moved
     wheel(QPoint(-60,0),QPoint(-120,0));          // swipe left: reveal the right
     const bool tableMoved=t->format().leftMargin()<m0-1;
     ok=pageMoved && tableStill && tableMoved;
     printf("%s vertical scroll moves the page, horizontal the table (page %d, table still %d, table moved %d)\n",ok?"ok  ":"FAIL",pageMoved,tableStill,tableMoved); }
   if(!ok) fails++; }
 { // Entering any of those blocks still leaves every height unchanged.
   const QString fenced="FENCED_TOKEN_"+QString("x").repeated(240);
   const QString indented="INDENTED_TOKEN_"+QString("y").repeated(240);
   const QString wide=QString("WIDE_CELL ").repeated(28);
   const QString src="intro\n\n```cpp\n"+fenced+"\n```\n\n| "+wide+" | "+wide+" |\n|---|---|\n| a | b |\n\n    "+indented+"\n\nafter";
   setup(src); e.resize(700,700); select("intro",0,0); const qreal base=e.document()->size().height();
   select("WIDE_CELL",1,1); const qreal tableH=e.document()->size().height();
   select("FENCED_TOKEN",1,1); const qreal codeH=e.document()->size().height();
   select("INDENTED_TOKEN",1,1); const qreal indentH=e.document()->size().height();
   const bool ok=qAbs(tableH-base)<0.5 && qAbs(codeH-base)<0.5 && qAbs(indentH-base)<0.5;
   if(!ok) fails++;
   printf("%s wide blocks keep their height while edited (%.1f %.1f %.1f %.1f)\n",ok?"ok  ":"FAIL",base,tableH,codeH,indentH); }
 { // Moving into a construct re-renders only what changed; the document
   // must come out identical to a full rebuild, from every starting point.
   const QString src="# Heading one\n\nSome *body* text with **bold**.\n\n| A | B |\n|---|---|\n| 1 | 2 |\n\nafter table\n\n## Heading two\n\n- item a\n- item b\n  - nested\n\n1. first\n2. second\n\n- [ ] task\n\n> quoted line\n\n    indented code\n\n```\ncode # x\n```\n\nlast";
   const QStringList probes{"Heading one","body","A","after table","Heading two","item a","nested","first","task","quoted","indented","code # x","last"};
   int bad=0; QString detail;
   for(const QString&from:probes) for(const QString&to:probes){
     auto run=[&](bool full){ if(full) qputenv("MYELIN_FULL_REBUILD","1"); else qunsetenv("MYELIN_FULL_REBUILD");
       setup(src); select(from,1,1); select(to,1,1); const QString dump=dumpDocument(); qunsetenv("MYELIN_FULL_REBUILD"); return dump; };
     auto typed=[&](bool full){ if(full) qputenv("MYELIN_FULL_REBUILD","1"); else qunsetenv("MYELIN_FULL_REBUILD");
       setup(src); select(from,1,1); QTest::keyClicks(E,"zq"); QApplication::processEvents(); select(to,1,1);
       const QString dump=dumpDocument()+"\n"+E->markdownSource(); qunsetenv("MYELIN_FULL_REBUILD"); return dump; };
     if(typed(false)!=typed(true)){ if(!bad) detail=QString("typed in %1 -> %2").arg(from,to); ++bad; }
     const QString inc=run(false), full=run(true);
     if(inc!=full){ if(!bad && qEnvironmentVariableIsSet("DUMP_DIFF")){ fprintf(stderr,"INC\n%s\nFULL\n%s\n",qPrintable(inc),qPrintable(full)); } if(!bad){ const QStringList a=inc.split('\n'), b=full.split('\n');
         for(int i=0;i<qMax(a.size(),b.size());++i) if(a.value(i)!=b.value(i)){ detail=QString("%1 -> %2\n      inc:  %3\n      full: %4").arg(from,to,a.value(i),b.value(i)); break; } }
       ++bad; } }
   if(bad) fails++;
   printf("%s partial re-render matches a full rebuild (%d of %d checks differ)%s%s\n", bad?"FAIL":"ok  ", bad, int(2*probes.size()*probes.size()), bad?"\n      ":"", bad?qPrintable(detail):""); }
 { // Window buttons follow the desktop's own order.
   using WindowChrome::Button; using L=QVector<Button>;
   const Button m=Button::Minimize, x=Button::Maximize, c=Button::Close;
   auto same=[](const WindowChrome::ButtonLayout&a,const L&l,const L&r){ return a.left==l && a.right==r; };
   const bool ok = same(WindowChrome::parseXfce("O|SHMC"),{},{m,x,c})
       && same(WindowChrome::parseXfce("CHM|O"),{c,m,x},{})
       && same(WindowChrome::parseXfce("HMC"),{},{m,x,c})
       && same(WindowChrome::parseGnome("appmenu:minimize,maximize,close"),{},{m,x,c})
       && same(WindowChrome::parseGnome("close,minimize,maximize:"),{c,m,x},{})
       && same(WindowChrome::parseGnome("appmenu:close"),{},{c})
       && same(WindowChrome::parseKde("MS","HIAX"),{},{m,x,c})
       && same(WindowChrome::parseKde("XIA",""),{c,m,x},{});
   if(!ok) fails++;
   printf("%s window buttons follow XFCE / GNOME / KDE order\n", ok?"ok  ":"FAIL"); }
 // Narrow pane: prose wraps, code/table bands fit the shown column, and the
 // editor never scrolls sideways (a long code line scrolls in its block and
 // the caret stays on screen).
 { MarkdownEditor n; n.resize(420,500); n.show();
   n.setMarkdownSource("Prose "+QString("word ").repeated(80)+"\n\n```\nshort();\nint a_really_long_identifier_name = compute(alpha, beta, gamma, delta, epsilon, zeta);\n```\n\n| A | B |\n|---|---|\n| 1 | 2 |\n");
   QApplication::processEvents();
   bool ok=n.horizontalScrollBar()->maximum()==0;
   QTextCursor c=n.document()->find("epsilon"); c.clearSelection(); n.setTextCursor(c); QApplication::processEvents();
   n.moveCursor(QTextCursor::EndOfBlock); QApplication::processEvents();
   const int x=n.cursorRect().x(); ok=ok&&x>0&&x<n.viewport()->width()&&n.horizontalScrollBar()->value()==0;
   n.resize(1200,500); QApplication::processEvents(); n.resize(420,500); QApplication::processEvents();
   ok=ok&&n.horizontalScrollBar()->maximum()==0;
   if(!ok) fails++;
   printf("%s narrow editor wraps and never scrolls sideways (caret x=%d)\n", ok?"ok  ":"FAIL", x); }
 // Ctrl+F in a note: matches in order, wrapping, hidden markup never matches.
 { MarkdownEditor n; n.resize(700,500); n.show();
   n.setMarkdownSource("Alpha one.\n\nSecond **alpha** here.\n\n[link](https://alpha.example) and alpha.\n");
   QApplication::processEvents();
   QTextCursor top(n.document()); n.setTextCursor(top);
   auto a=n.findStep("alpha",0); auto b=n.findStep("alpha",1); auto c=n.findStep("alpha",1); auto d=n.findStep("alpha",1);
   auto back=n.findStep("alpha",-1); auto none=n.findStep("zzz",0);
   bool ok=a.second==3 && a.first==0 && b.first==1 && c.first==2 && d.first==0 && back.first==2
        && none.first==-1 && none.second==0 && n.extraSelections().isEmpty();
   auto e=n.findStep("alpha",0); ok=ok&&n.textCursor().selectedText().compare("alpha",Qt::CaseInsensitive)==0&&n.extraSelections().size()==3;
   n.clearFind(); ok=ok&&n.extraSelections().isEmpty(); Q_UNUSED(e);
   if(!ok) fails++;
   printf("%s note find: order, wrap, no hidden markup (%d/%d %d %d %d back %d)\n", ok?"ok  ":"FAIL", a.first,a.second,b.first,c.first,d.first,back.first); }
 // Fenced code keeps its band: the hidden fence line must not replace the
 // cell format that carries the background.
 { MarkdownEditor n; n.resize(700,400); n.show();
   n.setMarkdownSource("text\n\n```\nint x = 3;\n```\n\nafter\n"); QApplication::processEvents();
   bool ok=false;
   for (QTextFrame *f : n.document()->rootFrame()->childFrames()) if (auto *t=qobject_cast<QTextTable*>(f)) {
     const QBrush b=t->cellAt(0,0).format().background();
     ok = b.style()!=Qt::NoBrush && b.color()==n.palette().color(QPalette::AlternateBase); }
   if(!ok) fails++;
   printf("%s fenced code block keeps its background band\n", ok?"ok  ":"FAIL"); }
 // Double-click on the title bar maximises and restores: a press must not
 // hand the pointer to the window manager before the second click.
 { QMainWindow win; auto *central=new QWidget(&win); auto *col=new QVBoxLayout(central);
   auto *bar=new QWidget(central); bar->setFixedHeight(40); auto *row=new QHBoxLayout(bar);
   col->addWidget(bar); col->addStretch(1); win.setCentralWidget(central);
   WindowChrome::install(&win, bar, row); win.resize(800,500); win.show(); QApplication::processEvents();
   const QPoint at(300,20);
   auto send=[&](QEvent::Type t){ QMouseEvent ev(t, QPointF(at), bar->mapToGlobal(QPointF(at)), Qt::LeftButton,
       t==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton, Qt::NoModifier); QApplication::sendEvent(bar,&ev); };
   auto dbl=[&]{ send(QEvent::MouseButtonPress); send(QEvent::MouseButtonRelease); send(QEvent::MouseButtonDblClick); send(QEvent::MouseButtonRelease); QApplication::processEvents(); };
   dbl(); const bool max=win.isMaximized(); dbl(); const bool back=!win.isMaximized();
   const bool ok=max&&back; if(!ok) fails++;
   printf("%s title bar double-click maximises and restores (%d %d)\n", ok?"ok  ":"FAIL", max, back); }
 // The placeholder is drawn where the caret starts: inside the centred
 // reading column, not at the frame's left edge.
 { MarkdownEditor n; n.resize(900,500); n.show(); n.setMarkdownSource("H"); QApplication::processEvents();
   const QImage typed=n.grab().toImage();
   n.setMarkdownSource(""); n.setPlaceholderText("H"); QApplication::processEvents();
   const QImage hint=n.grab().toImage();
   auto ink=[&](const QImage &img, bool placeholder){ QRect box; int x0=img.width(),y0=img.height(),x1=-1,y1=-1;
     for(int y=0;y<img.height();++y) for(int x=0;x<img.width();++x){ const QColor c=img.pixelColor(x,y);
       const bool hit=placeholder ? (qAbs(c.red()-c.green())<4&&qAbs(c.green()-c.blue())<4&&c.red()>=95&&c.red()<=160)
                                  : (c.red()>200&&c.green()>200&&c.blue()>200);
       if(hit){x0=qMin(x0,x);y0=qMin(y0,y);x1=qMax(x1,x);y1=qMax(y1,y);} }
     if(x1>=0) box=QRect(QPoint(x0,y0),QPoint(x1,y1)); return box; };
   const QRect t=ink(typed,false), h=ink(hint,true);
   const bool ok=!t.isNull() && !h.isNull() && qAbs(t.x()-h.x())<=2 && qAbs(t.y()-h.y())<=2;
   if(!ok) fails++;
   printf("%s placeholder starts at the writing position (%d,%d vs %d,%d)\n", ok?"ok  ":"FAIL", h.x(),h.y(),t.x(),t.y()); }
 { // Precise source edits let listeners update incrementally (no full-note
   // scan per keystroke); undo/redo signal a whole-source change and save.
   MarkdownEditor n; n.resize(700,500); n.show();
   n.setMarkdownSource("hello"); QApplication::processEvents();
   int edited=0, lastStart=-99, lastRemoved=-99, lastAdded=-99, changed=0;
   QObject::connect(&n,&MarkdownEditor::sourceEdited,[&](int s,int r,int a){
     ++edited; lastStart=s; lastRemoved=r; lastAdded=a; });
   QObject::connect(&n,&MarkdownEditor::sourceChanged,[&]{ ++changed; });
   QTextCursor c(n.document()); n.setTextCursor(c); QApplication::processEvents();
   QTest::keyClicks(&n,"x"); QApplication::processEvents();
   const int typedStart=lastStart, typedRemoved=lastRemoved, typedAdded=lastAdded;
   const bool typedOk=edited>0 && typedStart==0 && typedRemoved==0 && typedAdded==1
                      && n.markdownSource()=="xhello" && changed>0;
   const int beforeUndo=changed;
   QTest::keyClick(&n,Qt::Key_Z,Qt::ControlModifier); QApplication::processEvents();
   const bool undoOk=n.markdownSource()=="hello" && lastStart==-1 && lastRemoved==0
                     && lastAdded==0 && changed>beforeUndo;
   if(!typedOk || !undoOk) ++fails;
   printf("%s precise source edit signal and undo save (typed %d %d %d, undo %d, changed %d)\n",
          typedOk&&undoOk?"ok  ":"FAIL",typedStart,typedRemoved,typedAdded,lastStart,changed);
 }
 { // Pressing Enter in a new note must re-render the line just left and keep
   // only the caret's new line raw; new blocks have no line mapping yet.
   MarkdownEditor n; n.resize(700,500); n.show();
   n.setMarkdownSource(QString()); QApplication::processEvents();
   QTest::keyClicks(&n, QStringLiteral("# Heading"));
   QTest::keyClick(&n, Qt::Key_Return);
   QTest::keyClicks(&n, QStringLiteral("Body text"));
   QApplication::processEvents();
   int rawBlocks = 0;
   QString headingText;
   for (QTextBlock b = n.document()->begin(); b.isValid(); b = b.next()) {
     const QBrush brush = b.blockFormat().background();
     if (brush.style() != Qt::NoBrush && brush.color().alpha() > 0) ++rawBlocks;
     if (b.text().contains(QStringLiteral("Heading"))) headingText = b.text();
   }
   const bool ok = n.markdownSource() == QStringLiteral("# Heading\nBody text")
                   && rawBlocks == 1 && headingText.contains(QStringLiteral("Heading"))
                   && !headingText.contains(QLatin1Char('#'));
   if (!ok) ++fails;
   printf("%s Enter re-renders completed lines while typing (%s, raw=%d, heading=%s)\n",
          ok ? "ok  " : "FAIL", qPrintable(n.markdownSource().replace('\n', "\\n")),
          rawBlocks, qPrintable(headingText));
 }
 printf("\n%d failure(s)\n",fails); return fails?1:0; }
