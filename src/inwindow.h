#pragma once

#include <QLineEdit>
#include <QMessageBox>
#include <QString>

class QDialog;
class QWidget;

// The app has one window. Dialogs, questions and full source views open
// inside it, over the work they belong to, never as windows of their own.
//  - Panel: a titled card in the middle, the work dimmed behind it.
//  - Page: fills the window under the top bar, like any other screen; the
//    dialog brings its own way back.
// Esc closes both, Alt+Left a page. The window can still be moved, resized,
// minimised and closed meanwhile; its other shortcuts wait. From a page, a
// top bar button leaves the page and then does its job.
//
// Only the system's own file chooser is a separate window.
namespace InWindow {

enum class Style { Panel, Page };

// Shows `dialog` in the window of its parent and waits for the result, like
// QDialog::exec().
int exec(QDialog &dialog, Style style = Style::Panel);
// The same without waiting; `dialog` (made with new) is deleted when closed.
void open(QDialog *dialog, Style style = Style::Panel);
// Something is open over the work.
bool isOpen();

// QMessageBox and QInputDialog, in the window.
void information(QWidget *parent, const QString &title, const QString &text);
void warning(QWidget *parent, const QString &title, const QString &text);
QMessageBox::StandardButton question(
    QWidget *parent, const QString &title, const QString &text,
    QMessageBox::StandardButtons buttons = QMessageBox::Yes | QMessageBox::No,
    QMessageBox::StandardButton defaultButton = QMessageBox::NoButton);
QString getText(QWidget *parent, const QString &title, const QString &label,
                QLineEdit::EchoMode echo = QLineEdit::Normal, const QString &text = {},
                bool *ok = nullptr);

} // namespace InWindow
