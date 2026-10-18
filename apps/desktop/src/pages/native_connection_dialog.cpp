#include "pages/native_connection_dialog.hpp"

#include <QFile>
#include <QDateTime>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QSpinBox>
#include <QThread>
#include <QVBoxLayout>
#include "app/theme.hpp"
#include "widgets/primitives.hpp"

namespace stsync::desktop {
NativeConnectionDialog::NativeConnectionDialog(QString identity_path, QWidget* parent)
    : QDialog(parent), m_path(std::move(identity_path)) {
    setObjectName("nativeConnectionDialog");
    setWindowTitle(QStringLiteral("原生设备连接"));
    resize(820, 740);
    auto* layout = new QVBoxLayout(this);
    const auto& theme = Theme::instance();
    const int margin = theme.scaled(theme.tokens().spaceLg);
    layout->setContentsMargins(margin, margin, margin, margin);
    layout->setSpacing(theme.scaled(theme.tokens().spaceMd));
    auto* introduction = new Label(QStringLiteral("选择附近设备或输入地址，核对双方完整证书指纹后配对。当前可核对设备身份和连接状态。"), TextRole::kBody, this);
    introduction->setWordWrap(true);
    layout->addWidget(introduction);
    m_local = new Label({}, TextRole::kBody, this);
    m_local->setObjectName("nativeLocalIdentity");
    m_local->setWordWrap(true);
    m_local->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    layout->addWidget(m_local);
    m_peer = new Label({}, TextRole::kBody, this);
    m_peer->setObjectName("nativeVerifiedPeer");
    m_peer->setWordWrap(true);
    m_peer->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    layout->addWidget(m_peer);
    m_prepare = new Button(QStringLiteral("准备本机身份"), this);
    m_prepare->setObjectName("nativePrepareIdentity");
    layout->addWidget(m_prepare);
    m_discover = new Button(QStringLiteral("查找附近设备"), this);
    m_discover->setObjectName("nativeDiscover");
    layout->addWidget(m_discover);
    m_candidates = new QListWidget(this);
    m_candidates->setObjectName("nativeCandidates");
    m_candidates->setAccessibleName(QStringLiteral("附近设备候选地址"));
    layout->addWidget(m_candidates, 1);
    auto* form = new QFormLayout();
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_host = new QLineEdit(this);
    m_host->setObjectName("nativeHost");
    m_host->setAccessibleName(QStringLiteral("设备地址"));
    m_host->setPlaceholderText(QStringLiteral("手机局域网地址"));
    m_port = new QSpinBox(this);
    m_port->setObjectName("nativePort");
    m_port->setAccessibleName(QStringLiteral("设备端口"));
    m_port->setRange(1, 65535);
    m_port->setValue(8443);
    m_pin = new QLineEdit(this);
    m_pin->setObjectName("nativePeerFingerprint");
    m_pin->setAccessibleName(QStringLiteral("对端证书指纹"));
    m_pin->setMaxLength(64);
    m_pin->setPlaceholderText(QStringLiteral("对端显示的完整 SHA-256 指纹"));
    form->addRow(QStringLiteral("设备地址"), m_host);
    form->addRow(QStringLiteral("端口"), m_port);
    form->addRow(QStringLiteral("对端指纹"), m_pin);
    layout->addLayout(form);
    m_status = new Label({}, TextRole::kBody, this);
    m_status->setObjectName("nativeConnectionStatus");
    m_status->setWordWrap(true);
    m_status->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    layout->addWidget(m_status);
    auto* actions = new QHBoxLayout();
    m_connect = new Button(QStringLiteral("连接设备"), this);
    m_connect->setObjectName("nativeConnect");
    m_connect->setVariant(Button::Variant::kPrimary);
    m_confirm = new Button(QStringLiteral("确认配对"), this);
    m_confirm->setObjectName("nativeConfirmPairing");
    m_reject = new Button(QStringLiteral("拒绝配对"), this);
    m_disconnect = new Button(QStringLiteral("断开"), this);
    auto* close = new Button(QStringLiteral("关闭"), this);
    for (auto* button : {m_connect, m_confirm, m_reject, m_disconnect, close}) actions->addWidget(button);
    layout->addLayout(actions);
    connect(m_prepare, &QAbstractButton::clicked, this, [this] { prepare_identity(); });
    connect(m_connect, &QAbstractButton::clicked, this, [this] { connect_node(); });
    connect(m_confirm, &QAbstractButton::clicked, this, [this] {
        if (m_session) m_session->confirm_pairing(true);
        m_confirmed = true;
        refresh();
    });
    connect(m_reject, &QAbstractButton::clicked, this, [this] {
        if (m_session) m_session->confirm_pairing(false);
        refresh();
    });
    connect(m_disconnect, &QAbstractButton::clicked, this, &NativeConnectionDialog::disconnect_node);
    connect(close, &QAbstractButton::clicked, this, &QDialog::reject);
    connect(m_discover, &QAbstractButton::clicked, this, [this] {
        m_report = m_discovery.start() ? QStringLiteral("正在查找附近设备。也可直接输入地址。") : QStringLiteral("发现服务不可用，可使用手动地址。");
        refresh();
    });
    connect(&m_discovery, &NativeDiscovery::changed, this, [this] {
        m_candidates->clear();
        for (const auto& candidate : m_discovery.candidates()) {
            auto* item = new QListWidgetItem(QStringLiteral("%1 · %2:%3")
                .arg(candidate.service, candidate.address.toString()).arg(candidate.port), m_candidates);
            item->setData(Qt::UserRole, candidate.address.toString());
            item->setData(Qt::UserRole + 1, candidate.port);
        }
    });
    connect(m_candidates, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        m_host->setText(item->data(Qt::UserRole).toString());
        m_port->setValue(item->data(Qt::UserRole + 1).toInt());
        m_pin->clear();
        m_report = QStringLiteral("候选地址已填入，请核对该设备显示的完整证书指纹。");
        refresh();
    });
    if (QFile::exists(m_path)) {
        QString error;
        if (!load_native_identity(m_path, &m_identity, &error)) m_report = error;
    }
    connect(&m_timer, &QTimer::timeout, this, &NativeConnectionDialog::refresh);
    m_timer.start(100);
    refresh();
}

NativeConnectionDialog::~NativeConnectionDialog() {
    m_discovery.stop();
    if (m_worker) m_worker->wait();
    m_socket.reset();
}

bool NativeConnectionDialog::prepare_identity() {
    if (m_worker || !m_identity.certificate.isNull()) return false;
    struct Result { bool ok{false}; NativeIdentity identity; QString error; };
    const auto result = std::make_shared<Result>();
    m_report = QStringLiteral("正在准备本机设备身份…");
    m_worker = QThread::create([path = m_path, result] {
        result->ok = ensure_native_identity(path, &result->identity, &result->error);
    });
    m_worker->setParent(this);
    connect(m_worker, &QThread::finished, this, [this, result] {
        m_worker->deleteLater(); m_worker = nullptr;
        if (result->ok) m_identity = result->identity;
        m_report = result->ok ? QStringLiteral("本机身份已就绪，请在对端核对本机指纹。") : result->error;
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
        pin.size() != 64 || QByteArray::fromHex(pin.toLatin1()).toHex() != pin.toLatin1()) {
        m_report = QStringLiteral("请先准备本机身份，并填写设备地址、端口与完整证书指纹。");
        refresh(); return false;
    }
    disconnect_node();
    m_socket = std::make_unique<QSslSocket>();
    m_session = new NativeSession(*m_socket, m_path, pin, true, m_socket.get());
    m_report.clear();
    m_last_ping = 0;
    m_confirmed = false;
    m_socket->connectToHostEncrypted(host, static_cast<quint16>(m_port->value()));
    refresh();
    return true;
}

bool NativeConnectionDialog::authenticated() const {
    return m_session && m_session->state() == NativeSession::State::Ready;
}

QString NativeConnectionDialog::status_text() const { return m_status->text(); }

void NativeConnectionDialog::disconnect_node() {
    m_session = nullptr;
    m_socket.reset();
    m_report = QStringLiteral("连接已断开，配对身份与凭据保留。");
    refresh();
}

void NativeConnectionDialog::refresh() {
    using State = NativeSession::State;
    const bool active = m_session && m_session->state() != State::Failed && m_session->state() != State::Closed;
    const bool waiting = active && m_session->state() == State::AwaitingConfirmation;
    m_prepare->setEnabled(!m_worker && m_identity.certificate.isNull());
    m_discover->setEnabled(!active && !m_worker);
    m_connect->setEnabled(!m_worker && !m_identity.certificate.isNull() && !active);
    m_host->setEnabled(!active); m_port->setEnabled(!active); m_pin->setReadOnly(active);
    m_candidates->setEnabled(!active);
    m_confirm->setEnabled(waiting && !m_confirmed); m_reject->setEnabled(waiting); m_disconnect->setEnabled(active);
    m_local->setText(m_identity.certificate.isNull() ? QStringLiteral("本机设备身份尚未就绪。") :
        QStringLiteral("本机证书指纹：%1").arg(native_fingerprint(m_identity.certificate)));
    m_peer->setVisible(waiting || authenticated());
    if (waiting || authenticated()) m_peer->setText(QStringLiteral("对端证书指纹：%1")
        .arg(native_fingerprint(m_socket->peerCertificate())));
    if (!m_report.isEmpty()) m_status->setText(m_report);
    else if (m_session) {
        if (waiting) m_status->setText(m_confirmed ? QStringLiteral("本机已确认，等待对端确认配对。") :
            QStringLiteral("已核对对端证书，请确认双方指纹。对端指纹：%1").arg(m_pin->text()));
        else if (authenticated()) {
            const auto now = QDateTime::currentMSecsSinceEpoch();
            if (now - m_last_ping >= 15000) { m_session->ping(); m_last_ping = now; }
            m_status->setText(m_session->pong_count() > 0 ? QStringLiteral("设备已配对，连接正常（探测通过）。") : QStringLiteral("设备已配对，正在检查连接…"));
        } else if (m_session->state() == State::Failed) m_status->setText(m_session->error());
        else if (m_session->state() == State::Closed) m_status->setText(QStringLiteral("连接已结束，可重新连接。"));
        else m_status->setText(QStringLiteral("正在核对设备身份…"));
    } else m_status->setText(QStringLiteral("准备本机身份后选择设备，或输入地址手动连接。"));
}
}  // namespace stsync::desktop
