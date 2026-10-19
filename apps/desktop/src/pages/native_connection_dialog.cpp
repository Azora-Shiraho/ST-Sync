#include "pages/native_connection_dialog.hpp"

#include <QFile>
#include <algorithm>
#include <QDateTime>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QScrollArea>
#include <QSettings>
#include <QSet>
#include <QSpinBox>
#include <QThread>
#include <QVBoxLayout>
#include "app/theme.hpp"
#include "widgets/primitives.hpp"

namespace stsync::desktop {
NativeConnectionDialog::NativeConnectionDialog(QString identity_path, QWidget* parent)
    : QDialog(parent), m_path(std::move(identity_path)) {
    setObjectName("nativeConnectionDialog");
    setWindowTitle(QStringLiteral("连接手机"));
    resize(720, 680);
    auto* outer = new QVBoxLayout(this);
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget(scroll);
    auto* layout = new QVBoxLayout(content);
    const auto& theme = Theme::instance();
    const int margin = theme.scaled(theme.tokens().spaceLg);
    layout->setContentsMargins(margin, margin, margin, margin);
    layout->setSpacing(theme.scaled(theme.tokens().spaceMd));
    auto* introduction = new Label(QStringLiteral("选择设备 → 在手机上允许连接 → 选择同步内容"), TextRole::kBody, content);
    introduction->setWordWrap(true);
    layout->addWidget(introduction);
    auto* help = new Label(QStringLiteral("请在同一 Wi-Fi 下打开手机上的 ST-Sync。首次连接时核对两端确认码，允许后会记住此设备。"), TextRole::kBody, content);
    help->setWordWrap(true);
    layout->addWidget(help);
    m_discover = new Button(QStringLiteral("查找附近设备"), content);
    m_discover->setObjectName("nativeDiscover");
    layout->addWidget(m_discover);
    m_candidates = new QListWidget(content);
    m_candidates->setObjectName("nativeCandidates");
    m_candidates->setAccessibleName(QStringLiteral("选择手机"));
    m_candidates->setMinimumHeight(theme.scaled(120));
    layout->addWidget(m_candidates);
    m_status = new Label({}, TextRole::kBody, content);
    m_status->setObjectName("nativeConnectionStatus");
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    m_code = new Label({}, TextRole::kTitle, content);
    m_code->setObjectName("nativeConfirmationCode");
    m_code->setWordWrap(true);
    m_code->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    layout->addWidget(m_code);
    auto* scope = new Label(QStringLiteral("共享内容由手机上的“选择同步内容”授权。接收文件会先校验并暂存。"), TextRole::kBody, content);
    scope->setWordWrap(true);
    layout->addWidget(scope);
    m_files = new QWidget(content);
    auto* files = new QVBoxLayout(m_files);
    auto* choose = new Button(QStringLiteral("选择电脑接收位置"), m_files);
    files->addWidget(choose);
    m_read_files = new Button(QStringLiteral("查看手机共享内容"), m_files);
    m_read_files->setObjectName("nativeReadFiles");
    files->addWidget(m_read_files);
    m_file_list = new QListWidget(m_files);
    m_file_list->setObjectName("nativeFiles");
    m_file_list->setAccessibleName(QStringLiteral("手机共享文件"));
    m_file_list->setMinimumHeight(theme.scaled(120));
    files->addWidget(m_file_list);
    m_receive_file = new Button(QStringLiteral("接收选中文件"), m_files);
    m_receive_file->setObjectName("nativeReceiveFile");
    files->addWidget(m_receive_file);
    m_file_status = new Label({}, TextRole::kBody, m_files);
    m_file_status->setWordWrap(true);
    m_file_status->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    files->addWidget(m_file_status);
    layout->addWidget(m_files);
    connect(choose, &QAbstractButton::clicked, this, [this] {
        const auto path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择接收位置"), m_destination);
        if (path.isEmpty()) return;
        m_destination = path;
        QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
        settings.setValue(m_target_peer + "/destination", path);
        refresh();
    });
    connect(m_read_files, &QAbstractButton::clicked, this, [this] {
        m_list_loaded = false; m_file_list->clear();
        if (!m_session || !m_session->request_manifest())
            m_file_status->setText(QStringLiteral("当前手机版本暂不支持读取，请更新手机应用。"));
        refresh();
    });
    connect(m_receive_file, &QAbstractButton::clicked, this, [this] {
        const int row = m_file_list->currentRow();
        if (m_session && row >= 0) m_session->receive_file(static_cast<std::size_t>(row), m_destination);
        refresh();
    });
    auto* actions = new QGridLayout();
    m_connect = new Button(QStringLiteral("连接手机"), content);
    m_connect->setObjectName("nativeConnect");
    m_connect->setVariant(Button::Variant::kPrimary);
    m_confirm = new Button(QStringLiteral("确认码一致，允许连接"), content);
    m_confirm->setObjectName("nativeConfirmPairing");
    m_reject = new Button(QStringLiteral("拒绝连接"), content);
    m_disconnect = new Button(QStringLiteral("取消连接"), content);
    m_disconnect->setObjectName("nativeDisconnect");
    m_remove = new Button(QStringLiteral("移除设备"), content);
    m_remove->setObjectName("nativeRemoveDevice");
    auto* close = new Button(QStringLiteral("完成"), content);
    const QList<Button*> buttons{m_connect, m_confirm, m_reject, m_disconnect, m_remove, close};
    for (int i = 0; i < buttons.size(); ++i) actions->addWidget(buttons[i], i / 2, i % 2);
    layout->addLayout(actions);
    auto* advancedToggle = new Button(QStringLiteral("手动连接与开发诊断"), content);
    advancedToggle->setObjectName("nativeDiagnosticsToggle");
    advancedToggle->setCheckable(true);
    layout->addWidget(advancedToggle);
    m_advanced = new QWidget(content);
    m_advanced->setObjectName("nativeDiagnostics");
    auto* advanced = new QVBoxLayout(m_advanced);
    m_local = new Label({}, TextRole::kBody, m_advanced);
    m_local->setObjectName("nativeLocalIdentity");
    m_peer = new Label({}, TextRole::kBody, m_advanced);
    m_peer->setObjectName("nativeVerifiedPeer");
    m_diagnostics = new Label({}, TextRole::kBody, m_advanced);
    for (auto* label : {m_local, m_peer, m_diagnostics}) {
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        advanced->addWidget(label);
    }
    m_prepare = new Button(QStringLiteral("重试准备连接"), m_advanced);
    m_prepare->setObjectName("nativePrepareIdentity");
    advanced->addWidget(m_prepare);
    auto* form = new QFormLayout();
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_host = new QLineEdit(m_advanced);
    m_host->setObjectName("nativeHost");
    m_host->setAccessibleName(QStringLiteral("设备地址"));
    m_port = new QSpinBox(m_advanced);
    m_port->setObjectName("nativePort");
    m_port->setAccessibleName(QStringLiteral("设备端口"));
    m_port->setRange(1, 65535);
    m_port->setValue(8443);
    m_pin = new QLineEdit(m_advanced);
    m_pin->setObjectName("nativePeerFingerprint");
    m_pin->setAccessibleName(QStringLiteral("对端证书指纹"));
    m_pin->setMaxLength(64);
    m_pin->setPlaceholderText(QStringLiteral("留空使用双端确认码；兼容验证可填写完整指纹"));
    form->addRow(QStringLiteral("设备地址"), m_host);
    form->addRow(QStringLiteral("端口"), m_port);
    form->addRow(QStringLiteral("对端指纹"), m_pin);
    advanced->addLayout(form);
    layout->addWidget(m_advanced);
    m_advanced->hide();
    connect(advancedToggle, &QAbstractButton::toggled, m_advanced, &QWidget::setVisible);
    scroll->setWidget(content);
    outer->addWidget(scroll);
    connect(m_prepare, &QAbstractButton::clicked, this, [this] { prepare_identity(); });
    connect(m_connect, &QAbstractButton::clicked, this, [this] { connect_node(); });
    connect(m_confirm, &QAbstractButton::clicked, this, [this] {
        if (m_session) m_session->confirm_pairing(true);
        m_confirmed = true;
        refresh();
    });
    connect(m_reject, &QAbstractButton::clicked, this, [this] {
        m_reconnect = false;
        if (m_session) m_session->confirm_pairing(false);
        refresh();
    });
    connect(m_disconnect, &QAbstractButton::clicked, this, &NativeConnectionDialog::disconnect_node);
    connect(m_remove, &QAbstractButton::clicked, this, [this] {
        const auto id = m_target_peer;
        disconnect_node();
        QString error;
        if (!forget_native_peer(m_path, id, &error)) {
            m_diagnostic = error;
            m_report = QStringLiteral("移除失败，请重试或查看开发诊断。");
        } else {
            QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
            settings.remove(id);
            if (settings.value("last").toString() == id) settings.remove("last");
            load_native_identity(m_path, &m_identity, &error);
            m_target_peer.clear(); m_pin->clear();
            m_discovery.start();
            m_report = QStringLiteral("设备已移除。再次连接时需要重新允许。");
        }
        refresh();
    });
    connect(close, &QAbstractButton::clicked, this, &QDialog::hide);
    connect(m_discover, &QAbstractButton::clicked, this, [this] {
        m_report = m_discovery.start() ? QStringLiteral("正在查找手机，请保持手机应用打开。") : QStringLiteral("暂时找不到设备，请检查 Wi-Fi 或使用手动连接。");
        refresh();
    });
    connect(&m_discovery, &NativeDiscovery::changed, this, [this] {
        m_candidates->clear();
        QSet<QString> savedServices;
        for (auto it = m_identity.peers.cbegin(); it != m_identity.peers.cend(); ++it) {
            QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
            const auto service = settings.value(it.key() + "/service").toString();
            if (!service.isEmpty()) savedServices.insert(service);
            const auto name = settings.value(it.key() + "/name", QStringLiteral("已保存的手机")).toString();
            auto* item = new QListWidgetItem(name + QStringLiteral(" · 已允许连接"), m_candidates);
            item->setData(Qt::UserRole + 2, it.key());
        }
        auto candidates = m_discovery.candidates();
        std::stable_sort(candidates.begin(), candidates.end(), [](const NativeCandidate& a, const NativeCandidate& b) {
            return a.address.protocol() == QAbstractSocket::IPv4Protocol && b.address.protocol() != QAbstractSocket::IPv4Protocol;
        });
        QSet<QString> seen;
        for (const auto& candidate : candidates) {
            if (seen.contains(candidate.service)) continue;
            seen.insert(candidate.service);
            if (m_reconnect && !m_service.isEmpty() && candidate.service == m_service) {
                // An address hint never changes the saved authentication pin.
                m_host->setText(candidate.address.toString()); m_port->setValue(candidate.port);
            }
            if (savedServices.contains(candidate.service)) continue;
            const auto name = candidate.service.section("._stsync", 0, 0);
            auto* item = new QListWidgetItem(name + QStringLiteral(" · 附近设备"), m_candidates);
            item->setData(Qt::UserRole, candidate.address.toString());
            item->setData(Qt::UserRole + 1, candidate.port);
            item->setData(Qt::UserRole + 3, candidate.service);
        }
    });
    connect(m_candidates, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!item->data(Qt::UserRole + 2).toString().isEmpty()) {
            select_saved_peer(item->data(Qt::UserRole + 2).toString());
        } else {
            m_target_peer.clear(); m_service = item->data(Qt::UserRole + 3).toString();
            m_host->setText(item->data(Qt::UserRole).toString());
            m_port->setValue(item->data(Qt::UserRole + 1).toInt());
            m_pin->clear();
        }
        connect_node();
    });
    if (QFile::exists(m_path)) {
        QString error;
        if (!load_native_identity(m_path, &m_identity, &error)) m_diagnostic = error;
    }
    connect(&m_timer, &QTimer::timeout, this, &NativeConnectionDialog::refresh);
    m_timer.start(100);
    QTimer::singleShot(0, this, [this] {
        if (m_identity.certificate.isNull()) prepare_identity();
        m_discovery.start();
        QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
        const auto id = settings.value("last").toString();
        if (m_identity.peers.contains(id)) { select_saved_peer(id); connect_node(); }
    });
    refresh();
}

NativeConnectionDialog::~NativeConnectionDialog() {
    m_discovery.stop();
    if (m_worker) m_worker->wait();
    m_socket.reset();
}

void NativeConnectionDialog::select_saved_peer(const QString& id) {
    QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
    m_target_peer = id;
    m_service = settings.value(id + "/service").toString();
    m_host->setText(settings.value(id + "/host").toString());
    m_port->setValue(settings.value(id + "/port", 8443).toInt());
    m_pin->setText(m_identity.peers.value(id).certificate_sha256);
    for (const auto& candidate : m_discovery.candidates()) {
        if (candidate.service == m_service && candidate.address.protocol() == QAbstractSocket::IPv4Protocol) {
            m_host->setText(candidate.address.toString()); m_port->setValue(candidate.port); break;
        }
    }
}

bool NativeConnectionDialog::prepare_identity() {
    if (m_worker || !m_identity.certificate.isNull()) return false;
    struct Result { bool ok{false}; NativeIdentity identity; QString error; };
    const auto result = std::make_shared<Result>();
    m_report = QStringLiteral("正在准备连接…");
    m_worker = QThread::create([path = m_path, result] {
        result->ok = ensure_native_identity(path, &result->identity, &result->error);
    });
    m_worker->setParent(this);
    connect(m_worker, &QThread::finished, this, [this, result] {
        m_worker->deleteLater(); m_worker = nullptr;
        if (result->ok) m_identity = result->identity;
        m_diagnostic = result->error;
        m_report = result->ok ? QStringLiteral("请选择手机。") : QStringLiteral("暂时无法准备连接，请重试或查看开发诊断。");
        refresh();
    });
    m_worker->start();
    refresh();
    return true;
}

bool NativeConnectionDialog::connect_node() {
    const auto pin = m_pin->text().trimmed().toLower();
    const auto host = m_host->text().trimmed();
    if (m_worker || m_identity.certificate.isNull() || host.isEmpty() || host.contains('/') ||
        (!pin.isEmpty() && (pin.size() != 64 || QByteArray::fromHex(pin.toLatin1()).toHex() != pin.toLatin1()))) {
        m_report = QStringLiteral("请选择设备；手动连接时请检查地址与连接信息。");
        refresh(); return false;
    }
    m_retries = 0; m_reconnect = !m_target_peer.isEmpty(); m_retry_at = 0;
    begin_connection();
    return true;
}

void NativeConnectionDialog::begin_connection() {
    m_session = nullptr; m_socket.reset();
    m_socket = std::make_unique<QSslSocket>();
    m_session = new NativeSession(*m_socket, m_path, m_pin->text().trimmed().toLower(), true, m_socket.get());
    m_report.clear(); m_last_ping = 0; m_confirmed = false; m_saved = false;
    m_list_loaded = false; m_file_list->clear();
    m_socket->connectToHostEncrypted(m_host->text().trimmed(), static_cast<quint16>(m_port->value()));
}

bool NativeConnectionDialog::authenticated() const {
    return m_session && m_session->state() == NativeSession::State::Ready;
}
QString NativeConnectionDialog::status_text() const { return m_status->text(); }

void NativeConnectionDialog::disconnect_node() {
    m_reconnect = false; m_retry_at = 0;
    m_session = nullptr; m_socket.reset();
    m_report = QStringLiteral("已取消连接。此设备仍保留在列表中，可随时重新连接。");
    refresh();
}

void NativeConnectionDialog::refresh() {
    using State = NativeSession::State;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    const bool ended = m_session && (m_session->state() == State::Failed || m_session->state() == State::Closed);
    // Re-authentication failures must never silently rotate the saved identity.
    const auto error = m_session ? m_session->error() : QString{};
    const bool retryable = error.contains(QStringLiteral("超时")) || error.contains(QStringLiteral("连接中断")) ||
        (m_session && m_session->state() == State::Closed);
    if (ended && m_reconnect && retryable && m_retries < 3) {
        if (m_retry_at == 0) { m_retry_at = now + (2000LL << m_retries); m_discovery.start(); }
        if (now >= m_retry_at) { ++m_retries; m_retry_at = 0; begin_connection(); }
    }
    const bool active = m_session && m_session->state() != State::Failed && m_session->state() != State::Closed;
    const bool waiting = active && m_session->state() == State::AwaitingConfirmation;
    m_prepare->setEnabled(!m_worker && m_identity.certificate.isNull());
    m_discover->setEnabled(!active && !m_worker);
    m_connect->setEnabled(!m_worker && !m_identity.certificate.isNull() && !active);
    m_host->setEnabled(!active); m_port->setEnabled(!active); m_pin->setReadOnly(active);
    m_candidates->setEnabled(!active && m_retry_at == 0);
    m_confirm->setEnabled(waiting && !m_confirmed && !m_session->trusted_peer());
    m_reject->setEnabled(waiting);
    m_disconnect->setEnabled(active || m_retry_at != 0);
    m_disconnect->setText(authenticated() ? QStringLiteral("断开连接") : QStringLiteral("取消连接"));
    m_remove->setEnabled(!m_target_peer.isEmpty() && m_identity.peers.contains(m_target_peer));
    m_files->setVisible(authenticated());
    m_read_files->setEnabled(authenticated() && m_session->can_read_files() && !m_session->file_busy());
    m_receive_file->setEnabled(authenticated() && !m_session->file_busy() &&
        m_session->manifest_ready() && m_file_list->currentRow() >= 0 && !m_destination.isEmpty());
    if (authenticated()) {
        if (m_session->manifest_ready() && !m_list_loaded) {
            for (const auto& entry : m_session->manifest().entries)
                m_file_list->addItem(QStringLiteral("%1 · %2 字节").arg(QString::fromStdString(entry.path)).arg(entry.size_bytes));
            m_list_loaded = true;
        }
        if (!m_session->can_read_files()) m_file_status->setText(QStringLiteral("这部手机暂未开放文件共享。请更新手机应用后重试。"));
        else if (!m_session->transfer_error().isEmpty()) m_file_status->setText(m_session->transfer_error());
        else if (m_session->file_busy()) m_file_status->setText(QStringLiteral("正在读取或接收… 已接收 %1 字节。可随时取消连接。").arg(m_session->received_bytes()));
        else if (!m_session->received_path().isEmpty())
            m_file_status->setText(QStringLiteral("文件已校验并暂存。接收位置：%1\n文件尚未写入酒馆资料。").arg(m_destination));
        else m_file_status->setText(m_destination.isEmpty() ? QStringLiteral("请先在手机上选择同步内容，再选择电脑接收位置。") :
            QStringLiteral("接收位置：%1\n请选择要接收的文件。").arg(m_destination));
    }
    m_local->setText(QStringLiteral("本机证书指纹：%1").arg(native_fingerprint(m_identity.certificate)));
    m_peer->setText(m_socket ? QStringLiteral("对端证书指纹：%1").arg(native_fingerprint(m_socket->peerCertificate())) : QString{});
    m_code->setVisible(waiting);
    if (waiting) m_code->setText(m_session->confirmation_code().isEmpty() ?
        QStringLiteral("请在开发诊断中核对两端完整身份信息。") : m_session->confirmation_code());
    if (!m_report.isEmpty()) m_status->setText(m_report);
    else if (m_session) {
        if (waiting) m_status->setText(m_confirmed || m_session->trusted_peer() ? QStringLiteral("等待手机允许连接…") :
            QStringLiteral("请核对手机上的确认码。两端一致后允许连接；不同请拒绝。"));
        else if (authenticated()) {
            if (!m_saved) {
                QString ignored;
                load_native_identity(m_path, &m_identity, &ignored);
                m_target_peer = m_session->peer_id();
                m_pin->setText(native_fingerprint(m_socket->peerCertificate()));
                QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
                settings.setValue("last", m_target_peer);
                settings.setValue(m_target_peer + "/host", m_host->text());
                settings.setValue(m_target_peer + "/port", m_port->value());
                settings.setValue(m_target_peer + "/service", m_service);
                settings.setValue(m_target_peer + "/name", m_service.isEmpty() ? QStringLiteral("已保存的手机") : m_service.section("._stsync", 0, 0));
                m_destination = settings.value(m_target_peer + "/destination").toString();
                m_saved = true; m_reconnect = true; m_retries = 0;
                m_discovery.start();
            }
            if (now - m_last_ping >= 15000) { m_session->ping(); m_last_ping = now; }
            m_status->setText(QStringLiteral("已连接。请在手机上选择同步内容。"));
        } else if (ended) {
            m_diagnostic = error;
            m_status->setText(m_retry_at != 0 ? QStringLiteral("正在重新连接，请保持手机应用打开…") :
                (retryable ? QStringLiteral("暂时无法连接。请检查两端 Wi-Fi，点击连接手机重试。") :
                QStringLiteral("未能确认连接。请在两端重新检查设备，必要时移除设备后重试。")));
        } else m_status->setText(m_retries > 0 ? QStringLiteral("正在重新连接…") : QStringLiteral("正在连接手机…"));
    } else m_status->setText(QStringLiteral("请选择手机。"));
    m_diagnostics->setText(m_diagnostic);
    const auto summary = authenticated() ? QStringLiteral("已连接") : (m_retry_at != 0 || (m_retries > 0 && active)) ?
        QStringLiteral("正在重新连接") : active ? QStringLiteral("正在连接") : QStringLiteral("未连接");
    if (summary != m_summary) { m_summary = summary; emit connectionStateChanged(summary); }
}
}  // namespace stsync::desktop
