#pragma once

#include <QWidget>

#include <functional>

class CanvasWidget;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QTimer;
struct CanvasObject;

// Permanent left-sidebar inspector for the selected Canvas object. Editing is
// inline in the sidebar (no modal edit dialogs): fields populate from the
// primary selection and apply live as undoable canvas edits.
class CanvasInspector : public QWidget
{
    Q_OBJECT
public:
    explicit CanvasInspector(QWidget *parent = nullptr);

    void setCanvas(CanvasWidget *canvas);
    void refresh();
    void focusEditor();

private:
    void clearContent();
    void applyVisualJson(QPlainTextEdit *dataEdit, QPlainTextEdit *recipeEdit,
                         QComboBox *kindBox, QLabel *errorLabel, const QString &objectId);
    void applyFrom(const QString &objectId, const std::function<void(CanvasObject &)> &edit,
                   QLabel *errorLabel = nullptr);

    CanvasWidget *m_canvas = nullptr;
    QWidget *m_content = nullptr;
    QLabel *m_errorLabel = nullptr;
    QTimer *m_applyTimer = nullptr;
    std::function<void()> m_pendingApply;
    QString m_objectId;
    bool m_loading = false;
};

