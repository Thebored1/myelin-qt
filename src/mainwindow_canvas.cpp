#include "mainwindow.h"

#include "markdowneditor.h"
#include "activitybar.h"
#include "documentstore.h"
#include "canvasstore.h"
#include "canvaswidget.h"
#include "sourceexcursion.h"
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
    m_canvasStatus->setText(tr("Saved %1").arg(
        stored->modified.time().toString(QStringLiteral("HH:mm:ss"))));
    refreshCanvasViews();
    m_canvasSaveTimer->stop();
    m_canvasDirty = false;
    m_loading = false;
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
        auto *item = new QListWidgetItem(
            tr("%1 · (%2, %3) · %4×")
                .arg(i + 1)
                .arg(qRound(view.centerX))
                .arg(qRound(view.centerY))
                .arg(view.zoom, 0, 'f', 2),
            m_canvasViews);
        item->setToolTip(tr("Camera position %1 — drag to reorder with ↑ / ↓").arg(i + 1));
        if (i == int(m_canvas->routePosition() + 0.5)) m_canvasViews->setCurrentRow(i);
    }
    if (m_canvasViews->currentRow() < 0 && m_canvasViews->count() > 0) {
        m_canvasViews->setCurrentRow(qBound(0, oldRow, m_canvasViews->count() - 1));
    }
}

void MainWindow::updateCanvasActions()
{
    const bool editable = m_canvas && m_canvas->hasSelection()
        && m_canvas->mode() == CanvasWidget::Mode::Edit;
    if (m_canvasEditButton) m_canvasEditButton->setEnabled(editable);
    if (m_canvasDeleteButton) m_canvasDeleteButton->setEnabled(editable);
    if (m_canvasLinkButton) {
        m_canvasLinkButton->setEnabled(editable && m_canvas->selectedCanLink());
    }
    if (m_canvasUnlinkButton) {
        m_canvasUnlinkButton->setEnabled(editable && m_canvas->selectedHasLinks());
    }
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
    const bool selectedIsDecision = selected.kind == QLatin1String("text");
    if (!selectedIsDecision && selected.kind != QLatin1String("source")) return;
    QVector<const CanvasObject *> candidates;
    for (const CanvasObject &object : m_canvas->canvas().objects) {
        if (object.id == selected.id) continue;
        if (selectedIsDecision && object.kind == QLatin1String("source")) {
            candidates.append(&object);
        } else if (!selectedIsDecision && object.kind == QLatin1String("text")) {
            candidates.append(&object);
        }
    }
    if (candidates.isEmpty()) {
        QMessageBox::information(this, tr("Support link"),
            tr("Add a text decision or a source object to the canvas first, then link them."));
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Link observation to decision"));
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
            label = tr("Decision · %1").arg(object->text.simplified().left(56));
        }
        counterpart->addItem(label, object->id);
    }
    auto *labelEdit = new QLineEdit(QStringLiteral("supports"), &dialog);
    auto *hint = new QLabel(
        tr("The arrow points from the observation toward the decision it supports. "
           "In Read mode, clicking a linked object frames the exact pair."), &dialog);
    hint->setWordWrap(true);
    form->addRow(selectedIsDecision ? tr("Supported by") : tr("Supports decision"), counterpart);
    form->addRow(tr("Relation label"), labelEdit);
    form->addRow(QString(), hint);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    const QString chosen = counterpart->currentData().toString();
    const bool ok = selectedIsDecision
        ? m_canvas->addSupportLink(selected.id, chosen, labelEdit->text())
        : m_canvas->addSupportLink(chosen, selected.id, labelEdit->text());
    if (!ok) {
        QMessageBox::information(this, tr("Support link"),
                                 tr("That link already exists or could not be created."));
        return;
    }
    updateCanvasActions();
    m_canvasStatus->setText(tr("Linked observation to decision"));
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
    if (!m_canvas->addSourceObject(copy)) {
        QFile::setPermissions(copy, QFile::permissions(copy) | QFileDevice::WriteOwner);
        QFile::remove(copy);
    } else {
        m_canvas->setFocus();
    }
}

void MainWindow::editCanvasObject()
{
    if (!m_canvas || !m_canvas->hasSelection()) return;
    CanvasObject object = m_canvas->selectedObject();
    QDialog dialog(this);
    dialog.setWindowTitle(object.kind == QLatin1String("text") ? tr("Edit text")
                                                               : tr("Edit source region"));
    auto *root = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    root->addLayout(form);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (object.kind == QLatin1String("text")) {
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
        form->addRow(tr("Text"), text);
        form->addRow(tr("Font size"), fontSize);
        form->addRow(QString(), bold);
        form->addRow(QString(), italic);
        form->addRow(tr("Alignment"), align);
        if (dialog.exec() != QDialog::Accepted) return;
        object.text = text->toPlainText();
        object.fontSize = fontSize->value();
        object.bold = bold->isChecked();
        object.italic = italic->isChecked();
        object.align = align->currentData().toInt();
        m_canvas->updateSelectedObject(object);
        return;
    }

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
                 "Leave width and height zero to show the whole source.")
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
    form->addRow(QString(), hint);
    if (dialog.exec() != QDialog::Accepted) return;
    object.page = page->value() - 1;
    if (cropW->value() <= 0 || cropH->value() <= 0) {
        object.sourceRect = QRectF();
    } else {
        object.sourceRect = QRectF(cropX->value(), cropY->value(),
                                   cropW->value(), cropH->value());
    }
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
        QPdfDocument document;
        if (document.load(path) == QPdfDocument::Error::None && document.pageCount() > 0) {
            page = qBound(0, page, document.pageCount() - 1);
            const QSizeF points = document.pagePointSize(page);
            extent = points;
            // High-resolution page raster for inspection; the original file
            // can also be opened in its own application.
            qreal scale = 3.0;
            const qreal largest = qMax(points.width(), points.height()) * scale;
            if (largest > 4096.0) scale *= 4096.0 / largest;
            const QSize target(qMax(1, qRound(points.width() * scale)),
                               qMax(1, qRound(points.height() * scale)));
            QPdfDocumentRenderOptions options;
            options.setScaledSize(target);
            image = document.render(page, target, options);
        }
    }
    SourceExcursionDialog dialog(path, image, extent,
                                 extent.isEmpty() ? QRectF() : sourceRect, this);
    dialog.exec();
}

