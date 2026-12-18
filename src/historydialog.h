#pragma once

#include <QDialog>
#include <QString>

#include <functional>

class HistoryStore;
class QCheckBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QSpinBox;

// Viewing, restoring and pruning local history for one scope, plus global
// history management when the "all work" option is enabled for deletion.
class HistoryDialog : public QDialog
{
public:
    HistoryDialog(HistoryStore *store, const QString &kind, const QString &scopeId,
                  const QString &title, std::function<bool(qint64)> restoreCallback,
                  QWidget *parent = nullptr,
                  std::function<bool(qint64)> pinCallback = {});

private:
    void reload();
    void updateHeader();
    void updatePreview();
    QString previewFor(const QByteArray &snapshot) const;
    qint64 selectedRevision() const;

    HistoryStore *m_store = nullptr;
    QString m_kind;
    QString m_scopeId;
    std::function<bool(qint64)> m_restore;
    std::function<bool(qint64)> m_pin;
    QLabel *m_header = nullptr;
    QLabel *m_warning = nullptr;
    QListWidget *m_list = nullptr;
    QPlainTextEdit *m_preview = nullptr;
    QSpinBox *m_limitMb = nullptr;
    QSpinBox *m_days = nullptr;
    QCheckBox *m_allWork = nullptr;
    QPushButton *m_restoreButton = nullptr;
    QPushButton *m_pinButton = nullptr;
};
