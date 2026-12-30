// The app has one window: every dialog, question and source view opens inside
// it. Drives the real MainWindow offscreen.
//   MYELIN_SHOTS=dir ./inwindow-test   also saves a picture of each one
#include "canvaswidget.h"
#include "findbar.h"
#include "inwindow.h"
#include "mainwindow.h"
#include "sourceexcursion.h"
#include "sourcepane.h"
#include "theme.h"

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QInputDialog>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QPainter>
#include <QPdfWriter>
#include <QPushButton>
#include <QShortcut>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <cstdio>
#include <functional>

static int failures = 0;

static void check(bool condition, const QString &what)
{
    if (!condition) {
        std::printf("FAIL: %s\n", qPrintable(what));
        ++failures;
    }
}

static void settle(int ms = 40)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) QApplication::processEvents(QEventLoop::AllEvents, 5);
}

// Windows on screen, menus and tips aside.
static int windowCount()
{
    int count = 0;
    for (const QWidget *widget : QApplication::topLevelWidgets()) {
        const Qt::WindowType type = widget->windowType();
        if (widget->isVisible() && type != Qt::Popup && type != Qt::ToolTip) ++count;
    }
    return count;
}

static QWidget *topLayer(MainWindow &window)
{
    QWidget *top = nullptr;
    for (QWidget *layer : window.findChildren<QWidget *>(QStringLiteral("InWindowLayer"))) {
        if (layer->isVisible()) top = layer;
    }
    return top;
}

static void shot(MainWindow &window, const QString &name)
{
    const QString dir = qEnvironmentVariable("MYELIN_SHOTS");
    if (!dir.isEmpty()) window.grab().save(QDir(dir).filePath(name + QStringLiteral(".png")));
}

// Runs `open` (which blocks) and `look` while its dialog is up.
static void during(MainWindow &window, const QString &name, const std::function<void()> &open,
                   const std::function<void(QWidget *layer)> &look)
{
    bool looked = false;
    QTimer::singleShot(60, &window, [&] {
        QWidget *layer = topLayer(window);
        check(layer != nullptr, name + QStringLiteral(" opens inside the window"));
        check(windowCount() == 1, name + QStringLiteral(" opens no window of its own"));
        shot(window, name);
        looked = true;
        if (!layer) {
            for (QWidget *widget : QApplication::topLevelWidgets()) {
                if (qobject_cast<QDialog *>(widget)) widget->close();
            }
            return;
        }
        for (QWidget *panel : layer->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) {
            if (!panel->isWindow()) {
                check(layer->rect().contains(panel->geometry()), name + QStringLiteral(" fits the window"));
            }
        }
        look(layer);
    });
    open();
    for (int i = 0; i < 100 && !looked; ++i) settle(10);
    settle(20);
    check(looked, name + QStringLiteral(" was reached"));
    check(!InWindow::isOpen() && !topLayer(window), name + QStringLiteral(" is gone after closing"));
}

int main(int argc, char **argv)
{
    QTemporaryDir data;
    qputenv("MYELIN_DISABLE_PARAGRAPH_INDEX", "1");
    qputenv("MYELIN_DISABLE_OCR", "1");
    qputenv("MYELIN_DISABLE_FORMULAS", "1");
    for (const char *name : {"XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "HOME"}) {
        qputenv(name, data.filePath(QString::fromLatin1(name)).toUtf8());
    }
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("Myelin Notes"));
    QApplication::setOrganizationName(QStringLiteral("Myelin"));
    Theme::apply(app);

    const QString pdf = data.filePath(QStringLiteral("paper.pdf"));
    {
        QPdfWriter writer(pdf);
        QPainter painter(&writer);
        painter.drawText(400, 800, QStringLiteral("An exact quotation on the first page."));
    }
    const QString png = data.filePath(QStringLiteral("picture.png"));
    {
        QImage image(1200, 800, QImage::Format_RGB32);
        image.fill(Qt::white);
        image.save(png);
    }

    MainWindow window;
    window.resize(1100, 720);
    window.show();
    window.activateWindow();
    settle();
    const auto slot = [&window](const char *name) {
        return [&window, name] { QMetaObject::invokeMethod(&window, name, Qt::DirectConnection); };
    };
    const auto escape = [](QWidget *) { QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape); };

    // ---- Panels ----
    during(window, QStringLiteral("settings"), slot("openSettings"), [&](QWidget *layer) {
        auto *title = layer->findChild<QLabel *>(QStringLiteral("InWindowTitle"));
        check(title && title->text() == QStringLiteral("Settings"), QStringLiteral("a panel shows its title"));
        check(layer->isAncestorOf(QApplication::focusWidget()), QStringLiteral("a panel takes the focus"));
        bool stays = true;
        for (int i = 0; i < 20; ++i) {
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
            stays = stays && layer->isAncestorOf(QApplication::focusWidget());
        }
        check(stays, QStringLiteral("Tab stays inside a panel"));
        // Shortcuts of the work underneath wait.
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_F1);
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_N, Qt::ControlModifier);
        settle();
        check(topLayer(window) == layer, QStringLiteral("window shortcuts wait while a panel is open"));
        // So do the top bar's buttons, but not the window's own.
        for (QPushButton *button : window.findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("Help")) QTest::mouseClick(button, Qt::LeftButton);
        }
        settle();
        check(topLayer(window) == layer, QStringLiteral("top bar buttons wait while a panel is open"));
        window.resize(700, 460);
        settle();
        for (QWidget *panel : layer->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) {
            check(layer->rect().contains(panel->geometry()), QStringLiteral("a panel follows the window's size"));
        }
        window.resize(1100, 720);
        settle();
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    });
    {
        bool found = false;
        for (QAction *action : window.actions()) found = found || action->shortcut() == QKeySequence(Qt::Key_F1);
        check(found, QStringLiteral("shortcuts come back after a panel closes"));
    }
    during(window, QStringLiteral("shortcuts-help"),
           [&] { QTest::keyClick(&window, Qt::Key_F1); }, [&](QWidget *layer) {
        QTest::mouseClick(layer->findChild<QPushButton *>(QStringLiteral("InWindowClose")), Qt::LeftButton);
    });

    QMetaObject::invokeMethod(&window, "createNote", Qt::DirectConnection);
    settle();
    during(window, QStringLiteral("note-history"), slot("openNoteHistory"), escape);
    during(window, QStringLiteral("delete-note"), slot("deleteCurrentNote"), [&](QWidget *layer) {
        auto *box = layer->findChild<QMessageBox *>();
        check(box != nullptr, QStringLiteral("a question is a message box in the window"));
        check(box && qobject_cast<QPushButton *>(QApplication::focusWidget())
                  && QApplication::focusWidget() == box->button(QMessageBox::No),
              QStringLiteral("a question starts on its safe answer"));
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    });
    during(window, QStringLiteral("add-paper"), slot("addSourceByDoi"), escape);

    // Answers come back.
    {
        QString answer;
        bool ok = false;
        during(window, QStringLiteral("text-question"), [&] {
            answer = InWindow::getText(&window, QStringLiteral("Name"), QStringLiteral("Name:"),
                                       QLineEdit::Normal, QStringLiteral("first"), &ok);
        }, [&](QWidget *layer) {
            auto *edit = layer->findChild<QLineEdit *>();
            check(edit && edit->hasFocus(), QStringLiteral("a text question starts in its field"));
            QTest::keyClick(edit, Qt::Key_A, Qt::ControlModifier);
            QTest::keyClicks(edit, QStringLiteral("second"));
            QTest::keyClick(edit, Qt::Key_Return);
        });
        check(ok && answer == QStringLiteral("second"), QStringLiteral("a text question returns its answer"));
        QMessageBox::StandardButton button = QMessageBox::NoButton;
        during(window, QStringLiteral("yes-no"), [&] {
            button = InWindow::question(&window, QStringLiteral("Sure"), QStringLiteral("Really?"));
        }, [&](QWidget *layer) {
            QTest::mouseClick(layer->findChild<QMessageBox *>()->button(QMessageBox::Yes), Qt::LeftButton);
        });
        check(button == QMessageBox::Yes, QStringLiteral("a question returns its answer"));
        during(window, QStringLiteral("escaped-question"), [&] {
            button = InWindow::question(&window, QStringLiteral("Sure"), QStringLiteral("Really?"));
        }, escape);
        check(button != QMessageBox::Yes, QStringLiteral("Esc never says yes"));
    }

    // ---- A source from a canvas: a page of the window ----
    QMetaObject::invokeMethod(&window, "createCanvas", Qt::DirectConnection);
    settle();
    auto *canvas = window.findChild<CanvasWidget *>();
    canvas->setFocus();
    during(window, QStringLiteral("canvas-history"), slot("openCanvasHistory"), escape);
    const auto openSource = [&](const QString &path) {
        return [canvas, path] { emit canvas->followSourceRequested(path, 0, QRectF()); };
    };
    const auto backButton = [](QWidget *layer) {
        QPushButton *back = nullptr;
        for (QPushButton *button : layer->findChildren<QPushButton *>(QStringLiteral("SourceBackButton"))) {
            if (button->isVisible()) back = button;
        }
        return back;
    };
    for (const QString &path : {pdf, png}) {
        const QString name = path == pdf ? QStringLiteral("source-pdf") : QStringLiteral("source-image");
        during(window, name, openSource(path), [&](QWidget *layer) {
            auto *bar = window.findChild<QWidget *>(QStringLiteral("TopBar"));
            check(layer->y() == bar->mapTo(&window, QPoint(0, bar->height())).y()
                      && layer->width() == window.width()
                      && layer->geometry().bottom() == window.rect().bottom(),
                  name + QStringLiteral(" fills the window under the top bar"));
            auto *dialog = layer->findChild<SourceExcursionDialog *>();
            for (QWidget *child : dialog->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) {
                check(!child->isVisible() || dialog->layout()->indexOf(child) >= 0,
                      name + QStringLiteral(" has nothing outside its layout"));
            }
            QPushButton *back = backButton(layer);
            check(back != nullptr, name + QStringLiteral(" has a way back"));
            if (path == pdf) {
                QTest::keyClick(QApplication::focusWidget(), Qt::Key_F, Qt::ControlModifier);
                settle();
                auto *find = layer->findChild<FindBar *>();
                check(find && find->isVisible(), QStringLiteral("Ctrl+F searches the source on the page"));
                shot(window, QStringLiteral("source-find"));
                QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
                settle();
                check(topLayer(window) == layer && !find->isVisible(),
                      QStringLiteral("Esc closes the search before the page"));
            }
            if (back) QTest::mouseClick(back, Qt::LeftButton);
        });
        check(canvas->hasFocus(), name + QStringLiteral(" gives the focus back to the canvas"));
    }
    during(window, QStringLiteral("source-esc"), openSource(png), escape);
    during(window, QStringLiteral("source-alt-left"), openSource(png), [](QWidget *) {
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Left, Qt::AltModifier);
    });
    check(canvas->isVisible(), QStringLiteral("Alt+Left leaves the page, not the canvas"));
    // Its own dialogs open over it.
    during(window, QStringLiteral("source-history"), openSource(pdf), [&](QWidget *page) {
        QTimer::singleShot(60, &window, [&window, page] {
            QWidget *panel = topLayer(window);
            check(panel && panel != page && windowCount() == 1,
                  QStringLiteral("a source's History opens over the source, in the window"));
            shot(window, QStringLiteral("source-history-panel"));
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
        });
        page->findChild<SourcePane *>()->openHistory();
        settle(100);
        check(topLayer(window) == page, QStringLiteral("closing History returns to the source"));
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    });
    // The canvas's process view.
    during(window, QStringLiteral("process"), [&] {
        for (QPushButton *button : window.findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("Process")) {
                button->click();
                break;
            }
        }
    }, escape);
    // Home leaves the page and goes Home.
    during(window, QStringLiteral("source-home"), openSource(png), [&](QWidget *) {
        for (QPushButton *button : window.findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("Home")) {
                QTest::mouseClick(button, Qt::LeftButton);
                break;
            }
        }
    });
    check(!canvas->isVisible(), QStringLiteral("Home works from a source page"));

    // ---- Closing the app with something open ----
    during(window, QStringLiteral("close-app"), slot("openSettings"), [&](QWidget *) { window.close(); });
    check(!window.isVisible(), QStringLiteral("the app closes with a panel open"));

    if (failures == 0) std::printf("ok: everything opens in the one window\n");
    return failures ? 1 : 0;
}
