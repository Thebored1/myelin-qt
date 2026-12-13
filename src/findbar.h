#pragma once

#include <QWidget>

class QLabel;
class QLineEdit;
class QPushButton;

// Ctrl+F bar floating at the top right of the widget it searches (the note
// editor or the source pane). It only reports what was typed; the owner
// finds, highlights and reports the count back with setCount().
//
// Enter = next match, Shift+Enter = previous, Esc = close.
class FindBar : public QWidget
{
    Q_OBJECT
public:
    explicit FindBar(QWidget *parent);

    // Show with the query selected (seeded from a selection if given).
    void open(const QString &seed = QString());
    QString query() const;
    // current is 0-based; total < 0 = nothing searched; searching = still
    // scanning (count may grow).
    void setCount(int current, int total, bool searching = false);

signals:
    void queryChanged(const QString &query);
    void next();
    void previous();
    void closed();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void place();
    void close();

    QLineEdit *m_edit = nullptr;
    QLabel *m_count = nullptr;
};
