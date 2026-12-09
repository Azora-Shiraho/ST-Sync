#include "runtime/component_prepare.hpp"
#include "runtime/verification_policy.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace stsync::desktop {
#ifdef Q_OS_WIN
namespace {
QString prepare(const QString& root, const QString& id, const QString& url,
                const QByteArray& digest, const QStringList& entries,
                const std::string& proxyUrl,
                const std::function<bool()>& cancelled) {
    if (cancelled && cancelled()) return QStringLiteral("组件准备已取消，可以重新开始。");
    const QString destination = QDir(root).filePath(id);
    // Existing versions belong to the user; a damaged cache is never replaced.
    if (QFileInfo::exists(destination))
        return QStringLiteral("组件目录已存在但工具不完整，请保留该目录并检查内容后重试：") + destination;
    QTemporaryDir temporary(QDir(root).filePath(QStringLiteral("prepare-XXXXXX")));
    if (!temporary.isValid()) return QStringLiteral("无法创建组件暂存目录，请检查磁盘空间和写入权限。");
    const QString archive = temporary.filePath(QStringLiteral("package.zip"));
    QFile file(archive);
    if (!file.open(QIODevice::WriteOnly)) return QStringLiteral("无法写入组件下载文件。");
    QNetworkAccessManager network;
    if (!proxyUrl.empty()) {
        const QUrl parsed = QUrl::fromUserInput(QString::fromUtf8(proxyUrl.data(), static_cast<qsizetype>(proxyUrl.size())));
        if (parsed.isValid() && !parsed.host().isEmpty() && parsed.port() > 0) {
            const auto proxyType = parsed.scheme().startsWith(QLatin1String("socks"), Qt::CaseInsensitive)
                ? QNetworkProxy::Socks5Proxy
                : QNetworkProxy::HttpProxy;
            QNetworkProxy proxy(proxyType, parsed.host(), static_cast<quint16>(parsed.port()),
                                parsed.userName(), parsed.password());
            network.setProxy(proxy);
        }
    }
    QNetworkRequest request{QUrl(url)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(30000);
    QNetworkReply* reply = network.get(request);
    QEventLoop loop;
    QTimer poll, deadline;
    deadline.setSingleShot(true);
    QString error;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 bytes = 0;
    const auto drain = [&]() {
        const QByteArray chunk = reply->readAll();
        bytes += chunk.size();
        if (bytes > 160 * 1024 * 1024 || file.write(chunk) != chunk.size()) {
            error = QStringLiteral("组件下载超过大小限制或磁盘写入失败。");
            reply->abort();
            return;
        }
        hash.addData(chunk);
    };
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, drain);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&]() {
        if (cancelled && cancelled()) { error = QStringLiteral("组件准备已取消，可以重新开始。"); reply->abort(); }
    });
    QObject::connect(&deadline, &QTimer::timeout, &loop, [&]() {
        error = QStringLiteral("组件下载超时，请检查网络后重试。"); reply->abort();
    });
    poll.start(100);
    deadline.start(300000);
    if (!reply->isFinished()) loop.exec();
    drain();
    file.close();
    if (!error.isEmpty()) return error;
    if (reply->error() != QNetworkReply::NoError ||
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200)
        return QStringLiteral("组件下载失败，请检查网络或系统代理后重试；也可手动安装官方组件。");
    if (hash.result().toHex() != digest)
        return QStringLiteral("组件 SHA-256 校验失败，未解压或执行下载内容；请重试或使用官方完整安装包。");
    if (cancelled && cancelled()) return QStringLiteral("组件准备已取消，可以重新开始。");

    // Execute only the OS copy of PowerShell. Paths are data in environment
    // variables, never interpolated into a command or script.
    wchar_t system[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(system, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return QStringLiteral("无法定位系统解压工具。");
    const QString unpack = temporary.filePath(QStringLiteral("unpacked"));
    const QString script = QString::fromLatin1(R"PS(
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead($env:STSYNC_ARCHIVE)
try {
  $base = [IO.Path]::GetFullPath($env:STSYNC_UNPACK) + [IO.Path]::DirectorySeparatorChar
  $total = 0L
  foreach ($entry in $zip.Entries) {
    $name = $entry.FullName.Replace('/', '\')
    if ([IO.Path]::IsPathRooted($name) -or $name.Contains(':') -or
        ($name.Split('\') -contains '..') -or
        (($entry.ExternalAttributes -shr 16) -band 0xF000) -eq 0xA000) { throw 'Unsafe archive path' }
    $target = [IO.Path]::GetFullPath([IO.Path]::Combine($base, $name))
    if (-not $target.StartsWith($base, [StringComparison]::OrdinalIgnoreCase)) { throw 'Archive escapes staging' }
    $total += $entry.Length
    if ($total -gt 1073741824 -or $zip.Entries.Count -gt 50000) { throw 'Archive limit exceeded' }
  }
} finally { $zip.Dispose() }
[IO.Compression.ZipFile]::ExtractToDirectory($env:STSYNC_ARCHIVE, $env:STSYNC_UNPACK)
)PS");
    const QByteArray encoded(reinterpret_cast<const char*>(script.utf16()), static_cast<int>(script.size() * 2));
    Command command;
    command.executable = std::filesystem::path(system) / "WindowsPowerShell/v1.0/powershell.exe";
    command.arguments = {"-NoLogo", "-NoProfile", "-NonInteractive", "-EncodedCommand", encoded.toBase64().toStdString()};
    command.environment = {{"STSYNC_ARCHIVE", archive.toUtf8().toStdString()},
                           {"STSYNC_UNPACK", unpack.toUtf8().toStdString()}};
    command.timeout_ms = 120000;
    command.cancelled = cancelled;
    const auto result = run_command_capture(command);
    if (!result.ok()) return QStringLiteral("组件解压失败或已取消，未修改现有环境；请重试或手动安装官方组件。");
    for (const QString& entry : entries) {
        if (!QFileInfo(QDir(unpack).filePath(entry)).isFile())
            return QStringLiteral("组件内容不完整，未启用；请重新下载。");
    }
    Command probe;
    probe.executable = path_from_utf8(QDir(unpack).filePath(entries.front()).toUtf8().toStdString());
    probe.arguments = {"--version"};
    probe.timeout_ms = 10000;
    probe.cancelled = cancelled;
    if (!run_command_capture(probe).ok())
        return QStringLiteral("组件无法在当前 Windows 上运行，未启用；请使用匹配系统的官方组件。");
    if (entries.size() > 1) {
        probe.arguments = {QDir(unpack).filePath(entries.back()).toUtf8().toStdString(), "--version"};
        if (!run_command_capture(probe).ok())
            return QStringLiteral("npm 运行检查失败，未启用；请重试或手动安装官方组件。");
    }
    if (cancelled && cancelled()) return QStringLiteral("组件准备已取消，可以重新开始。");
    if (!QDir().rename(unpack, destination)) return QStringLiteral("无法启用组件，现有目录已保留；请检查权限后重试。");
    return {};
}
}
#endif

QString prepare_missing_components(const InstallRequest& request, InstallTools* tools,
                                   const std::function<bool()>& cancelled,
                                   const std::function<void(const QString&)>& progress) {
#ifdef Q_OS_WIN
    if (!request.prepare_missing_tools) return {};
    if (cancelled && cancelled()) return QStringLiteral("组件准备已取消，可以重新开始。");
    const bool needs_git = request.source != InstallSource::kExistingDirectory || request.install_launcher;
    if ((!needs_git || tools->git.ok()) && tools->node.ok() && tools->npm.ok()) return {};
#if !defined(_M_X64) && !defined(__x86_64__)
    return QStringLiteral("按需组件仅支持 Windows x64，请手动安装匹配架构的 Git 和 Node.js。");
#endif
    if (!verification::network_allowed()) return QStringLiteral("离线自检禁止下载组件。");
    const QString root = QString::fromStdWString(managed_tool_root().wstring());
    if (!QDir::isAbsolutePath(root)) return QStringLiteral("本机用户组件目录不是绝对路径，未写入。");
    for (QString ancestor = root; !ancestor.isEmpty();) {
        const QFileInfo info(ancestor);
        if (info.isSymLink() || info.isJunction())
            return QStringLiteral("组件目录含有链接，未写入；请检查本机用户组件目录。");
        const QString parent = info.absolutePath();
        if (parent == ancestor) break;
        ancestor = parent;
    }
    if (root.isEmpty() || !QDir().mkpath(root)) return QStringLiteral("无法创建本机组件目录，请检查用户目录权限。");
    QLockFile lock(QDir(root).filePath(QStringLiteral("prepare.lock")));
    if (!lock.tryLock(0)) return QStringLiteral("另一项组件准备正在运行，请稍后重试。");
    *tools = locate_install_tools(request);
    if (!tools->git.ok() && (request.source != InstallSource::kExistingDirectory || request.install_launcher)) {
        if (progress) progress(QStringLiteral("正在从 Git for Windows 官方源下载并校验 Git 2.56.0.4…"));
        const QString error = prepare(root, QStringLiteral("git-2.56.0.4"),
            QStringLiteral("https://github.com/git-for-windows/git/releases/download/v2.56.0.windows.4/MinGit-2.56.0.4-64-bit.zip"),
            "e3bf78351fe777fba47ddee5950082f8a98bb0f02604fdc7ba3ee2cb68ffa877", {QStringLiteral("cmd/git.exe")}, request.proxy, cancelled);
        if (!error.isEmpty()) return error;
    }
    if (!tools->node.ok() || !tools->npm.ok()) {
        if (progress) progress(QStringLiteral("正在从 Node.js 官方源下载并校验 Node.js 24.22.1 与 npm…"));
        const QString error = prepare(root, QStringLiteral("node-24.22.1"),
            QStringLiteral("https://nodejs.org/dist/v24.22.1/node-v24.22.1-win-x64.zip"),
            "d2046d28c2c3dcd211ac5145c0bf30e2047ef9dfb306693c8c6e2eccd8b95fa5",
            {QStringLiteral("node-v24.22.1-win-x64/node.exe"), QStringLiteral("node-v24.22.1-win-x64/npm.cmd"), QStringLiteral("node-v24.22.1-win-x64/node_modules/npm/bin/npm-cli.js")}, request.proxy, cancelled);
        if (!error.isEmpty()) return error;
    }
    *tools = locate_install_tools(request);
    if (!tools->node.ok() || !tools->npm.ok()) return QStringLiteral("组件已保留，但定位失败；请手动检查环境后重试。");
    return {};
#else
    (void)request; (void)tools; (void)cancelled; (void)progress;
    return QStringLiteral("当前平台不支持按需准备 Windows 组件。");
#endif
}
}
