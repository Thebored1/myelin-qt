#pragma once

#include "formulastore.h"

#include <QHash>
#include <QImage>
#include <QObject>
#include <QRectF>
#include <QVector>
#include <QWidget>

class HistoryStore;
class QComboBox;
class QLabel;
class QListWidget;
class QSplitter;
class ScanCard;
class QPlainTextEdit;
class QPushButton;
class QTimer;

// The editable surface for formula corrections of one source: live state in
// FormulaCorrectionStore, every change recorded in local history (kind
// "formulas", scope = source SHA-256 hex), persistent undo/redo, History
// dialog with non-destructive restore, and reconciliation on open (a live
// state newer than the history cursor becomes a recovered revision).
class FormulaCorrections : public QObject
{
    Q_OBJECT
public:
    FormulaCorrections(FormulaCorrectionStore *store, HistoryStore *history,
                       QObject *parent = nullptr);

    // Loads the source's corrections and reconciles them with history.
    void load(const QByteArray &docSha);
    QByteArray docSha() const { return m_sha; }
    const QVector<FormulaCorrection> &list() const { return m_list; }
    const FormulaCorrection *find(int page, const QRectF &box) const;

    // Sets (or replaces) the correction of the formula at page/box.
    bool set(int page, const QRectF &box, const QString &latex, bool confirmed);
    // Back to the machine reading.
    bool remove(int page, const QRectF &box);

    bool canUndo() const;
    bool canRedo() const;
    bool undo();
    bool redo();
    bool restoreHistoryRevision(qint64 revisionId);
    HistoryStore *history() const { return m_history; }

signals:
    void changed(const QVector<FormulaCorrection> &corrections);

private:
    bool commit(const QString &summary);
    bool applySnapshot(const QByteArray &bytes);
    QString scope() const;

    FormulaCorrectionStore *m_store = nullptr;
    HistoryStore *m_history = nullptr;
    QByteArray m_sha;
    QVector<FormulaCorrection> m_list;
};

// Review of a source's formula readings: the scan, the rendered reading of
// each recogniser, and a LaTeX editor with live preview. Saving stores a
// correction (user data); an unchanged one confirms the machine reading. Shown
// in the source pane, in place of the reading view it was opened from.
class FormulaReviewPanel : public QWidget
{
    Q_OBJECT
public:
    FormulaReviewPanel(FormulaCorrections *corrections, const QString &sourcePath,
                        const QHash<int, QVector<FormulaRecord>> &records, QWidget *parent = nullptr);

    // Shows the formula at page/box (or the first one needing review).
    void focusFormula(int page, const QRectF &box);
    // New readings arrived while the review is open.
    void updatePage(int page, const QVector<FormulaRecord> &records);

signals:
    void closed(); // back to reading

protected:
    void resizeEvent(QResizeEvent *event) override;

private:
    struct Entry
    {
        int page = 0;
        int index = 0;
    };
    void rebuildList();
    void showCurrent();
    void renderPreview();
    const FormulaRecord *current() const;
    void saveCurrent(bool confirmed);
    void revertCurrent();
    void nextNeedingReview();
    void updateButtons();
    QImage renderLatex(const QString &latex, QString *error) const;

    FormulaCorrections *m_corrections = nullptr;
    QString m_path;
    QHash<int, QVector<FormulaRecord>> m_records;
    QVector<Entry> m_entries;
    int m_current = -1;
    QComboBox *m_filter = nullptr;
    QLabel *m_counts = nullptr;
    QListWidget *m_list = nullptr;
    QSplitter *m_split = nullptr;
    ScanCard *m_scan = nullptr;
    QLabel *m_status = nullptr;
    ScanCard *m_preview = nullptr;
    QLabel *m_previewError = nullptr;
    ScanCard *m_candidateA = nullptr;
    ScanCard *m_candidateB = nullptr;
    QWidget *m_boxB = nullptr;
    QPushButton *m_useA = nullptr;
    QPushButton *m_useB = nullptr;
    QPlainTextEdit *m_editor = nullptr;
    QPushButton *m_save = nullptr;
    QPushButton *m_confirm = nullptr;
    QPushButton *m_revert = nullptr;
    QPushButton *m_next = nullptr;
    QPushButton *m_undo = nullptr;
    QPushButton *m_redo = nullptr;
    QPushButton *m_historyButton = nullptr;
    QTimer *m_previewTimer = nullptr;
};
