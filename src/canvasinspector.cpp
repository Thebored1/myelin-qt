#include "canvasinspector.h"

#include "canvaswidget.h"
#include "theme.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QSpinBox>
#include <QColor>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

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

QLabel *fieldLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    QPalette pal = label->palette();
    pal.setColor(QPalette::WindowText, Theme::TextDim);
    label->setPalette(pal);
    QFont font = label->font();
    font.setPointSizeF(qMax(7.0, font.pointSizeF() - 1.0));
    label->setFont(font);
    return label;
}

// Families are listed only when the list opens: selecting text on the canvas
// must not wait for every installed font.
class FontFamilyBox : public QComboBox
{
public:
    FontFamilyBox(const QString &family, QWidget *parent)
        : QComboBox(parent)
    {
        auto *list = new QListView(this);
        list->setUniformItemSizes(true); // or sizing the list loads every face
        setView(list);
        setMaxVisibleItems(14);
        setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        setMinimumContentsLength(10);
        addItem(CanvasInspector::tr("Inter (standard)"), QString());
        if (!family.isEmpty()) {
            addItem(QFontDatabase::hasFamily(family)
                        ? family : CanvasInspector::tr("%1 (not installed)").arg(family), family);
            setCurrentIndex(1);
        }
    }
    void showPopup() override
    {
        fill();
        QComboBox::showPopup();
    }
    void fill()
    {
        if (m_filled) return;
        m_filled = true;
        const QString current = currentData().toString();
        const QSignalBlocker blocker(this);
        QSet<QString> seen{current, Theme::InterfaceFamily};
        for (const QString &listed : QFontDatabase::families()) {
            // "C059 [urw]" names a foundry; the plain family is what a file
            // (and an exported page) can ask for.
            const QString family = listed.section(QStringLiteral(" ["), 0, 0);
            if (seen.contains(family) || QFontDatabase::isPrivateFamily(listed)) continue;
            seen.insert(family);
            addItem(family, family);
            // A symbol font cannot spell its own name.
            if (QFontDatabase::writingSystems(listed).contains(QFontDatabase::Latin)) {
                setItemData(count() - 1, QFont(family), Qt::FontRole);
            }
        }
        view()->setMinimumWidth(240);
    }

private:
    bool m_filled = false;
};

QIcon colourSwatch(const QColor &color)
{
    QPixmap pixmap(32, 32);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(Theme::BorderHi, 1));
    painter.setBrush(color);
    painter.drawRoundedRect(QRectF(1.5, 1.5, 13, 13), 3, 3);
    return QIcon(pixmap);
}

QDoubleSpinBox *cropSpin(QWidget *parent, qreal value)
{
    auto *spin = new QDoubleSpinBox(parent);
    spin->setRange(-100000, 100000);
    spin->setDecimals(2);
    spin->setSingleStep(8);
    spin->setValue(value);
    spin->setMinimumWidth(56);
    return spin;
}

QDoubleSpinBox *maskSpin(QWidget *parent, qreal value)
{
    auto *spin = new QDoubleSpinBox(parent);
    spin->setRange(0, 1);
    spin->setDecimals(3);
    spin->setSingleStep(0.05);
    spin->setValue(value);
    spin->setMinimumWidth(56);
    return spin;
}

QGridLayout *fourSpinGrid(QWidget *parent, const QStringList &names,
                          const QVector<QDoubleSpinBox *> &spins)
{
    auto *grid = new QGridLayout;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(2);
    for (int i = 0; i < 4 && i < spins.size(); ++i) {
        grid->addWidget(fieldLabel(names.value(i), parent), i / 2, (i % 2) * 2);
        grid->addWidget(spins.at(i), i / 2, (i % 2) * 2 + 1);
    }
    return grid;
}

} // namespace

CanvasInspector::CanvasInspector(QWidget *parent)
    : QWidget(parent)
    , m_applyTimer(new QTimer(this))
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);
    m_errorLabel = new QLabel(this);
    m_errorLabel->setWordWrap(true);
    m_errorLabel->setVisible(false);
    QPalette danger = m_errorLabel->palette();
    danger.setColor(QPalette::WindowText, Theme::Danger);
    m_errorLabel->setPalette(danger);
    root->addWidget(m_errorLabel);
    m_content = new QWidget(this);
    root->addWidget(m_content);
    root->addStretch(1);

    m_applyTimer->setSingleShot(true);
    m_applyTimer->setInterval(240);
    connect(m_applyTimer, &QTimer::timeout, this, [this] {
        if (m_pendingApply) m_pendingApply();
    });
}

void CanvasInspector::setCanvas(CanvasWidget *canvas)
{
    if (m_canvas == canvas) return;
    if (m_canvas) disconnect(m_canvas, nullptr, this, nullptr);
    m_canvas = canvas;
    if (m_canvas) {
        connect(m_canvas, &CanvasWidget::selectionChanged, this, &CanvasInspector::refresh);
        connect(m_canvas, &CanvasWidget::historyRestored, this, &CanvasInspector::refresh);
    }
    refresh();
}

void CanvasInspector::clearContent()
{
    m_applyTimer->stop();
    m_pendingApply = nullptr;
    m_errorLabel->clear();
    m_errorLabel->setVisible(false);
    if (QWidget *old = m_content) {
        delete old;
    }
    m_content = new QWidget(this);
    auto *root = qobject_cast<QVBoxLayout *>(layout());
    if (root) root->insertWidget(1, m_content);
}

void CanvasInspector::refresh()
{
    m_objectId.clear();
    clearContent();
    if (!m_canvas || !m_canvas->hasSelection()) return;
    const CanvasObject object = m_canvas->selectedObject();
    if (object.id.isEmpty()) return;
    m_objectId = object.id;
    m_loading = true;
    auto *formLayout = new QVBoxLayout(m_content);
    formLayout->setContentsMargins(0, 0, 0, 0);
    formLayout->setSpacing(6);
    auto *form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(6);
    form->setVerticalSpacing(4);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    formLayout->addLayout(form);

    auto schedule = [this](std::function<void()> fn) {
        m_pendingApply = std::move(fn);
        m_applyTimer->start();
    };
    auto apply = [this](const std::function<void(CanvasObject &)> &edit) {
        applyFrom(m_objectId, edit, m_errorLabel);
    };
    auto typeLabel = new QLabel(object.kind == QLatin1String("source")
                                    ? tr("Source window")
                                    : object.isTextLike() ? tr("Text object")
                                    : object.kind == QLatin1String("visual") ? tr("Structured visual")
                                    : object.kind == QLatin1String("connector") ? tr("Connector")
                                    : object.kind == QLatin1String("drawing")
                                          ? (object.canvasBoard ? tr("Canvas ink board")
                                                                : tr("Native drawing"))
                                    : tr("Shape"),
                                m_content);
    typeLabel->setObjectName(QStringLiteral("Section"));
    formLayout->addWidget(typeLabel);

    if (object.isTextLike()) {
        auto *text = new QPlainTextEdit(object.text, m_content);
        text->setPlaceholderText(tr("Text"));
        text->setMinimumHeight(78);
        text->setMaximumHeight(140);
        auto *fontSize = new QDoubleSpinBox(m_content);
        fontSize->setRange(8, 240);
        fontSize->setDecimals(1);
        fontSize->setSuffix(QStringLiteral(" u"));
        fontSize->setValue(object.fontSize);
        auto *bold = new QCheckBox(tr("Bold"), m_content);
        bold->setChecked(object.bold);
        auto *italic = new QCheckBox(tr("Italic"), m_content);
        italic->setChecked(object.italic);
        auto *align = new QComboBox(m_content);
        align->addItem(tr("Left"), 0);
        align->addItem(tr("Center"), 1);
        align->addItem(tr("Right"), 2);
        align->setCurrentIndex(qBound(0, object.align, 2));
        auto *family = new FontFamilyBox(object.fontFamily, m_content);
        family->setObjectName(QStringLiteral("CanvasTextFont"));
        family->setAccessibleName(tr("Font"));
        auto *color = new QPushButton(m_content);
        color->setObjectName(QStringLiteral("CanvasTextColor"));
        color->setToolTip(tr("Choose the text colour"));
        auto *plainColor = new QPushButton(tr("Standard"), m_content);
        plainColor->setObjectName(QStringLiteral("CanvasTextColorReset"));
        plainColor->setToolTip(tr("Follow the light or dark theme again"));
        auto showColor = [color, plainColor](const QString &value) {
            const QColor shown = value.isEmpty() ? Theme::Text : QColor(value);
            color->setIcon(colourSwatch(shown));
            color->setText(value.isEmpty() ? tr("Theme") : value);
            plainColor->setEnabled(!value.isEmpty());
        };
        showColor(object.textColor);
        auto *colorRow = new QHBoxLayout;
        colorRow->addWidget(color, 1);
        colorRow->addWidget(plainColor);
        auto *callout = new QSpinBox(m_content);
        callout->setRange(0, 999);
        callout->setSpecialValueText(tr("No number"));
        callout->setValue(object.callout);
        auto *styleRow = new QHBoxLayout;
        styleRow->addWidget(bold);
        styleRow->addWidget(italic);
        styleRow->addStretch(1);
        form->addRow(tr("Text"), text);
        form->addRow(tr("Font"), family);
        form->addRow(tr("Font size"), fontSize);
        form->addRow(tr("Colour"), colorRow);
        form->addRow(QString(), styleRow);
        form->addRow(tr("Alignment"), align);
        form->addRow(tr("Callout"), callout);
        connect(text, &QPlainTextEdit::textChanged, this, [=, this] {
            if (m_loading) return;
            schedule([this, objectId = m_objectId, text] {
                if (!m_canvas || m_canvas->selectedObject().id != objectId) return;
                const QString value = text->toPlainText();
                applyFrom(objectId, [value](CanvasObject &o) { o.text = value; }, m_errorLabel);
            });
        });
        connect(fontSize, &QDoubleSpinBox::editingFinished, this, [=, this] {
            if (!m_loading) apply([value = fontSize->value()](CanvasObject &o) { o.fontSize = value; });
        });
        connect(family, qOverload<int>(&QComboBox::currentIndexChanged), this, [=, this](int) {
            if (!m_loading) apply([value = family->currentData().toString()](CanvasObject &o) { o.fontFamily = value; });
        });
        connect(color, &QPushButton::clicked, this, [=, this, id = m_objectId] {
            if (!m_canvas || m_canvas->selectedObject().id != id) return;
            const QString now = m_canvas->selectedObject().textColor;
            const QPointer<QPushButton> alive(color);
            const QColor picked = QColorDialog::getColor(now.isEmpty() ? Theme::Text : QColor(now),
                                                         this, tr("Text colour"));
            if (!picked.isValid() || !alive) return;
            apply([value = picked.name()](CanvasObject &o) { o.textColor = value; });
            showColor(picked.name());
        });
        connect(plainColor, &QPushButton::clicked, this, [=, this] {
            apply([](CanvasObject &o) { o.textColor.clear(); });
            showColor(QString());
        });
        connect(bold, &QCheckBox::toggled, this, [=, this](bool on) {
            if (!m_loading) apply([on](CanvasObject &o) { o.bold = on; });
        });
        connect(italic, &QCheckBox::toggled, this, [=, this](bool on) {
            if (!m_loading) apply([on](CanvasObject &o) { o.italic = on; });
        });
        connect(align, qOverload<int>(&QComboBox::currentIndexChanged), this, [=, this](int) {
            if (!m_loading) apply([value = align->currentData().toInt()](CanvasObject &o) { o.align = value; });
        });
        connect(callout, qOverload<int>(&QSpinBox::valueChanged), this, [=, this](int value) {
            if (!m_loading) apply([value](CanvasObject &o) { o.callout = value; });
        });
    } else if (object.kind == QLatin1String("shape") || object.kind == QLatin1String("connector")) {
        auto *shapeLabel = new QLabel(object.shape.isEmpty() ? object.kind : object.shape, m_content);
        auto *fill = new QLineEdit(object.fill, m_content);
        fill->setPlaceholderText(tr("transparent"));
        auto *stroke = new QLineEdit(object.stroke, m_content);
        stroke->setPlaceholderText(QStringLiteral("#b4c2dc"));
        auto *width = new QDoubleSpinBox(m_content);
        width->setRange(0, 64);
        width->setSingleStep(0.5);
        width->setValue(object.strokeWidth);
        auto *pointsEdit = new QLineEdit(formatNormalizedPoints(object.points), m_content);
        pointsEdit->setPlaceholderText(QStringLiteral("0,0.5; 1,0.5"));
        form->addRow(tr("Shape"), shapeLabel);
        form->addRow(tr("Fill"), fill);
        form->addRow(tr("Stroke"), stroke);
        form->addRow(tr("Width"), width);
        if (object.kind == QLatin1String("shape")) {
            form->addRow(tr("Points"), pointsEdit);
        }
        QComboBox *fromCombo = nullptr;
        QComboBox *toCombo = nullptr;
        if (object.kind == QLatin1String("connector")) {
            fromCombo = new QComboBox(m_content);
            toCombo = new QComboBox(m_content);
            fromCombo->addItem(tr("Unanchored"), QString());
            toCombo->addItem(tr("Unanchored"), QString());
            for (const CanvasObject &other : m_canvas->canvas().objects) {
                if (other.id == object.id || other.kind == QLatin1String("connector")) continue;
                const QString label = other.isTextLike() ? other.text.simplified().left(24)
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
            form->addRow(tr("From"), fromCombo);
            form->addRow(tr("To"), toCombo);
        }
        connect(fill, &QLineEdit::editingFinished, this, [=, this] {
            if (!m_loading) apply([value = fill->text().trimmed()](CanvasObject &o) { o.fill = value; });
        });
        connect(stroke, &QLineEdit::editingFinished, this, [=, this] {
            if (!m_loading) apply([value = stroke->text().trimmed()](CanvasObject &o) { o.stroke = value; });
        });
        connect(width, &QDoubleSpinBox::editingFinished, this, [=, this] {
            if (!m_loading) apply([value = width->value()](CanvasObject &o) { o.strokeWidth = value; });
        });
        if (object.kind == QLatin1String("shape")) {
            connect(pointsEdit, &QLineEdit::editingFinished, this, [=, this] {
                if (m_loading) return;
                const QVector<QPointF> points = parseNormalizedPoints(pointsEdit->text());
                if (!points.isEmpty()) apply([points](CanvasObject &o) { o.points = points; });
            });
        }
        if (fromCombo && toCombo) {
            connect(fromCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [=, this](int) {
                if (!m_loading) apply([value = fromCombo->currentData().toString()](CanvasObject &o) { o.fromId = value; });
            });
            connect(toCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [=, this](int) {
                if (!m_loading) apply([value = toCombo->currentData().toString()](CanvasObject &o) { o.toId = value; });
            });
        }
    } else if (object.kind == QLatin1String("drawing")) {
        auto *strokesLabel = new QLabel(
            object.strokes.isEmpty() ? tr("No strokes yet")
                : object.canvasBoard
                    ? tr("Whole-canvas board · %1 brush stroke(s)").arg(object.strokes.size())
                    : tr("%1 native brush stroke(s)").arg(object.strokes.size()),
            m_content);
        strokesLabel->setWordWrap(true);
        const CanvasStroke first = object.strokes.value(0);
        auto *color = new QLineEdit(object.strokes.isEmpty() ? Theme::DefaultStroke.name()
                                                             : first.color, m_content);
        color->setPlaceholderText(QStringLiteral("#b4c2dc"));
        auto *width = new QDoubleSpinBox(m_content);
        width->setRange(0.5, 64);
        width->setDecimals(1);
        width->setSingleStep(0.5);
        width->setSuffix(QStringLiteral(" u"));
        width->setValue(object.strokes.isEmpty() ? 4.0 : first.width);
        auto *strokeOpacity = new QDoubleSpinBox(m_content);
        strokeOpacity->setRange(0, 100);
        strokeOpacity->setDecimals(0);
        strokeOpacity->setSuffix(QStringLiteral(" %"));
        strokeOpacity->setValue((object.strokes.isEmpty() ? 1.0 : first.opacity) * 100.0);
        auto *clear = new QPushButton(tr("Clear strokes"), m_content);
        auto *hint = new QLabel(
            tr("Strokes stay native vector points. Move, resize, erase or edit them; "
               "nothing is flattened."), m_content);
        hint->setWordWrap(true);
        QPalette hp = hint->palette();
        hp.setColor(QPalette::WindowText, Theme::TextMuted);
        hint->setPalette(hp);
        form->addRow(tr("Drawing"), strokesLabel);
        form->addRow(tr("Colour"), color);
        form->addRow(tr("Width"), width);
        form->addRow(tr("Stroke opacity"), strokeOpacity);
        form->addRow(QString(), clear);
        form->addRow(QString(), hint);
        connect(color, &QLineEdit::editingFinished, this, [=, this] {
            if (m_loading) return;
            const QString value = color->text().trimmed();
            if (value.isEmpty() || !QColor(value).isValid()) {
                color->setText(object.strokes.isEmpty() ? Theme::DefaultStroke.name() : first.color);
                return;
            }
            apply([value](CanvasObject &o) {
                for (CanvasStroke &stroke : o.strokes) stroke.color = value;
            });
        });
        connect(width, &QDoubleSpinBox::editingFinished, this, [=, this] {
            if (m_loading) return;
            const qreal value = width->value();
            apply([value](CanvasObject &o) {
                for (CanvasStroke &stroke : o.strokes) stroke.width = value;
            });
        });
        connect(strokeOpacity, &QDoubleSpinBox::editingFinished, this, [=, this] {
            if (m_loading) return;
            const qreal value = strokeOpacity->value() / 100.0;
            apply([value](CanvasObject &o) {
                for (CanvasStroke &stroke : o.strokes) stroke.opacity = value;
            });
        });
        connect(clear, &QPushButton::clicked, this, [=, this] {
            apply([](CanvasObject &o) { o.strokes.clear(); });
            QTimer::singleShot(0, this, &CanvasInspector::refresh);
        });
    } else if (object.kind == QLatin1String("visual")) {
        auto *kind = new QComboBox(m_content);
        for (const auto &[label, value] : QVector<QPair<QString, QString>>{
                 {tr("Timeline"), QStringLiteral("timeline")},
                 {tr("Matrix"), QStringLiteral("matrix")},
                 {tr("Radar chart"), QStringLiteral("radar")},
                 {tr("Map"), QStringLiteral("map")},
                 {tr("Relational diagram"), QStringLiteral("relations")}}) {
            kind->addItem(label, value);
        }
        const int kindIndex = kind->findData(object.visualKind);
        if (kindIndex >= 0) kind->setCurrentIndex(kindIndex);
        auto *data = new QPlainTextEdit(
            QString::fromUtf8(QJsonDocument(object.data).toJson(QJsonDocument::Indented)), m_content);
        data->setMinimumHeight(90);
        data->setMaximumHeight(160);
        auto *recipe = new QPlainTextEdit(
            QString::fromUtf8(QJsonDocument(object.recipe).toJson(QJsonDocument::Indented)), m_content);
        recipe->setMinimumHeight(64);
        recipe->setMaximumHeight(120);
        auto *hint = new QLabel(
            tr("Data + recipe stay editable JSON; edits apply live when valid."), m_content);
        hint->setWordWrap(true);
        QPalette hp = hint->palette();
        hp.setColor(QPalette::WindowText, Theme::TextMuted);
        hint->setPalette(hp);
        form->addRow(tr("Type"), kind);
        form->addRow(tr("Data (JSON)"), data);
        form->addRow(tr("Recipe"), recipe);
        form->addRow(QString(), hint);
        connect(kind, qOverload<int>(&QComboBox::currentIndexChanged), this, [=, this](int) {
            if (!m_loading) apply([value = kind->currentData().toString()](CanvasObject &o) { o.visualKind = value; });
        });
        auto queueJson = [=, this] {
            if (m_loading) return;
            schedule([this, objectId = m_objectId, data, recipe, kind] {
                if (!m_canvas || m_canvas->selectedObject().id != objectId) return;
                applyVisualJson(data, recipe, kind, m_errorLabel, objectId);
            });
        };
        connect(data, &QPlainTextEdit::textChanged, this, queueJson);
        connect(recipe, &QPlainTextEdit::textChanged, this, queueJson);
    } else if (object.kind == QLatin1String("source")) {
        auto *pathLabel = new QLabel(QFileInfo(object.sourcePath).fileName(), m_content);
        pathLabel->setWordWrap(true);
        auto *page = new QSpinBox(m_content);
        const int pageCount = qMax(1, m_canvas->sourcePageCount(object.sourcePath));
        page->setRange(1, pageCount);
        page->setValue(qBound(0, object.page, pageCount - 1) + 1);
        auto *cropX = cropSpin(m_content, object.sourceRect.x());
        auto *cropY = cropSpin(m_content, object.sourceRect.y());
        auto *cropW = cropSpin(m_content, object.sourceRect.width());
        auto *cropH = cropSpin(m_content, object.sourceRect.height());
        auto *mask = new QComboBox(m_content);
        mask->addItem(tr("None"), QStringLiteral("none"));
        mask->addItem(tr("Rectangle"), QStringLiteral("rect"));
        mask->addItem(tr("Ellipse"), QStringLiteral("ellipse"));
        mask->addItem(tr("Polygon"), QStringLiteral("polygon"));
        const int maskIndex = mask->findData(object.mask);
        if (maskIndex >= 0) mask->setCurrentIndex(maskIndex);
        auto *maskX = maskSpin(m_content, object.maskRect.x());
        auto *maskY = maskSpin(m_content, object.maskRect.y());
        auto *maskW = maskSpin(m_content, object.maskRect.width());
        auto *maskH = maskSpin(m_content, object.maskRect.height());
        auto *maskPolygon = new QLineEdit(formatNormalizedPoints(object.maskPolygon), m_content);
        maskPolygon->setPlaceholderText(QStringLiteral("0.5,0.02; 0.98,0.4; 0.8,0.98"));
        const QString suffix = QFileInfo(object.sourcePath).suffix().toLower();
        const bool rendered = suffix == QLatin1String("pdf") || suffix == QLatin1String("png")
            || suffix == QLatin1String("jpg") || suffix == QLatin1String("jpeg")
            || suffix == QLatin1String("webp") || suffix == QLatin1String("bmp")
            || suffix == QLatin1String("gif");
        auto *hint = new QLabel(rendered
            ? tr("PDF points for PDFs, pixels for images. Zero crop size shows the whole source.")
            : tr("External source: opens in its system application."), m_content);
        hint->setWordWrap(true);
        QPalette hp = hint->palette();
        hp.setColor(QPalette::WindowText, Theme::TextMuted);
        hint->setPalette(hp);
        if (!rendered) {
            page->setEnabled(false);
            cropX->setEnabled(false); cropY->setEnabled(false);
            cropW->setEnabled(false); cropH->setEnabled(false);
        }
        auto *cropGrid = fourSpinGrid(m_content, {QStringLiteral("X"), QStringLiteral("Y"),
                                                  QStringLiteral("W"), QStringLiteral("H")},
                                      {cropX, cropY, cropW, cropH});
        auto *maskGrid = fourSpinGrid(m_content, {QStringLiteral("X"), QStringLiteral("Y"),
                                                  QStringLiteral("W"), QStringLiteral("H")},
                                      {maskX, maskY, maskW, maskH});
        form->addRow(tr("Source"), pathLabel);
        form->addRow(tr("Page"), page);
        form->addRow(tr("Crop"), cropGrid);
        form->addRow(tr("Mask"), mask);
        form->addRow(tr("Mask rect"), maskGrid);
        form->addRow(tr("Polygon"), maskPolygon);
        form->addRow(QString(), hint);
        auto applySource = [=, this] {
            if (m_loading) return;
            const int nextPage = page->value() - 1;
            const QRectF crop(cropX->value(), cropY->value(), cropW->value(), cropH->value());
            const QString nextMask = mask->currentData().toString();
            const QRectF maskRect(maskX->value(), maskY->value(), maskW->value(), maskH->value());
            const QVector<QPointF> polygon = parseNormalizedPoints(maskPolygon->text());
            apply([=, this](CanvasObject &o) {
                o.page = nextPage;
                o.sourceRect = (crop.width() <= 0 || crop.height() <= 0) ? QRectF() : crop;
                o.mask = nextMask;
                o.maskRect = maskRect.isEmpty() ? QRectF(0, 0, 1, 1) : maskRect;
                if (!polygon.isEmpty()) o.maskPolygon = polygon;
            });
        };
        connect(page, qOverload<int>(&QSpinBox::valueChanged), this, [=, this](int) { applySource(); });
        for (QDoubleSpinBox *spin : {cropX, cropY, cropW, cropH, maskX, maskY, maskW, maskH}) {
            connect(spin, &QDoubleSpinBox::editingFinished, this, applySource);
        }
        connect(mask, qOverload<int>(&QComboBox::currentIndexChanged), this, [=, this](int) { applySource(); });
        connect(maskPolygon, &QLineEdit::editingFinished, this, applySource);
    }

    // Common treatment controls.
    auto *opacity = new QDoubleSpinBox(m_content);
    opacity->setRange(0, 100);
    opacity->setDecimals(0);
    opacity->setSuffix(QStringLiteral(" %"));
    opacity->setValue(qBound<qreal>(0, object.opacity, 1) * 100);
    auto *gray = new QCheckBox(tr("Grayscale"), m_content);
    gray->setChecked(object.grayscale);
    const bool canGray = object.kind == QLatin1String("source");
    gray->setEnabled(canGray);
    gray->setVisible(canGray);
    if (object.canRotate()) {
        auto *rotation = new QDoubleSpinBox(m_content);
        rotation->setObjectName(QStringLiteral("CanvasRotation"));
        rotation->setRange(0, 359.99);
        rotation->setDecimals(1);
        rotation->setWrapping(true);
        rotation->setSuffix(QStringLiteral("°"));
        rotation->setValue(object.rotation);
        rotation->setToolTip(tr("Clockwise. Or drag the round handle on the canvas; "
                                "hold Shift for steps of 15°."));
        form->addRow(tr("Rotation"), rotation);
        connect(rotation, &QDoubleSpinBox::valueChanged, this, [=, this](double value) {
            if (!m_loading) apply([value](CanvasObject &o) { o.rotation = CanvasObject::normalizedRotation(value); });
        });
    }
    form->addRow(tr("Opacity"), opacity);
    if (canGray) form->addRow(QString(), gray);
    connect(opacity, &QDoubleSpinBox::editingFinished, this, [=, this] {
        if (!m_loading) apply([value = opacity->value() / 100.0](CanvasObject &o) { o.opacity = value; });
    });
    if (canGray) {
        connect(gray, &QCheckBox::toggled, this, [=, this](bool on) {
            if (!m_loading) apply([on](CanvasObject &o) { o.grayscale = on; });
        });
    }
    m_loading = false;
}

void CanvasInspector::focusEditor()
{
    if (!m_content) return;
    for (QWidget *child : m_content->findChildren<QWidget *>()) {
        if (!child->isEnabled() || !child->isVisibleTo(this)) continue;
        if (qobject_cast<QPlainTextEdit *>(child) || qobject_cast<QLineEdit *>(child)
            || qobject_cast<QSpinBox *>(child) || qobject_cast<QDoubleSpinBox *>(child)
            || qobject_cast<QComboBox *>(child) || qobject_cast<QCheckBox *>(child)) {
            child->setFocus();
            return;
        }
    }
}

void CanvasInspector::applyFrom(const QString &objectId,
                                const std::function<void(CanvasObject &)> &edit,
                                QLabel *errorLabel)
{
    if (!m_canvas || objectId.isEmpty() || m_canvas->selectedObject().id != objectId) return;
    CanvasObject object = m_canvas->selectedObject();
    edit(object);
    if (errorLabel) errorLabel->setVisible(false);
    m_canvas->updateSelectedObject(object);
}

void CanvasInspector::applyVisualJson(QPlainTextEdit *dataEdit, QPlainTextEdit *recipeEdit,
                                      QComboBox *kindBox, QLabel *errorLabel,
                                      const QString &objectId)
{
    QJsonParseError error;
    const QJsonDocument dataDoc = QJsonDocument::fromJson(dataEdit->toPlainText().toUtf8(), &error);
    if (dataDoc.isNull() || !dataDoc.isObject()) {
        if (errorLabel) {
            errorLabel->setText(tr("Data is not a valid JSON object: %1").arg(error.errorString()));
            errorLabel->setVisible(true);
        }
        return;
    }
    const QJsonDocument recipeDoc = QJsonDocument::fromJson(recipeEdit->toPlainText().toUtf8(), &error);
    if (recipeDoc.isNull() || !recipeDoc.isObject()) {
        if (errorLabel) {
            errorLabel->setText(tr("Recipe is not a valid JSON object: %1").arg(error.errorString()));
            errorLabel->setVisible(true);
        }
        return;
    }
    const QString kind = kindBox->currentData().toString();
    applyFrom(objectId, [&](CanvasObject &object) {
        object.visualKind = kind;
        object.data = dataDoc.object();
        object.recipe = recipeDoc.object();
    }, errorLabel);
}
