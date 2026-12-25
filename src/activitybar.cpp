#include "activitybar.h"

#include "theme.h"

#include <QPainter>
#include <QPainterPath>

namespace {
constexpr int kBarWidth = 90;
constexpr int kBarHeight = 4;
constexpr int kShowDelayMs = 300;
} // namespace

ActivityBar::ActivityBar(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_OpaquePaintEvent, false);
    hide();
    m_showDelay.setSingleShot(true);
    m_showDelay.setInterval(kShowDelayMs);
    connect(&m_showDelay, &QTimer::timeout, this, [this] {
        if (!m_jobs.isEmpty()) {
            show();
            refresh();
        }
    });
    m_animation.setInterval(40); // 25 fps, only while indeterminate and shown
    connect(&m_animation, &QTimer::timeout, this, [this] {
        update(QRect(width() - kBarWidth, 0, kBarWidth, height()));
    });
    m_clock.start();
}

QSize ActivityBar::sizeHint() const
{
    return {320, fontMetrics().height() + 4};
}

void ActivityBar::setJob(const QString &key, const QString &label, int done, int total)
{
    for (Job &job : m_jobs) {
        if (job.key == key) {
            job.label = label;
            job.done = done;
            job.total = total;
            refresh();
            return;
        }
    }
    m_jobs.append({key, label, done, total});
    if (!isVisible() && !m_showDelay.isActive()) {
        m_showDelay.start();
    }
    refresh();
}

void ActivityBar::finishJob(const QString &key)
{
    for (int i = 0; i < m_jobs.size(); ++i) {
        if (m_jobs.at(i).key == key) {
            m_jobs.removeAt(i);
            break;
        }
    }
    if (m_jobs.isEmpty()) {
        m_showDelay.stop();
        m_animation.stop();
        hide();
        return;
    }
    refresh();
}

bool ActivityBar::hasJob(const QString &key) const
{
    for (const Job &job : m_jobs) {
        if (job.key == key) return true;
    }
    return false;
}

QString ActivityBar::currentText() const
{
    if (m_jobs.isEmpty()) return {};
    const Job &job = m_jobs.first();
    QString text = job.label;
    if (job.total > 0) {
        text += QStringLiteral(" · %1/%2").arg(job.done).arg(job.total);
    }
    if (m_jobs.size() > 1) {
        text += tr("  +%1 more").arg(m_jobs.size() - 1);
    }
    return text;
}

void ActivityBar::refresh()
{
    if (!isVisible()) return;
    QStringList all;
    for (const Job &job : std::as_const(m_jobs)) {
        all.append(job.total > 0 ? QStringLiteral("%1 · %2/%3").arg(job.label).arg(job.done).arg(job.total)
                                 : job.label);
    }
    setToolTip(all.join(QLatin1Char('\n')));
    const bool indeterminate = !m_jobs.isEmpty() && m_jobs.first().total <= 0;
    if (indeterminate && !m_animation.isActive()) m_animation.start();
    if (!indeterminate) m_animation.stop();
    update();
}

void ActivityBar::paintEvent(QPaintEvent *)
{
    if (m_jobs.isEmpty()) return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const Job &job = m_jobs.first();

    const QRectF track(width() - kBarWidth, (height() - kBarHeight) / 2.0, kBarWidth, kBarHeight);
    QPainterPath trackPath;
    trackPath.addRoundedRect(track, 2, 2);
    p.fillPath(trackPath, Theme::BorderHi);
    p.setClipPath(trackPath);
    if (job.total > 0) {
        const qreal fraction = qBound(0.0, qreal(job.done) / job.total, 1.0);
        p.fillRect(QRectF(track.left(), track.top(), track.width() * fraction, track.height()),
                   Theme::Brand);
    } else {
        // A 30% segment sliding across: "working, length unknown".
        const qreal phase = (m_clock.elapsed() % 1200) / 1200.0;
        const qreal segment = track.width() * 0.3;
        const qreal x = track.left() - segment + phase * (track.width() + segment);
        p.fillRect(QRectF(x, track.top(), segment, track.height()), Theme::Brand);
    }
    p.setClipping(false);

    p.setPen(Theme::TextDim);
    const QRect textRect(0, 0, width() - kBarWidth - 10, height());
    p.drawText(textRect, Qt::AlignVCenter | Qt::AlignRight,
               fontMetrics().elidedText(currentText(), Qt::ElideMiddle, textRect.width()));
}
