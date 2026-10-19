#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QJsonDocument>
#include <QLockFile>
#include <QNetworkProxy>
#include <QTcpServer>
#include <QTextStream>
#include <QThread>
#include <memory>

#include "runtime/native_identity.hpp"
#include "runtime/native_session.hpp"
#include "runtime/native_discovery.hpp"

using namespace stsync::desktop;
namespace {
bool wait_for(const std::function<bool()>& predicate) {
    QElapsedTimer time;
    time.start();
    while (!predicate() && time.elapsed() < 6000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    return predicate();
}
QByteArray bytes(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
class Listener : public QTcpServer {
public:
    QString identity, pin;
    QSslSocket* socket{nullptr};
    NativeSession* session{nullptr};
    void incomingConnection(qintptr descriptor) override {
        socket = new QSslSocket(this);
        session = new NativeSession(*socket, identity, pin, false, socket);
        if (!socket->setSocketDescriptor(descriptor)) return;
        socket->startServerEncryption();
    }
};
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    // LAN transport must work even when system/download traffic uses HTTP proxy.
    QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::HttpProxy, "127.0.0.1", 1));
    const auto args = app.arguments();
    if (args.size() != 6) return 2;
    const QSslCertificate certA(bytes(args[1])), certB(bytes(args[3]));
    const QSslKey keyA(bytes(args[2]), QSsl::Rsa), keyB(bytes(args[4]), QSsl::Rsa);
    const QString root = QDir(args[5]).absolutePath();
    if (!QDir().mkpath(root)) return 2;
    const QString pathA = root + "/a.identity", pathB = root + "/b.identity";
    int passed = 0, failed = 0;
    const auto check = [&](bool ok, const char* name) {
        QTextStream(stdout) << (ok ? "[通过] " : "[失败] ") << name << '\n';
        ok ? ++passed : ++failed;
    };
    {
        NativeDiscovery discovery;
        check(discovery.start(), "HTTP 代理开启时发现套接字直接绑定本地接口");
        discovery.stop();
        const auto encodeName = [](const QByteArray& value) {
            QByteArray encoded;
            for (const auto& label : value.split('.')) { encoded.append(static_cast<char>(label.size())); encoded += label; }
            encoded.append('\0'); return encoded;
        };
        const auto word = [](quint16 value) {
            QByteArray encoded; encoded.append(static_cast<char>(value >> 8));
            encoded.append(static_cast<char>(value & 255)); return encoded;
        };
        const auto record = [&](const QByteArray& owner, quint16 type, const QByteArray& data, bool goodbye = false) {
            return encodeName(owner) + word(type) + word(1) +
                (goodbye ? QByteArray(4, '\0') : QByteArray::fromHex("00000078")) + word(static_cast<quint16>(data.size())) + data;
        };
        const auto packet = [&](const QByteArray& records, quint16 count) {
            return word(discovery.query_id()) + word(0x8400) + word(0) + word(count) + word(0) + word(0) + records;
        };
        const QByteArray instance("phone._stsync._tcp.local"), host("phone.local");
        const auto pointer = record("_stsync._tcp.local", 12, encodeName(instance));
        const auto service = record(instance, 33, QByteArray(4, '\0') + word(18443) + encodeName(host));
        const auto address = record(host, 1, QByteArray::fromHex("c0a8017b"));
        check(discovery.accept_response(packet(pointer, 1), 5353) && discovery.candidates().isEmpty() &&
            discovery.accept_response(packet(service + address, 2), 5353) && discovery.candidates().size() == 1 &&
            discovery.candidates()[0].address == QHostAddress("192.168.1.123") && discovery.candidates()[0].port == 18443,
            "发现跨报文组合 PTR、SRV 与地址记录");
        auto wrongId = packet(pointer + service + address, 3);
        wrongId[0] = static_cast<char>(wrongId[0] ^ 1);
        check(!discovery.accept_response(wrongId, 5353) &&
            !discovery.accept_response(packet(pointer, 1), 1234), "发现拒绝错误查询标识与来源端口");
        check(!discovery.accept_response(packet(pointer, 1).chopped(1), 5353) &&
            discovery.candidates().size() == 1, "截断发现报文不污染有效候选缓存");
        const auto loop = packet(QByteArray::fromHex("c00c") + word(12) + word(1) + QByteArray(6, '\0'), 1);
        check(!discovery.accept_response(loop, 5353), "发现拒绝循环压缩指针");
        const auto compressed = record("_stsync._tcp.local", 12, QByteArray("\x05phone", 6) + QByteArray::fromHex("c00c"));
        check(discovery.accept_response(packet(compressed, 1), 5353) && discovery.candidates().size() == 1,
            "发现接受有界向后名称压缩");
        check(discovery.accept_response(packet(record("_stsync._tcp.local", 12, encodeName(instance), true), 1), 5353) &&
            discovery.candidates().isEmpty(), "服务告别记录及时移除候选地址");
    }
    QString error;
    NativeIdentity generated, restored;
    check(ensure_native_identity(root + "/generated.identity", &generated, &error) &&
        ensure_native_identity(root + "/generated.identity", &restored, &error) &&
        generated.device_id() == restored.device_id() && !generated.private_key.isNull(),
        "系统密钥与自签证书自动生成后可持久重读");
    check(create_native_identity(pathA, certA, keyA, &error) &&
        create_native_identity(pathB, certB, keyB, &error), "两端独立持久身份由 Windows 账户保护");
    NativeIdentity identityA, identityB;
    check(load_native_identity(pathA, &identityA, &error) && load_native_identity(pathB, &identityB, &error) &&
        identityA.device_id() != identityB.device_id() && identityA.private_key.toPem() == keyA.toPem(),
        "身份重新读取保持设备标识与私钥");
    check(!bytes(pathA).contains("PRIVATE KEY") && !bytes(pathA).contains(keyA.toPem()) &&
        QJsonDocument::fromJson(bytes(pathA)).isNull(), "凭据文件未保存明文私钥或明文配对 JSON");
    check(!create_native_identity(pathA, certB, keyB, &error), "已有身份拒绝隐式覆盖");
    check(!remember_native_peer(pathA, certB, true, false, &error) &&
        !remember_native_peer(pathA, certB, false, true, &error), "单方确认不能保存配对关系");
    {
        QLockFile lock(pathA + ".lock");
        check(lock.tryLock(0) && !remember_native_peer(pathA, certB, true, true, &error),
            "凭据并发写入被锁定并明确失败");
    }
    const auto connect_pair = [&](bool existing, bool reject, bool wrongPin, bool corrupt) {
        Listener server;
        server.identity = pathB;
        server.pin = native_fingerprint(certA);
        if (!server.listen(QHostAddress::LocalHost, 0)) return false;
        QSslSocket socket;
        NativeSession client(socket, pathA, wrongPin ? QString(64, '0') : native_fingerprint(certB), true);
        check(!client.ping(), "握手与配对完成前业务探测不可用");
        socket.connectToHostEncrypted("127.0.0.1", server.serverPort());
        if (wrongPin) {
            return wait_for([&] { return client.state() == NativeSession::State::Failed; }) &&
                client.pong_count() == 0 && client.error().contains(QStringLiteral("指纹"));
        }
        if (!wait_for([&] { return server.session &&
            (client.state() == NativeSession::State::AwaitingConfirmation ||
             client.state() == NativeSession::State::Ready); })) return false;
        if (reject) {
            client.confirm_pairing(false);
            return client.state() == NativeSession::State::Failed && !client.ping();
        }
        if (!existing) {
            client.confirm_pairing(true);
            // Consume the remote confirmation before confirming on that end.
            wait_for([&] { return server.session->state() == NativeSession::State::AwaitingConfirmation; });
            QCoreApplication::processEvents();
            check(client.state() != NativeSession::State::Ready, "对端确认前本机保持等待配对");
            server.session->confirm_pairing(true);
        }
        if (!wait_for([&] { return client.state() == NativeSession::State::Ready &&
            server.session->state() == NativeSession::State::Ready; })) return false;
        if (corrupt) {
            socket.write(QByteArray(32, '!'));
            return wait_for([&] { return server.session->state() == NativeSession::State::Failed; });
        }
        if (!client.ping() || !server.session->ping() ||
            !wait_for([&] { return client.pong_count() == 1 && server.session->pong_count() == 1; })) return false;
        socket.abort();
        return wait_for([&] { return server.session->state() != NativeSession::State::Ready; });
    };
    check(connect_pair(false, true, false, false), "首次 TLS 会话可明确拒绝配对");
    check(load_native_identity(pathA, &identityA, &error) && identityA.peers.isEmpty(),
        "拒绝配对后未持久授权");
    check(connect_pair(false, false, false, false), "实际 TLS 完成双方配对与双向探测并处理断线");
    check(load_native_identity(pathA, &identityA, &error) && load_native_identity(pathB, &identityB, &error) &&
        identityA.peers.contains(native_device_id(certB)) && identityB.peers.contains(native_device_id(certA)),
        "双方配对回执均已持久保存");
    check(connect_pair(true, false, false, false), "端口变化后读取凭据并重新建立认证会话");
    check(connect_pair(true, false, true, false), "错误证书指纹阻止原生会话");
    check(connect_pair(true, false, false, true), "错误公共帧触发断开且不进入业务");
    check(forget_native_peer(pathA, native_device_id(certB), &error) &&
        load_native_identity(pathA, &identityA, &error) && identityA.peers.isEmpty(), "撤销配对原子保存");
    {
        Listener server;
        server.identity = root + "/generated.identity";
        server.pin = native_fingerprint(certA);
        QSslSocket socket;
        NativeSession client(socket, pathA, native_fingerprint(generated.certificate), true);
        const bool listening = server.listen(QHostAddress::LocalHost, 0);
        socket.connectToHostEncrypted("127.0.0.1", server.serverPort());
        const bool waiting = listening && wait_for([&] { return server.session &&
            client.state() == NativeSession::State::AwaitingConfirmation &&
            server.session->state() == NativeSession::State::AwaitingConfirmation; });
        if (waiting) { client.confirm_pairing(true); server.session->confirm_pairing(true); }
        if (!waiting) QTextStream(stdout) << "系统身份会话诊断：client=" << client.error()
            << " socket=" << socket.errorString() << " server=" << (server.session ? server.session->error() : "not accepted") << '\n';
        check(waiting && wait_for([&] { return client.state() == NativeSession::State::Ready; }) &&
            client.ping() && wait_for([&] { return client.pong_count() == 1; }),
            "系统自动生成的身份完成实际 TLS 配对与探测");
    }
    const QString damaged = root + "/damaged.identity";
    QFile file(damaged);
    if (!file.open(QIODevice::WriteOnly)) return 2;
    file.write(bytes(pathA).left(48));
    file.close();
    check(!load_native_identity(damaged, &identityA, &error), "损坏凭据拒绝读取并保持身份待核验");
    QTextStream(stdout) << "合计：通过 " << passed << " 项，失败 " << failed << " 项\n";
    return failed == 0 ? 0 : 1;
}
