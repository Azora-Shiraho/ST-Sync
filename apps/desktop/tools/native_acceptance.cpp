#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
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
#include "runtime/native_share.hpp"
#include "runtime/native_task_store.hpp"
#include "stsync/core/content.hpp"

using namespace stsync::desktop;
namespace {
bool wait_for(const std::function<bool()>& predicate, int timeout_ms = 6000) {
    QElapsedTimer time;
    time.start();
    while (!predicate() && time.elapsed() < timeout_ms) {
        QCoreApplication::processEvents();
        // Windows timer granularity makes a one millisecond sleep far coarser than
        // its name suggests, which bounds a 16 MiB chunk-confirmed transfer; yield
        // instead of sleeping so the loop back run stays bounded in wall time.
        QThread::yieldCurrentThread();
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
    NativeShareStore* shares{nullptr};
    NativeShareSource* source{nullptr};
    NativeTaskStore* tasks{nullptr};
    QSslSocket* socket{nullptr};
    NativeSession* session{nullptr};
    void incomingConnection(qintptr descriptor) override {
        socket = new QSslSocket(this);
        session = new NativeSession(*socket, identity, pin, false, socket);
        if (shares != nullptr) session->attach_share(shares, source);
        if (tasks != nullptr) session->attach_task_store(tasks);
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
    // -----------------------------------------------------------------------
    // §14 reverse share service: two local nodes over the loopback interface.
    // The provider exposes a dedicated share; the reader behaves like the phone:
    // every chunk is acknowledged with task_status and file_end is answered with
    // a verified task_result. All samples live under the supplied build root.
    // -----------------------------------------------------------------------
    {
        const auto write_bytes = [](const QString& path, const QByteArray& content) {
            if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly)) return false;
            return file.write(content) == content.size();
        };
        const QString share_first = root + "/share-source";
        const QString share_second = root + "/share-source-second";
        const QString stage = root + "/share-stage";
        QDir().mkpath(share_first);
        QDir().mkpath(share_second);
        QDir().mkpath(stage);
        QByteArray big;
        big.reserve(16 * 1024 * 1024);
        for (int index = 0; index < 16 * 1024 * 1024; ++index)
            big.append(static_cast<char>((index * 31) % 251));
        const QByteArray role = QStringLiteral("角色卡样本内容").toUtf8();
        QHash<QString, QByteArray> expected;
        expected.insert(QStringLiteral("角色卡/爱丽丝.txt"), role);
        expected.insert(QStringLiteral("空文件.txt"), QByteArray{});
        expected.insert(QStringLiteral("大文件.bin"), big);
        bool samples = write_bytes(share_first + QStringLiteral("/角色卡/爱丽丝.txt"), role) &&
            write_bytes(share_first + QStringLiteral("/空文件.txt"), QByteArray{}) &&
            write_bytes(share_first + QStringLiteral("/大文件.bin"), big) &&
            write_bytes(share_first + QStringLiteral("/.git/config"), QByteArray("ignored")) &&
            write_bytes(share_first + QStringLiteral("/node_modules/依赖.txt"), QByteArray("ignored")) &&
            write_bytes(share_first + QStringLiteral("/_sync-report/report.json"), QByteArray("ignored"));
        for (int index = 1; index <= 40 && samples; ++index) {
            const QString name = QStringLiteral("批量/样本%1.txt").arg(index, 2, 10, QChar('0'));
            const QByteArray content = QStringLiteral("样本%1\n").arg(index).toUtf8();
            expected.insert(name, content);
            samples = write_bytes(share_first + QLatin1Char('/') + name, content);
        }
        samples = samples &&
            write_bytes(share_second + QStringLiteral("/第二个范围/a.txt"), QByteArray("a")) &&
            write_bytes(share_second + QStringLiteral("/第二个范围/b.txt"), QByteArray("b"));
        check(samples, "§14 专用共享样本与暂存目录准备");

        NativeShareStore share_store(root + "/share-store");
        NativeTaskStore reader_tasks(root + "/tasks-reader");
        NativeTaskStore provider_tasks(root + "/tasks-provider");
        QString store_error;
        const QString device_a = native_device_id(certA);
        NativeShareMapping mapping;
        const bool stores_ready = share_store.load(&store_error) &&
            reader_tasks.load(&store_error) && provider_tasks.load(&store_error);
        check(stores_ready, "§14 共享与任务记录可加载");
        check(share_store.grant(device_a, share_first, &mapping, &store_error) &&
              mapping.mapping_id.size() == 36 && mapping.root_id.size() == 36 &&
              share_store.mapping(device_a, &mapping), "§14 按设备授权的共享目录记录可保存");

        NativeShareSource source;
        Listener provider;
        provider.identity = pathB;
        provider.pin = native_fingerprint(certA);
        provider.shares = &share_store;
        provider.source = &source;
        provider.tasks = &provider_tasks;
        const bool listening = provider.listen(QHostAddress::LocalHost, 0);
        check(listening, "§14 共享服务监听本地回环");
        QSslSocket socket;
        NativeSession reader(socket, pathA, native_fingerprint(certB), true);
        reader.attach_task_store(&reader_tasks);
        reader.set_terminal_receipt(true);
        socket.connectToHostEncrypted("127.0.0.1", provider.serverPort());
        const bool paired = listening && wait_for([&] {
            return provider.session != nullptr &&
                reader.state() == NativeSession::State::AwaitingConfirmation &&
                provider.session->state() == NativeSession::State::AwaitingConfirmation;
        });
        if (paired) {
            reader.confirm_pairing(true);
            provider.session->confirm_pairing(true);
        }
        const bool ready = paired && wait_for([&] {
            return reader.state() == NativeSession::State::Ready &&
                provider.session != nullptr &&
                provider.session->state() == NativeSession::State::Ready;
        });
        check(ready, "§14 共享服务完成双方确认并进入可操作状态");
        if (ready) {
            QStringList provider_events;
            provider.session->set_event_handler([&](const QString& text) {
                provider_events.push_back(text);
            });
            check(reader.request_manifest(), "§14 读取方发起清单请求");
            check(wait_for([&] { return reader.manifest_ready(); }) &&
                  reader.manifest().entries.size() == 43, "§14 清单包含全部共享文件");
            check(provider.session->shared_manifest_batches() == 2,
                  "§14 清单按每批至多 32 项分批");
            bool excluded = false;
            bool digest_ok = true;
            for (const auto& entry : reader.manifest().entries) {
                const QString path = QString::fromStdString(entry.path);
                if (path.startsWith(QStringLiteral(".git")) ||
                    path.startsWith(QStringLiteral("node_modules")) ||
                    path.startsWith(QStringLiteral("_sync-report"))) {
                    excluded = true;
                }
                const auto expected_content = expected.value(path);
                const auto digest = stsync::core::ContentDigest::from_bytes(
                    std::string_view(expected_content.constData(),
                                     static_cast<std::size_t>(expected_content.size())));
                if (entry.digest != digest.hex) digest_ok = false;
            }
            check(!excluded, "§14 清单应用公共默认排除规则");
            check(digest_ok, "§14 清单摘要与实际内容一致");

            bool all_received = true;
            std::uint64_t expected_chunks = 0;
            QString staged_role, staged_big;
            for (std::size_t index = 0; index < reader.manifest().entries.size(); ++index) {
                const auto& entry = reader.manifest().entries[index];
                const QString path = QString::fromStdString(entry.path);
                if (entry.size_bytes > 0)
                    expected_chunks += (entry.size_bytes + 65535) / 65536;
                if (!reader.receive_file(index, stage)) {
                    QTextStream(stdout) << "接收诊断：发起失败 index=" << index
                        << " path=" << path << " size=" << entry.size_bytes
                        << " error=" << reader.transfer_error()
                        << " busy=" << reader.file_busy()
                        << " manifest=" << reader.manifest_ready()
                        << " stream_cap=" << reader.can_read_files() << '\n';
                    all_received = false;
                    break;
                }
                if (!wait_for([&] { return !reader.file_busy(); }, 60000)) {
                    QTextStream(stdout) << "接收诊断：等待超时 index=" << index
                        << " path=" << path << " size=" << entry.size_bytes
                        << " received=" << reader.received_bytes()
                        << " busy=" << reader.file_busy()
                        << " error=" << reader.transfer_error()
                        << " reader_state=" << static_cast<int>(reader.state())
                        << " provider_state=" << static_cast<int>(provider.session->state())
                        << " serving=" << provider.session->serving()
                        << " chunks=" << provider.session->serve_chunks_acked() << '\n';
                    all_received = false;
                    break;
                }
                const QString received = reader.received_path();
                QFile content(received);
                if (received.isEmpty() || !reader.transfer_error().isEmpty() ||
                    !content.open(QIODevice::ReadOnly) ||
                    content.readAll() != expected.value(path)) {
                    QTextStream(stdout) << "接收诊断：index=" << index
                        << " path=" << path << " size=" << entry.size_bytes
                        << " busy=" << reader.file_busy()
                        << " received=" << reader.received_bytes()
                        << " staged=" << received
                        << " error=" << reader.transfer_error()
                        << " reader_state=" << static_cast<int>(reader.state())
                        << " provider_state=" << static_cast<int>(provider.session->state())
                        << " provider_error=" << provider.session->error()
                        << " serving=" << provider.session->serving()
                        << " chunks=" << provider.session->serve_chunks_acked() << '\n';
                    all_received = false;
                    break;
                }
                if (path == QStringLiteral("角色卡/爱丽丝.txt")) staged_role = received;
                if (path == QStringLiteral("大文件.bin")) staged_big = received;
            }
            check(all_received, "§14 逐块确认并暂存全部共享文件");
            check(provider.session->serve_chunks_acked() == static_cast<int>(expected_chunks),
                  "§14 每个文件块都得到读取方确认");
            // The reader sends the verified receipt after it has the last byte, so
            // the provider records the last task slightly later: wait for the
            // terminal state instead of sampling the store mid-write.
            const bool records_settled = wait_for([&] {
                const auto current = provider_tasks.query(device_a, {},
                                                         QStringLiteral("serve"), 100);
                if (current.size() != 43) return false;
                for (const auto& record : current)
                    if (record.state != QStringLiteral("verified")) return false;
                return true;
            }, 15000);
            const auto served = provider_tasks.query(device_a, {}, QStringLiteral("serve"), 100);
            const auto staged = reader_tasks.query(native_device_id(certB), {},
                                                   QStringLiteral("receive"), 100);
            bool records_ok = records_settled && served.size() == 43 && staged.size() == 43;
            for (const auto& record : served) records_ok = records_ok &&
                record.state == QStringLiteral("verified") && record.direction == QStringLiteral("serve");
            for (const auto& record : staged) records_ok = records_ok &&
                record.state == QStringLiteral("verified") && record.direction == QStringLiteral("receive");
            if (!records_ok) {
                QTextStream(stdout) << "任务记录诊断：served=" << served.size()
                    << " staged=" << staged.size() << '\n';
                for (const auto& record : served)
                    QTextStream(stdout) << "  served: " << record.task_id << ' ' << record.state
                        << ' ' << record.path << '\n';
                for (const auto& record : staged)
                    QTextStream(stdout) << "  staged: " << record.task_id << ' ' << record.state
                        << ' ' << record.path << '\n';
            }
            check(records_ok, "§14 双向任务记录原子保存并绑定设备、映射与内容身份");

            std::size_t big_index = 0;
            std::size_t role_index = 0;
            for (std::size_t index = 0; index < reader.manifest().entries.size(); ++index) {
                if (reader.manifest().entries[index].path == "大文件.bin") big_index = index;
                if (reader.manifest().entries[index].path == "角色卡/爱丽丝.txt") role_index = index;
            }
            // Preparation is asynchronous: an immediate cancellation must never
            // send a request. A separate wire cancellation waits for the provider
            // to enter the actual stream, then cancels before completion.
            // Remove the staged copy of the same content identity first, otherwise
            // the reader would reuse it and no byte stream would start.
            check(!staged_big.isEmpty() &&
                  QDir(QFileInfo(staged_big).absolutePath()).removeRecursively(),
                  "§14 清除大文件暂存以验证取消");
            const int events_before_prepare_cancel = provider_events.size();
            check(reader.receive_file(big_index, stage), "§14 准备期取消测试开始");
            check(reader.cancel_transfer() && wait_for([&] { return !reader.file_busy(); }) &&
                  reader.received_path().isEmpty() && !provider.session->serving() &&
                  provider_events.size() == events_before_prepare_cancel,
                  "§14 准备期取消不向共享端发起请求并完成排空");
            const int events_before_cancel = provider_events.size();
            check(reader.receive_file(big_index, stage), "§14 取消测试开始后台准备");
            check(wait_for([&] { return provider.session->serving(); }),
                  "§14 等待实际文件请求到达共享端");
            check(reader.cancel_transfer(), "§14 读取方取消当前文件请求");
            check(wait_for([&] {
                      return provider_events.size() > events_before_cancel &&
                          !provider.session->serving();
                  }, 15000),
                  "§14 读取方取消后共享端停止当前文件流");
            QString cancelled_state;
            for (const auto& record : provider_tasks.query(device_a, {}, QStringLiteral("serve"), 100))
                if (record.path == QStringLiteral("大文件.bin")) cancelled_state = record.state;
            if (cancelled_state != QStringLiteral("failed")) {
                QTextStream(stdout) << "取消记录诊断：state=" << cancelled_state << '\n';
                for (const auto& record : provider_tasks.query(device_a, {}, QStringLiteral("serve"), 100))
                    if (record.path == QStringLiteral("大文件.bin"))
                        QTextStream(stdout) << "  大文件记录：" << record.task_id << ' '
                            << record.state << " transferred=" << record.transferred_bytes << '\n';
            }
            check(cancelled_state == QStringLiteral("failed"), "§14 取消保存终止记录");
            check(wait_for([&] { return !reader.file_busy(); }), "§14 取消后接收线程完成排空");
            check(reader.receive_file(big_index, stage) &&
                  wait_for([&] { return !reader.file_busy(); }) &&
                  !reader.received_path().isEmpty() && reader.transfer_error().isEmpty(),
                  "§14 取消后同一内容身份可重试接收");
            // The provider's verified receipt arrives after the reader finishes.
            check(wait_for([&] {
                      for (const auto& record : provider_tasks.query(device_a, {},
                                                                    QStringLiteral("serve"), 100))
                          if (record.path == QStringLiteral("大文件.bin") &&
                              record.state == QStringLiteral("verified"))
                              return true;
                      return false;
                  }, 15000),
                  "§14 重试终态持久保存");
            int big_records = 0;
            for (const auto& record : provider_tasks.query(device_a, {}, QStringLiteral("serve"), 100))
                if (record.path == QStringLiteral("大文件.bin")) {
                    ++big_records;
                    check(record.state == QStringLiteral("verified"), "§14 重试后任务记录为已验证");
                }
            check(big_records == 1, "§14 相同内容身份重试不重复建立任务");

            // Same length, different bytes: the size check passes and the served
            // content hash must stop the transfer with a retryable error. The
            // staged copy of the same content identity is removed first, otherwise
            // the reader would legitimately reuse it instead of downloading.
            check(!staged_role.isEmpty() &&
                  QDir(QFileInfo(staged_role).absolutePath()).removeRecursively(),
                  "§14 清除已暂存内容以验证源端内容变化");
            const QByteArray tampered(role.size(), 'X');
            check(write_bytes(share_first + QStringLiteral("/角色卡/爱丽丝.txt"), tampered),
                  "§14 内容变化样本准备");
            check(reader.receive_file(role_index, stage), "§14 内容变化发起文件请求");
            const bool mismatch_ended = wait_for([&] { return !reader.file_busy(); });
            if (!mismatch_ended || reader.transfer_error().isEmpty()) {
                QTextStream(stdout) << "内容变化诊断：busy=" << mismatch_ended
                    << " error=" << reader.transfer_error()
                    << " state=" << static_cast<int>(reader.state())
                    << " received=" << reader.received_path() << '\n';
                check(false, "§14 内容变化以可重试错误终止（诊断见上）");
            } else {
                check(true, "§14 内容变化以可重试错误终止");
            }
            check(reader.received_path().isEmpty(), "§14 未校验内容不作为完成记录");
            check(write_bytes(share_first + QStringLiteral("/角色卡/爱丽丝.txt"), role),
                  "§14 样本恢复");
            check(reader.request_manifest() && wait_for([&] { return reader.manifest_ready(); }),
                  "§14 内容恢复后重新读取清单");
            check(reader.receive_file(role_index, stage) &&
                  wait_for([&] { return !reader.file_busy(); }) &&
                  !reader.received_path().isEmpty(),
                  "§14 恢复后重新接收同一文件");

            QString query_error;
            check(reader.query_tasks(QStringLiteral("query-serve"), {}, QStringLiteral("serve"),
                                     &query_error) &&
                  wait_for([&] { return !reader.query_pending(); }) &&
                  reader.query_error().isEmpty(), "§14 读取方查询对端服务任务");
            const auto remote_tasks = reader.query_result();
            bool directions_ok = remote_tasks.size() == 43;
            for (const auto& record : remote_tasks)
                directions_ok = directions_ok &&
                    record.direction == QStringLiteral("serve") &&
                    record.state == QStringLiteral("verified");
            check(directions_ok, "§14 任务查询返回对端记录且不改状态");
            check(provider.session->query_tasks(QStringLiteral("query-receive"), {},
                                                QStringLiteral("receive"), &query_error) &&
                  wait_for([&] { return !provider.session->query_pending(); }) &&
                  provider.session->query_error().isEmpty() &&
                  provider.session->query_result().size() == 43,
                  "§14 共享服务方向查询读取方接收任务");
            check(reader.query_tasks(QStringLiteral("query-missing"),
                                     {QStringLiteral("no-such-task")}, {}, &query_error) &&
                  wait_for([&] { return !reader.query_pending(); }) &&
                  reader.query_error().isEmpty() && reader.query_result().isEmpty(),
                  "§14 未知任务标识返回空列表且不报错");

            check(share_store.revoke(device_a, &store_error), "§14 撤销共享记录");
            check(provider.session->report_capabilities(), "§14 撤销后发布能力报告");
            check(wait_for([&] { return !reader.peer_can("file.read.manifest"); }),
                  "§14 读取方按能力报告撤销读取能力");
            check(!reader.request_manifest(), "§14 撤销后拒绝清单请求");
            NativeShareMapping second;
            check(share_store.grant(device_a, share_second, &second, &store_error) &&
                  second.mapping_id == mapping.mapping_id && second.root_id != mapping.root_id,
                  "§14 更换共享目录保持映射身份并更换根身份");
            check(provider.session->report_capabilities() &&
                  wait_for([&] { return reader.peer_can("file.read.manifest"); }),
                  "§14 重新授权后发布能力报告");
            check(reader.request_manifest() &&
                  wait_for([&] { return reader.manifest_ready(); }) &&
                  reader.manifest().entries.size() == 2,
                  "§14 更换目录后按新范围返回清单");
        }
        socket.abort();
        wait_for([&] { return reader.state() != NativeSession::State::Ready; });
    }

    QTextStream(stdout) << "合计：通过 " << passed << " 项，失败 " << failed << " 项\n";
    return failed == 0 ? 0 : 1;
}
