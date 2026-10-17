#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#include <QTcpServer>
#include <QTextStream>
#include <QThread>
#include <functional>

#include "stsync/protocol/frame.hpp"

namespace {
class Listener : public QTcpServer {
public:
    QSslCertificate certificate;
    QSslKey key;
    void incomingConnection(qintptr descriptor) override {
        auto* socket = new QSslSocket(this);
        socket->setLocalCertificate(certificate);
        socket->setPrivateKey(key);
        socket->setPeerVerifyMode(QSslSocket::VerifyNone);
        socket->setProtocol(QSsl::TlsV1_2OrLater);
        socket->setSocketDescriptor(descriptor);
        QObject::connect(socket, &QSslSocket::readyRead, socket, [socket] {
            socket->write(socket->readAll());
        });
        QObject::connect(socket, &QSslSocket::disconnected, socket, &QObject::deleteLater);
        socket->startServerEncryption();
    }
};

bool wait_for(const std::function<bool()>& predicate) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!predicate() && elapsed.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    return predicate();
}
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 3) return 2;  // ephemeral certificate and key
    QFile cert_file(args[1]);
    QFile key_file(args[2]);
    if (!cert_file.open(QIODevice::ReadOnly) || !key_file.open(QIODevice::ReadOnly)) return 2;
    Listener server;
    server.certificate = QSslCertificate(cert_file.readAll(), QSsl::Pem);
    server.key = QSslKey(key_file.readAll(), QSsl::Rsa, QSsl::Pem);
    int passed = 0;
    int failed = 0;
    const auto check = [&](bool result, const char* name) {
        QTextStream(stdout) << (result ? "[通过] " : "[失败] ") << name << '\n';
        result ? ++passed : ++failed;
    };
    check(QSslSocket::supportsSsl(), "Qt TLS 后端可用");
    check(server.listen(QHostAddress::LocalHost, 0), "专用回环 TLS 监听");
    const auto connect_client = [&](QSslSocket& client, const QString& name, bool trust) {
        auto config = QSslConfiguration::defaultConfiguration();
        config.setCaCertificates(trust ? QList<QSslCertificate>{server.certificate}
                                       : QList<QSslCertificate>{});
        config.setPeerVerifyMode(QSslSocket::VerifyPeer);
        config.setProtocol(QSsl::TlsV1_2OrLater);
        client.setSslConfiguration(config);
        client.setPeerVerifyName(name);
        client.connectToHostEncrypted(QStringLiteral("127.0.0.1"), server.serverPort());
    };
    QSslSocket trusted;
    connect_client(trusted, QStringLiteral("localhost"), true);
    check(wait_for([&] { return trusted.isEncrypted(); }), "受信证书与主机名校验后完成加密握手");
    namespace protocol = stsync::protocol;
    const QByteArray payload("{\"probe\":true}");
    protocol::FrameHeader header;
    header.type = protocol::MessageType::kPing;
    header.payload_length = static_cast<std::uint64_t>(payload.size());
    header.payload_crc32 = protocol::crc32(reinterpret_cast<const std::uint8_t*>(payload.constData()),
                                          static_cast<std::size_t>(payload.size()));
    const auto encoded = protocol::encode_header(header);
    QByteArray frame(reinterpret_cast<const char*>(encoded.data()), static_cast<qsizetype>(encoded.size()));
    frame += payload;
    QByteArray received;
    trusted.write(frame.left(7));
    wait_for([&] { received += trusted.readAll(); return received.size() >= 7; });
    check(received.size() == 7, "TLS 流保留不完整帧头供后续分片拼接");
    trusted.write(frame.mid(7));
    check(wait_for([&] { received += trusted.readAll(); return received.size() == frame.size(); }),
          "TLS 分片回传得到完整协议帧");
    protocol::FrameHeader decoded;
    const auto parsed = protocol::decode_header(reinterpret_cast<const std::uint8_t*>(received.constData()),
                                                 static_cast<std::size_t>(received.size()), decoded);
    const bool complete = parsed == protocol::FrameError::kOk &&
        protocol::validate_payload(decoded, reinterpret_cast<const std::uint8_t*>(received.constData() + 32),
                                    static_cast<std::size_t>(received.size() - 32)) == protocol::FrameError::kOk;
    check(complete, "TLS 中的公共帧头、长度与 CRC 校验一致");
    QSslSocket wrong_name;
    bool wrong_name_error = false;
    QObject::connect(&wrong_name, &QSslSocket::sslErrors, &app,
                     [&](const QList<QSslError>&) { wrong_name_error = true; });
    connect_client(wrong_name, QStringLiteral("unrelated.invalid"), true);
    wait_for([&] { return wrong_name_error; });
    check(wrong_name_error && !wrong_name.isEncrypted(), "主机名不匹配时拒绝加密会话");
    QSslSocket untrusted;
    bool trust_error = false;
    QObject::connect(&untrusted, &QSslSocket::sslErrors, &app,
                     [&](const QList<QSslError>&) { trust_error = true; });
    connect_client(untrusted, QStringLiteral("localhost"), false);
    wait_for([&] { return trust_error; });
    check(trust_error && !untrusted.isEncrypted(), "未知证书在传输业务消息前被拒绝");
    trusted.abort();
    wrong_name.abort();
    untrusted.abort();
    QTextStream(stdout) << "TLS后端=" << QSslSocket::activeBackend()
        << " 运行库=" << QSslSocket::sslLibraryVersionString() << '\n';
    QTextStream(stdout) << "合计：通过 " << passed << " 项，失败 " << failed << " 项\n";
    return failed == 0 ? 0 : 1;
}
