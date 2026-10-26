#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QElapsedTimer>
#include <QTextStream>
#include <QTimer>
#include "runtime/native_discovery.hpp"
#include "runtime/native_session.hpp"
#include "runtime/native_share.hpp"
#include "runtime/native_task_store.hpp"

// Android interop probe. All credentials and samples belong to the supplied
// dedicated paths; nothing here touches real user data.
//
// Existing §13 modes:
//   --identity <path>
//   --forget <path> <peer-id>
//   --discover
//   --provision <path> <cert-pem> <key-pem>
//   --manifest <identity> <host> <port> <pin|->   (read the phone share)
//   --receive  <identity> <host> <port> <pin|-> <data-space>   (read and stage)
//   --connect / --connect-unconfirmed / --monitor <identity> <host> <port> <pin|->
//
// §14 modes:
//   --share <identity> <host> <port> <pin|-> <share-dir> <task-store> [<hold-seconds>]
//       Connect to the phone, bind the shared directory to the authenticated
//       device, answer manifest_request / file_request / task.query and record
//       the served tasks. It exits 0 after the first verified file and a short
//       idle window, 3 on the hold timeout and 1 when the session drops.
//       Stable lines: 共享目录/映射身份/根身份, then the §14 event lines
//       清单应答、文件请求、块确认、文件完成、文件未完成、任务查询应答。
//   --query-tasks <identity> <host> <port> <pin|-> <task-store> [receive|serve]
//       Ask the phone for its task records and print them; 0 on a handled query,
//       5 on an error or timeout.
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
    const bool shareMode = (args.size() == 8 || args.size() == 9) && args[1] == "--share";
    const bool queryMode = (args.size() == 7 || args.size() == 8) && args[1] == "--query-tasks";
    if (!manifestMode && !receiveMode && !shareMode && !queryMode &&
        (args.size() != 6 || (args[1] != "--connect" &&
        args[1] != "--connect-unconfirmed" && args[1] != "--monitor"))) return 2;
    bool numeric = false;
    const auto port = args[4].toUShort(&numeric);
    if (!numeric || port == 0) return 2;
    stsync::desktop::NativeIdentity identity;
    if (!stsync::desktop::load_native_identity(args[2], &identity, &error)) return 2;

    // §14 stores are optional and only created by the modes that use them.
    stsync::desktop::NativeShareStore shares(
        shareMode ? args[7] + QStringLiteral("/shares") : QString{});
    stsync::desktop::NativeShareSource source;
    stsync::desktop::NativeTaskStore tasks(
        shareMode ? args[7] : (queryMode ? args[6] : (receiveMode ? args[2] + QStringLiteral(".tasks") : QString{})));
    if (shareMode && (!shares.load(&error) || !tasks.load(&error))) {
        QTextStream(stderr) << error << '\n'; return 2;
    }
    if (queryMode && !tasks.load(&error)) {
        QTextStream(stderr) << error << '\n'; return 2;
    }
    if (receiveMode && !tasks.load(&error)) {
        QTextStream(stderr) << error << '\n'; return 2;
    }

    QTextStream(stdout) << "本机证书指纹：" << stsync::desktop::native_fingerprint(identity.certificate)
        << "\n已指定对端指纹：" << args[5] << "\n请在对端核对本机指纹并确认配对。\n";
    QSslSocket socket;
    stsync::desktop::NativeSession session(socket, args[2], args[5] == "-" ? QString{} : args[5], true);
    if (shareMode) {
        session.attach_share(&shares, &source);
        session.attach_task_store(&tasks);
        QTextStream(stdout) << "共享目录：" << args[6] << '\n';
    }
    if (queryMode) session.attach_task_store(&tasks);
    if (receiveMode) session.attach_task_store(&tasks);

    QTimer timer;
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 lastPing = -1000;
    bool pinged = false;
    bool reported = false;
    bool requested = false, receiving = false;
    std::size_t fileIndex = 0;
    bool granted = false, completed = false, queried = false;
    bool confirmationCodeRecorded = false;
    const QString shareDirectory = shareMode ? args[6] : QString{};
    const bool holdGiven = args.size() == 9;
    const int holdSeconds = holdGiven ? args[8].toInt() : 180;
    const QString queryDirection = queryMode && args.size() == 8 ? args[7] : QString{};
    QTimer idleTimer;
    idleTimer.setSingleShot(true);
    QObject::connect(&idleTimer, &QTimer::timeout, &app, [&] {
        QTextStream(stdout) << "共享服务退出：任务已验证，空闲结束。\n";
        app.exit(0);
    });
    QTimer holdTimer;
    holdTimer.setSingleShot(true);
    if (shareMode) {
        holdTimer.start(holdSeconds > 0 ? holdSeconds * 1000 : 180000);
        QObject::connect(&holdTimer, &QTimer::timeout, &app, [&] {
            QTextStream(stdout) << (completed ? "共享服务退出：等待超时，已完成的文件保持校验结果。\n"
                                              : "共享服务退出：等待超时，没有完成的文件。\n");
            app.exit(completed ? 0 : 3);
        });
    }
    session.set_event_handler([&](const QString& text) {
        QTextStream(stdout) << text << '\n';
        QTextStream(stdout).flush();
        if (shareMode && text.contains(QStringLiteral("文件完成"))) completed = true;
        // An explicit hold argument keeps the service connected until the hold
        // timeout so an interactive run can query tasks and inspect the UI; the
        // idle window is only for the short automated/manual default.
        if (shareMode && completed && !holdGiven) idleTimer.start(5000);
    });
    QObject::connect(&timer, &QTimer::timeout, &app, [&] {
        using State = stsync::desktop::NativeSession::State;
        if (session.state() == State::AwaitingConfirmation && !confirmationCodeRecorded) {
            const auto codePath = qEnvironmentVariable("STSYNC_PROBE_CONFIRMATION_CODE_FILE");
            if (!codePath.isEmpty()) {
                QFile codeFile(codePath);
                const auto code = session.confirmation_code();
                if (codeFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    codeFile.write(code.toUtf8());
                    codeFile.write("\n");
                    codeFile.flush();
                    confirmationCodeRecorded = !code.isEmpty();
                }
            } else {
                confirmationCodeRecorded = true;
            }
        }
        if (session.state() == State::AwaitingConfirmation && args[1] != "--connect-unconfirmed" && args[5] != "-") session.confirm_pairing(true);
        if (shareMode && session.state() == State::Ready && !granted) {
            stsync::desktop::NativeShareMapping mapping;
            if (!shares.grant(session.peer_id(), shareDirectory, &mapping, &error)) {
                QTextStream(stderr) << error << '\n'; app.exit(4); return;
            }
            QTextStream(stdout) << "映射身份：" << mapping.mapping_id << '\n'
                << "根身份：" << mapping.root_id << '\n';
            if (!session.report_capabilities()) { QTextStream(stderr) << session.error() << '\n'; app.exit(4); return; }
            granted = true;
            QTextStream(stdout) << "共享就绪：device=" << session.peer_id() << '\n';
        }
        if (queryMode && session.state() == State::Ready && !queried && !session.query_pending()) {
            const QString queryId = QStringLiteral("probe-") +
                QString::number(QDateTime::currentMSecsSinceEpoch());
            if (!session.query_tasks(queryId, {}, queryDirection, &error)) {
                QTextStream(stderr) << error << '\n'; app.exit(5); return;
            }
            queried = true;
        }
        if (queryMode && queried && !session.query_pending()) {
            if (!session.query_error().isEmpty()) {
                QTextStream(stderr) << session.query_error() << '\n'; app.exit(5); return;
            }
            const auto records = session.query_result();
            QTextStream(stdout) << "任务查询应答：tasks=" << records.size() << '\n';
            for (const auto& record : records)
                QTextStream(stdout) << "任务：task=" << record.task_id
                    << " direction=" << record.direction << " state=" << record.state
                    << " mapping=" << record.mapping_id << " path=" << record.path
                    << " size=" << record.size_bytes << " transferred=" << record.transferred_bytes
                    << " updated=" << record.updated_utc << '\n';
            app.exit(0);
        }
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
            if (args[1] != "--monitor" && !manifestMode && !receiveMode && !shareMode && !queryMode) app.exit(0);
        }
        if (session.state() == State::Failed || session.state() == State::Closed) {
            QTextStream(stderr) << session.error() << '\n'; app.exit(1);
        }
        if (elapsed.elapsed() >= 90000 && !shareMode) app.exit(3);
    });
    timer.start(20);
    socket.connectToHostEncrypted(args[3], port);
    return app.exec();
}
