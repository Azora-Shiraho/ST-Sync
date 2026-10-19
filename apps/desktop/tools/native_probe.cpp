#include <QCoreApplication>
#include <QFile>
#include <QElapsedTimer>
#include <QTextStream>
#include <QTimer>
#include "runtime/native_discovery.hpp"
#include "runtime/native_session.hpp"

// Android interop probe. All credentials belong to the supplied dedicated path.
// --identity path; --forget path peer-id; --discover; --connect path host port pin
// --connect-unconfirmed uses the same arguments but never approves locally.
// --monitor keeps probing an already paired node until disconnect or 90 seconds.
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    QString error;
    if (args.size() == 3 && args[1] == "--identity") {
        stsync::desktop::NativeIdentity identity;
        if (!stsync::desktop::ensure_native_identity(args[2], &identity, &error)) {
            QTextStream(stderr) << error << '\n'; return 1;
        }
        QTextStream(stdout) << "本机证书指纹：" << stsync::desktop::native_fingerprint(identity.certificate)
            << "\n设备身份：" << identity.device_id() << "\n配对数量：" << identity.peers.size() << '\n';
        for (const auto& peer : identity.peers)
            QTextStream(stdout) << "对端设备：" << peer.device_id << '\n';
        return 0;
    }
    if (args.size() == 4 && args[1] == "--forget") {
        if (!stsync::desktop::forget_native_peer(args[2], args[3], &error)) {
            QTextStream(stderr) << error << '\n'; return 1;
        }
        return 0;
    }
    if (args.size() == 2 && args[1] == "--discover") {
        stsync::desktop::NativeDiscovery discovery;
        if (!discovery.start()) return 1;
        QTimer::singleShot(14000, &app, [&] {
            const auto candidates = discovery.candidates();
            for (const auto& candidate : candidates)
                QTextStream(stdout) << candidate.service << ' ' << candidate.address.toString()
                    << ' ' << candidate.port << '\n';
            app.exit(candidates.isEmpty() ? 1 : 0);
        });
        return app.exec();
    }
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
    const bool manifestMode = args.size() == 6 && args[1] == "--manifest";
    const bool receiveMode = args.size() == 7 && args[1] == "--receive";
    if (!manifestMode && !receiveMode && (args.size() != 6 || (args[1] != "--connect" &&
        args[1] != "--connect-unconfirmed" && args[1] != "--monitor"))) return 2;
    bool numeric = false;
    const auto port = args[4].toUShort(&numeric);
    if (!numeric || port == 0) return 2;
    stsync::desktop::NativeIdentity identity;
    if (!stsync::desktop::load_native_identity(args[2], &identity, &error)) return 2;
    QTextStream(stdout) << "本机证书指纹：" << stsync::desktop::native_fingerprint(identity.certificate)
        << "\n已指定对端指纹：" << args[5] << "\n请在对端核对本机指纹并确认配对。\n";
    QSslSocket socket;
    stsync::desktop::NativeSession session(socket, args[2], args[5] == "-" ? QString{} : args[5], true);
    QTimer timer;
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 lastPing = -1000;
    bool pinged = false;
    bool reported = false;
    bool requested = false, receiving = false;
    std::size_t fileIndex = 0;
    QObject::connect(&timer, &QTimer::timeout, &app, [&] {
        using State = stsync::desktop::NativeSession::State;
        if (session.state() == State::AwaitingConfirmation && args[1] != "--connect-unconfirmed" && args[5] != "-") session.confirm_pairing(true);
        if ((manifestMode || receiveMode) && session.state() == State::Ready) {
            if (!requested) { requested = session.request_manifest(); if (!requested) app.exit(4); }
            if (!session.transfer_error().isEmpty()) { QTextStream(stderr) << session.transfer_error() << '\n'; app.exit(5); }
            if (session.manifest_ready() && !session.file_busy()) {
                const auto& manifest = session.manifest();
                if (manifestMode) {
                    for (const auto& entry : manifest.entries)
                        QTextStream(stdout) << QString::fromStdString(entry.path) << " size=" << entry.size_bytes
                            << " digest=" << QString::fromStdString(entry.digest) << '\n';
                    QTextStream(stdout) << "清单条目：" << manifest.entries.size() << '\n'; app.exit(0);
                } else {
                    if (receiving) {
                        if (session.received_path().isEmpty()) { app.exit(6); return; }
                        QTextStream(stdout) << "已校验暂存：" << session.received_path() << '\n';
                        ++fileIndex; receiving = false;
                    }
                    if (fileIndex >= manifest.entries.size()) {
                        QTextStream(stdout) << "接收完成：" << fileIndex << '\n'; app.exit(0);
                    } else {
                        receiving = session.receive_file(fileIndex, args[6]);
                        if (!receiving) { QTextStream(stderr) << session.transfer_error() << '\n'; app.exit(7); }
                    }
                }
            }
        }
        if (session.state() == State::Ready && (!pinged || (args[1] == "--monitor" && elapsed.elapsed() - lastPing >= 1000))) {
            pinged = session.ping();
            lastPing = elapsed.elapsed();
        }
        if (session.pong_count() > 0) {
            if (!reported) QTextStream(stdout) << "原生身份、双方确认与会话探测完成。\n";
            reported = true;
            if (args[1] != "--monitor" && !manifestMode && !receiveMode) app.exit(0);
        }
        if (session.state() == State::Failed || session.state() == State::Closed) {
            QTextStream(stderr) << session.error() << '\n'; app.exit(1);
        }
        if (elapsed.elapsed() >= 90000) app.exit(3);
    });
    timer.start(20);
    socket.connectToHostEncrypted(args[3], port);
    return app.exec();
}
