#include "mainwindow.h"

#include "markdowneditor.h"
#include "activitybar.h"
#include "documentstore.h"
#include "canvascuration.h"
#include "canvasvalidation.h"
#include "canvasstore.h"
#include "canvaswidget.h"
#include "sourceexcursion.h"
#include "sourceidentitybinder.h"
#include "exporter.h"
#include "findbar.h"
#include "homewidgets.h"
#include "paperfetch.h"
#include "paragraphindex.h"
#include "searchindex.h"
#include "searchpalette.h"
#include "markdownrenderer.h"
#include "note.h"
#include "notestore.h"
#include "sourcepane.h"
#include "theme.h"
#include "windowchrome.h"

#include <QAction>
#include <QResizeEvent>
#include <functional>
#include <QMouseEvent>
#include <QPainter>
#include <QLocale>
#include <QGridLayout>
#include <QScrollArea>
#include <QStackedWidget>
#include <QFrame>
#include <QFontDatabase>
#include <QApplication>
#include <QInputDialog>
#include <QMenu>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QUrlQuery>
#include <QJsonObject>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QImageReader>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QPdfDocument>
#include <QPixmap>
#include <QScreen>
#include <QCloseEvent>
#include <QDir>
#include <QSettings>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QFont>
#include <QKeyEvent>
#include <QKeySequence>
#include <QShowEvent>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>
#include <QVector>

#include <algorithm>

#include "mainwindow_p.h"

using namespace MainWindowDetail;

void MainWindow::createCanvas()
{
    flushPendingSave();
    if (!m_search->text().isEmpty()) {
        m_search->clear();
    }
    const CanvasWork canvas = m_canvases->createCanvas();
    switchToCanvas(canvas.id);
    showNoteScreen(); // redirects to the canvas screen
    m_canvasTitle->setFocus();
    m_canvasTitle->selectAll();
}

void MainWindow::switchToCanvas(const QString &id)
{
    const CanvasWork *stored = m_canvases->canvas(id);
    if (!stored) return;
    if (id == m_currentCanvasId) {
        m_screens->setCurrentWidget(m_canvasScreen);
        m_homeButton->setEnabled(true);
        updateEditorState();
        selectWorkInList(id);
        m_canvas->setFocus();
        return;
    }
    flushPendingSave();
    saveSourcePaneWidth();
    ++m_sourceLoadSerial;
    m_sourcesPending = false;
    m_pendingSourceNote.clear();

    m_loading = true;
    m_currentId.clear();
    m_currentDocumentId.clear();
    m_currentCanvasId = id;
    m_canvas->setCanvas(*stored);
    m_canvas->setMode(CanvasWidget::Mode::Edit);
    {
        QSignalBlocker block(m_canvasModeButton);
        m_canvasModeButton->setChecked(false);
        m_canvasModeButton->setText(tr("Read"));
    }
    m_canvasTitle->setText(stored->title);
    m_canvasTitle->setCursorPosition(0);
    m_canvasTitle->setReadOnly(false);
    {
        // Stored timestamps are UTC; show local time, and the date when the
        // last save was not today.
        const QDateTime saved = stored->modified.toLocalTime();
        m_canvasStatus->setText(saved.date() == QDate::currentDate()
            ? tr("Saved %1").arg(saved.time().toString(QStringLiteral("HH:mm:ss")))
            : tr("Saved %1").arg(QLocale().toString(saved, QLocale::ShortFormat)));
    }
    refreshCanvasViews();
    m_canvasSaveTimer->stop();
    m_canvasDirty = false;
    m_loading = false;
    updateCanvasModeChrome();
    updateCanvasActions();
    m_screens->setCurrentWidget(m_canvasScreen);
    m_homeButton->setEnabled(true);
    updateEditorState();
    selectWorkInList(id);
    m_canvas->setFocus();
}

void MainWindow::markCanvasDirty()
{
    if (m_loading || m_currentCanvasId.isEmpty()) return;
    m_canvasDirty = true;
    m_canvasSaveTimer->start();
    if (m_canvasStatus) m_canvasStatus->setText(tr("Unsaved changes…"));
}

void MainWindow::saveCurrentCanvas()
{
    if (m_canvasSaveTimer) m_canvasSaveTimer->stop();
    if (m_currentCanvasId.isEmpty() || !m_canvas || !m_canvasDirty) return;
    if (!m_canvases->canvas(m_currentCanvasId)) return;
    CanvasWork canvas = m_canvas->canvas();
    canvas.title = m_canvasTitle ? m_canvasTitle->text() : canvas.title;
    if (m_canvases->save(canvas)) {
        m_canvasDirty = false;
        if (m_canvasStatus) {
            m_canvasStatus->setText(tr("Saved %1").arg(
                QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))));
        }
    } else if (m_canvasStatus) {
        m_canvasStatus->setText(tr("Could not save the canvas"));
    }
}

void MainWindow::refreshCanvasViews()
{
    if (!m_canvasViews || !m_canvas) return;
    const int oldRow = m_canvasViews->currentRow();
    const QSignalBlocker block(m_canvasViews);
    m_canvasViews->clear();
    const QVector<CanvasView> &views = m_canvas->views();
    for (int i = 0; i < views.size(); ++i) {
        const CanvasView &view = views.at(i);
        const QString staleBadge = view.frameBroken ? tr("  ⚠ broken frame")
            : view.sceneChanged ? tr("  ⚠ scene changed") : QString();
        auto *item = new QListWidgetItem(
            tr("%1   %2%3").arg(i + 1)
                .arg(view.name.isEmpty() ? tr("View %1").arg(i + 1) : view.name)
                .arg(staleBadge),
            m_canvasViews);
        item->setToolTip(view.stale
            ? tr("%1\nRight-click → Update to current camera%2 or remove it.")
                  .arg(view.staleReason.isEmpty()
                           ? tr("This view no longer matches its intended state.")
                           : view.staleReason,
                       view.frameBroken ? QString() : tr(" / Acknowledge content change"))
            : tr("Camera at (%1, %2), %3% zoom\n"
                 "Click to fly there · double-click to rename · right-click for more")
                  .arg(qRound(view.centerX))
                  .arg(qRound(view.centerY))
                  .arg(qRound(view.zoom * 100)));
        if (view.stale) item->setForeground(Theme::Warning);
        if (i == int(m_canvas->routePosition() + 0.5)) m_canvasViews->setCurrentRow(i);
    }
    if (m_canvasViews->currentRow() < 0 && m_canvasViews->count() > 0) {
        m_canvasViews->setCurrentRow(qBound(0, oldRow, m_canvasViews->count() - 1));
    }
}

void MainWindow::updateCanvasActions()
{
    if (!m_canvas) return;
    const bool composing = m_canvas->mode() == CanvasWidget::Mode::Edit;
    const bool editable = composing && m_canvas->hasSelection();
    const bool canLink = editable && m_canvas->selectedCanLink();
    const bool canUnlink = editable && m_canvas->selectedHasLinks();
    const int count = editable ? int(m_canvas->selectionIndices().size()) : 0;
    // The permanent selection sidebar stays docked; its controls enable only
    // for states they apply to, with a short state hint.
    if (m_canvasEditButton) m_canvasEditButton->setEnabled(editable);
    if (m_canvasLinkButton) m_canvasLinkButton->setEnabled(canLink);
    if (m_canvasUnlinkButton) m_canvasUnlinkButton->setEnabled(canUnlink);
    if (m_canvasDeleteButton) m_canvasDeleteButton->setEnabled(editable);
    if (m_canvasSelectionHint) {
        m_canvasSelectionHint->setText(!composing
            ? tr("Switch to Edit mode to edit the selection.")
            : editable ? tr("%n selected object(s).", nullptr, count)
                       : tr("Select an object to edit, link or remove it."));
    }
    // Shortcut-carrying actions follow the same state so a key never fires
    // an operation that does not apply (menus refresh themselves on open).
    auto enable = [this](const char *key, bool on) {
        if (QAction *a = m_canvasActions.value(QLatin1String(key))) a->setEnabled(on);
    };
    enable("edit", editable);
    enable("delete", editable);
    enable("group", count >= 2);
    enable("ungroup", editable && !m_canvas->selectionGroupId().isEmpty());
    enable("front", editable);
    enable("forward", editable);
    enable("backward", editable);
    enable("back", editable);
    enable("selectAll", composing && !m_canvas->canvas().objects.isEmpty());
    enable("link", canLink);
    enable("unlink", editable && m_canvas->selectedHasLinks());
    enable("retain", editable);
    enable("captureStage", composing);
    auto enableMenu = [this](const char *key, bool on) {
        if (QMenu *m = m_canvasMenus.value(QLatin1String(key))) m->menuAction()->setEnabled(on);
    };
    enableMenu("align", count >= 2);
    enableMenu("distribute", count >= 3);
    enableMenu("order", editable);
    enableMenu("mask", editable);
    updateCanvasRouteButton();
}

void MainWindow::updateCanvasRouteButton()
{
    if (!m_canvasRouteButton || !m_canvas) return;
    const bool read = m_canvas->mode() == CanvasWidget::Mode::Read;
    m_canvasRouteButton->setEnabled(read);
    if (!read) {
        m_canvasRouteButton->setText(tr("Free inspect"));
        m_canvasRouteButton->setToolTip(
            tr("In Read mode, stop following the route and inspect freely"));
        return;
    }
    const bool exploring = m_canvas->exploring();
    m_canvasRouteButton->setText(exploring ? tr("Return to route") : tr("Free inspect"));
    m_canvasRouteButton->setToolTip(
        exploring ? tr("Return to your route position without losing your place (Esc)")
                  : tr("Stop the route and inspect freely; wheel pans and Ctrl+wheel zooms"));
}

void MainWindow::linkCanvasObject()
{
    if (!m_canvas || !m_canvas->hasSelection()) return;
    const CanvasObject selected = m_canvas->selectedObject();
    const bool selectedIsDecision = selected.isTextLike() || selected.kind == QLatin1String("visual");
    if (!selectedIsDecision && selected.kind != QLatin1String("source")) return;
    QVector<const CanvasObject *> candidates;
    for (const CanvasObject &object : m_canvas->canvas().objects) {
        if (object.id == selected.id) continue;
        if (selectedIsDecision && object.kind == QLatin1String("source")) {
            candidates.append(&object);
        } else if (!selectedIsDecision
                   && (object.isTextLike() || object.kind == QLatin1String("visual"))) {
            candidates.append(&object);
        }
    }
    if (candidates.isEmpty()) {
        QMessageBox::information(this, tr("Link evidence"),
            tr("Add a text decision or a source object to the canvas first, then link them."));
        return;
    }
    const Note *note = m_currentId.isEmpty() ? nullptr : m_store->note(m_currentId);
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Link evidence to claim"));
    auto *root = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    root->addLayout(form);
    auto *counterpart = new QComboBox(&dialog);
    for (const CanvasObject *object : candidates) {
        QString label;
        if (object->kind == QLatin1String("source")) {
            label = tr("Observation · %1 (p.%2)")
                .arg(QFileInfo(object->sourcePath).fileName())
                .arg(object->page + 1);
        } else {
            const QString title = object->isTextLike() ? object->text.simplified()
                                                       : object->visualKind;
            label = tr("Claim · %1").arg(title.left(56));
        }
        counterpart->addItem(label, object->id);
    }
    auto *labelEdit = new QLineEdit(QStringLiteral("supports"), &dialog);
    auto *evidenceBox = new QComboBox(&dialog);
    evidenceBox->addItem(tr("Loose association (whole objects — not verified evidence)"),
                         QStringLiteral("association"));
    evidenceBox->addItem(tr("Note anchor (verified locator)"), QStringLiteral("anchor"));
    evidenceBox->addItem(tr("Visual region on the Source (verified locator)"),
                         QStringLiteral("region"));
    auto *anchorCombo = new QComboBox(&dialog);
    auto *regionLabel = new QLabel(&dialog);
    regionLabel->setWordWrap(true);
    auto *hint = new QLabel(
        tr("Evidence says what supports the claim; the camera route says how to reveal it. "
           "A whole-object association is never presented as verified support."), &dialog);
    hint->setWordWrap(true);
    form->addRow(selectedIsDecision ? tr("Supported by") : tr("Supports claim"), counterpart);
    form->addRow(tr("Relation label"), labelEdit);
    form->addRow(tr("Evidence"), evidenceBox);
    form->addRow(tr("Note anchor"), anchorCombo);
    form->addRow(QString(), regionLabel);
    form->addRow(QString(), hint);

    auto sourceObject = [&]() -> const CanvasObject * {
        const QString sourceId = selectedIsDecision
            ? counterpart->currentData().toString() : selected.id;
        for (const CanvasObject &object : m_canvas->canvas().objects) {
            if (object.id == sourceId) return &object;
        }
        return nullptr;
    };
    auto refreshEvidenceUi = [&]() {
        const CanvasObject *source = sourceObject();
        const QString kind = evidenceBox->currentData().toString();
        anchorCombo->setEnabled(kind == QLatin1String("anchor"));
        anchorCombo->clear();
        if (kind == QLatin1String("anchor")) {
            if (note && source && source->sourceSha256.size() == 32) {
                for (const Anchor &anchor : note->anchors) {
                    if (anchor.sourceSha256 != source->sourceSha256) continue;
                    anchorCombo->addItem(
                        tr("“%1” · p.%2 · %3")
                            .arg(anchor.text.simplified().left(42))
                            .arg(anchor.page + 1)
                            .arg(anchor.id), anchor.id);
                }
            }
            if (anchorCombo->count() == 0) {
                anchorCombo->addItem(tr("No matching anchor in the current note"), QString());
            }
        }
        if (kind == QLatin1String("region")) {
            if (!source || source->kind != QLatin1String("source")) {
                regionLabel->setText(tr("Select a placed Source object."));
            } else {
                QRectF region = source->sourceRect;
                if (region.isEmpty()) {
                    const QSizeF extent = m_canvas->sourceExtent(source->sourcePath, source->page);
                    if (extent.width() > 0 && extent.height() > 0) {
                        region = QRectF(0, 0, extent.width(), extent.height());
                    }
                }
                if (region.isEmpty()) {
                    regionLabel->setText(tr("This Source has no valid page/region to cite."));
                } else {
                    regionLabel->setText(tr("Page %1 · region (%2, %3, %4 × %5) %6")
                                             .arg(source->page + 1)
                                             .arg(region.x(), 0, 'f', 1)
                                             .arg(region.y(), 0, 'f', 1)
                                             .arg(region.width(), 0, 'f', 1)
                                             .arg(region.height(), 0, 'f', 1)
                                             .arg(QFileInfo(source->sourcePath).suffix().toLower()
                                                      == QLatin1String("pdf")
                                                      ? tr("PDF points") : tr("pixels")));
                }
            }
        } else {
            regionLabel->clear();
        }
    };
    connect(counterpart, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [refreshEvidenceUi](int) { refreshEvidenceUi(); });
    connect(evidenceBox, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [refreshEvidenceUi](int) { refreshEvidenceUi(); });
    refreshEvidenceUi();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;

    const QString chosen = counterpart->currentData().toString();
    const CanvasObject *source = sourceObject();
    if (!source || source->kind != QLatin1String("source")) {
        QMessageBox::warning(this, tr("Link evidence"), tr("The placed Source is missing."));
        return;
    }
    CanvasLink link;
    link.fromId = selectedIsDecision ? selected.id : chosen;
    link.toId = selectedIsDecision ? chosen : selected.id;
    link.label = labelEdit->text().trimmed().isEmpty() ? QStringLiteral("supports")
                                                       : labelEdit->text().trimmed();
    link.evidenceKind = evidenceBox->currentData().toString();
    link.evidenceSourceId = source->sourceId;
    link.evidenceRevision = source->sourceSha256.size() == 32
        ? QString::fromLatin1(source->sourceSha256.toHex()) : QString();
    if (link.evidenceKind == QLatin1String("anchor")) {
        const QString anchorId = anchorCombo->currentData().toString();
        if (anchorId.isEmpty() || !note) {
            QMessageBox::information(this, tr("Link evidence"),
                tr("Choose an existing note anchor that points at this Source revision."));
            return;
        }
        link.evidenceNoteId = note->id;
        link.evidenceAnchorId = anchorId;
        const QVector<int> pieces = Note::anchorIndices(note->anchors, anchorId);
        if (!pieces.isEmpty()) link.evidencePage = note->anchors.at(pieces.first()).page;
        link.evidenceSourceId = source->sourceId;
    } else if (link.evidenceKind == QLatin1String("region")) {
        link.evidencePage = source->page;
        link.evidenceRegion = source->sourceRect;
        if (link.evidenceRegion.isEmpty()) {
            const QSizeF extent = m_canvas->sourceExtent(source->sourcePath, source->page);
            link.evidenceRegion = QSizeF(extent).isEmpty()
                ? QRectF() : QRectF(QPointF(0, 0), extent);
        }
        if (link.evidenceRegion.isEmpty()) {
            QMessageBox::information(this, tr("Link evidence"),
                tr("This Source has no page/region geometry to cite."));
            return;
        }
    }
    {
        CanvasWork preview = m_canvas->canvas();
        preview.links.append(link);
        const CanvasCuration::AnchorLookup verifyLookup =
            [this](const QString &noteId, const QString &anchorId, Anchor *out) -> bool {
                const Note *n = m_store->note(noteId);
                if (!n) return false;
                const QVector<int> pieces = Note::anchorIndices(n->anchors, anchorId);
                if (pieces.isEmpty()) return false;
                if (out) *out = n->anchors.at(pieces.first());
                return true;
            };
        const CanvasCuration::EvidenceVerification verified =
            CanvasValidation::verifyEvidence(preview, link, verifyLookup);
        if (!verified.ok) {
            QMessageBox::information(this, tr("Link evidence"),
                tr("This evidence locator cannot be verified against the placed Source: %1")
                    .arg(verified.reason));
            return;
        }
    }
    if (!m_canvas->addCanvasLink(link)) {
        QMessageBox::information(this, tr("Link evidence"),
            tr("That link already exists or its evidence identity could not be stored."));
        return;
    }
    updateCanvasActions();
    m_canvasStatus->setText(link.isVerifiedEvidence()
        ? tr("Linked verified evidence (%1)").arg(link.evidenceKind)
        : tr("Linked loose association — not verified evidence"));
    m_canvas->setFocus();
}

void MainWindow::unlinkCanvasObject()
{
    if (!m_canvas || !m_canvas->selectedHasLinks()) return;
    const int removed = m_canvas->removeLinksForSelected();
    updateCanvasActions();
    if (removed > 0) m_canvasStatus->setText(tr("Removed %n support link(s)", nullptr, removed));
    m_canvas->setFocus();
}

void MainWindow::addCanvasSource()
{
    if (m_currentCanvasId.isEmpty() || !m_canvas) return;
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Add source to canvas"), QString(),
        tr("Sources (*.pdf *.png *.jpg *.jpeg *.webp *.bmp *.gif);;"
           "PDF (*.pdf);;Images (*.png *.jpg *.jpeg *.webp *.bmp *.gif);;All files (*)"));
    if (path.isEmpty()) return;
    const QString copy = m_canvases->importSource(m_currentCanvasId, path);
    if (copy.isEmpty()) {
        QMessageBox::warning(this, tr("Add source"),
                             tr("Could not copy the source into the canvas."));
        return;
    }
    // Gather known SourceInfo inputs here; identity matching/detection policy
    // lives in the headless SourceIdentityBinder.
    QVector<SourceIdentityBinder::KnownSource> knownSources;
    for (const Note &note : m_store->notes()) {
        for (auto it = note.sourceInfo.cbegin(); it != note.sourceInfo.cend(); ++it) {
            if (it.value().id.isEmpty()) continue;
            QByteArray recordedSha;
            for (const Anchor &anchor : note.anchors) {
                if (anchor.sourceSha256.size() == 32 && anchor.sourceUri == it.key()) {
                    recordedSha = anchor.sourceSha256;
                    break;
                }
            }
            knownSources.append({it.key(), it.value(), recordedSha});
        }
    }
    const SourceIdentityBinder::Binding binding =
        SourceIdentityBinder::bindSource(copy, knownSources, path);
    const SourceInfo &sourceInfo = binding.info;
    if (!m_canvas->addSourceObject(copy, sourceInfo, binding.relatedLibraryId)) {
        // Never remove a deduplicated private copy still referenced by the Work.
        if (!m_canvas->canvas().sources.contains(copy)) {
            QFile::setPermissions(copy, QFile::permissions(copy) | QFileDevice::WriteOwner);
            QFile::remove(copy);
        }
    } else {
        m_canvas->setFocus();
    }
}

namespace {

QVector<QPointF> parseNormalizedPoints(const QString &text)
{
    QVector<QPointF> points;
    for (const QString &item : text.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        const QStringList parts = item.split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (parts.size() != 2) continue;
        bool okX = false, okY = false;
        const qreal x = parts.at(0).trimmed().toDouble(&okX);
        const qreal y = parts.at(1).trimmed().toDouble(&okY);
        if (okX && okY) points.append(QPointF(x, y));
    }
    return points;
}

QString formatNormalizedPoints(const QVector<QPointF> &points)
{
    QStringList out;
    for (const QPointF &p : points) {
        out.append(QStringLiteral("%1,%2").arg(p.x(), 0, 'f', 4).arg(p.y(), 0, 'f', 4));
    }
    return out.join(QStringLiteral("; "));
}

void addTreatmentRows(QFormLayout *form, CanvasObject &object, QDialog &dialog,
                      QDoubleSpinBox **opacitySpin, QCheckBox **grayCheck)
{
    auto *opacity = new QDoubleSpinBox(&dialog);
    opacity->setRange(0, 100);
    opacity->setDecimals(0);
    opacity->setSuffix(QStringLiteral(" %"));
    opacity->setValue(qBound<qreal>(0, object.opacity, 1) * 100);
    auto *gray = new QCheckBox(QObject::tr("Grayscale"), &dialog);
    gray->setChecked(object.grayscale);
    form->addRow(QObject::tr("Opacity"), opacity);
    form->addRow(QString(), gray);
    *opacitySpin = opacity;
    *grayCheck = gray;
}

} // namespace

void MainWindow::editCanvasObject()
{
    if (!m_canvas || !m_canvas->hasSelection()) return;
    CanvasObject object = m_canvas->selectedObject();
    QDialog dialog(this);
    const QString title = object.isTextLike() ? tr("Edit label / text")
        : object.kind == QLatin1String("source") ? tr("Edit source window")
        : object.kind == QLatin1String("visual") ? tr("Edit visual object")
        : object.kind == QLatin1String("connector") ? tr("Edit connector")
        : tr("Edit shape");
    dialog.setWindowTitle(title);
    auto *root = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    root->addLayout(form);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    QDoubleSpinBox *opacitySpin = nullptr;
    QCheckBox *grayCheck = nullptr;

    if (object.isTextLike()) {
        auto *text = new QPlainTextEdit(object.text, &dialog);
        text->setMinimumHeight(140);
        text->setMinimumWidth(360);
        auto *fontSize = new QDoubleSpinBox(&dialog);
        fontSize->setRange(8, 240);
        fontSize->setDecimals(1);
        fontSize->setSuffix(QStringLiteral(" u"));
        fontSize->setValue(object.fontSize);
        auto *bold = new QCheckBox(tr("Bold"), &dialog);
        bold->setChecked(object.bold);
        auto *italic = new QCheckBox(tr("Italic"), &dialog);
        italic->setChecked(object.italic);
        auto *align = new QComboBox(&dialog);
        align->addItem(tr("Left"), 0);
        align->addItem(tr("Center"), 1);
        align->addItem(tr("Right"), 2);
        align->setCurrentIndex(qBound(0, object.align, 2));
        auto *callout = new QSpinBox(&dialog);
        callout->setRange(0, 999);
        callout->setSpecialValueText(tr("No number"));
        callout->setValue(object.callout);
        form->addRow(tr("Text"), text);
        form->addRow(tr("Font size"), fontSize);
        form->addRow(QString(), bold);
        form->addRow(QString(), italic);
        form->addRow(tr("Alignment"), align);
        form->addRow(tr("Callout number"), callout);
        addTreatmentRows(form, object, dialog, &opacitySpin, &grayCheck);
        grayCheck->setVisible(false);
        if (dialog.exec() != QDialog::Accepted) return;
        object.text = text->toPlainText();
        object.fontSize = fontSize->value();
        object.bold = bold->isChecked();
        object.italic = italic->isChecked();
        object.align = align->currentData().toInt();
        object.callout = callout->value();
        object.opacity = opacitySpin->value() / 100.0;
        m_canvas->updateSelectedObject(object);
        return;
    }

    if (object.kind == QLatin1String("shape") || object.kind == QLatin1String("connector")) {
        auto *shapeLabel = new QLabel(object.shape.isEmpty() ? object.kind : object.shape, &dialog);
        auto *fill = new QLineEdit(object.fill, &dialog);
        fill->setPlaceholderText(tr("transparent"));
        auto *stroke = new QLineEdit(object.stroke, &dialog);
        stroke->setPlaceholderText(QStringLiteral("#b4c2dc"));
        auto *width = new QDoubleSpinBox(&dialog);
        width->setRange(0, 64);
        width->setSingleStep(0.5);
        width->setValue(object.strokeWidth);
        auto *pointsEdit = new QLineEdit(formatNormalizedPoints(object.points), &dialog);
        pointsEdit->setPlaceholderText(QStringLiteral("0,0.5; 1,0.5  (normalized 0..1)"));
        form->addRow(tr("Shape"), shapeLabel);
        form->addRow(tr("Fill colour"), fill);
        form->addRow(tr("Stroke colour"), stroke);
        form->addRow(tr("Stroke width"), width);
        if (object.kind == QLatin1String("shape")) {
            form->addRow(tr("Points"), pointsEdit);
        }
        QComboBox *fromCombo = nullptr;
        QComboBox *toCombo = nullptr;
        if (object.kind == QLatin1String("connector")) {
            fromCombo = new QComboBox(&dialog);
            toCombo = new QComboBox(&dialog);
            fromCombo->addItem(tr("Unanchored (use points)"), QString());
            toCombo->addItem(tr("Unanchored (use points)"), QString());
            for (const CanvasObject &other : m_canvas->canvas().objects) {
                if (other.id == object.id || other.kind == QLatin1String("connector")) continue;
                const QString label = other.isTextLike() ? other.text.simplified().left(30)
                    : other.kind == QLatin1String("source") ? QFileInfo(other.sourcePath).fileName()
                    : other.kind == QLatin1String("visual") ? other.visualKind
                    : other.shape;
                fromCombo->addItem(label, other.id);
                toCombo->addItem(label, other.id);
            }
            const int fromIndex = fromCombo->findData(object.fromId);
            const int toIndex = toCombo->findData(object.toId);
            if (fromIndex >= 0) fromCombo->setCurrentIndex(fromIndex);
            if (toIndex >= 0) toCombo->setCurrentIndex(toIndex);
            form->addRow(tr("From object"), fromCombo);
            form->addRow(tr("To object"), toCombo);
        }
        addTreatmentRows(form, object, dialog, &opacitySpin, &grayCheck);
        grayCheck->setVisible(false);
        if (dialog.exec() != QDialog::Accepted) return;
        object.fill = fill->text().trimmed();
        object.stroke = stroke->text().trimmed();
        object.strokeWidth = width->value();
        if (object.kind == QLatin1String("shape")) {
            const QVector<QPointF> points = parseNormalizedPoints(pointsEdit->text());
            if (!points.isEmpty()) object.points = points;
        }
        if (fromCombo && toCombo) {
            object.fromId = fromCombo->currentData().toString();
            object.toId = toCombo->currentData().toString();
        }
        object.opacity = opacitySpin->value() / 100.0;
        m_canvas->updateSelectedObject(object);
        return;
    }

    if (object.kind == QLatin1String("visual")) {
        auto *kind = new QComboBox(&dialog);
        const QVector<QPair<QString, QString>> kinds{
            {tr("Timeline"), QStringLiteral("timeline")},
            {tr("Matrix"), QStringLiteral("matrix")},
            {tr("Radar chart"), QStringLiteral("radar")},
            {tr("Map"), QStringLiteral("map")},
            {tr("Relational diagram"), QStringLiteral("relations")}};
        for (const auto &[label, value] : kinds) kind->addItem(label, value);
        const int kindIndex = kind->findData(object.visualKind);
        if (kindIndex >= 0) kind->setCurrentIndex(kindIndex);
        auto *data = new QPlainTextEdit(
            QString::fromUtf8(QJsonDocument(object.data).toJson(QJsonDocument::Indented)), &dialog);
        data->setMinimumSize(420, 170);
        auto *recipe = new QPlainTextEdit(
            QString::fromUtf8(QJsonDocument(object.recipe).toJson(QJsonDocument::Indented)), &dialog);
        recipe->setMinimumSize(420, 110);
        auto *hint = new QLabel(
            tr("Visuals keep their data and recipe as JSON. The canvas paints from them at any "
               "size; flattening happens only on export."), &dialog);
        hint->setWordWrap(true);
        form->addRow(tr("Visual type"), kind);
        form->addRow(tr("Data (JSON)"), data);
        form->addRow(tr("Recipe (JSON)"), recipe);
        form->addRow(QString(), hint);
        addTreatmentRows(form, object, dialog, &opacitySpin, &grayCheck);
        grayCheck->setVisible(false);
        if (dialog.exec() != QDialog::Accepted) return;
        QJsonParseError error;
        const QJsonDocument dataDoc = QJsonDocument::fromJson(data->toPlainText().toUtf8(), &error);
        if (dataDoc.isNull() || !dataDoc.isObject()) {
            QMessageBox::warning(this, tr("Edit visual object"),
                                 tr("The visual data is not a valid JSON object: %1")
                                     .arg(error.errorString()));
            return;
        }
        const QJsonDocument recipeDoc =
            QJsonDocument::fromJson(recipe->toPlainText().toUtf8(), &error);
        if (recipeDoc.isNull() || !recipeDoc.isObject()) {
            QMessageBox::warning(this, tr("Edit visual object"),
                                 tr("The visual recipe is not a valid JSON object: %1")
                                     .arg(error.errorString()));
            return;
        }
        object.visualKind = kind->currentData().toString();
        object.data = dataDoc.object();
        object.recipe = recipeDoc.object();
        object.opacity = opacitySpin->value() / 100.0;
        m_canvas->updateSelectedObject(object);
        return;
    }

    // Source window: crop, mask, opacity and grayscale treatment stay live.
    auto *pathLabel = new QLabel(QFileInfo(object.sourcePath).fileName(), &dialog);
    auto *page = new QSpinBox(&dialog);
    const int pageCount = qMax(1, m_canvas->sourcePageCount(object.sourcePath));
    page->setRange(1, pageCount);
    page->setValue(qBound(0, object.page, pageCount - 1) + 1);
    auto *cropX = new QDoubleSpinBox(&dialog);
    auto *cropY = new QDoubleSpinBox(&dialog);
    auto *cropW = new QDoubleSpinBox(&dialog);
    auto *cropH = new QDoubleSpinBox(&dialog);
    for (QDoubleSpinBox *spin : {cropX, cropY, cropW, cropH}) {
        spin->setRange(-100000, 100000);
        spin->setDecimals(2);
        spin->setSingleStep(8);
    }
    if (!object.sourceRect.isEmpty()) {
        cropX->setValue(object.sourceRect.x());
        cropY->setValue(object.sourceRect.y());
        cropW->setValue(object.sourceRect.width());
        cropH->setValue(object.sourceRect.height());
    }
    const QString sourceSuffix = QFileInfo(object.sourcePath).suffix().toLower();
    const bool renderedSource = sourceSuffix == QLatin1String("pdf")
        || sourceSuffix == QLatin1String("png") || sourceSuffix == QLatin1String("jpg")
        || sourceSuffix == QLatin1String("jpeg") || sourceSuffix == QLatin1String("webp")
        || sourceSuffix == QLatin1String("bmp") || sourceSuffix == QLatin1String("gif");
    auto *hint = new QLabel(
        renderedSource
            ? tr("Crop in source units: PDF points for a PDF, pixels for an image. "
                 "Leave width and height zero to show the whole source. Masks, opacity and "
                 "grayscale are non-destructive and apply only on draw/export.")
            : tr("External source: the original opens in its system application for "
                 "inspection; the canvas keeps this live card in place."), &dialog);
    hint->setWordWrap(true);
    if (!renderedSource) {
        page->setEnabled(false);
        cropX->setEnabled(false);
        cropY->setEnabled(false);
        cropW->setEnabled(false);
        cropH->setEnabled(false);
    }
    form->addRow(tr("Source"), pathLabel);
    form->addRow(tr("Page"), page);
    auto *cropRow = new QHBoxLayout;
    cropRow->addWidget(new QLabel(QStringLiteral("X"), &dialog));
    cropRow->addWidget(cropX);
    cropRow->addWidget(new QLabel(QStringLiteral("Y"), &dialog));
    cropRow->addWidget(cropY);
    cropRow->addWidget(new QLabel(QStringLiteral("W"), &dialog));
    cropRow->addWidget(cropW);
    cropRow->addWidget(new QLabel(QStringLiteral("H"), &dialog));
    cropRow->addWidget(cropH);
    form->addRow(tr("Crop"), cropRow);
    auto *mask = new QComboBox(&dialog);
    mask->addItem(tr("None"), QStringLiteral("none"));
    mask->addItem(tr("Rectangle"), QStringLiteral("rect"));
    mask->addItem(tr("Ellipse"), QStringLiteral("ellipse"));
    mask->addItem(tr("Polygon"), QStringLiteral("polygon"));
    const int maskIndex = mask->findData(object.mask);
    if (maskIndex >= 0) mask->setCurrentIndex(maskIndex);
    auto *maskRectRow = new QHBoxLayout;
    auto makeMaskSpin = [&](qreal value) {
        auto *spin = new QDoubleSpinBox(&dialog);
        spin->setRange(0, 1);
        spin->setDecimals(3);
        spin->setSingleStep(0.05);
        spin->setValue(value);
        return spin;
    };
    QDoubleSpinBox *maskX = makeMaskSpin(object.maskRect.x());
    QDoubleSpinBox *maskY = makeMaskSpin(object.maskRect.y());
    QDoubleSpinBox *maskW = makeMaskSpin(object.maskRect.width());
    QDoubleSpinBox *maskH = makeMaskSpin(object.maskRect.height());
    maskRectRow->addWidget(maskX);
    maskRectRow->addWidget(maskY);
    maskRectRow->addWidget(maskW);
    maskRectRow->addWidget(maskH);
    auto *maskPolygon = new QLineEdit(formatNormalizedPoints(object.maskPolygon), &dialog);
    maskPolygon->setPlaceholderText(QStringLiteral("0.5,0.02; 0.98,0.4; 0.8,0.98; 0.2,0.98; 0.02,0.4"));
    form->addRow(tr("Mask"), mask);
    form->addRow(tr("Mask rect (x,y,w,h)"), maskRectRow);
    form->addRow(tr("Mask polygon"), maskPolygon);
    form->addRow(QString(), hint);
    addTreatmentRows(form, object, dialog, &opacitySpin, &grayCheck);
    grayCheck->setEnabled(renderedSource);
    if (dialog.exec() != QDialog::Accepted) return;
    object.page = page->value() - 1;
    if (cropW->value() <= 0 || cropH->value() <= 0) object.sourceRect = QRectF();
    else object.sourceRect = QRectF(cropX->value(), cropY->value(),
                                    cropW->value(), cropH->value());
    object.mask = mask->currentData().toString();
    object.maskRect = QRectF(maskX->value(), maskY->value(), maskW->value(), maskH->value());
    if (object.maskRect.isEmpty()) object.maskRect = QRectF(0, 0, 1, 1);
    const QVector<QPointF> polygon = parseNormalizedPoints(maskPolygon->text());
    if (!polygon.isEmpty()) object.maskPolygon = polygon;
    object.grayscale = grayCheck->isChecked();
    object.opacity = opacitySpin->value() / 100.0;
    m_canvas->updateSelectedObject(object);
}

void MainWindow::showSourceExcursion(const QString &path, int page, const QRectF &sourceRect)
{
    if (path.isEmpty()) return;
    QImage image;
    QSizeF extent;
    const QString suffix = QFileInfo(path).suffix().toLower();
    const bool isImage = suffix == QLatin1String("png") || suffix == QLatin1String("jpg")
        || suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp")
        || suffix == QLatin1String("bmp") || suffix == QLatin1String("gif");
    if (isImage) {
        QImageReader reader(path);
        reader.setAutoTransform(true);
        image = reader.read(); // native full resolution
        extent = QSizeF(image.size());
    } else if (suffix == QLatin1String("pdf")) {
        // The real SourcePane opens PDFs directly at the page/region, so no
        // pre-rendered fallback image is needed here.
        QPdfDocument document;
        if (document.load(path) == QPdfDocument::Error::None && document.pageCount() > 0) {
            page = qBound(0, page, document.pageCount() - 1);
        }
    }
    SourceExcursionDialog dialog(path, image, extent, sourceRect,
                                 page, m_history, this);
    dialog.exec();
}

void MainWindow::openCanvasEvidence(const CanvasLink &link)
{
    if (!m_canvas || !m_canvases) return;
    const CanvasWork live = m_canvas->canvas();
    const CanvasCuration::AnchorLookup lookup =
        [this](const QString &noteId, const QString &anchorId, Anchor *out) -> bool {
            const Note *note = m_store->note(noteId);
            if (!note) return false;
            const QVector<int> pieces = Note::anchorIndices(note->anchors, anchorId);
            if (pieces.isEmpty()) return false;
            if (out) *out = note->anchors.at(pieces.first());
            return true;
        };
    const CanvasCuration::EvidenceVerification evidence =
        CanvasValidation::verifyEvidence(live, link, lookup);
    if (!evidence.ok || !evidence.verified) {
        if (m_canvasStatus) {
            m_canvasStatus->setText(evidence.ok
                ? tr("Loose association — not verified evidence")
                : tr("Evidence link could not be verified: %1").arg(evidence.reason));
        }
        return;
    }
    const CanvasObject *source = nullptr;
    for (const CanvasObject &object : live.objects) {
        if (object.id == link.toId) { source = &object; break; }
    }
    if (!source || source->kind != QLatin1String("source")) {
        if (m_canvasStatus) m_canvasStatus->setText(tr("The placed Source for this evidence is missing."));
        return;
    }
    if (evidence.kind == QLatin1String("anchor")) {
        const Note *note = m_store->note(evidence.noteId);
        if (!note) {
            if (m_canvasStatus) m_canvasStatus->setText(tr("The note containing this evidence anchor is missing."));
            return;
        }
        const QVector<int> pieces = Note::anchorIndices(note->anchors, evidence.anchorId);
        if (pieces.isEmpty()) {
            if (m_canvasStatus) m_canvasStatus->setText(tr("The evidence anchor is missing."));
            return;
        }
        Anchor resolved = note->anchors.at(pieces.first());
        resolved.text = evidence.quote;
        resolved.page = quint16(evidence.page);
        resolved.start = quint32(evidence.start);
        resolved.end = quint32(evidence.end);
        resolved.sourceSha256 = source->sourceSha256;
        resolved.sourceUri = source->sourcePath;
        resolved.blockId = evidence.blockId;
        resolved.blockStart = quint32(evidence.blockStart);
        resolved.blockEnd = quint32(evidence.blockEnd);
        SourceExcursionDialog dialog(source->sourcePath, QImage(), QSizeF(), QRectF(),
                                     evidence.page, m_history, this);
        dialog.showEvidenceAnchor(resolved);
        dialog.exec();
        if (m_canvasStatus) m_canvasStatus->setText(tr("Opened verified note anchor at the exact span"));
        return;
    }
    if (evidence.kind == QLatin1String("region")) {
        const QRectF region = !evidence.region.isEmpty() ? evidence.region : evidence.highlightRect;
        showSourceExcursion(source->sourcePath, evidence.page, region);
        if (m_canvasStatus) m_canvasStatus->setText(tr("Opened verified visual region on page %1")
                                                        .arg(evidence.page + 1));
    }
}

