#pragma once

#include <QDialog>
#include <QTimer>
#include <memory>
#include "runtime/native_discovery.hpp"
#include "runtime/native_session.hpp"

class QLineEdit;
class QLabel;
class QListWidget;
class QSpinBox;
class QThread;

namespace stsync::desktop {
class Button;
class NativeConnectionDialog : public QDialog {
    Q_OBJECT
public:
    NativeConnectionDialog(QString identity_path, QWidget* parent = nullptr);
    ~NativeConnectionDialog() override;
    bool prepare_identity();
    bool connect_node();
    bool preparing() const { return m_worker != nullptr; }
    bool authenticated() const;
    QString status_text() const;
    void disconnect_node();
    QString connection_summary() const { return m_summary; }
    QString device_name() const { return m_service.isEmpty() ? QStringLiteral("手机") : m_service.section("._stsync", 0, 0); }
signals:
    void connectionStateChanged(const QString& summary);
private:
    void refresh();
    void begin_connection();
    void select_saved_peer(const QString& id);
    QString m_path;
    NativeIdentity m_identity;
    NativeDiscovery m_discovery;
    std::unique_ptr<QSslSocket> m_socket;
    NativeSession* m_session{nullptr};
    QThread* m_worker{nullptr};
    QTimer m_timer;
    QLineEdit* m_host;
    QLineEdit* m_pin;
    QSpinBox* m_port;
    QLabel* m_local;
    QLabel* m_peer;
    QLabel* m_status;
    QListWidget* m_candidates;
    Button* m_prepare;
    Button* m_discover;
    Button* m_connect;
    Button* m_confirm;
    Button* m_reject;
    Button* m_disconnect;
    Button* m_remove;
    QLabel* m_code;
    QLabel* m_diagnostics;
    QWidget* m_advanced;
    QWidget* m_files;
    QListWidget* m_file_list;
    QLabel* m_file_status;
    Button* m_read_files;
    Button* m_receive_file;
    QString m_destination;
    QString m_summary;
    bool m_list_loaded{false};
    QString m_target_peer, m_service, m_diagnostic;
    qint64 m_retry_at{0};
    int m_retries{0};
    bool m_reconnect{false}, m_saved{false};
    QString m_report;
    qint64 m_last_ping{0};
    bool m_confirmed{false};
};
}  // namespace stsync::desktop
