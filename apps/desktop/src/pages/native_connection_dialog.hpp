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
private:
    void refresh();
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
    QString m_report;
    qint64 m_last_ping{0};
    bool m_confirmed{false};
};
}  // namespace stsync::desktop
