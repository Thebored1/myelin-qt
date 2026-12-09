#pragma once

#include <QHash>
#include <QWidget>
#include <QVector>

#include <functional>

#include "anchor.h"

class QLabel;
class PdfSelectionView;
class QPdfDocument;
class QPushButton;
class QStackedWidget;
class QTextBrowser;

class DotBar : public QWidget
{
    Q_OBJECT
public:
    explicit DotBar(QWidget *parent = nullptr);
    void setCount(int count);
    void setCurrent(int index);
    void setLabels(const QVector<QString> &labels);
    void setExpanded(bool expanded);

signals:
    void clicked(int index);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    int indexAt(int x) const;

    int m_count = 0;
    int m_current = -1;
    int m_hovered = -1;
    bool m_expanded = false;
    QVector<QString> m_labels;
};

class SourcePane : public QWidget
{
    Q_OBJECT

public:
    explicit SourcePane(QWidget *parent = nullptr);

    void setDocuments(const QVector<QString> &paths);
    // Switch to another note's sources: forget the previous note's view.
    // Attach a file: the note gets its own copy; the original is untouched.
    void addDocumentPath(const QString &path);
    void loadNoteDocuments(const QVector<QString> &paths, bool hasNote);
    QVector<QString> documents() const;
    int currentIndex() const;
    void jumpToPage(int page);
    void setSourcesExpanded(bool expanded);
    // Seed the per-document version counters from the note's anchors.
    void setKnownAnchors(const QVector<Anchor> &anchors);
    // Short labels ("arXiv 2301.01234") shown in tab tooltips.
    void setSourceLabels(const QHash<QString, QString> &labels);
    // Anchors whose [[anchor:N]] token is still in the note (0-based). Only
    // these are highlighted; deleting the token removes the highlight.
    void setReferencedAnchors(const QVector<bool> &referenced);
    // Turns a picked file into the note's private copy (empty = failed).
    void setImporter(std::function<QString(const QString &)> importer);
    void showAnchor(const Anchor &anchor, AnchorStatus status, int matchCount);
    ResolveResult resolveAnchor(const Anchor &anchor);

public slots:
    void select(int index);
    void pinQuote();

signals:
    void documentsChanged(const QVector<QString> &paths);
    void currentChanged(int index);
    void quotePinned(const Anchor &anchor);
    void sourceInfoRequested(const QString &path);
    void addArxivRequested();
    void addDoiRequested();

private slots:
    void addDocument();
    void removeCurrent();

private:
    QVector<QString> m_paths;
    int m_index = -1;
    QPdfDocument *m_pdfDocument = nullptr;
    PdfSelectionView *m_pdfView = nullptr;
    QString m_pdfQuote;
    int m_pdfQuoteStart = 0;
    int m_pdfQuoteEnd = 0;
    int m_pdfQuotePage = 0;
    QTextBrowser *mTextView = nullptr;
    QStackedWidget *m_stack = nullptr;
    DotBar *m_dots = nullptr;
    QPushButton *m_addButton = nullptr;
    QPushButton *m_removeButton = nullptr;
    QPushButton *m_pinButton = nullptr;
    QLabel *m_statusLabel = nullptr;
    class QHBoxLayout *m_tabs = nullptr;
    bool m_hasNote = false;

    void rebuildTabs();
    void refreshMarks();
    QVector<Anchor> m_anchors;
    QVector<bool> m_referenced;
    QHash<QString, QString> m_sourceLabels;
    std::function<QString(const QString &)> m_importer;
    void clearView();
    // source_uri -> (sha -> version); a new hash for a known file bumps it.
    QHash<QString, QHash<QByteArray, quint32>> m_versions;
    QHash<QString, QByteArray> m_shaCache; // unused: see shaFor()
    // Page texts of the loaded PDF, extracted once per document load.
    QVector<QString> m_pageTexts;
    const QVector<QString> &pageTexts();
    ResolveResult resolveLoaded(const Anchor &anchor, const QByteArray &sha);

    int documentIndexFor(const Anchor &anchor);
    QByteArray shaFor(const QString &path);
    quint32 versionFor(const QString &uri, const QByteArray &sha);
};