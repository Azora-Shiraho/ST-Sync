#include <QCoreApplication>
#include <QFile>
#include <QTextStream>
#include <QTimer>
#include "runtime/native_session.hpp"

// Manual Android interop probe: provision explicitly, then connect with an
// out-of-band certificate fingerprint. The phone must confirm independently.
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    QString error;
    if (args.size() == 5 && args[1] == "--provision") {
        QFile cert(args[3]), key(args[4]);
        if (!cert.open(QIODevice::ReadOnly) || !key.open(QIODevice::ReadOnly)) return 2;
        const QSslCertificate certificate(cert.readAll());
        const QSslKey privateKey(key.readAll(), QSsl::Rsa);
        if (!stsync::desktop::create_native_identity(args[2], certificate, privateKey, &error)) {
            QTextStream(stderr) << error << '\n'; return 1;
        }
        QTextStream(stdout) << "本机证书指纹：" << stsync::desktop::native_fingerprint(certificate) << '\n';
        QTextStream(stdout) << "设备身份：" << stsync::desktop::native_device_id(certificate) << '\n';
        return 0;
    }
    if (args.size() != 6 || args[1] != "--connect") return 2;
    bool numeric = false;
    const auto port = args[4].toUShort(&numeric);
    if (!numeric || port == 0) return 2;
    stsync::desktop::NativeIdentity identity;
    if (!stsync::desktop::load_native_identity(args[2], &identity, &error)) return 2;
    QTextStream(stdout) << "本机证书指纹：" << stsync::desktop::native_fingerprint(identity.certificate)
        << "\n已指定对端指纹：" << args[5] << "\n请在对端核对本机指纹并确认配对。\n";
    QSslSocket socket;
    stsync::desktop::NativeSession session(socket, args[2], args[5], true);
    QTimer timer;
    bool pinged = false;
    QObject::connect(&timer, &QTimer::timeout, &app, [&] {
        using State = stsync::desktop::NativeSession::State;
        if (session.state() == State::AwaitingConfirmation) session.confirm_pairing(true);
        if (session.state() == State::Ready && !pinged) pinged = session.ping();
        if (session.pong_count() > 0) {
            QTextStream(stdout) << "原生身份、双方确认与会话探测完成。\n";
            app.exit(0);
        } else if (session.state() == State::Failed || session.state() == State::Closed) {
            QTextStream(stderr) << session.error() << '\n'; app.exit(1);
        }
    });
    timer.start(20);
    socket.connectToHostEncrypted(args[3], port);
    return app.exec();
}
