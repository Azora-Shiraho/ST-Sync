#include <QHash>
#include <QThreadPool>
#if defined(STSYNC_WINDOWS_STAMP_COPY_CANDIDATE)
#include "windows_stamp_candidate_gate.hpp"
#endif
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
#include "windows_flat_candidate_gate.hpp"
#include "windows_flat_source.hpp"
#include <vector>
#endif
#include "runtime/native_bootstrap.hpp"
#include "runtime/bootstrap_cleanup_path.hpp"
#include "runtime/bootstrap_storage_probe.hpp"
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
#include "runtime/bootstrap_relative_path.hpp"
#endif
#include "runtime/copy_detail/tree_resource_stream.hpp"
#include <set>
#include "runtime/bootstrap_sort_record.hpp"
#include "runtime/managed_live_source_hold.hpp"
#include "runtime/verified_managed_candidate.hpp"
#include "runtime/owned_helper_process.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QThread>
#include <thread>
#if defined(STSYNC_WINDOWS_STAMP_COPY_CANDIDATE)
#include "windows_stamp_reader.hpp"
#endif
#include "runtime/managed_source_pause.hpp"
#include "engine/toolchain.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/tavern_layout.hpp"
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStorageInfo>
#include <QLockFile>
#include <QUuid>
#include <filesystem>
#include <algorithm>
#include <exception>
#include <limits>
#include "stsync/protocol/json.hpp"
#include "stsync/protocol/limits.hpp"

namespace stsync::desktop {
namespace {
constexpr quint64 kPage = 32;
constexpr auto kBrowserStatePath = "stsync-browser-state.sidecar.json";
bool reject(QString* error, const QString& text) { if (error) *error = text; return false; }
QString category(const QString& path) {
    const auto p = path.toLower();
    if (p.startsWith("data/")) return QStringLiteral("user_data");
    if (p.startsWith("plugins/") || p.startsWith("public/scripts/extensions/third-party/")) return QStringLiteral("plugins");
    if (p == "config.yaml") return QStringLiteral("other");
    if (p == "__stsync_bundle__.sttar" || p == "server.js" || p == "package.json" || p == "package-lock.json" || p.startsWith("src/") || p.startsWith("public/") || p.startsWith("default/")) return QStringLiteral("source");
    return QStringLiteral("other");
}
bool safe_path(const QString& root, const QString& relative) {
    if (!NativeBootstrapSource::valid_relative_path(relative)) return false;
    QString current = root;
    for (const auto& component : relative.split('/')) {
        current = QDir(current).filePath(component);
        const QFileInfo info(current);
        if (info.isSymLink() || info.canonicalFilePath() != QDir::cleanPath(current)) return false;
    }
    return true;
}
bool save_object(const QString& path, const QJsonObject& object) {
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}
QString prospective_canonical_path(const QString& path) {
    QString current = QDir(path).absolutePath(); QStringList missing;
    while (!QFileInfo::exists(current)) {
        const QFileInfo info(current);
        if (info.isSymLink() || info.fileName().isEmpty()) return {};
        missing.prepend(info.fileName());
        const auto parent = info.absolutePath(); if (parent == current) return {}; current = parent;
    }
    current = QFileInfo(current).canonicalFilePath();
    if (current.isEmpty() || !QFileInfo(current).isDir()) return {};
    for (const auto& part : missing) current = QDir(current).filePath(part);
    return current;
}
QString mapping_root(QString source, const QString& relative) {
    if (!relative.isEmpty()) source.chop(relative.size() + 1);
    return source;
}
QByteArray canonical_json(const QJsonObject& object) {
    const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    const auto parsed = protocol::parse_json(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
    return parsed ? QByteArray::fromStdString(protocol::write_canonical(*parsed)) : QByteArray{};
}
QString digest_json(const QJsonObject& object) {
    const auto bytes = canonical_json(object);
    return "sha256:" + QString::fromStdString(core::sha256_hex(bytes.constData(), static_cast<std::size_t>(bytes.size())));
}
QString row_key(const QByteArray& line) {
    return QString::fromStdString(core::fold_for_comparison(QJsonDocument::fromJson(line).object()["path"].toString().toUtf8().toStdString(), core::PathRules::windows()));
}
using StorageCheckpoint = std::function<bool(const QString&, quint64)>;
bool sort_index(const QString& directory, const std::atomic<bool>& cancelled, quint64 expected_files,
                const StorageCheckpoint& storage, QString* digest, bool v2 = false) {
    using SortRecord = detail::BootstrapSortRecord<QByteArray, QByteArray>;
    const auto keyed = [](QByteArray row) {
        return SortRecord(std::move(row), [](const QByteArray& bytes) { return row_key(bytes).toUtf8(); });
    };
    const auto name = [&](quint64 pass, quint64 run) { return QDir(directory).filePath(QString("sort-%1-%2").arg(pass).arg(run)); };
    QFile input(QDir(directory).filePath("unsorted"));
    if (!input.open(QIODevice::ReadOnly)) return false;
    quint64 runs = 0;
    while (!input.atEnd()) {
        if (cancelled) return false;
        std::vector<SortRecord> rows;
        rows.reserve(1024);
        for (int i = 0; i < 1024 && !input.atEnd(); ++i) { const auto row = input.readLine(32768); if (!row.endsWith('\n')) return false; rows.push_back(keyed(row)); }
        std::sort(rows.begin(), rows.end(), detail::bootstrap_sort_record_less<SortRecord>);
        quint64 run_bytes = 0;
        for (const auto& row : rows) run_bytes += static_cast<quint64>(row.row().size());
        if (!storage(QStringLiteral("sort_run"), run_bytes)) return false;
        QFile run(name(0, runs++)); if (!run.open(QIODevice::WriteOnly)) return false;
        for (const auto& row : rows) if (run.write(row.row()) != row.row().size()) return false;
        if (!run.flush()) return false;
    }
    if (!runs) return false;
    quint64 pass = 0;
    while (runs > 1) {
        for (quint64 i = 0; i < runs; i += 2) {
            if (cancelled) return false;
            QFile left(name(pass, i)), right(name(pass, i + 1)), output(name(pass + 1, i / 2));
            if (!left.open(QIODevice::ReadOnly) || (i + 1 < runs && !right.open(QIODevice::ReadOnly))) return false;
            const auto merge_bytes = static_cast<quint64>(left.size()) + static_cast<quint64>(right.isOpen() ? right.size() : 0);
            if (!storage(QStringLiteral("sort_merge"), merge_bytes) || !output.open(QIODevice::WriteOnly)) return false;
            auto a = keyed(left.readLine(32768));
            auto b = keyed(right.isOpen() ? right.readLine(32768) : QByteArray{});
            quint64 checked_output = 0;
            while (!a.row().isEmpty() || !b.row().isEmpty()) {
                if (cancelled) return false;
                const bool take_left = detail::bootstrap_merge_take_left(!a.row().isEmpty(), a, !b.row().isEmpty(), b);
                const auto& row = (take_left ? a : b).row();
                if (!row.endsWith('\n') || output.write(row) != row.size()) return false;
                const auto written = static_cast<quint64>(output.pos());
                if (written > merge_bytes) return false;
                if (written - checked_output >= 64 * 1024) {
                    if (!storage(QStringLiteral("sort_merge_progress"), merge_bytes - written)) return false;
                    checked_output = written;
                }
                if (take_left) a = keyed(left.readLine(32768)); else b = keyed(right.readLine(32768));
            }
            if (!output.flush()) return false;
            left.close(); right.close(); QFile::remove(name(pass, i)); QFile::remove(name(pass, i + 1));
        }
        runs = (runs + 1) / 2; ++pass;
    }
    QFile sorted(name(pass, 0)), records(QDir(directory).filePath("records")), offsets(QDir(directory).filePath("offsets"));
    if (!sorted.open(QIODevice::ReadOnly)) return false;
    // Each final row adds at most 18 entry-id digits and a 21-byte offset.
    // Keep a conservative bound, checked before either output is truncated.
    constexpr quint64 max = std::numeric_limits<quint64>::max();
    const auto sorted_bytes = static_cast<quint64>(sorted.size());
    if (expected_files > (max - sorted_bytes) / 64 ||
        !storage(QStringLiteral("index_output"), sorted_bytes + expected_files * 64) ||
        !records.open(QIODevice::WriteOnly) || !offsets.open(QIODevice::WriteOnly)) return false;
    QByteArray previous; std::set<QByteArray> file_paths; quint64 index = 0; core::Sha256 hash;
    while (!sorted.atEnd()) {
        if (cancelled) return false;
        const auto row = sorted.readLine(32768);
        const auto key = row_key(row).toUtf8();
        if (key.isEmpty() || (!previous.isEmpty() && (key <= previous || (!v2 && key.startsWith(previous + '/'))))) return false;
        auto object = QJsonDocument::fromJson(row).object();
        if (v2) {
            for (auto slash = key.indexOf('/'); slash >= 0; slash = key.indexOf('/', slash + 1))
                if (file_paths.contains(key.left(slash))) return false;
            if (object["kind"] == "file") file_paths.insert(key);
            else if (object["kind"] != "directory") return false;
        }
        previous = key; object["entry_id"] = QString::number(index++);
        const auto line = canonical_json(object) + '\n';
        const auto offset = QByteArray::number(records.pos()).rightJustified(20, '0') + '\n';
        if (offsets.write(offset) != offset.size() || records.write(line) != line.size()) return false;
        hash.update(line.constData(), static_cast<std::size_t>(line.size()));
    }
    if (index != expected_files || !records.flush() || !offsets.flush()) return false;
    *digest = "sha256:" + QString::fromStdString(core::to_lower_hex(hash.finish()));
    input.close(); sorted.close();
    QFile::remove(input.fileName()); QFile::remove(sorted.fileName());
    return true;
}

using SnapshotStorageProbe = detail::BootstrapStorageProbe<QStorageInfo>;
bool enough_snapshot_space(SnapshotStorageProbe& probe, const QString& directory,
                           quint64 file_bytes, bool resolve, const std::atomic<bool>& cancelled) {
    return probe.check(file_bytes, resolve,
        [&] { return QStorageInfo(directory); },
        [](QStorageInfo& storage) { storage.refresh(); },
        [&] { return cancelled.load(); });
}
QString path_key(const std::string& path) {
    return QString::fromStdString(core::sha256_hex(core::fold_for_comparison(path, core::PathRules::windows())));
}
QString object_path(const QString& directory, const std::string& path) {
    const auto key = path_key(path);
    return QDir(directory).filePath("objects/" + key.left(2) + "/" + key);
}
bool remove_owned_snapshot(const QString& directory, QJsonObject* failure = nullptr) {
    const auto failed = [&](const char* stage, int code = 0, const QString& category = QString{}) {
        if (failure) {
            failure->insert("cleanup_stage", QString::fromLatin1(stage));
            if (!category.isEmpty()) {
                failure->insert("cleanup_error_category", category);
                failure->insert("cleanup_error_code", code);
            }
        }
        return false;
    };
    const auto leaf = QFileInfo(directory).fileName();
    if (QUuid(leaf).isNull() || QUuid(leaf).toString(QUuid::WithoutBraces) != leaf)
        return failed("snapshot_id");
    if (QFileInfo(directory).canonicalFilePath() != directory) return failed("canonical_path");
    QFile owner(QDir(directory).filePath("owner.json"));
    if (!owner.open(QIODevice::ReadOnly))
        return failed("owner_open", static_cast<int>(owner.error()), QStringLiteral("qt_file"));
    if (owner.size() > 4096) return failed("owner_size");
    const auto record = QJsonDocument::fromJson(owner.readAll()).object(); owner.close();
    if (record["kind"] != "stsync-bootstrap-private-copy-v2" || record["snapshot_id"].toString() != leaf)
        return failed("owner_record");
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::recursive_directory_iterator it(path_from_utf8(directory.toUtf8().toStdString()), fs::directory_options::none, ec), end;
    if (ec) return failed("iterator_open", ec.value(), QString::fromLatin1(ec.category().name()));
    qint64 last_path_length = 0;
    while (!ec && it != end) {
        last_path_length = static_cast<qint64>(it->path().native().size());
        const auto status = it->symlink_status(ec);
        if (ec) {
            if (failure) failure->insert("cleanup_native_path_length", last_path_length);
            return failed("entry_status", ec.value(), QString::fromLatin1(ec.category().name()));
        }
        if (fs::is_symlink(status)) it.disable_recursion_pending();
        else if (fs::is_regular_file(status)) {
            const auto permission_path = detail::bootstrap_cleanup_permissions_path(it->path());
            if (permission_path) fs::permissions(*permission_path, fs::perms::owner_write, fs::perm_options::add, ec);
            else ec = std::make_error_code(std::errc::invalid_argument);
        }
        if (ec) {
            if (failure) failure->insert("cleanup_native_path_length", last_path_length);
            return failed("entry_permissions", ec.value(), QString::fromLatin1(ec.category().name()));
        }
        it.increment(ec);
    }
    if (ec) {
        if (failure) failure->insert("cleanup_native_path_length", last_path_length);
        return failed("iterator_next", ec.value(), QString::fromLatin1(ec.category().name()));
    }
    return QDir(directory).removeRecursively() || failed("remove_tree");
}
struct IncompleteSnapshotCleanup {
    QString directory;
    QLockFile* lease;
    std::atomic<bool>* done;
    bool committed{false};
    ~IncompleteSnapshotCleanup() {
        QJsonObject failure{{"state", "retry_cleanup"}};
        if (!committed && !remove_owned_snapshot(directory, &failure)) {
            save_object(QDir(directory).filePath("cleanup-pending.json"), failure);
        }
        lease->unlock();
        *done = true;
    }
};
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
constexpr quint64 kWindowsFlatCopyMaximumEntries = 1000000;
// Fixed-size handle observations persisted per file, never a successful-check
// cache. Every pass opens, inspects and reads the source afresh from one root.
QJsonObject windows_flat_stamp(const test::WindowsSourceMetadataSample& sample) {
    const auto& id = sample.id.file_id;
    return QJsonObject{
        {"file_id", QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(id.data()),
            static_cast<qsizetype>(id.size())).toHex())},
        {"volume", QString::number(sample.id.volume_serial_number)},
        {"file_type", QString::number(sample.file_type)},
        {"creation_time", QString::number(sample.basic.creation_time)},
        {"last_write_time", QString::number(sample.basic.last_write_time)},
        {"change_time", QString::number(sample.basic.change_time)},
        {"attributes", QString::number(sample.basic.attributes)},
        {"allocation_size", QString::number(sample.standard.allocation_size)},
        {"end_of_file", QString::number(sample.standard.end_of_file)},
        {"number_of_links", QString::number(sample.standard.number_of_links)},
        {"delete_pending", sample.standard.delete_pending},
        {"directory", sample.standard.directory},
        {"tag_attributes", QString::number(sample.attribute_tag.attributes)},
        {"reparse_tag", QString::number(sample.attribute_tag.reparse_tag)}};
}
bool windows_flat_mtime(const test::WindowsSourceMetadataSample& sample, QString* output) {
    constexpr std::int64_t unix_epoch = 116444736000000000;
    if (sample.basic.last_write_time < unix_epoch) return false;
    const auto milliseconds = static_cast<quint64>(sample.basic.last_write_time - unix_epoch) / 10000;
    if (milliseconds > static_cast<quint64>(std::numeric_limits<qint64>::max()) / 1000000) return false;
    // Match the existing private-copy mtime field's millisecond precision;
    // the exact native 100 ns write/change times are separately persisted.
    *output = QString::number(milliseconds * 1000000);
    return true;
}
bool copy_windows_flat_source(test::WindowsFlatSource& source, const QString& directory,
        const QJsonObject& prepare, quint64 max_file_bytes, quint64 max_bytes,
        const std::atomic<bool>& cancelled, const StorageCheckpoint& storage,
        QFile& records, QFile& exclusions, QJsonObject& category_files, QJsonObject& category_bytes,
        std::atomic<quint64>& files, std::atomic<quint64>& total_bytes,
        std::atomic<quint64>& excluded, QString* error) {
    test::WindowsFlatStatus status;
    test::WindowsFlatEntry entry;
    const auto rules = core::default_exclusion_rules();
    QByteArray buffer(256 * 1024, '\0');
    while (source.next(entry, status)) {
        if (cancelled) return reject(error, QStringLiteral("初始化已取消。"));
        const auto path = QString::fromUtf16(entry.name.data(), static_cast<qsizetype>(entry.name.size()));
        const auto relative = path.toUtf8().toStdString();
        if (core::is_excluded(relative, rules)) {
            ++excluded;
            QString reason;
            for (const auto& rule : rules) if (core::is_excluded(relative, {rule})) { reason = QString::fromStdString(rule.pattern); break; }
            const auto line = QJsonDocument(QJsonObject{{"path", path}, {"rule", reason}, {"reason", "rebuildable_or_local_metadata"}}).toJson(QJsonDocument::Compact) + '\n';
            if (!storage(QStringLiteral("exclusion_metadata"), static_cast<quint64>(line.size())) ||
                exclusions.write(line) != line.size()) return reject(error, QStringLiteral("无法保存初始化排除说明、已取消或空间不足。"));
            continue;
        }
        if (!NativeBootstrapSource::valid_relative_path(path) || entry.directory)
            return reject(error, QStringLiteral("平铺初始化候选不支持此路径或子目录：%1").arg(path));
        if (!prepare["categories"].toArray().contains(category(path)))
            return reject(error, QStringLiteral("无法证明所选类别与其他资料独立，请明确批准包含 %1 的完整范围：%2").arg(category(path), path));
        if (!source.open_file(status)) return reject(error, QStringLiteral("初始化源句柄不可用或内容变化：%1").arg(path));
        const auto* observed = source.opened_metadata();
        if (!observed) return reject(error, QStringLiteral("初始化源元数据不可用：%1").arg(path));
        const auto before = *observed;
        QString mtime;
        if (!windows_flat_mtime(before, &mtime)) return reject(error, QStringLiteral("初始化源时间戳不受支持：%1").arg(path));
        const auto size = static_cast<quint64>(before.standard.end_of_file);
        if (size > max_file_bytes || total_bytes.load() > max_bytes || size > max_bytes - total_bytes.load())
            return reject(error, QStringLiteral("初始化内容超过独立容量上限。"));
        const auto key = path_key(relative);
        const auto keys = QDir(directory).filePath("keys/" + key.left(2));
        if (!QDir().mkpath(keys)) return reject(error, QStringLiteral("初始化索引存储失败。"));
        QFile keyfile(QDir(keys).filePath(key));
        if (!keyfile.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return reject(error, QStringLiteral("初始化路径冲突或索引不可写：%1").arg(path));
        if (!storage(QStringLiteral("payload"), size))
            return reject(error, QStringLiteral("初始化已取消或电脑端快照可用空间不足，原资料未修改。"));
        const auto blob_path = object_path(directory, relative);
        if (!QDir().mkpath(QFileInfo(blob_path).absolutePath())) return reject(error, QStringLiteral("无法创建初始化快照目录。"));
        QSaveFile blob(blob_path); blob.setDirectWriteFallback(false);
        if (!blob.open(QIODevice::WriteOnly)) return reject(error, QStringLiteral("无法写入初始化快照。"));
        core::Sha256 hash;
        quint64 read = 0;
        for (;;) {
            if (cancelled) return reject(error, QStringLiteral("初始化已取消。"));
            const auto count = source.read(std::span<char>(buffer.data(), static_cast<std::size_t>(buffer.size())), status);
            if (status.code != test::WindowsFlatError::None || count > size - read)
                return reject(error, QStringLiteral("初始化源内容变化：%1").arg(path));
            if (!count) break;
            if (blob.write(buffer.constData(), static_cast<qint64>(count)) != static_cast<qint64>(count))
                return reject(error, QStringLiteral("电脑端快照空间不足或写入失败。"));
            hash.update(buffer.constData(), count); read += static_cast<quint64>(count);
        }
        if (read != size || !source.finish(status))
            return reject(error, QStringLiteral("初始化源内容变化：%1").arg(path));
        QJsonObject item{{"path", path}, {"size_bytes", QString::number(size)},
            {"digest", "sha256:" + QString::fromStdString(core::to_lower_hex(hash.finish()))},
            {"category", category(path)}, {"object_id", QString::fromStdString(core::sha256_hex(relative))}, {"entry_id", "0"}};
        QJsonObject stamp_object = item;
        stamp_object["kind"] = "file";
        stamp_object["mtime_ns"] = mtime;
        stamp_object["windows_flat_observation"] = windows_flat_stamp(before);
        stamp_object["windows_flat_ordinal"] = QString::number(files.load());
        const auto stamp = QJsonDocument(stamp_object).toJson(QJsonDocument::Compact);
        if (stamp.size() > 32768 || !storage(QStringLiteral("file_metadata"), static_cast<quint64>(stamp.size()) + 32768) ||
            keyfile.write(stamp) != stamp.size() || !keyfile.flush() || !blob.commit() ||
            !QFile::setPermissions(blob_path, QFile::ReadOwner))
            return reject(error, QStringLiteral("初始化快照或元数据保存失败。"));
        const auto category_name = category(path);
        category_files[category_name] = QString::number(category_files[category_name].toString().toULongLong() + 1);
        category_bytes[category_name] = QString::number(category_bytes[category_name].toString().toULongLong() + size);
        const auto line = QJsonDocument(item).toJson(QJsonDocument::Compact) + '\n';
        if (line.size() >= 32768 || records.write(line) != line.size()) return reject(error, QStringLiteral("初始化索引存储失败。"));
        ++files; total_bytes += size;
    }
    return (status.code == test::WindowsFlatError::None && !cancelled) ||
        reject(error, QStringLiteral("初始化源枚举失败或已取消。"));
}
bool verify_windows_flat_source(test::WindowsFlatSource& source, const QString& directory,
        quint64 expected_files, quint64 expected_directories, const std::atomic<bool>& cancelled) {
    if (cancelled || expected_directories != 0 || expected_files > kWindowsFlatCopyMaximumEntries) return false;
    test::WindowsFlatStatus status;
    if (!source.restart(status)) return false;
    test::WindowsFlatEntry entry;
    const auto rules = core::default_exclusion_rules();
    QByteArray buffer(256 * 1024, '\0');
    // Native directory enumeration can repeat an entry during concurrent
    // changes. Enforce once-only membership without retaining names or any
    // successful observation. At most 125000 bytes, one bit per copied file.
    std::vector<unsigned char> verified(static_cast<std::size_t>((expected_files + 7) / 8), 0);
    quint64 files = 0;
    while (source.next(entry, status)) {
        if (cancelled) return false;
        const auto path = QString::fromUtf16(entry.name.data(), static_cast<qsizetype>(entry.name.size()));
        const auto relative = path.toUtf8().toStdString();
        if (core::is_excluded(relative, rules)) continue;
        if (!NativeBootstrapSource::valid_relative_path(path) || entry.directory || ++files > expected_files) return false;
        const auto key = path_key(relative);
        // This is a private on-disk stamp, never a source pathname reopen. The
        // independent private-stamp candidate does not change this code path.
        QFile stamp(QDir(directory).filePath("keys/" + key.left(2) + "/" + key));
        if (!stamp.open(QIODevice::ReadOnly) || stamp.size() > 32768) return false;
        const auto bytes = stamp.read(32769);
        if (bytes.size() > 32768 || !stamp.atEnd() || stamp.error() != QFileDevice::NoError) return false;
        const auto expected = QJsonDocument::fromJson(bytes).object();
        if (expected["path"].toString() != path || expected["kind"] != "file") return false;
        bool valid_ordinal = false;
        const auto ordinal_text = expected["windows_flat_ordinal"].toString();
        const auto ordinal = ordinal_text.toULongLong(&valid_ordinal);
        if (!valid_ordinal || ordinal >= expected_files || QString::number(ordinal) != ordinal_text) return false;
        const auto byte = static_cast<std::size_t>(ordinal / 8);
        const auto bit = static_cast<unsigned char>(1u << (ordinal % 8));
        if ((verified[byte] & bit) != 0 || !source.open_file(status)) return false;
        const auto* observed = source.opened_metadata();
        if (!observed) return false;
        QString mtime;
        if (!windows_flat_mtime(*observed, &mtime) || expected["mtime_ns"].toString() != mtime ||
            expected["windows_flat_observation"].toObject() != windows_flat_stamp(*observed)) return false;
        bool valid_size = false;
        const auto size = expected["size_bytes"].toString().toULongLong(&valid_size);
        if (!valid_size || size != static_cast<quint64>(observed->standard.end_of_file)) return false;
        core::Sha256 hash; quint64 read = 0;
        for (;;) {
            if (cancelled) return false;
            const auto count = source.read(std::span<char>(buffer.data(), static_cast<std::size_t>(buffer.size())), status);
            if (status.code != test::WindowsFlatError::None || count > size - read) return false;
            if (!count) break;
            hash.update(buffer.constData(), count); read += static_cast<quint64>(count);
        }
        if (read != size || !source.finish(status) ||
            "sha256:" + QString::fromStdString(core::to_lower_hex(hash.finish())) != expected["digest"].toString()) return false;
        verified[byte] |= bit;
    }
    return status.code == test::WindowsFlatError::None && !cancelled && files == expected_files;
}
#endif
// Detect ordinary concurrent additions, removals and writes. This is deliberately
// not described as a transactional point-in-time snapshot: live applications
// still require a separately established stop-writing or OS snapshot lease.
bool verify_source_tree(const NativeShareMapping& mapping, const QString& directory,
                        quint64 expected_files, quint64 expected_directories,
                        std::atomic<bool>& cancelled) {
    namespace fs = std::filesystem;
    if (cancelled) return false;
#if defined(STSYNC_WINDOWS_STAMP_COPY_CANDIDATE)
    test::WindowsStampStatus stamp_status;
    // Borrow only within this synchronous verification scope. The worker owns
    // the atomic and outlives this function; the reader cannot escape the scope.
    const auto cancellation = std::shared_ptr<std::atomic_bool>(&cancelled, [](std::atomic_bool*) noexcept {});
    auto stamp_reader = test::WindowsStampReader::open(
        path_from_utf8(directory.toUtf8().toStdString()).make_preferred().wstring(), stamp_status, cancellation);
    if (!stamp_reader) return false;
    // All return/exception paths destroy the reader before the outer worker's
    // IncompleteSnapshotCleanup can rename/delete its pinned private directories.
#endif
    std::error_code ec;
    const auto root = path_from_utf8(mapping.root_path.toUtf8().toStdString());
    fs::recursive_directory_iterator it(root, fs::directory_options::none, ec), end;
    quint64 files = 0, directories = 0;
    while (!ec && it != end) {
        if (cancelled) return false;
        const auto relative = detail::bootstrap_relative_path_utf8(it->path(), root);
        if (core::is_excluded(relative, core::default_exclusion_rules())) it.disable_recursion_pending();
        else {
            const auto path = QString::fromStdString(relative);
            if (it.depth() >= 64 || !safe_path(mapping.root_path, path)) return false;
            const auto status = it->symlink_status(ec); if (ec) return false;
            if (fs::is_regular_file(status) || fs::is_directory(status)) {
                const auto key = path_key(relative);
#if defined(STSYNC_WINDOWS_STAMP_COPY_CANDIDATE)
                std::string stamp_bytes;
                if (!stamp_reader->read(key.toStdString(), stamp_bytes, stamp_status)) return false;
                const auto expected = QJsonDocument::fromJson(
                    QByteArray(stamp_bytes.data(), static_cast<qsizetype>(stamp_bytes.size()))).object();
#else
                QFile stamp(QDir(directory).filePath("keys/" + key.left(2) + "/" + key));
                if (!stamp.open(QIODevice::ReadOnly) || stamp.size() > 32768) return false;
                const auto expected = QJsonDocument::fromJson(stamp.readAll()).object();
#endif
                if (expected["path"].toString() != path) return false;
                if (fs::is_directory(status)) {
                    // Membership plus the final count catches renames, new
                    // directories and removals even without transferred files.
                    if (expected["kind"] != "directory" || ++directories > expected_directories ||
                        fs::is_empty(it->path(), ec) || ec) return false;
                    it.increment(ec);
                    continue;
                }
                if (expected["kind"] != "file" || ++files > expected_files) return false;
                QFile file(QDir(mapping.root_path).filePath(path));
                if (!file.open(QIODevice::ReadOnly)) return false;
                const auto size = expected["size_bytes"].toString().toULongLong();
                if (static_cast<quint64>(file.size()) != size) return false;
                core::Sha256 hash; quint64 read = 0;
                while (!file.atEnd()) {
                    if (cancelled) return false;
                    const auto bytes = file.read(256 * 1024);
                    if (bytes.isEmpty() || static_cast<quint64>(bytes.size()) > size - read) return false;
                    hash.update(bytes.constData(), static_cast<std::size_t>(bytes.size())); read += static_cast<quint64>(bytes.size());
                }
                if (read != size || "sha256:" + QString::fromStdString(core::to_lower_hex(hash.finish())) != expected["digest"].toString()) return false;
            } else return false;
        }
        it.increment(ec);
    }
    return !cancelled && !ec && files == expected_files && directories == expected_directories;
}
#endif
bool read_record(const QString& dir, quint64 index, QJsonObject* object) {
    QFile offsets(QDir(dir).filePath("offsets"));
    QFile records(QDir(dir).filePath("records"));
    if (!offsets.open(QIODevice::ReadOnly) || !records.open(QIODevice::ReadOnly) ||
        index >= static_cast<quint64>(offsets.size() / 21) || !offsets.seek(static_cast<qint64>(index * 21))) return false;
    bool ok = false;
    const quint64 offset = offsets.read(21).trimmed().toULongLong(&ok);
    if (!ok || !records.seek(static_cast<qint64>(offset))) return false;
    const auto line = records.readLine(32768);
    if (!line.endsWith('\n')) return false;
    const auto doc = QJsonDocument::fromJson(line);
    if (!doc.isObject()) return false;
    *object = doc.object();
    return true;
}
}
struct NativeBootstrapSource::Work {
    NativeShareMapping mapping;
    QString snapshot, directory, error;
    QJsonObject prepare;
    NativeBootstrapSource::ResourceFeed resource_feed;
    std::shared_ptr<QString> resource_error;
    std::shared_ptr<std::atomic_bool> capture_cancel;
    std::function<bool()> resource_current;
    bool native_capture = false;
    QByteArray browser_state;
    QJsonObject browser_state_metadata;
    std::shared_ptr<ManagedSnapshotVerifier> program_verifier;
    bool program_verified{false};
    QPointer<ManagedLiveSourceHold> capture_hold;
    std::string capture_binding;
    std::optional<snapshot::SourceDirectoryIdentity> capture_identity;
    std::chrono::steady_clock::time_point capture_deadline, committed_at;
    std::shared_ptr<std::atomic_bool> helper_exited_ok, capture_sealed;
    std::shared_ptr<const ManagedLiveSourceHold::CaptureSeal> seal;
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
    std::function<void(const QString&)> before_source_verification;
    std::function<bool(const QString&, const QString&, quint64)> storage_checkpoint;
    std::function<void(const QString&)> before_completion_claim, after_completion_claim;
#endif
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
    bool windows_flat_source{false};
#endif
    std::unique_ptr<QLockFile> lease;
    quint64 max_bytes{0}, max_file_bytes{0};
    std::atomic<bool> cancelled{false}, done{false};
    // One nonblocking linearization point: cancellation wins before Claiming;
    // after Claiming, completion owns the short final atomic-file operation.
    // This is only private-copy completion, never publication authority.
    enum class Completion { Open, Cancelled, Claiming, Committed, Failed };
    std::atomic<Completion> completion{Completion::Open};
    std::atomic<quint64> entries{0}, bytes{0}, excluded{0};
};
NativeBootstrapSource::NativeBootstrapSource(QString directory) : m_directory(std::move(directory)) {
    const auto canonical = QFileInfo(m_directory).canonicalFilePath();
    m_directory = canonical.isEmpty() ? QDir(m_directory).absolutePath() : canonical;
}
NativeBootstrapSource::~NativeBootstrapSource() {
    cancel();
    if (m_thread.joinable()) {
        auto thread = std::make_shared<std::thread>(std::move(m_thread));
        const auto work = m_work;
        const bool discard = m_discard_requested;
        QThreadPool::globalInstance()->start([thread, work, discard] {
            thread->join();
            if (discard && work) remove_owned_snapshot(work->directory);
        });
        m_work.reset();
    }
    if(m_discard_requested) { QString ignored; discard_current_private_index(&ignored); }
}
void NativeBootstrapSource::cancel() {
    if (!m_work) return;
    // Explicit cancellation revokes even a previously committed private copy.
    m_work->cancelled=true;
    if(m_work->capture_cancel)m_work->capture_cancel->store(true);
    auto expected = Work::Completion::Open;
    if (m_work->completion.compare_exchange_strong(expected, Work::Completion::Cancelled)) {
        m_work->cancelled = true;
        if(m_work->capture_cancel) m_work->capture_cancel->store(true);
    }
}
bool NativeBootstrapSource::discard_current_private_index(QString* error) {
    m_discard_requested=true;
    if(!m_work) {m_discard_requested=false;return true;}
    cancel();
    if(!m_work->done) return reject(error, QStringLiteral("初始化工作线程尚未结束，保留活动目录。"));
    if(m_thread.joinable()) m_thread.join();
    const auto directory=m_work->directory;
    if(m_work->snapshot.isEmpty() || directory!=QDir(m_directory).filePath(m_work->snapshot) ||
       QFileInfo(m_directory).canonicalFilePath()!=m_directory)
        return reject(error, QStringLiteral("私有索引归属无法核对，未删除。"));
    const auto root = m_directory;
    const auto snapshot = m_work->snapshot;
    QThreadPool::globalInstance()->start([root, snapshot, directory] {
        QLockFile lease(QDir(root).filePath("lease-" + snapshot + ".lock"));
        lease.setStaleLockTime(0);
        if (lease.tryLock(0)) remove_owned_snapshot(directory);
    });
    m_work.reset();m_discard_requested=false;
    return true;
}
bool NativeBootstrapSource::busy() const { return m_work && !m_work->done; }
QString NativeBootstrapSource::snapshot() const { return m_work ? m_work->snapshot : QString{}; }
bool NativeBootstrapSource::cleanup_incomplete(QString* error) {
    const auto canonical = QFileInfo(m_directory).canonicalFilePath();
    if (canonical.isEmpty() || canonical != m_directory) return reject(error, QStringLiteral("初始化索引位置无法安全核对。"));
    QLockFile cleanup_lock(QDir(m_directory).filePath("cleanup.lock")); cleanup_lock.setStaleLockTime(0);
    if (!cleanup_lock.tryLock(0)) return true;
    QDirIterator jobs(m_directory, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    while (jobs.hasNext()) {
        jobs.next(); const auto name = jobs.fileName();
        if (QUuid(name).isNull() || QUuid(name).toString(QUuid::WithoutBraces) != name) continue;
        const auto directory = QDir(m_directory).filePath(name);
        if (QFileInfo(directory).canonicalFilePath() != directory || QFileInfo::exists(QDir(directory).filePath("complete.json"))) continue;
        QFile owner(QDir(directory).filePath("owner.json"));
        if (!owner.open(QIODevice::ReadOnly) || owner.size() > 4096) continue;
        const auto record = QJsonDocument::fromJson(owner.readAll()).object(); owner.close();
        if (record["kind"] != "stsync-bootstrap-private-copy-v2" || record["snapshot_id"].toString() != name) continue;
        QLockFile lease(QDir(m_directory).filePath("lease-" + name + ".lock")); lease.setStaleLockTime(0);
        if (!lease.tryLock(0)) continue;
        if (!remove_owned_snapshot(directory)) return reject(error, QStringLiteral("旧初始化临时副本未能清理，请检查权限与空间；原资料未修改。"));
    }
    return true;
}
bool NativeBootstrapSource::authorize_publication(ManagedSourcePause& pause, const NativeShareMapping& mapping,
                                                  const QJsonObject& prepare, QString* error) const {
    const auto receipt = pause.receipt();
    if (!receipt || !receipt->valid()) return reject(error, QStringLiteral("受控停止租约已失效，未创建或发布初始化副本。"));
    const auto& binding = receipt->binding();
    if (!prepare["job_id"].isString() || prepare["job_id"].toString() != binding.task_id)
        return reject(error, QStringLiteral("初始化作业与停止租约不匹配。"));
    if (!mapping.active || mapping.peer.isEmpty() || mapping.mapping_id.isEmpty() || mapping.root_id.isEmpty() ||
        mapping.grant_token.isEmpty() || mapping.authorized_ns <= 0 ||
        QFileInfo(mapping.root_path).canonicalFilePath() != mapping.root_path ||
        prepare["mapping_id"].toString() != mapping.mapping_id || prepare["root_id"].toString() != mapping.root_id)
        return reject(error, QStringLiteral("初始化共享授权范围不匹配或缺少有效授权代次。"));
    if (!prepare["source_relative"].isString()) return reject(error, QStringLiteral("初始化来源范围无效。"));
    const auto relative = prepare["source_relative"].toString();
    if (!relative.isEmpty() && !safe_path(mapping.root_path, relative))
        return reject(error, QStringLiteral("初始化来源路径不可安全核对。"));
    const auto source = relative.isEmpty() ? mapping.root_path : QDir(mapping.root_path).filePath(relative);
    if (!QFileInfo(source).isDir() || QFileInfo(source).canonicalFilePath() != source || source != binding.before.source_root)
        return reject(error, QStringLiteral("初始化来源与受控实例目录不匹配。"));
    // This first layout cannot represent a separate or unresolved data root.
    if (binding.before.data_root.isEmpty() || binding.before.data_root != QDir(source).filePath("data"))
        return reject(error, QStringLiteral("独立资料目录尚未纳入初始化布局，未复制可能不完整的范围。"));
    const auto staging = prospective_canonical_path(m_directory);
    if (staging.isEmpty() || staging.compare(mapping.root_path, Qt::CaseInsensitive) == 0 ||
        staging.startsWith(mapping.root_path + '/', Qt::CaseInsensitive) ||
        mapping.root_path.startsWith(staging + '/', Qt::CaseInsensitive))
        return reject(error, QStringLiteral("初始化临时目录必须与共享范围完全分离。"));
    // Never upgrade a managed-main-process receipt, persisted complete.json,
    // filesystem permissions or a boolean into a whole-source freeze proof.
    // A system snapshot alone does not establish application consistency.
    // A future issuer must also hold the copy lifetime and drain it before
    // releasing maintenance. The validation copy engine is not used here.
    return reject(error, QStringLiteral("外部写入影响尚未排除，应用资料保存一致性也未验证。停止酒馆或创建系统快照都不能单独证明全部资料已保存；未创建或发布初始化副本。"));
}
bool NativeBootstrapSource::start(ManagedSourcePause& pause, const NativeShareMapping& mapping,
                                  const QJsonObject& prepare, QString* error) {
    return authorize_publication(pause, mapping, prepare, error);
}
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
bool NativeBootstrapSource::build_validation_copy(const NativeShareMapping& mapping, const QJsonObject& prepare, QString* error) {
    return build_private_index(mapping, prepare, std::move(m_resource_feed), error);
}
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
bool NativeBootstrapSource::build_validation_copy_impl(const NativeShareMapping& mapping, const QJsonObject& prepare,
                                                      QString* error, bool windows_flat_source) {
    return build_private_index(mapping, prepare, std::move(m_resource_feed), error, windows_flat_source);
}
#endif
#endif
bool NativeBootstrapSource::start_captured(ManagedLiveSourceHold& hold, const NativeShareMapping& mapping,
        const QJsonObject& prepare, const QString& recovery_parent_path, QString* error,
        std::shared_ptr<PreparedOwnedHelper> prepared_helper) {
    if(QThread::currentThread()!=hold.thread() || busy())
        return reject(error, QStringLiteral("捕获必须从持有会话所属线程发起且不能重复。"));
    if(prepare["version"].toInt()!=2 || prepare["tree_policy"]!="preserve-dependencies-v1" ||
       !prepare["source_relative"].isString() || !prepare["source_relative"].toString().isEmpty() ||
       !hold.helper_capture_matches(mapping,prepare))
        return reject(error, QStringLiteral("捕获版本、完整根范围或实际持有授权不匹配。"));
    const auto categories=prepare["categories"].toArray();
    if(categories.size()!=4 || !categories.contains("source") || !categories.contains("user_data") ||
       !categories.contains("plugins") || !categories.contains("other"))
        return reject(error, QStringLiteral("完整树捕获必须包含全部资料类别。"));
    const auto source=QFileInfo(mapping.root_path).canonicalFilePath();
    const auto recovery=QFileInfo(recovery_parent_path).canonicalFilePath();
    const auto staging=prospective_canonical_path(m_directory);
    const auto overlaps=[](const QString& a,const QString& b) {
        return a.compare(b,Qt::CaseInsensitive)==0 || a.startsWith(b+'/',Qt::CaseInsensitive) ||
            b.startsWith(a+'/',Qt::CaseInsensitive);
    };
    if(source.isEmpty() || source!=mapping.root_path || recovery.isEmpty() || recovery!=recovery_parent_path ||
       !QFileInfo(recovery).isDir() || staging.isEmpty() || overlaps(source,recovery) || overlaps(source,staging) || overlaps(recovery,staging))
        return reject(error, QStringLiteral("捕获来源、恢复目录和暂存范围无法安全核对。"));
    const auto binding=hold.helper_capture_binding();
    const auto identity=hold.helper_source_identity(binding);
    if(binding.empty() || !identity) return reject(error, QStringLiteral("实际持有来源身份不可用。"));
    const auto browser_state=hold.helper_browser_state(binding);
    if(!browser_state || browser_state->isEmpty() || browser_state->size()>8*1024*1024)
        return reject(error,QStringLiteral("实际持有的浏览器状态不存在或超限。"));
    const auto program_verifier=hold.helper_program_verifier(binding);
    if(!program_verifier)return reject(error,QStringLiteral("捕获前程序保护与完整核验清单不可用。"));
    OwnedHelperProcess::Options options;
    options.prepared=std::move(prepared_helper);
    options.diagnostic_transport_enabled=true; options.capture_tree_enabled=true;
    options.binding=binding;
    const auto deadline=hold.helper_capture_deadline(binding);
    if(!deadline) return reject(error, QStringLiteral("原始持有窗口已失效，不能续期捕获。"));
    options.deadline=*deadline;
    options.executable=path_from_utf8(QDir(QCoreApplication::applicationDirPath()).filePath(
        QStringLiteral("stsync_owned_helper_diagnostic.exe")).toUtf8().toStdString());
    // Wire budgets are canonical decimal strings, shared with the index builder
    // and Android's Scope encoder. Numeric JSON here would reject real prepares.
    bool total_ok=false,file_ok=false;
    const auto requested_total=prepare["max_bytes"].toString().toULongLong(&total_ok);
    const auto requested_file=prepare["max_file_bytes"].toString().toULongLong(&file_ok);
    if(!total_ok||!file_ok||!requested_total||!requested_file||requested_file>requested_total||
       QString::number(requested_total)!=prepare["max_bytes"].toString()||
       QString::number(requested_file)!=prepare["max_file_bytes"].toString())
        return reject(error,QStringLiteral("完整捕获必须使用明确的整数接收预算。"));
    const auto total_budget=std::min<quint64>(requested_total,8ULL*1024*1024*1024);
    const auto file_budget=std::min<quint64>(requested_file,1024ULL*1024*1024);
    const auto sidecar_bytes=static_cast<quint64>(browser_state->size());
    if(total_budget<=sidecar_bytes || file_budget<sidecar_bytes)
        return reject(error,QStringLiteral("协商预算无法容纳浏览器状态和完整来源。"));
    snapshot::SnapshotCaptureBudget budget;
    budget.max_bytes=total_budget-sidecar_bytes;
    budget.max_file_bytes=std::min<quint64>(file_budget,budget.max_bytes);
    budget.max_entries=99999; // Reserve the separately authenticated sidecar.
    budget.max_metadata_bytes=32ULL*1024*1024-1024;
    if(!budget.valid())return reject(error,QStringLiteral("完整捕获预算无效。"));
    // Canonical Qt paths use '/'. Native held-handle traversal requires the
    // platform separator; all lexical, no-reparse and private ACL checks remain.
    const auto job=make_native_capture_job(path_from_utf8(source.toUtf8().toStdString()),
        path_from_utf8(recovery.toUtf8().toStdString()),budget);
    auto capture_cancel=std::make_shared<std::atomic_bool>(false);
    const auto custody=hold.prepare_helper_lifecycle(binding,options.deadline);
    if(!custody) return reject(error, QStringLiteral("无法保留实际持有任务的辅助进程生命周期。"));
    try {
    const auto helper_exited_ok=std::make_shared<std::atomic_bool>(false);
    const auto capture_sealed=std::make_shared<std::atomic_bool>(false);
    const auto current=[custody,capture_cancel,capture_sealed] {
        return !capture_cancel->load() && (capture_sealed->load() || !custody->cancelled());
    };
    const QPointer<ManagedLiveSourceHold> point_hold(&hold);
    const auto browser_digest=QStringLiteral("sha256:")+QString::fromLatin1(
        QCryptographicHash::hash(*browser_state,QCryptographicHash::Sha256).toHex());
    const auto qualify_point=[point_hold,mapping,prepare,binding,identity=*identity,browser_digest,
                              deadline=*deadline,current,capture_cancel](std::string_view receipt) {
        if(!snapshot_point_matches_source(receipt,identity))return false;
        const std::string wire(receipt);auto active=std::make_shared<std::atomic_bool>(true);
        while(current()&&std::chrono::steady_clock::now()<deadline) {
            auto result=std::make_shared<std::atomic_int>(-1);
            if(!point_hold||!QMetaObject::invokeMethod(point_hold,[=] {
                if(!active->load()||capture_cancel->load()||!point_hold||
                   std::chrono::steady_clock::now()>=deadline){result->store(2);return;}
                QString why;
                if(point_hold->seal_recheck_pending(binding)){result->store(0);return;}
                if(!point_hold->request_seal_recheck(binding,&why)){result->store(2);return;}
                if(point_hold->seal_recheck_pending(binding)){result->store(0);return;}
                result->store(point_hold->qualify_snapshot_point(mapping,prepare,binding,identity,
                    browser_digest,wire,&why)?1:2);
            },Qt::QueuedConnection)){active->store(false);return false;}
            while(result->load()==-1&&current()&&std::chrono::steady_clock::now()<deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            const auto outcome=result->load();
            if(outcome==1){active->store(false);return true;}
            if(outcome!=0){active->store(false);capture_cancel->store(true);return false;}
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        active->store(false);capture_cancel->store(true);return false;
    };
    const auto resource_error=std::make_shared<QString>();
    const ResourceFeed feed=[options,custody,job,identity=*identity,current,helper_exited_ok,qualify_point,resource_error](const auto& accept) {
        std::string helper_error;
        auto helper=OwnedHelperProcess::start_held_capture(options,custody,job,identity,current,helper_error);
        const bool success=helper && current() && helper->pump_captured_tree(accept,qualify_point,&helper_error) && current();
        if(!success)*resource_error=QString::fromStdString(helper_error.empty()?"capture-authority-invalidated":helper_error).left(256);
        helper_exited_ok->store(success);return success;
    };
    // Private bytes and a completed index are not a publication permit. The
    // session must retain the real holder and check its separate gate per send.
    if(!build_private_index(mapping,prepare,feed,error,false,capture_cancel,current,true,*browser_state,program_verifier,resource_error)) {
        capture_cancel->store(true); hold.cancel(); return false;
    }
    m_work->capture_hold=&hold;m_work->capture_binding=binding;m_work->capture_identity=identity;
    m_work->capture_deadline=*deadline;m_work->helper_exited_ok=helper_exited_ok;m_work->capture_sealed=capture_sealed;
    return true;
    } catch(const std::exception&) {
        capture_cancel->store(true); hold.cancel();
        return reject(error, QStringLiteral("捕获作业准备失败，未保留来源持有。"));
    }
}
bool NativeBootstrapSource::captured_browser_state(const NativeShareMapping& mapping,
        const QString& snapshot, QJsonObject* output, QString* error) const {
    if(output)*output={};
    if(!output || !m_work || !m_work->native_capture || !m_work->done ||
       m_work->completion.load()!=Work::Completion::Committed || m_work->cancelled ||
       !m_work->error.isEmpty() || !m_work->resource_current || !m_work->resource_current() ||
       m_work->snapshot!=snapshot || !mapping.active ||
       m_work->mapping.peer!=mapping.peer || m_work->mapping.mapping_id!=mapping.mapping_id ||
       m_work->mapping.root_id!=mapping.root_id || m_work->mapping.root_path!=mapping.root_path ||
       m_work->mapping.authorized_ns!=mapping.authorized_ns || m_work->mapping.grant_token!=mapping.grant_token ||
       m_work->browser_state_metadata.isEmpty() ||
       (m_work->seal && (!m_work->capture_hold || !m_work->capture_hold->seal_current(
            m_work->seal,mapping,m_work->prepare,snapshot))))
        return reject(error,QStringLiteral("浏览器状态必须来自当前已完成的实际捕获与同一授权。"));
    *output=m_work->browser_state_metadata;
    return true;
}
NativeBootstrapSource::SealStatus NativeBootstrapSource::poll_captured_seal(ManagedLiveSourceHold& hold,
        const NativeShareMapping& mapping,const QJsonObject& prepare,QString* error) {
    const auto rejected=[&](const QString& reason){reject(error,reason);return SealStatus::Rejected;};
    if(QThread::currentThread()!=hold.thread()||!m_work||!m_work->native_capture||
       m_work->capture_hold!=&hold||m_work->cancelled||!m_work->error.isEmpty()||
       m_work->prepare!=prepare||!same_native_share_grant(m_work->mapping,mapping))
        return rejected(QStringLiteral("封存作业或授权身份不匹配。"));
    if(m_work->seal)return hold.seal_current(m_work->seal,mapping,prepare,m_work->snapshot)?SealStatus::Ready:
        rejected(QStringLiteral("已封存副本的独立资格已撤销。"));
    if(!m_work->done)return SealStatus::Pending;
    if(m_work->completion.load()!=Work::Completion::Committed||!m_work->program_verified||!m_work->helper_exited_ok||
       !m_work->helper_exited_ok->load()||!m_work->capture_identity||!m_work->capture_sealed||
       !m_work->resource_current||!m_work->resource_current()||m_work->browser_state_metadata.isEmpty())
        return rejected(QStringLiteral("实际快照复制尚未完整封存并确认辅助进程成功退出。"));
    const auto seal=hold.seal_capture(m_work->snapshot,mapping,prepare,m_work->capture_binding,
        *m_work->capture_identity,m_work->browser_state_metadata["sha256"].toString(),
        m_work->committed_at,m_work->capture_deadline,error);
    if(!seal)return SealStatus::Rejected;
    m_work->seal=seal;m_work->capture_sealed->store(true);
    return SealStatus::Ready;
}
bool NativeBootstrapSource::authorize_captured_publication(ManagedLiveSourceHold& hold,
        const NativeShareMapping& mapping, const QJsonObject& prepare, QString* error) const {
    if(!m_work||m_work->capture_hold!=&hold||!m_work->native_capture||!m_work->done||!m_work->program_verified||
       m_work->completion.load()!=Work::Completion::Committed||m_work->cancelled||
       !m_work->error.isEmpty()||!m_work->seal||!hold.seal_current(m_work->seal,mapping,prepare,m_work->snapshot))
        return reject(error,QStringLiteral("尚无同作业、同授权且未撤销的完整封存资格。"));
    return hold.authorize_publication(error);
}
bool NativeBootstrapSource::start_stopped_directory(const NativeShareMapping& mapping,
        const QJsonObject& prepare, std::function<bool()> stopped_current, QString* error) {
    const QFileInfo root(mapping.root_path);
    if (!stopped_current || !stopped_current())
        return reject(error, QStringLiteral("desktop_not_stopped"));
    if (!root.isDir() || root.isSymLink() || root.canonicalFilePath() != mapping.root_path ||
        !prepare["source_relative"].toString().isEmpty() || prepare["version"].toInt() != 2)
        return reject(error, QStringLiteral("停服捕获需要规范的完整实例目录与 v2 请求。"));
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    const auto current = [cancelled, stopped_current] { return !cancelled->load() && stopped_current(); };
    const auto resource_error = std::make_shared<QString>();
    const auto feed = [mapping, current, resource_error](const snapshot::copy_detail::ResourceEmit& emit_chunk) {
        QString active_path;
        snapshot::copy_detail::TreeResourceWriter writer(emit_chunk);
        struct ItemMeta {
            QString absolute;
            QString relative;
            std::string utf8_name;
            bool is_dir = false;
            qint64 size = 0;
            QDateTime modified;
        };
        QVector<ItemMeta> items;
        QStringList pending{mapping.root_path};
        const auto rules = core::default_exclusion_rules();
        while (!pending.isEmpty()) {
            const auto directory = pending.takeLast();
            active_path = QDir(mapping.root_path).relativeFilePath(directory);
            if (!QFileInfo(directory).isReadable()) {
                *resource_error = active_path + QStringLiteral("：目录无法读取");
                return false;
            }
            QDirIterator iterator(directory, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
            while (iterator.hasNext()) {
                if (!current()) {
                    *resource_error = QStringLiteral("任务已取消或停止状态已失效");
                    return false;
                }
                const auto absolute = iterator.next();
                const auto relative = QDir(mapping.root_path).relativeFilePath(absolute);
                active_path = relative;
                const auto name = relative.toUtf8().toStdString();
                if (core::is_excluded(name, rules)) continue;
                *resource_error = relative + QStringLiteral("：读取、写入失败或来源内容已变化");
                if (iterator.fileInfo().isSymLink() || iterator.fileInfo().isJunction()) {
                    *resource_error = relative + QStringLiteral("：不支持符号链接或目录联接");
                    return false;
                }
                if (!safe_path(mapping.root_path, relative)) return false;
                const QFileInfo info(absolute);
                if (info.isDir()) {
                    pending.append(absolute);
                    items.push_back({absolute, relative, name, true, 0, info.lastModified()});
                } else if (info.isFile()) {
                    items.push_back({absolute, relative, name, false, info.size(), info.lastModified()});
                } else {
                    *resource_error = relative + QStringLiteral("：不支持的特殊文件");
                    return false;
                }
            }
        }
        std::sort(items.begin(), items.end(), [](const ItemMeta& a, const ItemMeta& b) {
            return a.utf8_name < b.utf8_name;
        });

        // Compute exact sequential archive size:
        // "STSYNCB1" (8) + entries (1 + 4 + name_len + [8 + file_size]) + end marker (1)
        std::uint64_t bundle_size = 8 + 1;
        for (const ItemMeta& item : items) {
            bundle_size += 1 + 4 + static_cast<std::uint64_t>(item.utf8_name.size());
            if (!item.is_dir) {
                bundle_size += 8 + static_cast<std::uint64_t>(item.size);
            }
        }

        auto write_chunks = [&](const char* data, std::size_t len) -> bool {
            while (len > 0) {
                if (!current()) return false;
                const std::size_t chunk = (std::min)(len, std::size_t{16383});
                if (!writer.bytes(std::string_view(data, chunk))) return false;
                data += chunk;
                len -= chunk;
            }
            return true;
        };
        auto encode_u32_be = [](std::uint32_t v, char out[4]) {
            out[0] = static_cast<char>((v >> 24) & 0xFF);
            out[1] = static_cast<char>((v >> 16) & 0xFF);
            out[2] = static_cast<char>((v >> 8) & 0xFF);
            out[3] = static_cast<char>(v & 0xFF);
        };
        auto encode_u64_be = [](std::uint64_t v, char out[8]) {
            for (int i = 7; i >= 0; --i) {
                out[7 - i] = static_cast<char>((v >> (i * 8)) & 0xFF);
            }
        };

        if (!writer.file("__stsync_bundle__.sttar", bundle_size)) return false;
        if (!write_chunks("STSYNCB1", 8)) return false;

        for (const ItemMeta& item : items) {
            if (!current()) return false;
            active_path = item.relative;
            *resource_error = item.relative + QStringLiteral("：读取、写入失败或来源内容已变化");
            char hdr[13];
            hdr[0] = item.is_dir ? char{1} : char{2};
            encode_u32_be(static_cast<std::uint32_t>(item.utf8_name.size()), hdr + 1);
            if (!write_chunks(hdr, 5)) return false;
            if (!write_chunks(item.utf8_name.data(), item.utf8_name.size())) return false;
            if (item.is_dir) continue;

            char size_buf[8];
            encode_u64_be(static_cast<std::uint64_t>(item.size), size_buf);
            if (!write_chunks(size_buf, 8)) return false;

            QFile file(item.absolute);
            if (!file.open(QIODevice::ReadOnly)) {
                *resource_error = item.relative + QStringLiteral("：") + file.errorString();
                return false;
            }
            qint64 total = 0;
            while (!file.atEnd()) {
                if (!current()) return false;
                const auto bytes = file.read(256 * 1024);
                if (bytes.isEmpty() || file.error() != QFile::NoError) return false;
                total += bytes.size();
                if (!write_chunks(bytes.constData(), static_cast<std::size_t>(bytes.size()))) return false;
            }
            const QFileInfo after(item.absolute);
            if (total != item.size || after.size() != item.size || after.lastModified() != item.modified) {
                return false;
            }
        }
        const char end_marker = 0;
        if (!write_chunks(&end_marker, 1)) return false;
        if (!writer.end_file()) return false;

        // Quick post-pack stability verification (size + mtime)
        for (const ItemMeta& item : items) {
            if (!current()) return false;
            if (item.is_dir) continue;
            const QFileInfo after(item.absolute);
            if (!after.isFile() || after.size() != item.size || after.lastModified() != item.modified) {
                *resource_error = item.relative + QStringLiteral("：读取、写入失败或来源内容已变化");
                return false;
            }
        }
        return current() && writer.finish();
    };
    return build_private_index(mapping, prepare, feed, error, false, cancelled, current, false, {}, {}, resource_error);
}

bool NativeBootstrapSource::build_private_index(const NativeShareMapping& mapping, const QJsonObject& prepare,
        ResourceFeed feed, QString* error, bool windows_flat_source,
        std::shared_ptr<std::atomic_bool> capture_cancel, std::function<bool()> resource_current, bool native_capture, QByteArray browser_state,
        std::shared_ptr<ManagedSnapshotVerifier> program_verifier, std::shared_ptr<QString> resource_error) {
#ifndef STSYNC_BOOTSTRAP_TEST_BUILD
    if (!feed) return reject(error, QStringLiteral("生产初始化只接受内部辅助进程资源。"));
#endif
#if !defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
    if (windows_flat_source) return reject(error, QStringLiteral("平铺测试来源不可用。"));
#endif
    if (busy()) return reject(error, QStringLiteral("初始化扫描进行中。"));
    if (!mapping.active || mapping.peer.isEmpty() || mapping.root_id.isEmpty() ||
        QFileInfo(mapping.root_path).canonicalFilePath() != mapping.root_path)
        return reject(error, QStringLiteral("初始化共享授权已失效。"));
    const auto planned_index_root = prospective_canonical_path(m_directory);
    if (planned_index_root.isEmpty() || planned_index_root.compare(mapping.root_path, Qt::CaseInsensitive) == 0 ||
        planned_index_root.startsWith(mapping.root_path + '/', Qt::CaseInsensitive))
        return reject(error, QStringLiteral("初始化索引必须位于共享范围之外。"));
    if (!QDir().mkpath(planned_index_root)) return reject(error, QStringLiteral("无法创建初始化索引位置。"));
    const auto index_root = QFileInfo(planned_index_root).canonicalFilePath();
    if (index_root.isEmpty()) return reject(error, QStringLiteral("无法核对初始化索引位置。"));
    m_directory = index_root;
    if (index_root.compare(mapping.root_path, Qt::CaseInsensitive) == 0 || index_root.startsWith(mapping.root_path + '/', Qt::CaseInsensitive))
        return reject(error, QStringLiteral("初始化索引必须位于共享范围之外。"));
    if (m_thread.joinable()) m_thread.join();
    if (m_discard_requested && !discard_current_private_index(error)) return false;
    const auto cleanup_root = m_directory;
    QThreadPool::globalInstance()->start([cleanup_root] {
        NativeBootstrapSource source(cleanup_root);
        QString ignored; source.cleanup_incomplete(&ignored);
    });
    auto work = std::make_shared<Work>();
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
    work->windows_flat_source = windows_flat_source;
#endif
    work->resource_feed = std::move(feed);
    work->resource_error=std::move(resource_error);
    work->native_capture = native_capture;
    if(native_capture&&!program_verifier)return reject(error,QStringLiteral("快照程序完整核验清单缺失。"));
    work->program_verifier=std::move(program_verifier);
    work->browser_state = std::move(browser_state);
    if(native_capture) {
        const auto envelope=QJsonDocument::fromJson(work->browser_state);
        const auto binding=envelope.object()["binding"].toObject();
        if(!envelope.isObject() || binding.size()!=7 ||
           binding["job"].toString()!=prepare["job_id"].toString())
            return reject(error,QStringLiteral("已认证浏览器导出的作业绑定无效。"));
        for(const auto* key:{"bootId","job","user","chatId","instance","document","nonce"}) {
            if(!binding[QLatin1String(key)].isString() || binding[QLatin1String(key)].toString().isEmpty())
                return reject(error,QStringLiteral("已认证浏览器导出的绑定字段缺失。"));
        }
        work->browser_state_metadata=QJsonObject{{"binding",binding},
            {"sha256",QStringLiteral("sha256:")+QString::fromStdString(core::sha256_hex(
                work->browser_state.constData(),static_cast<std::size_t>(work->browser_state.size())))}};
    }
    work->capture_cancel = std::move(capture_cancel);
    work->resource_current = std::move(resource_current);
    work->mapping = mapping;
    work->prepare = prepare;
    const auto version = prepare["version"].toInt(1);
    if ((version != 1 && version != 2) || (version == 2 && (prepare["tree_policy"] != "preserve-dependencies-v1" || !work->resource_feed)))
        return reject(error, QStringLiteral("初始化版本、目录策略或资源来源不支持。"));
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
    work->before_source_verification = m_before_source_verification;
    work->storage_checkpoint = m_storage_checkpoint;
    work->before_completion_claim = m_before_completion_claim;
    work->after_completion_claim = m_after_completion_claim;
#endif
    bool bytes_ok = false, file_ok = false;
    work->max_bytes = prepare["max_bytes"].toString().toULongLong(&bytes_ok);
    work->max_file_bytes = prepare["max_file_bytes"].toString().toULongLong(&file_ok);
    const auto source = prepare["source_relative"].toString();
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
    if (windows_flat_source && !source.isEmpty())
        return reject(error, QStringLiteral("平铺初始化候选仅支持完整授权根。"));
#endif
    if (!bytes_ok || !file_ok || !work->max_bytes || !work->max_file_bytes ||
        !prepare["categories"].toArray().contains("source") ||
        (!source.isEmpty() && !safe_path(mapping.root_path, source)))
        return reject(error, QStringLiteral("初始化范围或接收预算无效。"));
    if (!source.isEmpty()) work->mapping.root_path = QDir(mapping.root_path).filePath(source);
    work->snapshot = QUuid::createUuid().toString(QUuid::WithoutBraces);
    work->directory = QDir(m_directory).filePath(work->snapshot);
    if (!QDir().mkpath(work->directory) || QFileInfo(work->directory).canonicalFilePath() != work->directory) return reject(error, QStringLiteral("无法保存初始化索引。"));
    work->lease = std::make_unique<QLockFile>(QDir(m_directory).filePath("lease-" + work->snapshot + ".lock")); work->lease->setStaleLockTime(0);
    if (!work->lease->tryLock(0)) return reject(error, QStringLiteral("初始化作业位置正在使用。"));
    if (!save_object(QDir(work->directory).filePath("owner.json"), QJsonObject{{"kind", "stsync-bootstrap-private-copy-v2"}, {"snapshot_id", work->snapshot}})) {
        work->lease->unlock(); QDir().rmdir(work->directory);
        return reject(error, QStringLiteral("无法标记初始化临时副本归属。"));
    }
    if (!QFile::setPermissions(work->directory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner) || !QDir().mkpath(QDir(work->directory).filePath("keys"))) {
        remove_owned_snapshot(work->directory); work->lease->unlock(); return reject(error, QStringLiteral("无法保存初始化索引。"));
    }
    m_work = work;
    try {
    m_thread = std::thread([work] {
        const auto finish = [&](const QString& error) { work->error = error; };
        IncompleteSnapshotCleanup cleanup{work->directory, work->lease.get(), &work->done};
        try {
        SnapshotStorageProbe storage_probe;
        const StorageCheckpoint storage = [&](const QString& stage, quint64 bytes) {
            if (work->cancelled || (work->resource_current && !work->resource_current())) return false;
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
            if (work->storage_checkpoint && !work->storage_checkpoint(stage, work->directory, bytes)) return false;
#endif
            // Every checkpoint refreshes and validates actual free space. Only
            // volume resolution is reused, within count/time/byte bounds.
            return enough_snapshot_space(storage_probe, work->directory, bytes,
                detail::bootstrap_storage_resolve_boundary(stage.toStdString()), work->cancelled);
        };
        if (!storage(QStringLiteral("initial_metadata"), 32768)) { finish(QStringLiteral("初始化已取消或电脑端元数据空间不足。")); return; }
        QJsonObject category_files{{"source", "0"}, {"user_data", "0"}, {"plugins", "0"}, {"other", "0"}};
        QJsonObject category_bytes = category_files;
        const bool v2 = work->prepare["version"].toInt(1) == 2;
        quint64 directory_count = 0;
        QFile exclusions(QDir(work->directory).filePath("exclusions.jsonl"));
        if (!exclusions.open(QIODevice::WriteOnly)) { finish(QStringLiteral("无法保存初始化排除说明。")); return; }
        QFile records(QDir(work->directory).filePath("unsorted")), offsets(QDir(work->directory).filePath("offsets"));
        if (!records.open(QIODevice::WriteOnly) || !offsets.open(QIODevice::WriteOnly)) { finish(QStringLiteral("无法保存初始化索引。")); return; }
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
        // The worker owns this reader only inside the cleanup guard's lifetime.
        // All exits release retained source handles before private-file cleanup.
        std::unique_ptr<test::WindowsFlatSource> flat_source;
        if (work->windows_flat_source) {
            test::WindowsFlatStatus status;
            const auto root_name = QDir::toNativeSeparators(work->mapping.root_path).toStdU16String();
            flat_source = test::WindowsFlatSource::open(root_name, status,
                std::shared_ptr<std::atomic_bool>(work, &work->cancelled), kWindowsFlatCopyMaximumEntries);
            if (!flat_source || !copy_windows_flat_source(*flat_source, work->directory, work->prepare,
                    work->max_file_bytes, work->max_bytes, work->cancelled, storage, records, exclusions,
                    category_files, category_bytes, work->entries, work->bytes, work->excluded, &work->error)) {
                if (work->error.isEmpty()) finish(QStringLiteral("无法固定平铺初始化源句柄。"));
                return;
            }
        } else {
#endif
        if (work->resource_feed) {
            // Resource import never opens the original path or silently drops
            // entries. Production supplies only its internally owned helper;
            // arbitrary feed injection exists only in the isolated test build.
            // Resource bytes still do not constitute publication authority.
            std::unique_ptr<QSaveFile> blob;
            std::unique_ptr<QFile> keyfile;
            QString path, blob_path;
            quint64 expected_size=0, written=0, metadata_bytes=0;
            const quint64 resource_byte_limit=std::min<quint64>(work->max_bytes,64ULL*1024*1024*1024);
            const quint64 resource_file_limit=std::min<quint64>(work->max_file_bytes,64ULL*1024*1024*1024);
            constexpr quint64 resource_entry_limit=100000, resource_metadata_limit=32ULL*1024*1024;
            core::Sha256 file_hash, transcript;
            bool ended=false, failed=false;
            std::set<std::string> directories, nonempty;
            auto receive=[&](std::string_view record)->bool {
                auto bad=[&](){failed=true;return false;};
                if(failed||ended||work->cancelled||(work->resource_current&&!work->resource_current())||record.empty()||record.size()>16384)return bad();
                if(record.front()=='T') {
                    if(blob||record.size()!=81||snapshot::copy_detail::resource_number(record.substr(1,8))!=work->entries.load()||
                       snapshot::copy_detail::resource_number(record.substr(9,8))!=work->bytes.load()||
                       record.substr(17)!=core::to_lower_hex(transcript.finish())||(!v2&&directories!=nonempty))return bad();
                    if(work->program_verifier) {
                        if(!work->program_verifier->finish())return bad();
                        work->program_verified=true;
                    }
                    ended=true;return true;
                }
                auto length=snapshot::copy_detail::resource_number(record.size());
                transcript.update(length.data(),length.size());transcript.update(record.data(),record.size());
                if(record.front()=='D'||record.front()=='F') {
                    if(blob||record.size()<2||(record.front()=='F'&&record.size()<10)||
                        work->entries.load()+directory_count>=resource_entry_limit)return bad();
                    auto name=record.substr(record.front()=='F'?9:1);
                    if(name.size()>8192||metadata_bytes+name.size()>resource_metadata_limit)return bad();
                    metadata_bytes+=name.size();
                    path=QString::fromUtf8(name.data(),static_cast<qsizetype>(name.size()));
                    if(path.toUtf8().toStdString()!=name||!NativeBootstrapSource::valid_relative_path(path)||
                       (!v2&&core::is_excluded(name,core::default_exclusion_rules())))return bad();
                    if(v2) {
                        const auto parts=path.toCaseFolded().split('/');
                        if(parts.contains(".stsync")||parts.contains("_sync-report")||
                           parts.front()==QLatin1String(kBrowserStatePath))return bad();
                    }
                    const std::string relative(name);auto slash=relative.rfind('/');
                    if(slash!=relative.npos) {auto parent=relative.substr(0,slash);if(!directories.contains(parent))return bad();nonempty.insert(parent);}
                    if(!work->prepare["categories"].toArray().contains(category(path)))return bad();
                    const auto key=QString::fromStdString(core::sha256_hex(core::fold_for_comparison(relative,core::PathRules::windows())));
                    const auto keys=QDir(work->directory).filePath("keys/"+key.left(2));
                    if(!QDir().mkpath(keys))return bad();
                    keyfile=std::make_unique<QFile>(QDir(keys).filePath(key));
                    if(!keyfile->open(QIODevice::WriteOnly|QIODevice::NewOnly))return bad();
                    if(record.front()=='D') {
                        if(work->program_verifier&&!work->program_verifier->directory(path))return bad();
                        if(!directories.insert(relative).second)return bad();
                        const auto stamp=QJsonDocument(QJsonObject{{"kind","directory"},{"path",path}}).toJson(QJsonDocument::Compact);
                        if(!storage(QStringLiteral("directory_metadata"),static_cast<quint64>(stamp.size()))||keyfile->write(stamp)!=stamp.size()||!keyfile->flush())return bad();
                        if(v2) {
                            const QJsonObject item{{"kind","directory"},{"entry_id","0"},{"path",path},{"category",category(path)}};
                            const auto line=QJsonDocument(item).toJson(QJsonDocument::Compact)+'\n';
                            if(line.size()>=32768||records.write(line)!=line.size())return bad();
                        }
                        keyfile.reset();++directory_count;return true;
                    }
                    expected_size=snapshot::copy_detail::resource_number(record.substr(1,8));
                    if(expected_size>resource_file_limit||work->bytes.load()>resource_byte_limit||
                       expected_size>resource_byte_limit-work->bytes.load()||!storage(QStringLiteral("payload"),expected_size))return bad();
                    blob_path=object_path(work->directory,relative);
                    if(!QDir().mkpath(QFileInfo(blob_path).absolutePath()))return bad();
                    blob=std::make_unique<QSaveFile>(blob_path);blob->setDirectWriteFallback(false);
                    if(!blob->open(QIODevice::WriteOnly))return bad();
                    written=0;file_hash=core::Sha256{};return true;
                }
                if(record.front()=='B') {
                    auto data=record.substr(1);
                    if(!blob||data.empty()||data.size()>expected_size-written||!storage(QStringLiteral("payload"),data.size())||
                       blob->write(data.data(),static_cast<qint64>(data.size()))!=static_cast<qint64>(data.size()))return bad();
                    file_hash.update(data.data(),data.size());written+=data.size();work->bytes+=data.size();return true;
                }
                if(record.front()=='E') {
                    if(!blob||written!=expected_size||record.size()!=65||record.substr(1)!=core::to_lower_hex(file_hash.finish()))return bad();
                    if(work->program_verifier&&!work->program_verifier->file(path,written,QByteArray(record.data()+1,64)))return bad();
                    const auto relative=path.toUtf8().toStdString();
                    QJsonObject item{{"path",path},{"size_bytes",QString::number(written)},
                        {"digest",QStringLiteral("sha256:")+QString::fromLatin1(record.data()+1,64)},
                        {"category",category(path)},{"object_id",QString::fromStdString(core::sha256_hex(relative))},{"entry_id","0"}};
                    if(v2)item["kind"]="file";
                    auto stamp_item=item;stamp_item["kind"]="file";stamp_item["mtime_ns"]="0";
                    const auto stamp=QJsonDocument(stamp_item).toJson(QJsonDocument::Compact);
                    if(!storage(QStringLiteral("file_metadata"),static_cast<quint64>(stamp.size())+32768)||
                       keyfile->write(stamp)!=stamp.size()||!keyfile->flush()||!blob->commit()||!QFile::setPermissions(blob_path,QFile::ReadOwner))return bad();
                    const auto line=QJsonDocument(item).toJson(QJsonDocument::Compact)+'\n';if(line.size()>=32768||records.write(line)!=line.size())return bad();
                    auto cat=category(path);category_files[cat]=QString::number(category_files[cat].toString().toULongLong()+1);
                    category_bytes[cat]=QString::number(category_bytes[cat].toString().toULongLong()+written);
                    ++work->entries;blob.reset();keyfile.reset();return true;
                }
                return bad();
            };
            if(!work->resource_feed(receive)||!ended||failed||blob||!records.flush()||!exclusions.flush()) {
                finish(work->resource_error&&!work->resource_error->isEmpty()
                    ? QStringLiteral("完整快照捕获失败：")+*work->resource_error
                    : QStringLiteral("完整树资源校验失败（resource-validation）。"));return;
            }
            // The authenticated browser payload is NOT part of the helper's
            // transcript. Only append after the original T/count/hash and child
            // exit have verified, so neither helper counts nor transcript change.
            if(work->native_capture) {
                auto append_browser=[&]() -> bool {
                    const auto size=static_cast<quint64>(work->browser_state.size());
                    if(!v2 || !size || size>8ULL*1024*1024 || work->cancelled ||
                       !work->resource_current || !work->resource_current() ||
                       work->entries.load()+directory_count>=resource_entry_limit ||
                       !work->prepare["categories"].toArray().contains("user_data") ||
                       size>resource_file_limit || work->bytes.load()>resource_byte_limit ||
                       size>resource_byte_limit-work->bytes.load() ||
                       metadata_bytes+std::string_view(kBrowserStatePath).size()>resource_metadata_limit ||
                       !storage(QStringLiteral("browser_payload"),size+32768))return false;
                    const std::string relative(kBrowserStatePath);
                    const auto key=QString::fromStdString(core::sha256_hex(
                        core::fold_for_comparison(relative,core::PathRules::windows())));
                    const auto keys=QDir(work->directory).filePath("keys/"+key.left(2));
                    if(!QDir().mkpath(keys))return false;
                    QFile browser_key(QDir(keys).filePath(key));
                    if(!browser_key.open(QIODevice::WriteOnly|QIODevice::NewOnly))return false;
                    const auto destination=object_path(work->directory,relative);
                    if(!QDir().mkpath(QFileInfo(destination).absolutePath()))return false;
                    QSaveFile browser_blob(destination);browser_blob.setDirectWriteFallback(false);
                    if(!browser_blob.open(QIODevice::WriteOnly) ||
                       browser_blob.write(work->browser_state)!=work->browser_state.size())return false;
                    QJsonObject item{{"kind","file"},{"entry_id","0"},{"path",QLatin1String(kBrowserStatePath)},
                        {"category","user_data"},{"size_bytes",QString::number(size)},
                        {"object_id",QString::fromStdString(core::sha256_hex(relative))},
                        {"digest",QStringLiteral("sha256:")+QString::fromStdString(core::sha256_hex(work->browser_state.constData(),static_cast<std::size_t>(work->browser_state.size())))}};
                    auto stamp=item;stamp["mtime_ns"]="0";
                    const auto metadata=QJsonDocument(stamp).toJson(QJsonDocument::Compact);
                    if(!work->resource_current() || browser_key.write(metadata)!=metadata.size() ||
                       !browser_key.flush() || !browser_blob.commit() ||
                       !QFile::setPermissions(destination,QFile::ReadOwner))return false;
                    const auto line=QJsonDocument(item).toJson(QJsonDocument::Compact)+'\n';
                    if(records.write(line)!=line.size() || !records.flush())return false;
                    category_files["user_data"]=QString::number(category_files["user_data"].toString().toULongLong()+1);
                    category_bytes["user_data"]=QString::number(category_bytes["user_data"].toString().toULongLong()+size);
                    ++work->entries;work->bytes+=size;work->browser_state.clear();
                    return work->resource_current() && !work->cancelled;
                };
                if(!append_browser()) {
                    finish(QStringLiteral("浏览器状态暂存失败、授权已失效或超出完整树预算。"));return;
                }
            }
        } else {
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
        namespace fs = std::filesystem;
        std::error_code ec;
        const auto root = path_from_utf8(work->mapping.root_path.toUtf8().toStdString());
        fs::recursive_directory_iterator it(root, fs::directory_options::none, ec), end;
        const auto rules = core::default_exclusion_rules();
        while (!ec && it != end) {
            if (work->cancelled) { finish(QStringLiteral("初始化已取消。")); return; }
            const auto relative = detail::bootstrap_relative_path_utf8(it->path(), root);
            const QString path = QString::fromUtf8(relative.data(), static_cast<qsizetype>(relative.size()));
            if (core::is_excluded(relative, rules)) {
                it.disable_recursion_pending(); ++work->excluded;
                QString reason;
                for (const auto& rule : rules) if (core::is_excluded(relative, {rule})) { reason = QString::fromStdString(rule.pattern); break; }
                const auto line = QJsonDocument(QJsonObject{{"path", path}, {"rule", reason}, {"reason", "rebuildable_or_local_metadata"}}).toJson(QJsonDocument::Compact) + '\n';
                if (!storage(QStringLiteral("exclusion_metadata"), static_cast<quint64>(line.size())) ||
                    exclusions.write(line) != line.size()) { finish(QStringLiteral("无法保存初始化排除说明、已取消或空间不足。")); return; }
            }
            else {
                if (it.depth() >= 64 || !safe_path(work->mapping.root_path, path)) { finish(QStringLiteral("初始化路径不兼容或含符号链接：%1").arg(path)); return; }
                const auto status = it->symlink_status(ec);
                if (ec) break;
                if (fs::is_regular_file(status)) {
                    if (!work->prepare["categories"].toArray().contains(category(path))) {
                        finish(QStringLiteral("无法证明所选类别与其他资料独立，请明确批准包含 %1 的完整范围：%2").arg(category(path), path)); return;
                    }
                    const QFileInfo before(QDir(work->mapping.root_path).filePath(path));
                    const quint64 size = static_cast<quint64>(before.size());
                    if (size > work->max_file_bytes || size > work->max_bytes - work->bytes) { finish(QStringLiteral("初始化内容超过独立容量上限。")); return; }
                    // Collision keys live on disk instead of retaining millions of paths.
                    const auto folded = core::fold_for_comparison(relative, core::PathRules::windows());
                    const auto key = QString::fromStdString(core::sha256_hex(folded));
                    const auto keys = QDir(work->directory).filePath("keys/" + key.left(2));
                    if (!QDir().mkpath(keys)) { finish(QStringLiteral("初始化索引存储失败。")); return; }
                    QFile keyfile(QDir(keys).filePath(key));
                    if (!keyfile.open(QIODevice::WriteOnly | QIODevice::NewOnly)) { finish(QStringLiteral("初始化路径冲突或索引不可写：%1").arg(path)); return; }
                    if (!storage(QStringLiteral("payload"), size)) { finish(QStringLiteral("初始化已取消或电脑端快照可用空间不足，原资料未修改。")); return; }
                    const auto blob_path = object_path(work->directory, relative);
                    if (!QDir().mkpath(QFileInfo(blob_path).absolutePath())) { finish(QStringLiteral("无法创建初始化快照目录。")); return; }
                    QSaveFile blob(blob_path); blob.setDirectWriteFallback(false);
                    if (!blob.open(QIODevice::WriteOnly)) { finish(QStringLiteral("无法写入初始化快照。")); return; }
                    QFile file(before.filePath());
                    if (!file.open(QIODevice::ReadOnly)) { finish(QStringLiteral("初始化文件不可读：%1").arg(path)); return; }
                    core::Sha256 hash;
                    quint64 read = 0;
                    while (!file.atEnd()) {
                        if (work->cancelled) { finish(QStringLiteral("初始化已取消。")); return; }
                        const auto bytes = file.read(256 * 1024);
                        if (bytes.isEmpty() || static_cast<quint64>(bytes.size()) > size - read) { finish(QStringLiteral("初始化源内容变化：%1").arg(path)); return; }
                        if (blob.write(bytes) != bytes.size()) { finish(QStringLiteral("电脑端快照空间不足或写入失败。")); return; }
                        hash.update(bytes.constData(), static_cast<std::size_t>(bytes.size())); read += static_cast<quint64>(bytes.size());
                    }
                    const QFileInfo after(before.filePath());
                    if (read != size || before.size() != after.size() || before.lastModified() != after.lastModified() || !safe_path(work->mapping.root_path, path)) { finish(QStringLiteral("初始化源内容变化：%1").arg(path)); return; }
                    QJsonObject item{{"path", path}, {"size_bytes", QString::number(size)},
                        {"digest", "sha256:" + QString::fromStdString(core::to_lower_hex(hash.finish()))},
                        {"category", category(path)}, {"object_id", QString::fromStdString(core::sha256_hex(relative))}, {"entry_id", "0"}};
                    QJsonObject stamp_object = item;
                    stamp_object["kind"] = "file";
                    stamp_object["mtime_ns"] = QString::number(before.lastModified().toMSecsSinceEpoch() * 1000000);
                    const auto stamp = QJsonDocument(stamp_object).toJson(QJsonDocument::Compact);
                    if (!storage(QStringLiteral("file_metadata"), static_cast<quint64>(stamp.size()) + 32768) ||
                        keyfile.write(stamp) != stamp.size() || !keyfile.flush() || !blob.commit() ||
                        !QFile::setPermissions(blob_path, QFile::ReadOwner)) { finish(QStringLiteral("初始化快照或元数据保存失败。")); return; }
                    const auto category_name = category(path);
                    category_files[category_name] = QString::number(category_files[category_name].toString().toULongLong() + 1);
                    category_bytes[category_name] = QString::number(category_bytes[category_name].toString().toULongLong() + size);
                    const auto line = QJsonDocument(item).toJson(QJsonDocument::Compact) + '\n';
                    if (line.size() >= 32768 || records.write(line) != line.size()) { finish(QStringLiteral("初始化索引存储失败。")); return; }
                    ++work->entries; work->bytes += size;
                } else if (fs::is_directory(status)) {
                    const bool empty_directory = fs::is_empty(it->path(), ec);
                    if (ec || empty_directory) { finish(QStringLiteral("初始化文件协议尚不能保留空目录，请先确认目录语义：%1").arg(path)); return; }
                    const auto key = QString::fromStdString(core::sha256_hex(core::fold_for_comparison(relative, core::PathRules::windows())));
                    const auto keys = QDir(work->directory).filePath("keys/" + key.left(2));
                    if (!QDir().mkpath(keys)) { finish(QStringLiteral("初始化目录索引不可写。")); return; }
                    QFile marker(QDir(keys).filePath(key));
                    if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) { finish(QStringLiteral("初始化路径层次或大小写冲突：%1").arg(path)); return; }
                    const auto stamp = QJsonDocument(QJsonObject{{"kind", "directory"}, {"path", path}}).toJson(QJsonDocument::Compact);
                    if (!storage(QStringLiteral("directory_metadata"), static_cast<quint64>(stamp.size())) ||
                        marker.write(stamp) != stamp.size() || !marker.flush()) { finish(QStringLiteral("初始化目录索引保存失败或空间不足。")); return; }
                    ++directory_count;
                } else { finish(QStringLiteral("初始化包含不支持的内容：%1").arg(path)); return; }
            }
            it.increment(ec);
        }
        if (ec || !records.flush() || !exclusions.flush()) { finish(QStringLiteral("初始化扫描或索引保存失败。")); return; }
#else
        finish(QStringLiteral("生产初始化资源来源缺失。")); return;
#endif
        } // resource feed versus original fixture-only scan
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
        }
        if (flat_source && (!records.flush() || !exclusions.flush())) {
            finish(QStringLiteral("初始化扫描或索引保存失败。")); return;
        }
#endif
        const auto rules = core::default_exclusion_rules();
        records.close(); offsets.close();
        QString index_digest;
        if (!sort_index(work->directory, work->cancelled, work->entries.load() + (v2 ? directory_count : 0), storage, &index_digest, v2)) { finish(QStringLiteral("初始化排序失败、空间不足、路径冲突或已取消。")); return; }
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
        if (work->before_source_verification && !work->cancelled) work->before_source_verification(work->directory);
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
        if (flat_source) {
            if (!verify_windows_flat_source(*flat_source, work->directory, work->entries.load(), directory_count, work->cancelled)) {
                finish(QStringLiteral("检测到初始化源树变化，未发布快照。")); return;
            }
        } else
#endif
        if (!work->resource_feed && !verify_source_tree(work->mapping, work->directory, work->entries.load(), directory_count, work->cancelled)) { finish(QStringLiteral("检测到初始化源树变化，未发布快照。")); return; }
#endif
        QJsonArray default_exclusions;
        if (!work->resource_feed) for (const auto& rule : rules) default_exclusions.append(QJsonObject{{"pattern", QString::fromStdString(rule.pattern)}, {"reason", QString::fromLatin1(core::to_string(rule.reason))}});
        if (!storage(QStringLiteral("summary"), 32768)) { finish(QStringLiteral("初始化摘要保存失败、已取消或空间不足。")); return; }
        QJsonObject summary{{"default_exclusion_rules", default_exclusions}, {"category_files", category_files}, {"category_bytes", category_bytes},
            {"excluded_roots", QString::number(work->excluded.load())}, {"excluded_details", "exclusions.jsonl"},
            {"source_snapshot_bytes", QString::number(work->bytes.load())},
            {"source_directories_verified", QString::number(directory_count)},
            {"source_min_free_reserve_bytes", QString::number(static_cast<quint64>(detail::kBootstrapSpaceReserve))},
            {"source_free_bytes_after_snapshot", QString::number(static_cast<qint64>(storage_probe.bytes_available()))},
            {"receiver_budget_bytes", QString::number(work->max_bytes)},
            {"receiver_file_budget_bytes", QString::number(work->max_file_bytes)},
            {"live_transaction_consistency_proven", false},
            {"source_space_policy", "payload_plus_index_and_filesystem_overhead_checked_incrementally"},
            {"consistency", work->resource_feed ? "resource_stream_not_source_authority" : "private_copy_with_rescan_not_live_transaction_snapshot"},
            {"plugin_activation", "never"}, {"association_policy", "all_nondefault_content_required"}};
        if (!save_object(QDir(work->directory).filePath("summary.json"), summary)) { finish(QStringLiteral("初始化摘要保存失败、已取消或空间不足。")); return; }
        QJsonObject scope{{"source_relative", work->prepare["source_relative"]}, {"categories", work->prepare["categories"]}, {"mapping_id", work->mapping.mapping_id}, {"root_id", work->mapping.root_id}};
        if(v2) {scope["version"]=2;scope["tree_policy"]=work->prepare["tree_policy"];}
        auto categories = scope["categories"].toArray();
        QStringList sorted_categories; for (const auto& value : categories) sorted_categories.append(value.toString());
        sorted_categories.sort(); categories = {}; for (const auto& value : sorted_categories) categories.append(value); scope["categories"] = categories;
        QJsonObject metadata{{"storage_version", 2}, {"job_id", work->prepare["job_id"]}, {"scope_digest", digest_json(scope)}, {"index_digest", index_digest}, {"peer", work->mapping.peer}, {"root_id", work->mapping.root_id}, {"mapping_id", work->mapping.mapping_id},
            {"root_path", mapping_root(work->mapping.root_path, work->prepare["source_relative"].toString())}, {"source_path", work->mapping.root_path}, {"authorized_ns", QString::number(work->mapping.authorized_ns)}, {"grant_token", work->mapping.grant_token},
            {"snapshot_id", work->snapshot}, {"total_files", QString::number(work->entries.load())}, {"total_bytes", QString::number(work->bytes.load())},
            {"excluded_entries", QString::number(work->excluded.load())}};
        if(v2) {metadata["version"]=2;metadata["tree_policy"]=work->prepare["tree_policy"];metadata["total_entries"]=QString::number(work->entries.load()+directory_count);metadata["total_directories"]=QString::number(directory_count);}
        if (!storage(QStringLiteral("completion"), 32768)) { finish(QStringLiteral("初始化已取消或完成标记空间不足。")); return; }
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
        if (work->before_completion_claim) work->before_completion_claim(work->directory);
#endif
        auto expected = Work::Completion::Open;
        if (!work->completion.compare_exchange_strong(expected, Work::Completion::Claiming)) {
            finish(QStringLiteral("初始化已取消，未提交完成标记。")); return;
        }
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
        if (work->after_completion_claim) work->after_completion_claim(work->directory);
#endif
        if (!save_object(QDir(work->directory).filePath("complete.json"), metadata)) {
            work->completion = Work::Completion::Failed;
            finish(QStringLiteral("初始化索引保存失败。")); return;
        }
        if(work->cancelled || (work->resource_current && !work->resource_current())) {
            work->completion = Work::Completion::Failed;
            finish(QStringLiteral("捕获会话在完成写入期间撤销，未保留已完成索引。")); return;
        }
        cleanup.committed = true;
        work->committed_at=std::chrono::steady_clock::now();
        work->completion = Work::Completion::Committed;
        finish({});
        } catch (const std::exception&) {
            if (work->completion == Work::Completion::Claiming) work->completion = Work::Completion::Failed;
            finish(QStringLiteral("初始化扫描失败，未发布不完整索引。"));
        }
    });
    } catch (const std::exception&) {
        work->error = QStringLiteral("无法启动初始化后台扫描。"); work->done = true;
        remove_owned_snapshot(work->directory); work->lease->unlock();
        return reject(error, work->error);
    }
    return true;
}
bool NativeBootstrapSource::page(const NativeShareMapping& mapping, const QString& snapshot,
                                quint64 cursor, QJsonObject* output, QString* error) const {
    if (!mapping.active || snapshot.isEmpty() || QUuid(snapshot).isNull() || QUuid(snapshot).toString(QUuid::WithoutBraces) != snapshot)
        return reject(error, QStringLiteral("初始化快照或授权已失效。"));
    if (m_work && snapshot == m_work->snapshot) {
        if (m_work->mapping.peer != mapping.peer || m_work->mapping.root_id != mapping.root_id || m_work->mapping.mapping_id != mapping.mapping_id || mapping_root(m_work->mapping.root_path, m_work->prepare["source_relative"].toString()) != mapping.root_path || m_work->mapping.authorized_ns != mapping.authorized_ns || m_work->mapping.grant_token != mapping.grant_token || (m_work->cancelled && !m_work->done))
            return reject(error, QStringLiteral("初始化授权已失效或任务已取消。"));
        if (!m_work->done) { *output = QJsonObject{{"state", "scanning"}, {"snapshot_id", snapshot}, {"scanned_entries", QString::number(m_work->entries.load())}, {"scanned_bytes", QString::number(m_work->bytes.load())}}; return true; }
        if (!m_work->error.isEmpty()) return reject(error, m_work->error);
    }
    const auto directory = QDir(m_directory).filePath(snapshot);
    QFile metadata(QDir(directory).filePath("complete.json"));
    if (!metadata.open(QIODevice::ReadOnly) || metadata.size() > 16384) return reject(error, QStringLiteral("初始化快照不存在或尚未完成。"));
    const auto object = QJsonDocument::fromJson(metadata.readAll()).object();
    if ((object.contains("grant_token") && !object["grant_token"].isString()) || object["storage_version"].toInt() != 2 || object["peer"].toString() != mapping.peer || object["mapping_id"].toString() != mapping.mapping_id || object["root_id"].toString() != mapping.root_id || object["root_path"].toString() != mapping.root_path || object["authorized_ns"].toString() != QString::number(mapping.authorized_ns) || object["grant_token"].toString() != mapping.grant_token) return reject(error, QStringLiteral("初始化快照授权不匹配。"));
    const auto version = object["version"].toInt(1);
    if ((version != 1 && version != 2) || (version == 2 && object["tree_policy"] != "preserve-dependencies-v1"))
        return reject(error, QStringLiteral("初始化索引版本或目录策略不支持。"));
    const bool v2 = version == 2;
    const auto count = object[v2 ? "total_entries" : "total_files"].toString().toULongLong();
    if (cursor > count || cursor % kPage != 0) return reject(error, QStringLiteral("初始化分页位置无效。"));
    QJsonArray entries;
    quint64 next = cursor;
    for (; next < count && next - cursor < kPage; ++next) { QJsonObject item; if (!read_record(directory, next, &item)) return reject(error, QStringLiteral("初始化索引损坏。")); entries.append(item); }
    // Persisted metadata describes a validation copy, never publication authority.
    // Copy only recognized data fields so forged proof claims cannot escape.
    *output = {};
    for (const auto* key : {"storage_version", "job_id", "scope_digest", "index_digest", "root_id",
                            "mapping_id", "snapshot_id", "total_files", "total_bytes", "excluded_entries"})
        output->insert(key, object[key]);
    if(v2) for(const auto* key:{"version","tree_policy","total_entries","total_directories"}) output->insert(key,object[key]);
    if(m_work && m_work->native_capture && m_work->snapshot==snapshot) {
        QJsonObject browser;
        if(!captured_browser_state(mapping,snapshot,&browser,error)){*output={};return false;}
        output->insert("browser_state",browser);
    }
    output->insert("state", "private_copy"); output->insert("publishable", false); output->insert("cursor", QString::number(cursor)); output->insert("next_cursor", QString::number(next)); output->insert("more", next < count); output->insert("entries", entries);
    return true;
}
bool NativeBootstrapSource::entry(const NativeShareMapping& mapping, const QString& snapshot, quint64 index,
                                 ManifestEntry* output, QString* error) const {
    QJsonObject page_object;
    if (!page(mapping, snapshot, (index / kPage) * kPage, &page_object, error) || page_object["state"] != "private_copy") return reject(error, QStringLiteral("初始化快照尚未就绪。"));
    const auto entries = page_object["entries"].toArray();
    if (index % kPage >= static_cast<quint64>(entries.size())) return reject(error, QStringLiteral("初始化文件索引无效。"));
    const auto item = entries[static_cast<int>(index % kPage)].toObject();
    if(item["kind"] == "directory") return reject(error, QStringLiteral("目录条目不包含文件块。"));
    output->path = item["path"].toString().toStdString(); output->size_bytes = item["size_bytes"].toString().toULongLong();
    output->digest = item["digest"].toString().mid(7).toStdString();
    const auto key = QString::fromStdString(core::sha256_hex(core::fold_for_comparison(output->path, core::PathRules::windows())));
    QFile stamp(QDir(m_directory).filePath(snapshot + "/keys/" + key.left(2) + "/" + key));
    if (!stamp.open(QIODevice::ReadOnly) || stamp.size() > 32768) return reject(error, QStringLiteral("初始化源元数据不可用。"));
    bool ok = false; output->mtime_ns = QJsonDocument::fromJson(stamp.readAll()).object()["mtime_ns"].toString().toULongLong(&ok);
    if (!ok) return reject(error, QStringLiteral("初始化源元数据损坏。"));
    return true;
}
bool NativeBootstrapSource::open_snapshot(const NativeShareMapping& mapping, const QString& snapshot,
                                         quint64 index, QFile* output, QString* error) const {
    ManifestEntry indexed;
    if (!output || !entry(mapping, snapshot, index, &indexed, error)) return false;
    const auto directory = QDir(m_directory).filePath(snapshot);
    const auto blob = object_path(directory, indexed.path);
    const auto relative = QDir(directory).relativeFilePath(blob);
    if (!safe_path(directory, relative) || !QFileInfo(blob).isFile()) return reject(error, QStringLiteral("初始化快照内容路径无效。"));
    output->setFileName(blob);
    if (!output->open(QIODevice::ReadOnly) || static_cast<quint64>(output->size()) != indexed.size_bytes) {
        output->close(); return reject(error, QStringLiteral("初始化快照内容缺失或已变化。"));
    }
    return true;
}
bool NativeBootstrapSource::open_snapshot_for_request(const NativeShareMapping& mapping, const QString& snapshot,
                                                      quint64 index, const QJsonObject& expected_entry,
                                                      QFile* output, ManifestEntry* out_entry, QString* error) const {
    if (!output || !out_entry || !mapping.active || snapshot.isEmpty() ||
        QUuid(snapshot).isNull() || QUuid(snapshot).toString(QUuid::WithoutBraces) != snapshot) {
        return reject(error, QStringLiteral("初始化快照或授权已失效。"));
    }
    const auto directory = QDir(m_directory).filePath(snapshot);
    quint64 count = 0;
    const bool cache_hit = !m_cached_snapshot.isEmpty() && m_cached_snapshot == snapshot &&
                           m_cached_peer == mapping.peer && m_cached_mapping_id == mapping.mapping_id &&
                           m_cached_root_id == mapping.root_id && m_cached_root_path == mapping.root_path &&
                           m_cached_authorized_ns == mapping.authorized_ns &&
                           m_cached_grant_token == mapping.grant_token;
    if (cache_hit) {
        count = m_cached_count;
    } else {
        QFile metadata(QDir(directory).filePath("complete.json"));
        if (!metadata.open(QIODevice::ReadOnly) || metadata.size() > 16384) {
            return reject(error, QStringLiteral("初始化快照不存在或尚未完成。"));
        }
        const auto object = QJsonDocument::fromJson(metadata.readAll()).object();
        if ((object.contains("grant_token") && !object["grant_token"].isString()) ||
            object["storage_version"].toInt() != 2 || object["peer"].toString() != mapping.peer ||
            object["mapping_id"].toString() != mapping.mapping_id || object["root_id"].toString() != mapping.root_id ||
            object["root_path"].toString() != mapping.root_path ||
            object["authorized_ns"].toString() != QString::number(mapping.authorized_ns) ||
            object["grant_token"].toString() != mapping.grant_token) {
            return reject(error, QStringLiteral("初始化快照授权不匹配。"));
        }
        const auto version = object["version"].toInt(1);
        const bool v2 = version == 2;
        count = object[v2 ? "total_entries" : "total_files"].toString().toULongLong();
        m_cached_snapshot = snapshot;
        m_cached_peer = mapping.peer;
        m_cached_mapping_id = mapping.mapping_id;
        m_cached_root_id = mapping.root_id;
        m_cached_root_path = mapping.root_path;
        m_cached_authorized_ns = mapping.authorized_ns;
        m_cached_grant_token = mapping.grant_token;
        m_cached_count = count;
    }
    if (index >= count) {
        return reject(error, QStringLiteral("初始化文件索引无效。"));
    }
    QJsonObject item;
    if (!read_record(directory, index, &item)) {
        return reject(error, QStringLiteral("初始化索引损坏。"));
    }
    if (item != expected_entry) {
        return reject(error, QStringLiteral("初始化文件与持久索引不符。"));
    }
    if (item["kind"] == "directory") {
        return reject(error, QStringLiteral("目录条目不包含文件块。"));
    }
    out_entry->path = item["path"].toString().toStdString();
    out_entry->size_bytes = item["size_bytes"].toString().toULongLong();
    out_entry->digest = item["digest"].toString().mid(7).toStdString();
    const auto blob = object_path(directory, out_entry->path);
    const auto relative = QDir(directory).relativeFilePath(blob);
    if (!safe_path(directory, relative) || !QFileInfo(blob).isFile()) {
        return reject(error, QStringLiteral("初始化快照内容路径无效。"));
    }
    output->setFileName(blob);
    if (!output->open(QIODevice::ReadOnly) || static_cast<quint64>(output->size()) != out_entry->size_bytes) {
        output->close();
        return reject(error, QStringLiteral("初始化快照内容缺失或已变化。"));
    }
    return true;
}
bool NativeBootstrapSource::summary(const NativeShareMapping& mapping, const QString& snapshot,
                                   QJsonObject* output, QString* error) const {
    QJsonObject first;
    if (!output || !page(mapping, snapshot, 0, &first, error) || first["state"] != "private_copy") return false;
    QFile file(QDir(m_directory).filePath(snapshot + "/summary.json"));
    if (!file.open(QIODevice::ReadOnly) || file.size() > 16384) return reject(error, QStringLiteral("初始化摘要不可读。"));
    const auto document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject()) return reject(error, QStringLiteral("初始化摘要损坏。"));
    const auto object = document.object();
    *output = {};
    for (const auto* key : {"default_exclusion_rules", "category_files", "category_bytes", "excluded_roots",
                            "excluded_details", "source_snapshot_bytes", "source_directories_verified",
                            "source_min_free_reserve_bytes", "source_free_bytes_after_snapshot", "receiver_budget_bytes",
                            "receiver_file_budget_bytes", "source_space_policy", "plugin_activation", "association_policy"})
        output->insert(key, object[key]);
    output->insert("live_transaction_consistency_proven", false);
    output->insert("publishable", false);
    output->insert("consistency", object["consistency"] == "resource_stream_not_source_authority" ? "resource_stream_not_source_authority" : "private_copy_with_rescan_not_live_transaction_snapshot");
    return true;
}
bool NativeBootstrapSource::snapshot_space_sufficient(qint64 available, quint64 next_file_bytes) {
    return detail::bootstrap_snapshot_space_sufficient(available, next_file_bytes);
}
bool NativeBootstrapSource::valid_relative_path(const QString& path) {
    const auto raw = path.toUtf8().toStdString();
    if (raw.size() > protocol::kMaxPathBytes) return false;
    const auto normalized = core::normalize_relative_path(raw, core::PathRules::windows());
    return normalized.ok() && normalized.path.value == raw && !path.contains('\\');
}
bool NativeBootstrapSource::unchanged(const NativeShareMapping& mapping, const ManifestEntry& entry) {
    const auto path = QString::fromStdString(entry.path);
    const QFileInfo info(QDir(mapping.root_path).filePath(path));
    return safe_path(mapping.root_path, path) && info.isFile() && static_cast<quint64>(info.size()) == entry.size_bytes &&
        (entry.mtime_ns == 0 || static_cast<quint64>(info.lastModified().toMSecsSinceEpoch()) * 1000000 == entry.mtime_ns);
}
} // namespace stsync::desktop
