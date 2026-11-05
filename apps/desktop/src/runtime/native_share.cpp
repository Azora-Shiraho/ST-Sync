#include "runtime/native_share.hpp"
#include "runtime/native_store_lock.hpp"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QUuid>
#include <QSet>
#include <limits>
#include <atomic>
#include <thread>
#include <exception>
#include "stsync/core/content.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::desktop {
namespace {

constexpr std::uint64_t kMaxSharedFiles = 4096;
constexpr std::uint64_t kMaxSharedDepth = 64;
constexpr std::uint64_t kMaxSharedFileBytes = 8ull * 1024 * 1024 * 1024;
constexpr std::uint64_t kMaxSharedTotalBytes = 64ull * 1024 * 1024 * 1024;
constexpr std::uint64_t kChunkLimit = 1024 * 1024;  // public file chunk bound

bool fail(QString* error, const QString& message) {
    if (error != nullptr) *error = message;
    return false;
}

qint64 now_ns() {
    return static_cast<qint64>(QDateTime::currentMSecsSinceEpoch()) * 1000000;
}

QString decimal_uint64(quint64 value) { return QString::number(value); }

bool read_decimal_uint64(const QJsonObject& object, const char* key, quint64* out) {
    const QJsonValue value = object.value(QLatin1String(key));
    if (!value.isString()) return false;
    bool ok = false;
    const quint64 parsed = value.toString().toULongLong(&ok);
    if (!ok) return false;
    *out = parsed;
    return true;
}

QString new_identity() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

}  // namespace

NativeShareStore::NativeShareStore(QString directory)
    : m_directory(std::move(directory)),
      m_file(QDir(m_directory).absoluteFilePath(QStringLiteral("shares.json"))) {}

bool NativeShareStore::load(QString* error) {
    auto lock = lock_native_store(m_file, error);
    std::vector<NativeShareMapping> mappings;
    return lock && read_locked(&mappings, error);
}

bool NativeShareStore::read_locked(std::vector<NativeShareMapping>* mappings, QString* error) const {
    mappings->clear();
    if (error) error->clear();
    QFile file(m_file);
    if (!file.exists()) {
        return true;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return fail(error, QStringLiteral("无法读取共享目录记录，请检查文件夹权限。"));
    }
    const QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError)
        return fail(error, QStringLiteral("共享目录记录读取中断。"));
    file.close();
    QJsonParseError parse_error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !document.isObject() ||
        document.object().value(QStringLiteral("version")).toInt() != 1) {
        return fail(error, QStringLiteral("共享目录记录已损坏，请重新授权共享目录。"));
    }
    const QJsonValue shares = document.object().value(QStringLiteral("shares"));
    if (!shares.isArray()) {
        return fail(error, QStringLiteral("共享目录记录缺少共享范围列表。"));
    }
    std::vector<NativeShareMapping> loaded;
    QSet<QString> peers;
    for (const QJsonValue& item : shares.toArray()) {
        if (!item.isObject()) return fail(error, QStringLiteral("共享目录记录条目无效。"));
        const QJsonObject object = item.toObject();
        NativeShareMapping mapping;
        mapping.peer = object.value(QStringLiteral("peer")).toString();
        mapping.mapping_id = object.value(QStringLiteral("mapping_id")).toString();
        mapping.root_id = object.value(QStringLiteral("root_id")).toString();
        mapping.root_path = object.value(QStringLiteral("root_path")).toString();
        quint64 authorized = 0;
        if (!read_decimal_uint64(object, "authorized_ns", &authorized) ||
            authorized > static_cast<quint64>(std::numeric_limits<qint64>::max()))
            return fail(error, QStringLiteral("共享授权时间记录无效。"));
        mapping.authorized_ns = static_cast<qint64>(authorized);
        const auto grant_token = object.value(QStringLiteral("grant_token"));
        // Only a missing field denotes a legacy record. A malformed explicit
        // epoch must not silently downgrade to the legacy empty epoch.
        if (!grant_token.isUndefined() && !grant_token.isString()) {
            return fail(error, QStringLiteral("共享授权代次记录无效，请重新授权共享目录。"));
        }
        mapping.grant_token = grant_token.toString();
        mapping.active = object.value(QStringLiteral("active")).toBool(false);
        if (mapping.peer.isEmpty() || mapping.mapping_id.isEmpty() ||
            mapping.root_id.isEmpty() || mapping.root_path.isEmpty() ||
            !object.value(QStringLiteral("active")).isBool() || peers.contains(mapping.peer)) {
            return fail(error, QStringLiteral("共享目录记录条目无效。"));
        }
        peers.insert(mapping.peer);
        loaded.push_back(std::move(mapping));
    }
    *mappings = std::move(loaded);
    return true;
}

bool NativeShareStore::save_locked(const std::vector<NativeShareMapping>& mappings, QString* error) const {
    QJsonArray shares;
    for (const NativeShareMapping& mapping : mappings) {
        QJsonObject object;
        object.insert(QStringLiteral("peer"), mapping.peer);
        object.insert(QStringLiteral("mapping_id"), mapping.mapping_id);
        object.insert(QStringLiteral("root_id"), mapping.root_id);
        object.insert(QStringLiteral("root_path"), mapping.root_path);
        object.insert(QStringLiteral("authorized_ns"),
                      decimal_uint64(static_cast<quint64>(mapping.authorized_ns)));
        object.insert(QStringLiteral("grant_token"), mapping.grant_token);
        object.insert(QStringLiteral("active"), mapping.active);
        shares.append(object);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("shares"), shares);
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
    QSaveFile output(m_file);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() ||
        !output.commit()) {
        return fail(error, QStringLiteral("无法保存共享目录记录，请检查存储空间和文件夹权限。"));
    }
    if (error) error->clear();
    return true;
}

bool NativeShareStore::grant(const QString& peer, const QString& root_path,
                             NativeShareMapping* mapping, QString* error) {
    if (peer.isEmpty()) return fail(error, QStringLiteral("共享目录必须绑定已配对设备。"));
    const QString canonical = QFileInfo(root_path).canonicalFilePath();
    if (canonical.isEmpty() || !QFileInfo(canonical).isDir()) {
        return fail(error, QStringLiteral("请选择存在且可读取的共享文件夹。"));
    }
    auto lock = lock_native_store(m_file, error);
    std::vector<NativeShareMapping> m_mappings;
    if (!lock || !read_locked(&m_mappings, error)) return false;
    NativeShareMapping result;
    bool found = false;
    for (NativeShareMapping& existing : m_mappings) {
        if (existing.peer != peer) continue;
        found = true;
        result = existing;
        break;
    }
    if (!found) {
        result.peer = peer;
        result.mapping_id = new_identity();
        result.root_id = new_identity();
    } else if (result.root_path != canonical) {
        // §14.2: a different directory is a different grant identity, while the
        // mapping identity stays stable for the device.
        result.root_id = new_identity();
    }
    result.root_path = canonical;
    result.authorized_ns = now_ns();
    // Wall-clock timestamps are metadata, not unique authorization epochs.
    result.grant_token = new_identity();
    result.active = true;
    bool replaced = false;
    for (NativeShareMapping& existing : m_mappings) {
        if (existing.peer == peer) {
            existing = result;
            replaced = true;
            break;
        }
    }
    if (!replaced) m_mappings.push_back(result);
    if (!save_locked(m_mappings, error)) return false;
    if (mapping != nullptr) *mapping = result;
    return true;
}

bool NativeShareStore::revoke(const QString& peer, QString* error) {
    auto lock = lock_native_store(m_file, error);
    std::vector<NativeShareMapping> m_mappings;
    if (!lock || !read_locked(&m_mappings, error)) return false;
    bool changed = false;
    for (NativeShareMapping& mapping : m_mappings) {
        if (mapping.peer == peer && mapping.active) {
            mapping.active = false;
            changed = true;
        }
    }
    if (!changed) return true;
    return save_locked(m_mappings, error);
}

bool same_native_share_grant(const NativeShareMapping& left, const NativeShareMapping& right) {
    return left.active && right.active && left.peer == right.peer &&
        left.mapping_id == right.mapping_id && left.root_id == right.root_id &&
        left.root_path == right.root_path && left.authorized_ns == right.authorized_ns &&
        left.grant_token == right.grant_token;
}

std::unique_ptr<NativeShareAuthorization> NativeShareStore::authorize(const QString& peer,
                                                                       QString* error) const {
    auto lock = lock_native_store(m_file, error, 0);
    std::vector<NativeShareMapping> mappings;
    if (!lock || !read_locked(&mappings, error)) return {};
    for (const auto& mapping : mappings) {
        if (mapping.peer != peer || !mapping.active) continue;
        auto authorization = std::make_unique<NativeShareAuthorization>();
        authorization->m_mapping = mapping;
        authorization->m_lock = std::move(lock);
        return authorization;
    }
    fail(error, QStringLiteral("当前设备没有可用的共享授权。"));
    return {};
}

bool NativeShareStore::mapping(const QString& peer, NativeShareMapping* mapping) const {
    if (!mapping) return false;
    *mapping = {};
    const auto authorization = authorize(peer, nullptr);
    if (!authorization) return false;
    *mapping = authorization->mapping();
    return true;
}

bool NativeShareStore::any_active() const {
    auto lock = lock_native_store(m_file, nullptr, 0);
    std::vector<NativeShareMapping> mappings;
    if (!lock || !read_locked(&mappings, nullptr)) return false;
    for (const auto& mapping : mappings) if (mapping.active) return true;
    return false;
}

bool NativeShareSource::scan(const NativeShareMapping& mapping, Manifest* manifest,
                             QString* error, const ManifestProgressFn& progress, const ScanCancelFn& cancelled) {
    if (cancelled && cancelled()) return fail(error, QStringLiteral("共享扫描已取消。"));
    if (manifest == nullptr || !mapping.active || mapping.root_path.isEmpty()) {
        return fail(error, QStringLiteral("共享范围已失效，请重新授权共享目录。"));
    }
    const QFileInfo root_info(mapping.root_path);
    const QString canonical = root_info.canonicalFilePath();
    if (canonical.isEmpty() || !QFileInfo(canonical).isDir()) {
        return fail(error, QStringLiteral("共享文件夹不可读，请检查文件夹权限。"));
    }
    ManifestScanLimits limits;
    limits.max_entries = static_cast<std::size_t>(kMaxSharedFiles);
    limits.max_depth = static_cast<std::size_t>(kMaxSharedDepth);
    limits.max_file_bytes = static_cast<std::size_t>(kMaxSharedFileBytes);
    limits.max_total_bytes = kMaxSharedTotalBytes;
    limits.max_errors = 64;
    Manifest collected = collect_manifest(canonical.toUtf8().toStdString(),
                                          mapping.mapping_id.toStdString(), limits, progress, cancelled);
    if (!collected.errors.empty()) {
        return fail(error, QString::fromStdString(collected.errors.front()));
    }
    if (collected.truncated) {
        return fail(error, QStringLiteral("共享内容超过上限，请缩小共享范围。"));
    }

    Manifest filtered;
    filtered.root = collected.root;
    filtered.mapping_id = collected.mapping_id;
    filtered.truncated = false;
    std::vector<std::string> paths;
    paths.reserve(collected.entries.size());
    for (const ManifestEntry& entry : collected.entries) {
        const auto validation = core::normalize_relative_path(entry.path, core::PathRules::windows());
        const auto digest = core::ContentDigest::from_hex(entry.digest);
        if (!validation.ok() || validation.path.value != entry.path ||
            entry.path.find('\\') != std::string::npos ||
            core::is_excluded(entry.path, core::default_exclusion_rules()) || !digest.valid()) {
            return fail(error, QStringLiteral("共享范围包含不兼容路径，请调整共享范围。"));
        }
        filtered.total_bytes += entry.size_bytes;
        filtered.entries.push_back(entry);
        paths.push_back(entry.path);
    }
    const auto collisions = core::detect_case_collisions(paths, core::PathRules::windows());
    if (!collisions.empty()) {
        return fail(error, QStringLiteral("共享范围包含大小写冲突：%1 与 %2")
                                .arg(QString::fromStdString(collisions.front().first),
                                     QString::fromStdString(collisions.front().second)));
    }
    if (cancelled && cancelled()) return fail(error, QStringLiteral("共享扫描已取消。"));
    *manifest = std::move(filtered);
    return true;
}

bool NativeShareSource::open(const NativeShareMapping& mapping, const QString& relative_path,
                             const ManifestEntry& entry, QFile* file, QString* error) {
    if (file == nullptr) return fail(error, QStringLiteral("共享文件不可用。"));
    if (relative_path.isEmpty() || !mapping.active) {
        return fail(error, QStringLiteral("共享范围已失效，请重新授权共享目录。"));
    }
    const auto validation =
        core::normalize_relative_path(relative_path.toUtf8().toStdString(), core::PathRules::windows());
    if (!validation.ok() || validation.path.value != relative_path.toUtf8().toStdString() ||
        relative_path.contains(QLatin1Char('\\')) ||
        core::is_excluded(relative_path.toUtf8().toStdString(),
                          core::default_exclusion_rules())) {
        return fail(error, QStringLiteral("共享路径不在允许范围内。"));
    }
    const QString root_canonical = QFileInfo(mapping.root_path).canonicalFilePath();
    const QString absolute = QDir(mapping.root_path).absoluteFilePath(relative_path);
    const QString canonical = QFileInfo(absolute).canonicalFilePath();
    if (root_canonical.isEmpty() || canonical.isEmpty() ||
        !canonical.startsWith(root_canonical + QLatin1Char('/'), Qt::CaseInsensitive) ||
        QFileInfo(canonical).isSymLink() || !QFileInfo(canonical).isFile()) {
        return fail(error, QStringLiteral("共享文件不可读或已离开共享范围。"));
    }
    const QFileInfo info(canonical);
    if (static_cast<quint64>(info.size()) != entry.size_bytes) {
        return fail(error, QStringLiteral("共享文件已变化，请重新读取清单。"));
    }
    file->setFileName(canonical);
    if (!file->open(QIODevice::ReadOnly)) {
        return fail(error, QStringLiteral("无法读取共享文件，请检查文件夹权限。"));
    }
    return true;
}

bool NativeShareSource::read(QFile* file, quint64 offset, quint64 max_bytes, QByteArray* data,
                             QString* error) {
    if (file == nullptr || data == nullptr || max_bytes == 0 || max_bytes > kChunkLimit) {
        return fail(error, QStringLiteral("共享文件读取请求无效。"));
    }
    const quint64 size = static_cast<quint64>(file->size());
    if (offset > size) return fail(error, QStringLiteral("共享文件读取位置无效。"));
    const quint64 remaining = size - offset;
    const quint64 amount = remaining < max_bytes ? remaining : max_bytes;
    if (amount == 0) return fail(error, QStringLiteral("共享文件读取位置无效。"));
    if (!file->seek(static_cast<qint64>(offset))) {
        return fail(error, QStringLiteral("无法定位共享文件内容。"));
    }
    *data = file->read(static_cast<qint64>(amount));
    if (static_cast<quint64>(data->size()) != amount) {
        return fail(error, QStringLiteral("共享文件读取中断，请重新读取清单。"));
    }
    return true;
}


namespace { std::atomic<int> active_share_scans{0}; }
struct NativeShareScan::Work {
    std::atomic<bool> cancelled{false}, done{false};
    std::atomic<std::size_t> visited{0};
    Manifest manifest;
    QString error;
    bool ok{false};
};
NativeShareScan::NativeShareScan() = default;
NativeShareScan::~NativeShareScan() { cancel(); }
void NativeShareScan::cancel() { if (m_work) m_work->cancelled.store(true); }
bool NativeShareScan::done() const { return m_work && m_work->done.load(std::memory_order_acquire); }
std::size_t NativeShareScan::visited() const { return m_work ? m_work->visited.load() : 0; }
bool NativeShareScan::start(const NativeShareMapping& mapping, QString* error) {
    if (m_work) return fail(error, QStringLiteral("共享扫描任务不能重复开始。"));
    if (active_share_scans.fetch_add(1) >= 2) {
        active_share_scans.fetch_sub(1);
        return fail(error, QStringLiteral("共享扫描正忙，请稍后重试。"));
    }
    try {
        m_work = std::make_shared<Work>();
        const auto work = m_work;
        std::thread([work, mapping] {
            try {
                work->ok = NativeShareSource::scan(mapping, &work->manifest, &work->error,
                    [work](const ManifestScanProgress& progress) { work->visited.store(progress.visited); },
                    [work] { return work->cancelled.load(); });
            } catch (const std::exception&) {
                work->error = QStringLiteral("共享扫描异常，未发布不完整清单。");
            } catch (...) {
                work->error = QStringLiteral("共享扫描失败，未发布不完整清单。");
            }
            active_share_scans.fetch_sub(1);
            work->done.store(true, std::memory_order_release);
        }).detach();
    } catch (...) {
        active_share_scans.fetch_sub(1);
        m_work.reset();
        return fail(error, QStringLiteral("无法启动共享扫描后台任务。"));
    }
    return true;
}
bool NativeShareScan::take_result(Manifest* manifest, QString* error) {
    if (!done()) return fail(error, QStringLiteral("共享扫描尚未完成。"));
    if (m_taken) return fail(error, QStringLiteral("共享清单结果已经取出。"));
    if (m_work->cancelled.load()) return fail(error, QStringLiteral("共享扫描已取消。"));
    if (!m_work->ok) return fail(error, m_work->error);
    if (!manifest) return fail(error, QStringLiteral("共享清单目标无效。"));
    *manifest = std::move(m_work->manifest);
    m_taken = true;
    return true;
}

}  // namespace stsync::desktop
