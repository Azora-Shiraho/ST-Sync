#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QJsonDocument>
#include <QLockFile>
#include <QTcpServer>
#include <QTextStream>
#include <QThread>
#include <memory>

#include "runtime/native_identity.hpp"
#include "runtime/native_session.hpp"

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
    QString error;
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
                client.pong_count() == 0;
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
    const QString damaged = root + "/damaged.identity";
    QFile file(damaged);
    if (!file.open(QIODevice::WriteOnly)) return 2;
    file.write(bytes(pathA).left(48));
    file.close();
    check(!load_native_identity(damaged, &identityA, &error), "损坏凭据拒绝读取并保持身份待核验");
    QTextStream(stdout) << "合计：通过 " << passed << " 项，失败 " << failed << " 项\n";
    return failed == 0 ? 0 : 1;
}
