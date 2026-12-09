#pragma once

#include "searchindex.h"

#include <QFrame>

#include <functional>

class QLineEdit;
class QListWidget;

// Ctrl+K palette: type to search notes and source pages, Up/Down to move,
// Enter to open, Esc to close. Queries run synchronously per keystroke
// (FTS5 answers in well under a frame); no debounce timer needed.
class SearchPalette : public QFrame
{
    Q_OBJECT
public:
    SearchPalette(SearchIndex *index, QWidget *parent);

    // Note titles for page hits ("Note · file.pdf p.3").
    void setTitleResolver(std::function<QString(const QString &noteId)> resolver);
    void open();
    void runQuery(const QString &text); // public for the benchmark
    bool resultsPending() const { return m_pending != 0; }

signals:
    void activated(const SearchIndex::Hit &hit);

protected:
    bool eventFilter(QObject *obj, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void reposition();
    void activateCurrent();

    SearchIndex *m_index;
    QLineEdit *m_input;
    QListWidget *m_list;
    QVector<SearchIndex::Hit> m_hits;
    quint64 m_pending = 0;
    void showHits(const QVector<SearchIndex::Hit> &hits);
    std::function<QString(const QString &)> m_titleOf;
};
