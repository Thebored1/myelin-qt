#include "formulareview.h"

#include "historydialog.h"
#include "historystore.h"
#include "latexrender.h"
#include "ocr.h"
#include "pdfiumlib.h"
#include "theme.h"

#include <QComboBox>
#include <QDateTime>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QTimer>
#include <QVBoxLayout>

namespace {

const QString kKind = QStringLiteral("formulas");

} // namespace

// ---------------------------------------------------------------- model

FormulaCorrections::FormulaCorrections(FormulaCorrectionStore *store, HistoryStore *history,
                                       QObject *parent)
    : QObject(parent), m_store(store), m_history(history)
{
}

QString FormulaCorrections::scope() const
{
    return QString::fromLatin1(m_sha.toHex());
}

void FormulaCorrections::load(const QByteArray &docSha)
{
    m_sha = docSha;
    m_list = m_store ? m_store->corrections(docSha) : QVector<FormulaCorrection>();
    // Reconcile: live corrections that differ from the history cursor (an
    // interrupted session, or a store written elsewhere) become a recovered
    // revision, so history always ends at the live state.
    if (m_history && !m_sha.isEmpty()) {
        const QByteArray live = FormulaCorrectionStore::snapshot(m_list);
        const bool any = m_history->hasAny(kKind, scope());
        const QByteArray current = any ? m_history->currentSnapshot(kKind, scope()) : QByteArray();
        if ((any && current != live) || (!any && !m_list.isEmpty())) {
            m_history->record(kKind, scope(), live, tr("Recovered formula corrections"));
        }
    }
    emit changed(m_list);
}

const FormulaCorrection *FormulaCorrections::find(int page, const QRectF &box) const
{
    const int i = FormulaCorrectionStore::match(m_list, page, box);
    return i >= 0 ? &m_list.at(i) : nullptr;
}

bool FormulaCorrections::commit(const QString &summary)
{
    if (!m_store || m_sha.isEmpty()) return false;
    if (!m_store->replaceAll(m_sha, m_list)) return false;
    if (m_history) m_history->record(kKind, scope(), FormulaCorrectionStore::snapshot(m_list), summary);
    emit changed(m_list);
    return true;
}

bool FormulaCorrections::set(int page, const QRectF &box, const QString &latex, bool confirmed)
{
    if (latex.trimmed().isEmpty() || m_sha.isEmpty()) return false;
    // The state before the first correction is a revision too, so undo can
    // return to "no corrections".
    if (m_history && !m_history->hasAny(kKind, scope())) {
        m_history->record(kKind, scope(), FormulaCorrectionStore::snapshot(m_list),
                          tr("Formula readings before corrections"));
    }
    FormulaCorrection c;
    c.page = page;
    c.box = box;
    c.latex = latex.trimmed();
    c.confirmed = confirmed;
    c.modifiedMs = QDateTime::currentMSecsSinceEpoch();
    const int i = FormulaCorrectionStore::match(m_list, page, box);
    if (i >= 0) {
        if (m_list.at(i).latex == c.latex && m_list.at(i).confirmed == c.confirmed) return true;
        m_list[i] = c;
    } else {
        m_list.append(c);
    }
    return commit(confirmed ? tr("Confirmed formula on page %1").arg(page + 1)
                            : tr("Corrected formula on page %1").arg(page + 1));
}

bool FormulaCorrections::remove(int page, const QRectF &box)
{
    const int i = FormulaCorrectionStore::match(m_list, page, box);
    if (i < 0) return false;
    m_list.removeAt(i);
    return commit(tr("Reverted formula on page %1 to the machine reading").arg(page + 1));
}

bool FormulaCorrections::canUndo() const
{
    return m_history && !m_sha.isEmpty() && m_history->canUndo(kKind, scope());
}

bool FormulaCorrections::canRedo() const
{
    return m_history && !m_sha.isEmpty() && m_history->canRedo(kKind, scope());
}

bool FormulaCorrections::applySnapshot(const QByteArray &bytes)
{
    QVector<FormulaCorrection> restored;
    if (!FormulaCorrectionStore::fromSnapshot(bytes, &restored)) return false;
    m_list = restored;
    if (!m_store->replaceAll(m_sha, m_list)) return false;
    emit changed(m_list);
    return true;
}

bool FormulaCorrections::undo()
{
    if (!canUndo()) return false;
    qint64 id = 0;
    if (!m_history->undo(kKind, scope(), &id)) return false;
    return applySnapshot(m_history->snapshot(m_history->revision(kKind, scope(), id)));
}

bool FormulaCorrections::redo()
{
    if (!canRedo()) return false;
    qint64 id = 0;
    if (!m_history->redo(kKind, scope(), &id)) return false;
    return applySnapshot(m_history->snapshot(m_history->revision(kKind, scope(), id)));
}

bool FormulaCorrections::restoreHistoryRevision(qint64 revisionId)
{
    if (!m_history || m_sha.isEmpty()) return false;
    const qint64 id = m_history->restore(kKind, scope(), revisionId);
    if (id <= 0) return false;
    return applySnapshot(m_history->snapshot(m_history->revision(kKind, scope(), id)));
}

// ---------------------------------------------------------------- dialog

FormulaReviewDialog::FormulaReviewDialog(FormulaCorrections *corrections, const QString &sourcePath,
                                         const QHash<int, QVector<FormulaRecord>> &records,
                                         QWidget *parent)
    : QDialog(parent), m_corrections(corrections), m_path(sourcePath), m_records(records)
{
    setWindowTitle(tr("Formulas — %1").arg(QFileInfo(sourcePath).fileName()));
    resize(1100, 720);

    auto *root = new QVBoxLayout(this);
    auto *bar = new QHBoxLayout;
    m_filter = new QComboBox(this);
    m_filter->addItems({tr("Need a look"), tr("All formulas"), tr("Corrected by you")});
    m_counts = new QLabel(this);
    m_undo = new QPushButton(tr("Undo"), this);
    m_redo = new QPushButton(tr("Redo"), this);
    m_historyButton = new QPushButton(tr("History…"), this);
    bar->addWidget(m_filter);
    bar->addWidget(m_counts, 1);
    bar->addWidget(m_undo);
    bar->addWidget(m_redo);
    bar->addWidget(m_historyButton);
    root->addLayout(bar);

    auto *split = new QSplitter(this);
    m_list = new QListWidget(split);
    m_list->setMinimumWidth(260);
    m_list->setWordWrap(true);
    m_list->setTextElideMode(Qt::ElideRight);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *right = new QWidget(split);
    auto *col = new QVBoxLayout(right);
    auto label = [&](const QString &text) {
        auto *l = new QLabel(text, right);
        QFont f = l->font();
        f.setBold(true);
        l->setFont(f);
        return l;
    };
    auto card = [&](QLabel *l) {
        l->setAlignment(Qt::AlignCenter);
        l->setMinimumHeight(70);
        l->setAutoFillBackground(true);
        QPalette p = l->palette();
        p.setColor(QPalette::Window, Qt::white);
        p.setColor(QPalette::WindowText, Qt::black);
        l->setPalette(p);
        return l;
    };
    col->addWidget(label(tr("Scan")));
    m_scan = card(new QLabel(right));
    m_scan->setMinimumHeight(110);
    col->addWidget(m_scan);
    m_status = new QLabel(right);
    m_status->setWordWrap(true);
    col->addWidget(m_status);
    col->addWidget(label(tr("Your reading (LaTeX)")));
    m_editor = new QPlainTextEdit(right);
    m_editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_editor->setFixedHeight(90);
    col->addWidget(m_editor);
    m_preview = card(new QLabel(right));
    col->addWidget(m_preview);
    m_previewError = new QLabel(right);
    QPalette ep = m_previewError->palette();
    ep.setColor(QPalette::WindowText, Theme::Danger);
    m_previewError->setPalette(ep);
    col->addWidget(m_previewError);
    auto *candidates = new QHBoxLayout;
    auto candidate = [&](const QString &title, QLabel **image, QPushButton **use) {
        auto *box = new QVBoxLayout;
        box->addWidget(label(title));
        *image = card(new QLabel(right));
        box->addWidget(*image);
        *use = new QPushButton(tr("Use this reading"), right);
        box->addWidget(*use);
        candidates->addLayout(box, 1);
    };
    candidate(tr("First reader"), &m_candidateA, &m_useA);
    candidate(tr("Second reader"), &m_candidateB, &m_useB);
    col->addLayout(candidates);
    auto *actions = new QHBoxLayout;
    m_revert = new QPushButton(tr("Back to machine reading"), right);
    m_confirm = new QPushButton(right); // unused: one Save button covers both
    m_confirm->hide();
    m_save = new QPushButton(tr("Save reading"), right);
    m_save->setToolTip(tr("Keep the reading in the editor (Ctrl+Enter). Unchanged = you confirm it."));
    m_save->setDefault(true);
    m_next = new QPushButton(tr("Next to review ›"), right);
    actions->addWidget(m_revert);
    actions->addStretch(1);
    actions->addWidget(m_confirm);
    actions->addWidget(m_save);
    actions->addWidget(m_next);
    col->addLayout(actions);
    col->addStretch(1);
    split->setStretchFactor(1, 1);
    root->addWidget(split, 1);

    m_previewTimer = new QTimer(this);
    m_previewTimer->setSingleShot(true);
    m_previewTimer->setInterval(120);
    connect(m_previewTimer, &QTimer::timeout, this, &FormulaReviewDialog::renderPreview);
    connect(m_editor, &QPlainTextEdit::textChanged, m_previewTimer, qOverload<>(&QTimer::start));
    connect(m_filter, &QComboBox::currentIndexChanged, this, &FormulaReviewDialog::rebuildList);
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        m_current = row;
        showCurrent();
    });
    connect(m_save, &QPushButton::clicked, this, [this] { saveCurrent(false); });
    connect(m_revert, &QPushButton::clicked, this, &FormulaReviewDialog::revertCurrent);
    connect(m_next, &QPushButton::clicked, this, &FormulaReviewDialog::nextNeedingReview);
    connect(m_useA, &QPushButton::clicked, this, [this] {
        if (const FormulaRecord *r = current()) m_editor->setPlainText(FormulaLatex::tidy(r->latexA));
    });
    connect(m_useB, &QPushButton::clicked, this, [this] {
        if (const FormulaRecord *r = current()) m_editor->setPlainText(FormulaLatex::tidy(r->latexB));
    });
    connect(m_undo, &QPushButton::clicked, this, [this] { m_corrections->undo(); });
    connect(m_redo, &QPushButton::clicked, this, [this] { m_corrections->redo(); });
    connect(m_historyButton, &QPushButton::clicked, this, [this] {
        HistoryDialog dialog(m_corrections->history(), QStringLiteral("formulas"),
                             QString::fromLatin1(m_corrections->docSha().toHex()),
                             tr("Formula corrections — %1").arg(QFileInfo(m_path).fileName()),
                             [this](qint64 id) { return m_corrections->restoreHistoryRevision(id); },
                             this);
        dialog.exec();
        updateButtons();
    });
    auto *saveKey = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return), this);
    connect(saveKey, &QShortcut::activated, this, [this] { saveCurrent(false); });
    connect(m_corrections, &FormulaCorrections::changed, this, [this] {
        const int keep = m_current;
        rebuildList();
        if (keep >= 0 && keep < m_list->count()) m_list->setCurrentRow(keep);
    });
    m_historyButton->setEnabled(m_corrections->history() != nullptr);
    rebuildList();
}

const FormulaRecord *FormulaReviewDialog::current() const
{
    if (m_current < 0 || m_current >= m_entries.size()) return nullptr;
    const Entry &e = m_entries.at(m_current);
    const auto it = m_records.constFind(e.page);
    if (it == m_records.cend() || e.index >= it->size()) return nullptr;
    return &it->at(e.index);
}

void FormulaReviewDialog::rebuildList()
{
    const int filter = m_filter->currentIndex();
    QList<int> pages = m_records.keys();
    std::sort(pages.begin(), pages.end());
    const Entry previous = (m_current >= 0 && m_current < m_entries.size()) ? m_entries.at(m_current)
                                                                             : Entry{-1, -1};
    m_entries.clear();
    const QSignalBlocker blocker(m_list);
    m_list->clear();
    int total = 0, review = 0, corrected = 0;
    for (const int page : pages) {
        const QVector<FormulaRecord> &records = m_records.value(page);
        for (int i = 0; i < records.size(); ++i) {
            const FormulaRecord &r = records.at(i);
            const FormulaCorrection *c = m_corrections->find(page, r.box);
            const FormulaStatus::Status status = FormulaStatus::of(r, c);
            ++total;
            if (status == FormulaStatus::NeedsReview) ++review;
            if (status == FormulaStatus::Corrected) ++corrected;
            if (filter == 0 && status != FormulaStatus::NeedsReview) continue;
            if (filter == 2 && status != FormulaStatus::Corrected) continue;
            const QString mark = status == FormulaStatus::NeedsReview ? QStringLiteral("⚠")
                               : status == FormulaStatus::Corrected   ? QStringLiteral("✎")
                               : status == FormulaStatus::Pending     ? QStringLiteral("…")
                                                                      : QStringLiteral("✓");
            QString text = FormulaStatus::text(r, c).simplified();
            if (text.size() > 60) text = text.left(58) + QStringLiteral("…");
            m_list->addItem(QStringLiteral("%1  p.%2 · %3\n%4").arg(mark).arg(page + 1).arg(i + 1).arg(text));
            m_entries.append({page, i});
        }
    }
    m_counts->setText(tr("%1 formulas · %2 need a look · %3 corrected").arg(total).arg(review).arg(corrected));
    int row = -1;
    for (int k = 0; k < m_entries.size(); ++k) {
        if (m_entries.at(k).page == previous.page && m_entries.at(k).index == previous.index) row = k;
    }
    if (row < 0 && !m_entries.isEmpty()) row = 0;
    m_current = row;
    if (row >= 0) m_list->setCurrentRow(row);
    showCurrent();
}

QPixmap FormulaReviewDialog::renderLatex(const QString &latex, QString *error) const
{
    const LatexRender::Result r = LatexRender::render(latex, 26.0, Qt::black, Qt::white);
    if (error) *error = r.error;
    if (r.image.isNull()) return {};
    QImage image = r.image;
    if (image.width() > 620) image = image.scaledToWidth(620, Qt::SmoothTransformation);
    return QPixmap::fromImage(image);
}

void FormulaReviewDialog::showCurrent()
{
    const FormulaRecord *r = current();
    const bool any = r != nullptr;
    for (QWidget *w : {static_cast<QWidget *>(m_editor), static_cast<QWidget *>(m_save),
                       static_cast<QWidget *>(m_confirm), static_cast<QWidget *>(m_useA),
                       static_cast<QWidget *>(m_useB)}) {
        w->setEnabled(any);
    }
    if (!r) {
        m_scan->setPixmap({});
        m_scan->setText(m_records.isEmpty() ? tr("No formula has been read yet in this source.")
                                            : tr("Nothing here."));
        m_preview->clear();
        m_candidateA->clear();
        m_candidateB->clear();
        m_status->clear();
        {
            const QSignalBlocker blocker(m_editor);
            m_editor->clear();
        }
        updateButtons();
        return;
    }
    // The scan, at a readable size.
    QImage scan;
    const QRectF box = r->box.adjusted(-3, -3, 3, 3);
    if (Ocr::isImagePath(m_path)) {
        scan = Ocr::loadImage(m_path).copy(box.toAlignedRect());
    } else {
        scan = Pdfium::renderRegion(m_path, r->page, box, 3.0);
    }
    if (scan.width() > 620) scan = scan.scaledToWidth(620, Qt::SmoothTransformation);
    m_scan->setPixmap(QPixmap::fromImage(scan));
    const FormulaCorrection *c = m_corrections->find(r->page, r->box);
    const FormulaStatus::Status status = FormulaStatus::of(*r, c);
    if (status == FormulaStatus::Corrected) {
        m_status->setText(c->confirmed ? tr("You confirmed this reading.")
                                       : tr("Corrected by you. The machine readings are below."));
    } else if (status == FormulaStatus::Pending) {
        m_status->setText(tr("First reading; the second recogniser is still reading this formula."));
    } else if (status == FormulaStatus::Trusted) {
        m_status->setText(tr("Both recognisers read the same formula."));
    } else if (!r->agreed()) {
        m_status->setText(tr("The recognisers disagree: compare their readings with the scan."));
    } else if (FormulaLatex::misread(r->best())) {
        m_status->setText(tr("Both read a †, ♯ or • here, which is often a misread ½ or bold letter: "
                             "please check it."));
    } else {
        m_status->setText(tr("The reading does not render: please check it."));
    }
    QString error;
    const QPixmap a = renderLatex(r->latexA, &error);
    if (a.isNull()) m_candidateA->setText(tr("Does not render"));
    else m_candidateA->setPixmap(a);
    const QPixmap b = renderLatex(r->latexB, &error);
    if (b.isNull()) m_candidateB->setText(tr("Does not render"));
    else m_candidateB->setPixmap(b);
    {
        const QSignalBlocker blocker(m_editor);
        m_editor->setPlainText(FormulaStatus::text(*r, c));
    }
    renderPreview();
    updateButtons();
}

void FormulaReviewDialog::renderPreview()
{
    QString error;
    const QPixmap p = renderLatex(m_editor->toPlainText(), &error);
    if (p.isNull()) {
        m_preview->setPixmap({});
        m_preview->setText(QString());
    } else {
        m_preview->setPixmap(p);
    }
    m_previewError->setText(error);
}

void FormulaReviewDialog::saveCurrent(bool)
{
    const FormulaRecord *r = current();
    if (!r) return;
    const QString latex = m_editor->toPlainText().trimmed();
    if (latex.isEmpty()) return;
    // Unchanged machine reading: the user confirms it.
    const bool confirmed = FormulaLatex::agree(latex, r->best()) && !r->partial;
    const int page = r->page;
    const QRectF box = r->box;
    m_corrections->set(page, box, latex, confirmed);
    if (m_filter->currentIndex() == 0) nextNeedingReview();
}

void FormulaReviewDialog::revertCurrent()
{
    const FormulaRecord *r = current();
    if (r) m_corrections->remove(r->page, r->box);
}

void FormulaReviewDialog::nextNeedingReview()
{
    for (int k = 1; k <= m_entries.size(); ++k) {
        const int row = (qMax(0, m_current) + k) % qMax<qsizetype>(1, m_entries.size());
        const Entry &e = m_entries.at(row);
        const FormulaRecord &r = m_records.value(e.page).at(e.index);
        if (FormulaStatus::of(r, m_corrections->find(e.page, r.box)) == FormulaStatus::NeedsReview) {
            m_list->setCurrentRow(row);
            return;
        }
    }
}

void FormulaReviewDialog::updateButtons()
{
    const FormulaRecord *r = current();
    m_revert->setEnabled(r && m_corrections->find(r->page, r->box));
    const bool showB = r && !r->partial && !r->agreed();
    m_useB->setVisible(showB);
    m_candidateB->setVisible(showB);
    m_undo->setEnabled(m_corrections->canUndo());
    m_redo->setEnabled(m_corrections->canRedo());
}

void FormulaReviewDialog::focusFormula(int page, const QRectF &box)
{
    if (page < 0) {
        m_filter->setCurrentIndex(0);
        if (m_entries.isEmpty()) m_filter->setCurrentIndex(1);
        return;
    }
    for (int pass = 0; pass < 2; ++pass) {
        for (int k = 0; k < m_entries.size(); ++k) {
            const Entry &e = m_entries.at(k);
            if (e.page != page) continue;
            const QRectF b = m_records.value(e.page).at(e.index).box;
            if (box.isNull() || b.intersects(box)) {
                m_list->setCurrentRow(k);
                return;
            }
        }
        m_filter->setCurrentIndex(1); // not among "need a look": show all
    }
}

void FormulaReviewDialog::updatePage(int page, const QVector<FormulaRecord> &records)
{
    m_records.insert(page, records);
    rebuildList();
}
