#pragma once

#include "paragraphindex.h"
#include "searchindex.h"

#include <QFrame>

#include <functional>

class QLabel;
class QLineEdit;
class QListWidget;
class QTimer;

// Ctrl+K palette. When a ParagraphIndex is available it shows up to ten real
// paragraphs that match a vague description; those run through the offline
// Harrier model on a worker thread, debounced so typing stays cheap. In
// citation mode the query is seeded from the cursor sentence, the panel sits
// over the note pane, and moving the selection live-previews the PDF span.
// If the model is not set up, it falls back to the FTS note/page search.
class SearchPalette : public QFrame
{
    Q_OBJECT
public:
    SearchPalette(SearchIndex *index, ParagraphIndex *paragraphs, QWidget *parent = nullptr);

    // Note titles for page hits ("Note · file.pdf p.3").
    void setTitleResolver(std::function<QString(const QString &noteId)> resolver);
    // Put the panel over this widget (the note pane) instead of the centre of
    // the window.
    void setPlacementWidget(QWidget *widget);
    // Restrict paragraph results to one note (citation mode).
    void setNoteFilter(const QString &noteId);
    void open();
    // Ctrl+K from the editor: seed the query, show up to ten paragraphs and
    // live-preview them in the source pane as the selection moves.
    void openCitation(const QString &seed);
    bool citationMode() const { return m_citationMode; }
    void runQuery(const QString &text); // FTS only; public for the benchmark
    bool resultsPending() const { return m_pending != 0; }
    QString currentQuery() const;

signals:
    void activated(const SearchIndex::Hit &hit);
    void paragraphActivated(const ParagraphHit &hit);
    void paragraphHighlighted(const ParagraphHit &hit);
    void dismissed();

protected:
    bool eventFilter(QObject *obj, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void onTextChanged(const QString &text);
    void runSemantic(const QString &text);
    void positionRelativeToHost();
    void setStatus(const QString &text);
    void showHitList(const QVector<SearchIndex::Hit> &hits);
    void showParagraphList(const QVector<ParagraphHit> &hits);
    void activateCurrent();

    SearchIndex *m_index;
    ParagraphIndex *m_paragraphs;
    QLineEdit *m_input;
    QListWidget *m_list;
    QLabel *m_status;
    QTimer *m_semanticTimer;
    QVector<SearchIndex::Hit> m_hits;
    QVector<SearchIndex::Hit> m_ftsHits;
    QVector<ParagraphHit> m_paragraphHits;
    QString m_ftsQuery;
    quint64 m_pending = 0;
    quint64 m_semanticPending = 0;
    bool m_ftsReady = false;
    bool m_semanticMode = false;
    bool m_semanticStarted = false;
    bool m_semanticUnavailable = false;
    bool m_citationMode = false;
    QWidget *m_placementWidget = nullptr;
    QString m_noteFilter;
    std::function<QString(const QString &)> m_titleOf;
};