#include "historydialog.h"

#include "inwindow.h"
#include "canvasstore.h"
#include "historystore.h"

#include <QCheckBox>
#include <QColor>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QVBoxLayout>

namespace {

QString formatBytes(qint64 bytes)
{
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
}

QString notePreview(const QByteArray &snapshot)
{
    const QJsonObject object = QJsonDocument::fromJson(snapshot).object();
    QString out = object.value(QStringLiteral("title")).toString();
    if (out.trimmed().isEmpty()) out = QStringLiteral("Untitled");
    const QString body = object.value(QStringLiteral("body")).toString();
    out += QStringLiteral("\n\n") + (body.size() > 4000 ? body.left(4000) + QStringLiteral("…") : body);
    return out;
}

QString canvasPreview(const QByteArray &snapshot)
{
    const CanvasWork canvas = CanvasWork::fromJson(QJsonDocument::fromJson(snapshot).object());
    QStringList lines;
    lines.append(canvas.displayTitle());
    lines.append(QStringLiteral("%1 objects · %2 groups · %3 views · %4 links")
                     .arg(canvas.objects.size()).arg(canvas.groups.size())
                     .arg(canvas.views.size()).arg(canvas.links.size()));
    for (int i = 0; i < canvas.objects.size() && i < 60; ++i) {
        const CanvasObject &o = canvas.objects.at(i);
        QString detail = o.kind;
        if (o.isTextLike()) detail += QStringLiteral(": ") + o.text.simplified().left(60);
        else if (o.kind == QLatin1String("visual")) detail += QStringLiteral(": ") + o.visualKind;
        else if (o.kind == QLatin1String("shape") || o.kind == QLatin1String("connector"))
            detail += QStringLiteral(": ") + o.shape;
        else if (o.kind == QLatin1String("source"))
            detail += QStringLiteral(": ") + QFileInfo(o.sourcePath).fileName();
        lines.append(detail);
    }
    if (canvas.objects.size() > 60) lines.append(QStringLiteral("…"));
    return lines.join(QLatin1Char('\n'));
}

QString marksPreview(const QByteArray &snapshot)
{
    const QJsonArray array = QJsonDocument::fromJson(snapshot).array();
    QStringList lines;
    lines.append(QStringLiteral("%1 mark(s)").arg(array.size()));
    for (const QJsonValue &value : array) {
        const QJsonObject mark = value.toObject();
        lines.append(QStringLiteral("page %1 · %2 · %3")
                         .arg(mark.value(QStringLiteral("page")).toInt() + 1)
                         .arg(mark.value(QStringLiteral("kind")).toInt())
                         .arg(mark.value(QStringLiteral("text")).toString().simplified().left(60)));
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace

HistoryDialog::HistoryDialog(HistoryStore *store, const QString &kind, const QString &scopeId,
                             const QString &title, std::function<bool(qint64)> restoreCallback,
                             QWidget *parent, std::function<bool(qint64)> pinCallback)
    : QDialog(parent)
    , m_store(store)
    , m_kind(kind)
    , m_scopeId(scopeId)
    , m_restore(std::move(restoreCallback))
    , m_pin(std::move(pinCallback))
{
    setWindowTitle(tr("History — %1").arg(title));
    resize(700, 620);
    auto *root = new QVBoxLayout(this);
    m_header = new QLabel(this);
    m_header->setTextInteractionFlags(Qt::TextSelectableByMouse);
    root->addWidget(m_header);

    m_warning = new QLabel(this);
    m_warning->setWordWrap(true);
    QPalette warnPalette = m_warning->palette();
    warnPalette.setColor(QPalette::WindowText, QColor(229, 181, 62));
    m_warning->setPalette(warnPalette);
    root->addWidget(m_warning);

    auto *limitRow = new QHBoxLayout;
    limitRow->addWidget(new QLabel(tr("Notify when history grows larger than"), this));
    m_limitMb = new QSpinBox(this);
    m_limitMb->setRange(1, 100000);
    m_limitMb->setSuffix(tr(" MB"));
    m_limitMb->setValue(qMax<qint64>(1, m_store->limitBytes() / (1024 * 1024)));
    limitRow->addWidget(m_limitMb);
    limitRow->addStretch(1);
    root->addLayout(limitRow);
    connect(m_limitMb, qOverload<int>(&QSpinBox::valueChanged), this, [this](int mb) {
        m_store->setLimitBytes(qint64(mb) * 1024 * 1024);
        QSettings().setValue(QStringLiteral("history/limitMb"), mb);
        updateHeader();
    });

    auto *body = new QHBoxLayout;
    m_list = new QListWidget(this);
    m_list->setMinimumWidth(280);
    body->addWidget(m_list, 1);
    m_preview = new QPlainTextEdit(this);
    m_preview->setReadOnly(true);
    m_preview->setMinimumWidth(300);
    body->addWidget(m_preview, 1);
    root->addLayout(body, 1);

    auto *manageRow = new QHBoxLayout;
    m_restoreButton = new QPushButton(tr("Restore selected"), this);
    manageRow->addWidget(m_restoreButton);
    if (m_pin) {
        m_pinButton = new QPushButton(tr("Pin as stage…"), this);
        m_pinButton->setToolTip(tr("Keep this revision as a named reader-facing stage; "
                                   "it survives history deletion"));
        manageRow->addWidget(m_pinButton);
    }
    manageRow->addStretch(1);
    manageRow->addWidget(new QLabel(tr("Delete revisions older than"), this));
    m_days = new QSpinBox(this);
    m_days->setRange(1, 3650);
    m_days->setValue(2);
    m_days->setSuffix(tr(" days"));
    manageRow->addWidget(m_days);
    m_allWork = new QCheckBox(tr("All work"), this);
    m_allWork->setChecked(true);
    manageRow->addWidget(m_allWork);
    auto *deleteOlder = new QPushButton(tr("Delete older"), this);
    manageRow->addWidget(deleteOlder);
    root->addLayout(manageRow);

    auto *bottom = new QHBoxLayout;
    auto *deleteAll = new QPushButton(tr("Delete all history"), this);
    bottom->addWidget(deleteAll);
    bottom->addStretch(1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    bottom->addWidget(buttons);
    root->addLayout(bottom);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    m_list->setFocus(); // not the size limit, where a stray key changes it

    connect(m_list, &QListWidget::currentRowChanged, this, [this] {
        m_restoreButton->setEnabled(selectedRevision() > 0);
        if (m_pinButton) m_pinButton->setEnabled(selectedRevision() > 0);
        updatePreview();
    });
    if (m_pinButton) {
        connect(m_pinButton, &QPushButton::clicked, this, [this] {
            const qint64 id = selectedRevision();
            if (id <= 0) return;
            if (!m_pin || !m_pin(id)) {
                InWindow::warning(this, tr("Pin as stage"),
                                     tr("This revision could not be pinned as a stage."));
            }
            reload();
        });
    }
    connect(m_restoreButton, &QPushButton::clicked, this, [this] {
        const qint64 id = selectedRevision();
        if (id <= 0) return;
        if (!m_restore || !m_restore(id)) {
            InWindow::warning(this, tr("History"),
                                 tr("This revision could not be restored."));
            return;
        }
        reload();
    });
    connect(deleteOlder, &QPushButton::clicked, this, [this] {
        const int days = m_days->value();
        const bool all = m_allWork->isChecked();
        const QDateTime cutoff = QDateTime::currentDateTime().addDays(-days);
        const QString scope = all ? QString() : m_scopeId;
        const QString kind = all ? QString() : m_kind;
        const QString what = all ? tr("all work") : tr("this surface");
        if (InWindow::question(this, tr("Delete old history"),
                tr("Delete revisions older than %1 days for %2? "
                   "Live work is not changed.").arg(days).arg(what))
            != QMessageBox::Yes) {
            return;
        }
        const int removed = m_store->deleteBefore(cutoff, kind, scope);
        InWindow::information(this, tr("Delete old history"),
                                 tr("Removed %n revision(s).", nullptr, removed));
        reload();
    });
    connect(deleteAll, &QPushButton::clicked, this, [this] {
        const bool all = m_allWork->isChecked();
        const QString what = all ? tr("all work") : tr("this surface");
        if (InWindow::question(this, tr("Delete all history"),
                tr("Delete ALL history for %1? Live work is not changed.").arg(what))
            != QMessageBox::Yes) {
            return;
        }
        m_store->deleteAll(all ? QString() : m_kind, all ? QString() : m_scopeId);
        reload();
    });

    reload();
}

qint64 HistoryDialog::selectedRevision() const
{
    const QListWidgetItem *item = m_list->currentItem();
    return item ? item->data(Qt::UserRole).toLongLong() : -1;
}

void HistoryDialog::reload()
{
    m_list->clear();
    const qint64 current = m_store->currentId(m_kind, m_scopeId);
    const QVector<HistoryStore::Revision> revisions = m_store->revisions(m_kind, m_scopeId);
    for (int i = revisions.size() - 1; i >= 0; --i) {
        const HistoryStore::Revision &r = revisions.at(i);
        const QString label = QStringLiteral("%1%2  ·  %3  ·  %4  ·  %5")
            .arg(r.id == current ? QStringLiteral("● ") : QStringLiteral("   "))
            .arg(r.created.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")), r.summary,
                 formatBytes(r.storedSize))
            .arg(QStringLiteral("#%1").arg(r.id));
        auto *item = new QListWidgetItem(label, m_list);
        item->setData(Qt::UserRole, r.id);
        if (r.id == current) m_list->setCurrentItem(item);
    }
    m_restoreButton->setEnabled(selectedRevision() > 0);
    if (m_pinButton) m_pinButton->setEnabled(selectedRevision() > 0);
    updateHeader();
    updatePreview();
}

void HistoryDialog::updateHeader()
{
    const qint64 total = m_store->totalBytes();
    const int count = m_store->revisions(m_kind, m_scopeId).size();
    m_header->setText(tr("This history: %1 revision(s) · History store: %2 across all work (%3 revision(s))")
                          .arg(count).arg(formatBytes(total))
                          .arg(m_store->totalRevisions()));
    const bool large = total >= m_store->limitBytes();
    m_warning->setVisible(large);
    if (large) {
        m_warning->setText(tr("History has grown large (%1). Delete older revisions below to "
                              "shrink it — live work is never changed.")
                               .arg(formatBytes(total)));
    }
}

void HistoryDialog::updatePreview()
{
    m_preview->clear();
    const qint64 id = selectedRevision();
    if (id <= 0) return;
    const HistoryStore::Revision rev = m_store->revision(m_kind, m_scopeId, id);
    if (rev.id <= 0) return;
    const QByteArray bytes = m_store->snapshot(rev);
    m_preview->setPlainText(previewFor(bytes));
}

QString HistoryDialog::previewFor(const QByteArray &snapshot) const
{
    if (m_kind == QLatin1String("note")) return notePreview(snapshot);
    if (m_kind == QLatin1String("canvas")) return canvasPreview(snapshot);
    if (m_kind == QLatin1String("marks")) return marksPreview(snapshot);
    return QString::fromUtf8(snapshot.left(10000));
}
