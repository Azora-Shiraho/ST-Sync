#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSslSocket>
#include <QTextStream>
#include <QThread>

#include "runtime/legacy_http_client.hpp"
#include "runtime/legacy_receive_task.hpp"
#include "stsync/core/sha256.hpp"

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 3 && args[1] == "--crash-worker") {
        // Credentials travel through an anonymous pipe, never argv or evidence.
        QFile input;
        if (!input.open(stdin, QIODevice::ReadOnly)) return 2;
        const auto request = QJsonDocument::fromJson(input.readLine()).object();
        using namespace stsync::desktop;
        const QUrl endpoint(request.value("endpoint").toString());
        LegacyHttpClient client(endpoint);
        const auto report = client.inspect(request.value("username").toString(),
            request.value("password").toString().toUtf8(), "m1");
        const auto* entry = report.manifest.find("large.bin");
        if (!report.ok || !entry) return 3;
        QString id, output, error;
        const bool result = receive_legacy_task(client, endpoint, report, *entry, args[2], {},
            &id, &output, &error, {}, [&](std::uint64_t, std::uint64_t) {
                QTextStream stream(stdout);
                stream << id << '\n';
                stream.flush();
                // Parent terminates this process while QSaveFile is uncommitted.
                QThread::sleep(30);
            });
        return result ? 0 : 4;
    }
    if (args.size() != 4) return 2;  // legacy root, fixture script, dedicated work
    const QString root = QDir(args[3]).absolutePath();
    if (!QDir().mkpath(root + QStringLiteral("/source"))) return 2;
    const auto write = [](const QString& path, const QByteArray& bytes) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    };
    const QString relative = QString::fromUtf8("说明😀.txt");
    const QByteArray content("legacy-file\n");
    if (!write(root + QStringLiteral("/source/") + relative, content)) return 2;
    const QString largePath = root + QStringLiteral("/source/large.bin");
    const QByteArray block(1024 * 1024, 'L');
    const auto makeLarge = [&] {
        QFile file(largePath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        for (int i = 0; i < 40; ++i)
            if (file.write(block) != block.size()) return false;
        return true;
    };
    if (!makeLarge()) return 2;
    QProcess service;
    service.setProgram(QStringLiteral("C:/Program Files/nodejs/node.exe"));
    service.setArguments({args[2], args[1], root + QStringLiteral("/source")});
    service.start();
    if (!service.waitForStarted(10000) || !service.waitForReadyRead(15000)) return 3;
    const auto credentials = QJsonDocument::fromJson(service.readLine()).object();
    if (!credentials.value("port").isDouble()) { service.kill(); return 3; }
    int passed = 0;
    int failed = 0;
    const auto check = [&](bool result, const QString& name) {
        QTextStream(stdout) << (result ? "[通过] " : "[失败] ") << name << '\n';
        result ? ++passed : ++failed;
    };
    using namespace stsync::desktop;
    const QUrl endpoint(QStringLiteral("http://127.0.0.1:%1/").arg(credentials.value("port").toInt()));
    LegacyHttpClient client(endpoint);
    const auto rejected = client.inspect(credentials.value("username").toString(), "wrong", "m1");
    check(!rejected.ok && rejected.error.contains(QStringLiteral("认证")), QStringLiteral("真实服务拒绝错误认证"));
    const auto report = client.inspect(credentials.value("username").toString(),
                                       credentials.value("password").toString().toUtf8(), "m1");
    check(report.ok, QStringLiteral("真实既有服务完成身份、认证、状态与清单读取"));
    check(report.manifest.entries.size() == 2, QStringLiteral("专用目录的中文、表情与大文件清单完整"));
    check(report.capabilities.manifest_read && report.capabilities.file_read &&
        !report.capabilities.file_write && !report.capabilities.saved_state_ack &&
        !report.capabilities.maintenance_pause && !report.capabilities.program_alignment,
        QStringLiteral("兼容能力报告保留保存确认、暂停与版本对齐门槛"));
    const auto* entry = report.manifest.find(relative.toStdString());
    const auto* large = report.manifest.find("large.bin");
    check(entry != nullptr && entry->digest == stsync::core::sha256_hex(content.toStdString()),
          QStringLiteral("清单摘要与公共 SHA-256 一致"));
    if (entry) {
        if (large) {
            const QString batchSpace = root + "/durable-batch";
            QString error;
            bool stop = false;
            const std::vector<ManifestEntry> selected{*entry, *large};
            check(!receive_legacy_batch(client, endpoint, report, selected, batchSpace, &error,
                [&] { return stop; }, [&](std::size_t index, std::size_t, std::uint64_t, std::uint64_t) {
                    if (index == 1) stop = true;
                }), QStringLiteral("真实多文件接收可在首文件完成后取消"));
            const auto pending = legacy_receive_tasks(batchSpace);
            int completed = 0;
            for (const auto& task : pending) if (task.received) ++completed;
            check(pending.size() == 2 && completed == 1,
                QStringLiteral("传输前已持久保存全部选项且取消保留未开始文件"));
            int smallUpdates = 0;
            check(receive_legacy_batch(client, endpoint, report, selected, batchSpace, &error, {},
                [&](std::size_t index, std::size_t, std::uint64_t, std::uint64_t total) {
                    if (index == 0 && total > 0) ++smallUpdates;
                }) && smallUpdates == 0, QStringLiteral("重新提交多选项复用已完成文件并接收剩余内容"));
            const auto finished = legacy_receive_tasks(batchSpace);
            check(finished.size() == 2 && finished[0].received && finished[1].received,
                QStringLiteral("批量恢复使用原任务身份且两项回执完成"));
            check(!receive_legacy_batch(client, endpoint, report, {*entry, *entry}, batchSpace, &error) &&
                legacy_receive_tasks(batchSpace).size() == 2,
                QStringLiteral("重复批量路径在创建或接收前被拒绝"));
        }
        const QString space = root + QStringLiteral("/multi-crash-tasks");
        QString firstId, firstOutput, error;
        check(receive_legacy_task(client, endpoint, report, *entry, space, {},
            &firstId, &firstOutput, &error), QStringLiteral("多文件批次首文件独立校验并保存回执"));
        QProcess worker;
        worker.setProgram(QCoreApplication::applicationFilePath());
        worker.setArguments({"--crash-worker", space});
        worker.start();
        if (!worker.waitForStarted(10000)) return 3;
        QJsonObject request = credentials;
        request.insert("endpoint", endpoint.toString());
        worker.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
        worker.closeWriteChannel();
        const bool progressed = worker.waitForReadyRead(15000);
        const QString crashedId = QString::fromUtf8(worker.readLine()).trimmed();
        worker.kill();
        const bool exited = worker.waitForFinished(10000);
        check(progressed && exited && worker.exitStatus() == QProcess::CrashExit &&
            !crashedId.isEmpty(), QStringLiteral("独立接收进程在第二文件传输中被强制终止"));
        LegacyReceiveTask crashed;
        check(load_legacy_receive_task(space, crashedId, &crashed, &error) &&
            !crashed.received && !QFile::exists(space + "/.stsync/legacy-receive/" + crashedId + "/content"),
            QStringLiteral("异常退出保留任务记录且残缺内容未提交"));
        LegacyHttpClient restart(endpoint);
        const auto fresh = restart.inspect(credentials.value("username").toString(),
            credentials.value("password").toString().toUtf8(), "m1");
        int firstTransfers = 0;
        check(receive_legacy_task(restart, endpoint, fresh, *entry, space, firstId,
            nullptr, nullptr, &error, {}, [&](std::uint64_t, std::uint64_t) { ++firstTransfers; }) &&
            firstTransfers == 0, QStringLiteral("进程重开复用批次中已完成的首文件"));
        QString secondOutput;
        check(large && receive_legacy_task(restart, endpoint, fresh, *large, space, crashedId,
            nullptr, &secondOutput, &error), QStringLiteral("进程重开重新认证后恢复第二文件"));
        const auto tasks = legacy_receive_tasks(space);
        check(tasks.size() == 2 && tasks[0].received && tasks[1].received,
            QStringLiteral("多文件恢复后两个持久回执均为完成"));
        QFile first(firstOutput), second(secondOutput);
        check(first.open(QIODevice::ReadOnly) && first.readAll() == content &&
            second.open(QIODevice::ReadOnly) && large &&
            stsync::core::sha256_hex(second.readAll().toStdString()) == large->digest,
            QStringLiteral("多文件批次逐项独立复核最终内容"));
    }
    if (entry) {
        const QString output = root + QStringLiteral("/received.txt");
        QString error;
        check(client.fetch_verified(*entry, output, &error), QStringLiteral("真实单文件接收、校验与原子暂存"));
        auto changed = *entry;
        changed.digest = stsync::core::sha256_hex("different");
        check(!client.fetch_verified(changed, output, &error), QStringLiteral("摘要不符时拒绝覆盖暂存结果"));
        QFile saved(output);
        check(saved.open(QIODevice::ReadOnly) && saved.readAll() == content,
              QStringLiteral("校验失败后已保存内容保持完整"));
        check(!client.fetch_verified(*entry, output, &error, [] { return true; }),
              QStringLiteral("取消请求阻止接收"));
    }
    check(large != nullptr, QStringLiteral("大文件清单可读"));
    if (large) {
        const QString output = root + QStringLiteral("/large-received.bin");
        QString error;
        std::uint64_t last = 0;
        bool bounded = true;
        int updates = 0;
        check(client.fetch_verified(*large, output, &error, {},
            [&](std::uint64_t done, std::uint64_t total) {
                bounded = bounded && done > last && done - last <= 256 * 1024 &&
                    total == large->size_bytes;
                last = done;
                ++updates;
            }), QStringLiteral("40 MiB 文件流式接收超过控制响应上限"));
        check(bounded && updates > 1 && last == large->size_bytes,
              QStringLiteral("进度按有界分块递增且总长度正确"));
        const auto savedIsLarge = [&] {
            QFile saved(output);
            if (!saved.open(QIODevice::ReadOnly)) return false;
            stsync::core::Sha256 hash;
            while (!saved.atEnd()) {
                const auto chunk = saved.read(256 * 1024);
                hash.update(chunk.constData(), static_cast<std::size_t>(chunk.size()));
            }
            return static_cast<std::uint64_t>(saved.size()) == large->size_bytes &&
                stsync::core::to_lower_hex(hash.finish()) == large->digest;
        };
        check(savedIsLarge(), QStringLiteral("大文件暂存结果经独立分块摘要复核"));
        bool stop = false;
        check(!client.fetch_verified(*large, output, &error, [&] { return stop; },
            [&](std::uint64_t, std::uint64_t) { stop = true; }) &&
            error.contains(QStringLiteral("取消")) && savedIsLarge(),
            QStringLiteral("传输中取消保留原有完整暂存文件"));
        {
            QFile source(largePath);
            if (!source.open(QIODevice::ReadWrite) || !source.resize(1024 * 1024)) return 2;
        }
        check(!client.fetch_verified(*large, output, &error) && savedIsLarge(),
              QStringLiteral("预览后源文件截短拒绝提交并保留原件"));
        {
            QFile source(largePath);
            if (!source.open(QIODevice::ReadWrite) || !source.resize(41 * 1024 * 1024)) return 2;
        }
        check(!client.fetch_verified(*large, output, &error) && savedIsLarge(),
              QStringLiteral("响应超过清单长度时中止并保留原件"));
        if (!makeLarge()) return 2;
        check(client.fetch_verified(*large, output, &error) && savedIsLarge(),
              QStringLiteral("失败后重新读取完整文件并通过校验"));
        auto invalid = *large;
        invalid.path = "folder/../large.bin";
        check(!client.fetch_verified(invalid, output, &error), QStringLiteral("非规范下载路径被拒绝"));
        LegacyLimits smallLimit;
        smallLimit.file_bytes = 1024;
        LegacyHttpClient limited(endpoint, smallLimit);
        const auto limitedReport = limited.inspect(credentials.value("username").toString(),
            credentials.value("password").toString().toUtf8(), "m1");
        check(limitedReport.ok && !limited.fetch_verified(*large, output, &error) && savedIsLarge(),
              QStringLiteral("文件独立容量上限在接收前生效"));
        const QString space = root + QStringLiteral("/disconnect-task");
        QString interruptedId, interruptedOutput;
        if (!write(root + "/source/.stsync/fixture-disconnect", "drop")) return 2;
        check(!receive_legacy_task(client, endpoint, report, *large, space, {},
            &interruptedId, &interruptedOutput, &error) && !interruptedId.isEmpty(),
            QStringLiteral("真实 HTTP 响应中途断线时接收失败"));
        LegacyReceiveTask interrupted;
        check(load_legacy_receive_task(space, interruptedId, &interrupted, &error) &&
            !interrupted.received && !QFile::exists(interruptedOutput),
            QStringLiteral("断线保留待恢复记录且不提交残缺文件"));
        LegacyHttpClient reconnect(endpoint);
        const auto reconnected = reconnect.inspect(credentials.value("username").toString(),
            credentials.value("password").toString().toUtf8(), "m1");
        check(receive_legacy_task(reconnect, endpoint, reconnected, *large, space, interruptedId,
            nullptr, &interruptedOutput, &error) &&
            load_legacy_receive_task(space, interruptedId, &interrupted, &error) && interrupted.received,
            QStringLiteral("断线后新会话重新认证并恢复同一任务"));
    }
    if (entry) {
        const QString space = root + QStringLiteral("/tasks");
        QString id, output, error;
        bool stop = false;
        check(!receive_legacy_task(client, endpoint, report, *entry, space, {}, &id, &output, &error,
            [&] { return stop; }, [&](std::uint64_t, std::uint64_t) { stop = true; }) && !id.isEmpty(),
            QStringLiteral("中断接收前持久保存任务身份"));
        LegacyReceiveTask pending;
        check(load_legacy_receive_task(space, id, &pending, &error) && !pending.received &&
            pending.entry.path == entry->path && pending.entry.digest == entry->digest,
            QStringLiteral("待恢复记录保留来源与内容身份"));
        LegacyHttpClient restarted(endpoint);
        const auto fresh = restarted.inspect(credentials.value("username").toString(),
            credentials.value("password").toString().toUtf8(), "m1");
        check(receive_legacy_task(restarted, endpoint, fresh, *entry, space, id, nullptr, &output, &error),
              QStringLiteral("新客户端重新认证后恢复中断任务"));
        LegacyReceiveTask completed;
        check(load_legacy_receive_task(space, id, &completed, &error) && completed.received,
              QStringLiteral("校验成功后原子保存接收回执"));
        int transferUpdates = 0;
        check(receive_legacy_task(restarted, endpoint, fresh, *entry, space, id, nullptr, &output, &error,
            {}, [&](std::uint64_t, std::uint64_t) { ++transferUpdates; }) && transferUpdates == 0,
            QStringLiteral("重复恢复核验已有内容并复用完成结果"));
        auto changed = fresh;
        changed.manifest.entries.front().digest = stsync::core::sha256_hex("changed");
        auto changedEntry = *entry;
        changedEntry.digest = stsync::core::sha256_hex("changed");
        // Locate the same source path regardless of manifest ordering.
        for (auto& item : changed.manifest.entries)
            if (item.path == changedEntry.path) item.digest = changedEntry.digest;
        check(!receive_legacy_task(restarted, endpoint, changed, changedEntry, space, id,
            nullptr, nullptr, &error), QStringLiteral("恢复拒绝已变化的来源内容身份"));
        check(!receive_legacy_task(restarted, QUrl("http://127.0.0.1:1/"), fresh, *entry,
            space, id, nullptr, nullptr, &error), QStringLiteral("恢复拒绝不同节点地址"));
        QFile journal(space + "/.stsync/legacy-receive/" + id + "/task.json");
        check(journal.open(QIODevice::ReadOnly) &&
            !journal.readAll().contains(credentials.value("password").toString().toUtf8()),
            QStringLiteral("接收任务记录不保存认证密码"));
        journal.close();
        check(write(output, "damaged") && receive_legacy_task(restarted, endpoint, fresh, *entry,
            space, id, nullptr, &output, &error), QStringLiteral("已接收内容损坏后重新获取并校验"));
        restarted.forget_credentials();
        check(!receive_legacy_task(restarted, endpoint, fresh, *entry, space, id,
            nullptr, nullptr, &error), QStringLiteral("恢复已有结果仍要求有效认证"));
        check(!load_legacy_receive_task(space, "../escape", &pending, &error),
              QStringLiteral("任务身份越界被拒绝"));
    }
    client.forget_credentials();
    QString forgottenError;
    check(entry && !client.fetch_verified(*entry, root + "/received.txt", &forgottenError),
          QStringLiteral("清除认证后停止读取"));
    const auto digest = QByteArray::fromStdString(stsync::core::sha256_hex("x"));
    const auto line = QByteArray("{\"p\":\"a.txt\",\"s\":1,\"m\":1,\"h\":\"") + digest + "\"}\n";
    check(parse_legacy_manifest(line, "m1").ok(), QStringLiteral("固定清单数值与摘要解析"));
    check(!parse_legacy_manifest(line + line, "m1").ok(), QStringLiteral("重复路径清单被拒绝"));
    auto traversal = line;
    traversal.replace("a.txt", "../a.txt");
    check(!parse_legacy_manifest(traversal, "m1").ok(), QStringLiteral("越界路径清单被拒绝"));
    LegacyLimits limit;
    limit.manifest_entries = 0;
    check(!parse_legacy_manifest(line, "m1", limit).ok(), QStringLiteral("清单条目上限生效"));
    check(!parse_legacy_manifest(line.left(line.size() - 5), "m1").ok(), QStringLiteral("截断清单被拒绝"));
    QTextStream(stdout) << "TLS后端=" << QSslSocket::activeBackend()
        << " 可用=" << QSslSocket::supportsSsl() << "\n";
    QTextStream(stdout) << "合计：通过 " << passed << " 项，失败 " << failed << " 项\n";
    service.kill();
    service.waitForFinished(10000);
    return failed == 0 ? 0 : 1;
}
