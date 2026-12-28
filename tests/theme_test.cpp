// Light and dark: one set of tokens, exchanged live. How the app looks never
// reaches stored canvases or exports.
#include "canvasstore.h"
#include "canvasvisuals.h"
#include "markdowneditor.h"
#include "theme.h"
#include "toolbar.h"

#include <QApplication>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextFragment>
#include <QSet>

#include <cmath>

namespace {

double luminance(const QColor &c)
{
    auto linear = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    return 0.2126 * linear(c.redF()) + 0.7152 * linear(c.greenF()) + 0.0722 * linear(c.blueF());
}

double contrast(const QColor &a, const QColor &b)
{
    const double x = luminance(a), y = luminance(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

QColor linkColor(const MarkdownEditor &editor)
{
    for (QTextBlock block = editor.document()->begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            if (it.fragment().text().contains(QStringLiteral("linked"))) {
                return it.fragment().charFormat().foreground().color();
            }
        }
    }
    return {};
}

} // namespace

class ThemeTest : public QObject
{
    Q_OBJECT
private slots:
    void init() { Theme::setPreference(QStringLiteral("dark")); }

    void darkUnlessChosen()
    {
        QSettings().remove(QStringLiteral("ui/theme"));
        QCOMPARE(Theme::preference(), QStringLiteral("dark"));
        QCOMPARE(Theme::scheme(), Theme::Scheme::Dark);
        Theme::setPreference(QStringLiteral("light"));
        QCOMPARE(Theme::scheme(), Theme::Scheme::Light);
        QCOMPARE(QSettings().value(QStringLiteral("ui/theme")).toString(), QStringLiteral("light"));
    }

    void openWidgetsFollow()
    {
        QWidget pane;
        Theme::tint(&pane, Theme::SourceBg);
        QLabel dim(QStringLiteral("dim"), &pane);
        QPalette palette = dim.palette();
        palette.setColor(QPalette::WindowText, Theme::TextDim);
        dim.setPalette(palette);
        QLabel authored(QStringLiteral("own colour"), &pane);
        palette.setColor(QPalette::WindowText, QColor(1, 2, 3));
        authored.setPalette(palette);
        QPushButton primary(QStringLiteral("Go"), &pane);
        primary.setObjectName(QStringLiteral("Primary"));
        pane.show();
        const QColor before = dim.palette().color(QPalette::WindowText);
        Theme::setPreference(QStringLiteral("light"));
        QCOMPARE(pane.palette().color(QPalette::Window), Theme::SourceBg);
        QCOMPARE(dim.palette().color(QPalette::WindowText), Theme::TextDim);
        QVERIFY(dim.palette().color(QPalette::WindowText) != before);
        QCOMPARE(authored.palette().color(QPalette::WindowText), QColor(1, 2, 3));
        QCOMPARE(primary.palette().color(QPalette::ButtonText), Theme::OnBrand);
        QCOMPARE(QApplication::palette().color(QPalette::Text), Theme::Text);
        Theme::setPreference(QStringLiteral("dark"));
        QCOMPARE(dim.palette().color(QPalette::WindowText), before);
        QCOMPARE(primary.palette().color(QPalette::ButtonText), Theme::OnBrand);
        // There and back any number of times.
        for (const char *name : {"light", "dark", "light"}) Theme::setPreference(QString::fromLatin1(name));
        QCOMPARE(primary.palette().color(QPalette::ButtonText), Theme::OnBrand);
        QCOMPARE(pane.palette().color(QPalette::Window), Theme::SourceBg);
    }

    void textIsReadable()
    {
        for (const char *name : {"dark", "light"}) {
            Theme::setPreference(QString::fromLatin1(name));
            for (const QColor &paper : {Theme::Surface, Theme::Canvas, Theme::Raised}) {
                QVERIFY2(contrast(Theme::Text, paper) >= 7, name);
                QVERIFY2(contrast(Theme::TextDim, paper) >= 4.5, name);
                QVERIFY2(contrast(Theme::TextMuted, paper) >= 3.5, name);
                QVERIFY2(contrast(Theme::Link, paper) >= 4.5, name);
                QVERIFY2(contrast(Theme::Danger, paper) >= 4.5, name);
            }
            QVERIFY2(contrast(Theme::OnBrand, Theme::Brand) >= 4.5, name);
            QVERIFY2(contrast(Theme::AccentInk, Theme::VioletBg) >= 4.5, name);
        }
    }

    void toolRowsShareOneLook()
    {
        // Every icon draws something of its own, within the grid, in the
        // theme's colour; every button is the same size.
        QSet<QByteArray> pictures;
        for (const char *scheme : {"dark", "light"}) {
            Theme::setPreference(QString::fromLatin1(scheme));
            for (const QString &name : ToolBar::iconNames()) {
                const QImage image = ToolBar::icon(name).pixmap(QSize(64, 64), 1.0).toImage()
                                         .convertToFormat(QImage::Format_ARGB32);
                QCOMPARE(image.size(), QSize(64, 64));
                int ink = 0;
                bool edge = false;
                for (int y = 0; y < 64; ++y) {
                    for (int x = 0; x < 64; ++x) {
                        const QColor c = image.pixelColor(x, y);
                        if (c.alpha() < 250) continue;
                        ++ink;
                        edge = edge || x == 0 || y == 0 || x == 63 || y == 63;
                        QVERIFY2(qAbs(c.red() - Theme::TextDim.red()) < 4, qPrintable(name));
                    }
                }
                QVERIFY2(ink > 60, qPrintable(name));
                QVERIFY2(!edge, qPrintable(name));
                pictures.insert(QByteArray(reinterpret_cast<const char *>(image.constBits()), image.sizeInBytes()));
            }
        }
        QCOMPARE(pictures.size(), 2 * ToolBar::iconNames().size());
        QWidget host;
        for (const QString &name : ToolBar::iconNames()) {
            const QPushButton *button = ToolBar::button(name, QStringLiteral("Tip"), &host);
            QCOMPARE(button->size(), QSize(ToolBar::ButtonWidth, ToolBar::ButtonHeight));
            QCOMPARE(button->iconSize(), QSize(ToolBar::IconSize, ToolBar::IconSize));
            QCOMPARE(button->accessibleName(), QStringLiteral("Tip"));
        }
    }

    void editorKeepsTextAndCaret()
    {
        MarkdownEditor editor;
        editor.resize(600, 400);
        const QString source = QStringLiteral("# Title\n\nFirst paragraph.\n\nA [linked](https://example.org) word.\n");
        editor.setMarkdownSource(source);
        const QColor dark = linkColor(editor);
        QCOMPARE(dark, Theme::Link);
        QTextCursor cursor = editor.textCursor();
        cursor.setPosition(4);
        editor.setTextCursor(cursor);
        Theme::setPreference(QStringLiteral("light"));
        QCOMPARE(linkColor(editor), Theme::Link);
        QVERIFY(linkColor(editor) != dark);
        QCOMPARE(editor.markdownSource(), source);
        QCOMPARE(editor.textCursor().position(), 4);
    }

    void canvasesAndExportsDoNotChange()
    {
        CanvasObject drawing;
        drawing.id = QStringLiteral("d");
        drawing.kind = QStringLiteral("drawing");
        drawing.w = drawing.h = 100;
        CanvasStroke stroke;
        stroke.points = {QPointF(0.1, 0.1), QPointF(0.9, 0.9)};
        drawing.strokes = {stroke};
        const QByteArray stored = QJsonDocument(drawing.toJson()).toJson();
        const QByteArray dark = QJsonDocument(CanvasStrokes::display(drawing)).toJson();
        Theme::setPreference(QStringLiteral("light"));
        QCOMPARE(QJsonDocument(drawing.toJson()).toJson(), stored);
        // On screen the default pen turns dark; an exported one stays.
        QVERIFY(QJsonDocument(CanvasStrokes::display(drawing)).toJson() != dark);
        {
            const Theme::ExportColors colors;
            QCOMPARE(QJsonDocument(CanvasStrokes::display(drawing)).toJson(), dark);
        }
        QCOMPARE(Theme::scheme(), Theme::Scheme::Light);
        QCOMPARE(Theme::shown(QColor(0x12, 0x34, 0x56)), QColor(0x12, 0x34, 0x56));
    }
};

int main(int argc, char **argv)
{
    QTemporaryDir data;
    for (const char *key : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"}) {
        qputenv(key, data.path().toUtf8());
    }
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Myelin Theme Test"));
    QApplication::setOrganizationName(QStringLiteral("Myelin"));
    Theme::apply(app);
    ThemeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "theme_test.moc"
