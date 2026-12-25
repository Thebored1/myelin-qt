#pragma once

#include <QElapsedTimer>
#include <QString>
#include <QTimer>
#include <QVector>
#include <QWidget>

// Background work made visible: "Parsing paper.pdf · page 3/23" plus a thin
// progress bar, so slow CPU-only work never looks stuck. Several jobs can run
// at once; the oldest is shown with "+N more", the tooltip lists all of them.
//
// Cheap by construction: setJob() only stores numbers and schedules one
// update(); painting is a label and two rectangles. The animation timer runs
// only while an indeterminate job is visible. Jobs that finish within the
// show delay never appear, so cached work does not flicker.
class ActivityBar : public QWidget
{
    Q_OBJECT
public:
    explicit ActivityBar(QWidget *parent = nullptr);

    // total <= 0: indeterminate (no page count known yet).
    void setJob(const QString &key, const QString &label, int done = 0, int total = 0);
    void finishJob(const QString &key);
    bool hasJobs() const { return !m_jobs.isEmpty(); }
    bool hasJob(const QString &key) const;
    // The text currently shown (tests).
    QString currentText() const;

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    struct Job
    {
        QString key;
        QString label;
        int done = 0;
        int total = 0;
    };
    void refresh();

    QVector<Job> m_jobs; // in start order
    QTimer m_showDelay;
    QTimer m_animation;
    QElapsedTimer m_clock;
};
