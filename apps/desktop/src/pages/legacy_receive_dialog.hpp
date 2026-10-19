#pragma once

#include <QDialog>
#include <atomic>
#include <functional>
#include <memory>
#include "runtime/legacy_receive_task.hpp"

class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QTableView;
class QThread;

namespace stsync::desktop {
class Button;
class LegacyManifestModel;

class LegacyReceiveDialog : public QDialog {
    Q_OBJECT
public:
    LegacyReceiveDialog(QString data_space, QString mapping_id, QWidget* parent = nullptr);
    ~LegacyReceiveDialog() override;
    bool busy() const { return m_worker != nullptr; }
    bool inspect_node();
    bool receive_selected();
    int entry_count() const;
    QString status_text() const;
    void cancel();
signals:
    void operationFinished(bool ok);
protected:
    void reject() override;
private:
    void run(std::function<void()> work, std::function<void()> complete);
    void refresh_actions();
    void refresh_tasks();
    void invalidate();
    QString m_space;
    QString m_mapping;
    QUrl m_endpoint;
    LegacyInspection m_inspection;
    std::unique_ptr<LegacyHttpClient> m_client;
    QThread* m_worker{nullptr};
    std::atomic<bool> m_cancel{false};
    QLineEdit* m_address;
    QLineEdit* m_username;
    QLineEdit* m_password;
    QComboBox* m_tasks;
    QTableView* m_table;
    LegacyManifestModel* m_model;
    QLabel* m_status;
    QLabel* m_diagnostics;
    QProgressBar* m_progress;
    Button* m_inspect;
    Button* m_receive;
    Button* m_cancelButton;
};
}  // namespace stsync::desktop
