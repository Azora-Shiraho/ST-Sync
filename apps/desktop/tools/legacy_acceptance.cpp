#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSslSocket>
#include <QTextStream>

#include "runtime/legacy_http_client.hpp"
#include "stsync/core/sha256.hpp"

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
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
    check(report.manifest.entries.size() == 1, QStringLiteral("专用目录的中文与表情文件清单完整"));
    check(report.capabilities.manifest_read && report.capabilities.file_read &&
        !report.capabilities.file_write && !report.capabilities.saved_state_ack &&
        !report.capabilities.maintenance_pause && !report.capabilities.program_alignment,
        QStringLiteral("兼容能力报告保留保存确认、暂停与版本对齐门槛"));
    const auto* entry = report.manifest.find(relative.toStdString());
    check(entry != nullptr && entry->digest == stsync::core::sha256_hex(content.toStdString()),
          QStringLiteral("清单摘要与公共 SHA-256 一致"));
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
        client.forget_credentials();
        check(!client.fetch_verified(*entry, output, &error), QStringLiteral("清除认证后停止读取"));
    }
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
