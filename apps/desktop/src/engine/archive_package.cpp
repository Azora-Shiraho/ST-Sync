#include "engine/archive_package.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QUuid>

#include "stsync/core/utf8.hpp"

namespace stsync::desktop {
namespace {

QString text_from_utf8_local(const std::string& value) {
    return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
}

QString read_tavern_version(const QString& tavernDir) {
    QFile pkg(QDir(tavernDir).filePath(QStringLiteral("package.json")));
    if (!pkg.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(pkg.readAll());
    return doc.object().value(QStringLiteral("version")).toString().trimmed();
}

bool run_powershell(const QString& script, const QProcessEnvironment& env, QByteArray* stdOut,
                    QString* error) {
    QProcess proc;
    proc.setProcessEnvironment(env);
    proc.start(QStringLiteral("powershell.exe"),
               {QStringLiteral("-NoProfile"), QStringLiteral("-NonInteractive"),
                QStringLiteral("-ExecutionPolicy"), QStringLiteral("Bypass"),
                QStringLiteral("-Command"), script});
    if (!proc.waitForStarted(10000)) {
        if (error != nullptr) *error = QStringLiteral("无法启动 PowerShell 压缩组件。");
        return false;
    }
    if (!proc.waitForFinished(30 * 60 * 1000)) {
        proc.kill();
        if (error != nullptr) *error = QStringLiteral("归档操作超时。");
        return false;
    }
    if (stdOut != nullptr) *stdOut = proc.readAllStandardOutput();
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        const QString stderrText = QString::fromLocal8Bit(proc.readAllStandardError()).trimmed();
        if (error != nullptr) {
            *error = stderrText.isEmpty() ? QStringLiteral("归档处理失败。") : stderrText;
        }
        return false;
    }
    return true;
}

}  // namespace

QString suggested_archive_filename(const QString& kind, const QString& layout,
                                   const QString& tavernVersion) {
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const QString suffix = QUuid::createUuid().toString(QUuid::Id128).left(4);
    const QString layoutTag = layout == QLatin1String("full") ? QStringLiteral("full") : QStringLiteral("data");
    QString verTag = tavernVersion.trimmed();
    verTag.remove(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")));
    if (!verTag.isEmpty()) verTag.prepend(QLatin1Char('-'));
    return QStringLiteral("stsync-%1-%2%3-%4-%5.stsync.zip").arg(kind, layoutTag, verTag, stamp, suffix);
}

bool export_stsync_archive(const Profile& profile, const ArchiveExportOptions& options,
                           QString* error) {
    const TavernInstance* active = profile.active_instance();
    if (active == nullptr || profile.data_space_root.empty()) {
        if (error != nullptr) *error = QStringLiteral("当前未配置有效的酒馆实例。");
        return false;
    }
    const QString rootDir = QDir::cleanPath(text_from_utf8_local(profile.data_space_root));
    const QString tavernRel = text_from_utf8_local(active->relative_path).replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QString tavernDir = QDir::cleanPath(QDir(rootDir).filePath(tavernRel));
    if (!QFileInfo::exists(QDir(tavernDir).filePath(QStringLiteral("server.js")))) {
        if (error != nullptr) *error = QStringLiteral("未找到酒馆运行目录（缺少 server.js）。");
        return false;
    }

    const QString dataRel = active->data_relative_path.empty()
                                ? (tavernRel + QStringLiteral("/data"))
                                : text_from_utf8_local(active->data_relative_path).replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QString dataDir = QDir::cleanPath(QDir(rootDir).filePath(dataRel));
    const QString defaultDataDir = QDir::cleanPath(QDir(tavernDir).filePath(QStringLiteral("data")));
    const bool hasIndependentDataDir =
        QDir::toNativeSeparators(dataDir).compare(QDir::toNativeSeparators(defaultDataDir),
                                                  Qt::CaseInsensitive) != 0 &&
        QFileInfo(dataDir).isDir();
    const QString version = read_tavern_version(tavernDir);
    const bool isFull = options.layout == QLatin1String("full");
    const bool isLauncher = !active->launcher_relative_path.empty() ||
                            tavernRel.contains(QStringLiteral("Launcher"), Qt::CaseInsensitive);

    if (QFileInfo::exists(options.outputPath)) {
        if (error != nullptr) {
            *error = QStringLiteral("目标备份文件已存在，为避免覆盖已有恢复点已取消写入。");
        }
        return false;
    }

    QJsonArray sources;
    QString tavernSubpath;

    if (!isFull) {
        if (!QFileInfo(dataDir).isDir()) {
            if (error != nullptr) *error = QStringLiteral("未找到用户资料目录（data/）。");
            return false;
        }
        sources.append(QJsonObject{
            {QStringLiteral("src"), dataDir},
            {QStringLiteral("prefix"), QStringLiteral("content")},
        });
    } else {
        QStringList extraRels;
        if (profile.scope.kind == core::ScopeKind::kWholeMaterialSpace) {
            const QString topAncestor = tavernRel.section(QLatin1Char('/'), 0, 0);
            const QDir root(rootDir);
            for (const QFileInfo& info : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                const QString name = info.fileName();
                if (name == topAncestor || name == QLatin1String(".git") || name == QLatin1String(".stsync") ||
                    name == QLatin1String("_sync-report") || name == QLatin1String("node_modules")) {
                    continue;
                }
                extraRels.append(name);
            }
        } else if (profile.scope.kind == core::ScopeKind::kTavernWithExtras) {
            for (const std::string& extra : profile.scope.extras) {
                const QString rel = text_from_utf8_local(extra).trimmed().replace(QLatin1Char('\\'), QLatin1Char('/'));
                if (!rel.isEmpty() && QFileInfo::exists(QDir(rootDir).filePath(rel))) {
                    extraRels.append(rel);
                }
            }
        }

        const bool keepNested = isLauncher || !extraRels.isEmpty();
        const QJsonArray staleDataExclude =
            hasIndependentDataDir ? QJsonArray{defaultDataDir} : QJsonArray{};
        if (keepNested) {
            tavernSubpath = tavernRel;
            const QString launcherParent = tavernRel.contains(QLatin1Char('/'))
                                               ? tavernRel.section(QLatin1Char('/'), 0, -2)
                                               : QString();
            if (isLauncher && !launcherParent.isEmpty()) {
                QJsonObject entry{
                    {QStringLiteral("src"), QDir(rootDir).filePath(launcherParent)},
                    {QStringLiteral("prefix"), QStringLiteral("content/") + launcherParent},
                };
                if (!staleDataExclude.isEmpty()) {
                    entry.insert(QStringLiteral("excludePaths"), staleDataExclude);
                }
                sources.append(entry);
            } else {
                QJsonObject entry{
                    {QStringLiteral("src"), tavernDir},
                    {QStringLiteral("prefix"), QStringLiteral("content/") + tavernSubpath},
                };
                if (!staleDataExclude.isEmpty()) {
                    entry.insert(QStringLiteral("excludePaths"), staleDataExclude);
                }
                sources.append(entry);
            }
            if (hasIndependentDataDir) {
                sources.append(QJsonObject{
                    {QStringLiteral("src"), dataDir},
                    {QStringLiteral("prefix"), QStringLiteral("content/") + tavernSubpath + QStringLiteral("/data")},
                });
            }
            for (const QString& rel : extraRels) {
                const QString extraFull = QDir::cleanPath(QDir(rootDir).filePath(rel));
                if (hasIndependentDataDir &&
                    QDir::toNativeSeparators(extraFull).compare(QDir::toNativeSeparators(dataDir),
                                                                Qt::CaseInsensitive) == 0) {
                    continue;
                }
                sources.append(QJsonObject{
                    {QStringLiteral("src"), extraFull},
                    {QStringLiteral("prefix"), QStringLiteral("content/") + rel},
                });
            }
        } else {
            QJsonObject entry{
                {QStringLiteral("src"), tavernDir},
                {QStringLiteral("prefix"), QStringLiteral("content")},
            };
            if (!staleDataExclude.isEmpty()) {
                entry.insert(QStringLiteral("excludePaths"), staleDataExclude);
            }
            sources.append(entry);
            if (hasIndependentDataDir) {
                sources.append(QJsonObject{
                    {QStringLiteral("src"), dataDir},
                    {QStringLiteral("prefix"), QStringLiteral("content/data")},
                });
            }
        }
    }

    QJsonObject extraMeta;
    extraMeta.insert(QStringLiteral("managedBy"), isLauncher ? QStringLiteral("launcher") : QStringLiteral("direct"));

    QJsonObject manifest;
    manifest.insert(QStringLiteral("format"), QStringLiteral("stsync-package"));
    manifest.insert(QStringLiteral("version"), 1);
    manifest.insert(QStringLiteral("kind"), options.kind.isEmpty() ? QStringLiteral("backup") : options.kind);
    manifest.insert(QStringLiteral("layout"), isFull ? QStringLiteral("full") : QStringLiteral("data-only"));
    manifest.insert(QStringLiteral("createdAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    manifest.insert(QStringLiteral("sourceDevice"), QSysInfo::machineHostName());
    manifest.insert(QStringLiteral("platform"), QStringLiteral("windows"));
    if (!version.isEmpty()) manifest.insert(QStringLiteral("tavernVersion"), version);
    if (!tavernSubpath.isEmpty()) manifest.insert(QStringLiteral("tavernSubpath"), tavernSubpath);
    manifest.insert(QStringLiteral("extra"), extraMeta);

    QTemporaryDir tempDir;
    if (!tempDir.isValid()) {
        if (error != nullptr) *error = QStringLiteral("无法创建临时工作目录。");
        return false;
    }
    const QString manifestFile = tempDir.filePath(QStringLiteral("stsync.json"));
    const QString planFile = tempDir.filePath(QStringLiteral("plan.json"));
    {
        QFile f(manifestFile);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (error != nullptr) *error = QStringLiteral("无法写入清单文件。");
            return false;
        }
        f.write(QJsonDocument(manifest).toJson(QJsonDocument::Indented));
    }
    {
        QFile f(planFile);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (error != nullptr) *error = QStringLiteral("无法写入打包计划。");
            return false;
        }
        f.write(QJsonDocument(sources).toJson(QJsonDocument::Compact));
    }

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("STSYNC_OUT"), QDir::toNativeSeparators(options.outputPath));
    env.insert(QStringLiteral("STSYNC_MANIFEST"), QDir::toNativeSeparators(manifestFile));
    env.insert(QStringLiteral("STSYNC_PLAN"), QDir::toNativeSeparators(planFile));

    const QString script = QStringLiteral(R"(
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$outPath = $env:STSYNC_OUT
$tmpOut = "$outPath.part"
$outFull = [IO.Path]::GetFullPath($outPath)
$tmpFull = [IO.Path]::GetFullPath($tmpOut)
if (Test-Path -LiteralPath $tmpOut) { Remove-Item -LiteralPath $tmpOut -Force }
$skipDirs = @('.git', 'node_modules', '.stsync', '_sync-report', 'logs', '.cache', 'npm-cache', '.github', '.vscode')
$storeExts = @('.png','.jpg','.jpeg','.webp','.gif','.bmp','.ico','.mp3','.mp4','.ogg','.m4a','.webm','.wav','.flac','.zip','.gz','.tgz','.7z','.rar','.woff2')
$plan = Get-Content -LiteralPath $env:STSYNC_PLAN -Raw -Encoding UTF8 | ConvertFrom-Json
$zip = [IO.Compression.ZipFile]::Open($tmpOut, [IO.Compression.ZipArchiveMode]::Create)
try {
    [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $env:STSYNC_MANIFEST, 'stsync.json', [IO.Compression.CompressionLevel]::Optimal) | Out-Null
    foreach ($item in $plan) {
        $srcRoot = [IO.Path]::GetFullPath($item.src)
        $prefix = $item.prefix.TrimEnd('/')
        $excludeFulls = @()
        if ($null -ne $item.excludePaths) {
            foreach ($ex in $item.excludePaths) {
                if (-not [string]::IsNullOrWhiteSpace($ex)) {
                    $excludeFulls += [IO.Path]::GetFullPath($ex)
                }
            }
        }
        if (-not (Test-Path -LiteralPath $srcRoot)) { continue }
        $stack = New-Object System.Collections.Generic.Stack[string]
        $stack.Push($srcRoot)
        while ($stack.Count -gt 0) {
            $dir = $stack.Pop()
            $emittedInDir = $false
            foreach ($entry in [IO.Directory]::EnumerateFileSystemEntries($dir)) {
                $attr = [IO.File]::GetAttributes($entry)
                if (($attr -band [IO.FileAttributes]::ReparsePoint) -ne 0) { continue }
                $name = [IO.Path]::GetFileName($entry)
                if (($attr -band [IO.FileAttributes]::Directory) -ne 0) {
                    if ($skipDirs -contains $name) { continue }
                    $dirFull = [IO.Path]::GetFullPath($entry)
                    $skipExcluded = $false
                    foreach ($exFull in $excludeFulls) {
                        if ([string]::Equals($dirFull, $exFull, [StringComparison]::OrdinalIgnoreCase)) {
                            $skipExcluded = $true
                            break
                        }
                    }
                    if ($skipExcluded) { continue }
                    $emittedInDir = $true
                    $stack.Push($entry)
                } else {
                    if ($name -eq '.DS_Store' -or $name -eq '.nomedia') { continue }
                    $entryFull = [IO.Path]::GetFullPath($entry)
                    if ([string]::Equals($entryFull, $outFull, [StringComparison]::OrdinalIgnoreCase) -or
                        [string]::Equals($entryFull, $tmpFull, [StringComparison]::OrdinalIgnoreCase)) { continue }
                    $rel = $entry.Substring($srcRoot.Length).TrimStart('\','/').Replace('\','/')
                    $zipPath = "$prefix/$rel"
                    $ext = [IO.Path]::GetExtension($entry).ToLowerInvariant()
                    $level = if ($storeExts -contains $ext) { [IO.Compression.CompressionLevel]::NoCompression } else { [IO.Compression.CompressionLevel]::Optimal }
                    [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $entry, $zipPath, $level) | Out-Null
                    $emittedInDir = $true
                }
            }
            if (-not $emittedInDir) {
                $relDir = $dir.Substring($srcRoot.Length).TrimStart('\','/').Replace('\','/')
                $zipDir = if ([string]::IsNullOrEmpty($relDir)) { "$prefix/" } else { "$prefix/$relDir/" }
                $zip.CreateEntry($zipDir) | Out-Null
            }
        }
    }
} finally {
    $zip.Dispose()
}
if (Test-Path -LiteralPath $outPath) {
    Remove-Item -LiteralPath $tmpOut -Force
    throw "目标备份文件已存在，已拒绝覆盖：$outPath"
}
Move-Item -LiteralPath $tmpOut -Destination $outPath
)");

    return run_powershell(script, env, nullptr, error);
}

ArchiveManifestInfo inspect_stsync_archive(const QString& archivePath) {
    ArchiveManifestInfo info;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("STSYNC_ARCHIVE"), QDir::toNativeSeparators(archivePath));
    const QString script = QStringLiteral(R"(
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead($env:STSYNC_ARCHIVE)
try {
    $entry = $zip.GetEntry('stsync.json')
    if ($null -eq $entry) { throw '缺少 stsync.json，不是标准的 ST-Sync 备份包' }
    $reader = New-Object IO.StreamReader($entry.Open(), [Text.Encoding]::UTF8)
    try {
        [Console]::OutputEncoding = [Text.Encoding]::UTF8
        Write-Output $reader.ReadToEnd()
    } finally { $reader.Dispose() }
} finally { $zip.Dispose() }
)");

    QByteArray out;
    QString err;
    if (!run_powershell(script, env, &out, &err)) {
        info.error = err;
        return info;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(out);
    if (!doc.isObject()) {
        info.error = QStringLiteral("stsync.json 格式无效。");
        return info;
    }
    const QJsonObject obj = doc.object();
    info.format = obj.value(QStringLiteral("format")).toString();
    info.version = obj.value(QStringLiteral("version")).toInt(-1);
    info.kind = obj.value(QStringLiteral("kind")).toString();
    info.layout = obj.value(QStringLiteral("layout")).toString();
    info.createdAt = obj.value(QStringLiteral("createdAt")).toString();
    info.sourceDevice = obj.value(QStringLiteral("sourceDevice")).toString();
    info.platform = obj.value(QStringLiteral("platform")).toString();
    info.tavernVersion = obj.value(QStringLiteral("tavernVersion")).toString();
    info.tavernSubpath = obj.value(QStringLiteral("tavernSubpath")).toString();
    if (info.format != QLatin1String("stsync-package") || info.version != 1) {
        info.error = QStringLiteral("不支持的备份包格式或协议版本。");
        return info;
    }
    info.valid = true;
    return info;
}

bool import_stsync_archive(const QString& archivePath, const QString& targetDirectory,
                           ArchiveManifestInfo* outManifest, QString* error) {
    const ArchiveManifestInfo info = inspect_stsync_archive(archivePath);
    if (!info.valid) {
        if (error != nullptr) *error = info.error.isEmpty() ? QStringLiteral("备份包校验失败。") : info.error;
        return false;
    }
    if (outManifest != nullptr) *outManifest = info;

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("STSYNC_ARCHIVE"), QDir::toNativeSeparators(archivePath));
    env.insert(QStringLiteral("STSYNC_TARGET"), QDir::toNativeSeparators(targetDirectory));
    const QString script = QStringLiteral(R"PS1(
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$destRoot = [IO.Path]::GetFullPath($env:STSYNC_TARGET)
$destTrimmed = $destRoot.TrimEnd('\','/')
$destVolumeRoot = [IO.Path]::GetPathRoot($destRoot)
$parentDir = [IO.Path]::GetDirectoryName($destTrimmed)
if ([string]::IsNullOrEmpty($parentDir)) {
    throw "不支持直接导入到磁盘根目录，请选择具体的子目录：$destRoot"
}
[IO.Directory]::CreateDirectory($destRoot) | Out-Null
$destPrefix = $destTrimmed + [IO.Path]::DirectorySeparatorChar
$baseName = [IO.Path]::GetFileName($destTrimmed)
if ([string]::IsNullOrEmpty($baseName)) { $baseName = 'stsync-import' }
$tag = [Guid]::NewGuid().ToString('N').Substring(0, 8)
$stageRoot = [IO.Path]::GetFullPath((Join-Path $parentDir "$baseName.stsync-stage-$tag"))
$backupRoot = [IO.Path]::GetFullPath((Join-Path $parentDir "$baseName.stsync-backup-$tag"))
if (-not [string]::Equals([IO.Path]::GetPathRoot($stageRoot), $destVolumeRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw "暂存目录与目标目录不在同一磁盘卷，无法安全导入。"
}
$stagePrefix = $stageRoot.TrimEnd('\','/') + [IO.Path]::DirectorySeparatorChar
$maxEntries = 200000
$maxSingleFileBytes = [int64]4 * 1024 * 1024 * 1024
$maxTotalBytes = [int64]32 * 1024 * 1024 * 1024
$reservedSpaceBytes = [int64]256 * 1024 * 1024
$reservedNames = [System.Collections.Generic.HashSet[string]]::new(
    [string[]]@('CON','PRN','AUX','NUL','COM1','COM2','COM3','COM4','COM5','COM6','COM7','COM8','COM9','LPT1','LPT2','LPT3','LPT4','LPT5','LPT6','LPT7','LPT8','LPT9'),
    [StringComparer]::OrdinalIgnoreCase
)
$seenFiles = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
$stagedDirs = New-Object System.Collections.Generic.List[string]
$stagedFiles = New-Object System.Collections.Generic.List[string]
$appliedFiles = New-Object System.Collections.Generic.List[object]
$createdDirs = New-Object System.Collections.Generic.List[string]
$committed = $false
try {
    [IO.Directory]::CreateDirectory($stageRoot) | Out-Null
    $zip = [IO.Compression.ZipFile]::OpenRead($env:STSYNC_ARCHIVE)
    try {
        $entryCount = 0
        $totalUncompressed = [int64]0
        foreach ($entry in $zip.Entries) {
            $norm = $entry.FullName.Replace('\','/')
            if (-not $norm.StartsWith('content/')) { continue }
            $rel = $norm.Substring(8).TrimStart('/')
            if ([string]::IsNullOrEmpty($rel)) { continue }
            $entryCount++
            if ($entryCount -gt $maxEntries) {
                throw "备份包条目数量超过安全上限（$maxEntries）。"
            }
            $isDirEntry = $norm.EndsWith('/')
            $relTrimmed = $rel.TrimEnd('/')
            if (-not [string]::IsNullOrEmpty($relTrimmed)) {
                $segments = $relTrimmed.Split('/')
                foreach ($seg in $segments) {
                    if ([string]::IsNullOrEmpty($seg) -or $seg -eq '.' -or $seg -eq '..') {
                        throw "非法路径段：$norm"
                    }
                    if ($seg.Contains(':') -or $seg.EndsWith(' ') -or $seg.EndsWith('.')) {
                        throw "不安全的 Windows 路径名：$norm"
                    }
                    $dotIdx = $seg.IndexOf('.')
                    $baseSeg = if ($dotIdx -ge 0) { $seg.Substring(0, $dotIdx) } else { $seg }
                    if ($reservedNames.Contains($baseSeg)) {
                        throw "包含 Windows 保留设备名：$norm"
                    }
                }
            }
            if (-not $isDirEntry) {
                if ($entry.Length -lt 0 -or $entry.Length -gt $maxSingleFileBytes) {
                    throw "备份包单文件体积超过安全上限：$norm"
                }
                $totalUncompressed += $entry.Length
                if ($totalUncompressed -gt $maxTotalBytes) {
                    throw "备份包解压总大小超过安全上限。"
                }
                if (-not $seenFiles.Add($rel)) {
                    throw "备份包存在重复或仅大小写不同的条目：$norm"
                }
            }
        }
        $drive = [IO.DriveInfo]::new($destVolumeRoot)
        if ($drive.AvailableFreeSpace -lt ($totalUncompressed + $reservedSpaceBytes)) {
            throw "目标磁盘剩余空间不足，无法安全解压备份包。"
        }

        foreach ($entry in $zip.Entries) {
            $norm = $entry.FullName.Replace('\','/')
            if (-not $norm.StartsWith('content/')) { continue }
            $rel = $norm.Substring(8).TrimStart('/')
            if ([string]::IsNullOrEmpty($rel)) { continue }
            $stageTarget = [IO.Path]::GetFullPath((Join-Path $stageRoot $rel))
            if (-not $stageTarget.StartsWith($stagePrefix, [StringComparison]::OrdinalIgnoreCase)) { throw "路径越界：$norm" }
            $destCheck = [IO.Path]::GetFullPath((Join-Path $destRoot $rel))
            if (-not $destCheck.StartsWith($destPrefix, [StringComparison]::OrdinalIgnoreCase)) { throw "路径越界：$norm" }
            if ($norm.EndsWith('/')) {
                [IO.Directory]::CreateDirectory($stageTarget) | Out-Null
                $stagedDirs.Add($rel.TrimEnd('/'))
            } else {
                $stageParent = [IO.Path]::GetDirectoryName($stageTarget)
                [IO.Directory]::CreateDirectory($stageParent) | Out-Null
                [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $stageTarget, $true)
                $stagedFiles.Add($rel)
            }
        }
    } finally { $zip.Dispose() }

    # Pre-validate destination type conflicts and symlink/junction reparse points before modifying any target file.
    if (([IO.File]::GetAttributes($destRoot) -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
        throw "目标目录为符号链接或联接点，已拒绝导入：$destRoot"
    }
    foreach ($relDir in $stagedDirs) {
        if ([string]::IsNullOrEmpty($relDir)) { continue }
        $destPath = [IO.Path]::GetFullPath((Join-Path $destRoot $relDir))
        if ([IO.File]::Exists($destPath)) { throw "目标路径已存在同名文件：$relDir" }
        if ([IO.Directory]::Exists($destPath) -and (([IO.File]::GetAttributes($destPath) -band [IO.FileAttributes]::ReparsePoint) -ne 0)) {
            throw "目标子目录为符号链接或联接点：$relDir"
        }
    }
    foreach ($relFile in $stagedFiles) {
        $destPath = [IO.Path]::GetFullPath((Join-Path $destRoot $relFile))
        if ([IO.Directory]::Exists($destPath)) { throw "目标路径已存在同名目录：$relFile" }
        if ([IO.File]::Exists($destPath) -and (([IO.File]::GetAttributes($destPath) -band [IO.FileAttributes]::ReparsePoint) -ne 0)) {
            throw "目标文件为符号链接：$relFile"
        }
        $curParent = [IO.Path]::GetDirectoryName($destPath)
        while (-not [string]::IsNullOrEmpty($curParent) -and -not [string]::Equals($curParent, $destTrimmed, [StringComparison]::OrdinalIgnoreCase)) {
            if ([IO.File]::Exists($curParent)) { throw "目标父路径为已存在文件：$curParent" }
            if ([IO.Directory]::Exists($curParent) -and (([IO.File]::GetAttributes($curParent) -band [IO.FileAttributes]::ReparsePoint) -ne 0)) {
                throw "目标父目录为符号链接或联接点：$curParent"
            }
            $curParent = [IO.Path]::GetDirectoryName($curParent)
        }
    }

    # Apply with best-effort rollback and explicit error reporting on any failure.
    [IO.Directory]::CreateDirectory($backupRoot) | Out-Null
    foreach ($relDir in $stagedDirs) {
        if ([string]::IsNullOrEmpty($relDir)) { continue }
        $destPath = [IO.Path]::GetFullPath((Join-Path $destRoot $relDir))
        if (-not [IO.Directory]::Exists($destPath)) {
            [IO.Directory]::CreateDirectory($destPath) | Out-Null
            $createdDirs.Add($destPath)
        }
    }
    foreach ($relFile in $stagedFiles) {
        $srcPath = [IO.Path]::GetFullPath((Join-Path $stageRoot $relFile))
        $destPath = [IO.Path]::GetFullPath((Join-Path $destRoot $relFile))
        $destParent = [IO.Path]::GetDirectoryName($destPath)
        if (-not [IO.Directory]::Exists($destParent)) {
            [IO.Directory]::CreateDirectory($destParent) | Out-Null
            $createdDirs.Add($destParent)
        }
        $hadOld = [IO.File]::Exists($destPath)
        $bakPath = [IO.Path]::GetFullPath((Join-Path $backupRoot $relFile))
        if ($hadOld) {
            [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($bakPath)) | Out-Null
            [IO.File]::Move($destPath, $bakPath)
        }
        try {
            [IO.File]::Move($srcPath, $destPath)
        } catch {
            if ($hadOld -and [IO.File]::Exists($bakPath) -and -not [IO.File]::Exists($destPath)) {
                [IO.File]::Move($bakPath, $destPath)
            }
            throw
        }
        $appliedFiles.Add([PSCustomObject]@{ Dest = $destPath; Bak = $bakPath; HadOld = $hadOld })
    }
    $committed = $true
} catch {
    $origMsg = $_.Exception.Message
    $rollbackErrors = New-Object System.Collections.Generic.List[string]
    for ($i = $appliedFiles.Count - 1; $i -ge 0; $i--) {
        $item = $appliedFiles[$i]
        try {
            if ([IO.File]::Exists($item.Dest)) { [IO.File]::Delete($item.Dest) }
        } catch {
            $rollbackErrors.Add("删除新文件失败 $($item.Dest): $($_.Exception.Message)")
        }
        try {
            if ($item.HadOld -and [IO.File]::Exists($item.Bak)) {
                [IO.File]::Move($item.Bak, $item.Dest)
            }
        } catch {
            $rollbackErrors.Add("恢复旧文件失败 $($item.Dest): $($_.Exception.Message)")
        }
    }
    for ($i = $createdDirs.Count - 1; $i -ge 0; $i--) {
        $d = $createdDirs[$i]
        try {
            if ([IO.Directory]::Exists($d) -and ([IO.Directory]::GetFileSystemEntries($d).Length -eq 0)) {
                [IO.Directory]::Delete($d)
            }
        } catch {}
    }
    if ($rollbackErrors.Count -gt 0) {
        $summary = ($rollbackErrors | Select-Object -First 3) -join '; '
        throw "$origMsg（部分文件回滚失败，原始备份保留在：$backupRoot；详情：$summary）"
    }
    throw
} finally {
    if ([IO.Directory]::Exists($stageRoot)) {
        try { [IO.Directory]::Delete($stageRoot, $true) } catch {}
    }
    if ($committed -and [IO.Directory]::Exists($backupRoot)) {
        try { [IO.Directory]::Delete($backupRoot, $true) } catch {}
    } elseif (-not $committed -and [IO.Directory]::Exists($backupRoot)) {
        try {
            if ([IO.Directory]::GetFileSystemEntries($backupRoot).Length -eq 0) {
                [IO.Directory]::Delete($backupRoot, $true)
            }
        } catch {}
    }
}
)PS1");
    return run_powershell(script, env, nullptr, error);
}

}  // namespace stsync::desktop
