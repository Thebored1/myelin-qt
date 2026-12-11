#include "markdowneditor.h"
#include "theme.h"
#include <QApplication>
#include <QTextBlock>
#include <QTest>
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
 printf("\n%d failure(s)\n",fails); return fails?1:0; }
