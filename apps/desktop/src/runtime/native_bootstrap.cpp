#include "runtime/native_bootstrap.hpp"
#include "engine/toolchain.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/tavern_layout.hpp"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>
#include <filesystem>
#include <algorithm>
#include <exception>
#include "stsync/protocol/json.hpp"
#include "stsync/protocol/limits.hpp"

namespace stsync::desktop {
namespace {
constexpr quint64 kPage = 32;
bool reject(QString* error, const QString& text) { if (error) *error = text; return false; }
QString category(const QString& path) {
    const auto p = path.toLower();
    if (p.startsWith("data/")) return QStringLiteral("user_data");
    if (p.startsWith("plugins/") || p.startsWith("public/scripts/extensions/third-party/")) return QStringLiteral("plugins");
    if (p == "config.yaml") return QStringLiteral("other");
    if (p == "server.js" || p == "package.json" || p == "package-lock.json" || p.startsWith("src/") || p.startsWith("public/") || p.startsWith("default/")) return QStringLiteral("source");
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
bool sort_index(const QString& directory, const std::atomic<bool>& cancelled, QString* digest) {
    const auto name = [&](quint64 pass, quint64 run) { return QDir(directory).filePath(QString("sort-%1-%2").arg(pass).arg(run)); };
    QFile input(QDir(directory).filePath("unsorted"));
    if (!input.open(QIODevice::ReadOnly)) return false;
    quint64 runs = 0;
    while (!input.atEnd()) {
        if (cancelled) return false;
        std::vector<QByteArray> rows;
        for (int i = 0; i < 1024 && !input.atEnd(); ++i) { const auto row = input.readLine(32768); if (!row.endsWith('\n')) return false; rows.push_back(row); }
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return row_key(a).toUtf8() < row_key(b).toUtf8(); });
        QFile run(name(0, runs++)); if (!run.open(QIODevice::WriteOnly)) return false;
        for (const auto& row : rows) if (run.write(row) != row.size()) return false;
        if (!run.flush()) return false;
    }
    if (!runs) return false;
    quint64 pass = 0;
    while (runs > 1) {
        for (quint64 i = 0; i < runs; i += 2) {
            if (cancelled) return false;
            QFile left(name(pass, i)), right(name(pass, i + 1)), output(name(pass + 1, i / 2));
            if (!left.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly) || (i + 1 < runs && !right.open(QIODevice::ReadOnly))) return false;
            QByteArray a = left.readLine(32768), b = right.isOpen() ? right.readLine(32768) : QByteArray{};
            while (!a.isEmpty() || !b.isEmpty()) {
                if (cancelled) return false;
                const bool take_left = b.isEmpty() || (!a.isEmpty() && row_key(a).toUtf8() < row_key(b).toUtf8());
                const auto& row = take_left ? a : b;
                if (!row.endsWith('\n') || output.write(row) != row.size()) return false;
                if (take_left) a = left.readLine(32768); else b = right.readLine(32768);
            }
            if (!output.flush()) return false;
            left.close(); right.close(); QFile::remove(name(pass, i)); QFile::remove(name(pass, i + 1));
        }
        runs = (runs + 1) / 2; ++pass;
    }
    QFile sorted(name(pass, 0)), records(QDir(directory).filePath("records")), offsets(QDir(directory).filePath("offsets"));
    if (!sorted.open(QIODevice::ReadOnly) || !records.open(QIODevice::WriteOnly) || !offsets.open(QIODevice::WriteOnly)) return false;
    QByteArray previous; quint64 index = 0; core::Sha256 hash;
    while (!sorted.atEnd()) {
        if (cancelled) return false;
        const auto row = sorted.readLine(32768);
        const auto key = row_key(row).toUtf8();
        if (key.isEmpty() || (!previous.isEmpty() && (key <= previous || key.startsWith(previous + '/')))) return false;
        previous = key;
        auto object = QJsonDocument::fromJson(row).object(); object["entry_id"] = QString::number(index++);
        const auto line = canonical_json(object) + '\n';
        const auto offset = QByteArray::number(records.pos()).rightJustified(20, '0') + '\n';
        if (offsets.write(offset) != offset.size() || records.write(line) != line.size()) return false;
        hash.update(line.constData(), static_cast<std::size_t>(line.size()));
    }
    if (!records.flush() || !offsets.flush()) return false;
    *digest = "sha256:" + QString::fromStdString(core::to_lower_hex(hash.finish()));
    return true;
}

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
    quint64 max_bytes{0}, max_file_bytes{0};
    std::atomic<bool> cancelled{false}, done{false};
    std::atomic<quint64> entries{0}, bytes{0}, excluded{0};
};
NativeBootstrapSource::NativeBootstrapSource(QString directory) : m_directory(std::move(directory)) {}
NativeBootstrapSource::~NativeBootstrapSource() { cancel(); if (m_thread.joinable()) m_thread.join(); }
void NativeBootstrapSource::cancel() { if (m_work) m_work->cancelled = true; }
bool NativeBootstrapSource::busy() const { return m_work && !m_work->done; }
QString NativeBootstrapSource::snapshot() const { return m_work ? m_work->snapshot : QString{}; }
bool NativeBootstrapSource::start(const NativeShareMapping& mapping, const QJsonObject& prepare, QString* error) {
    if (busy()) return reject(error, QStringLiteral("初始化扫描进行中。"));
    if (!mapping.active || mapping.peer.isEmpty() || mapping.root_id.isEmpty() ||
        QFileInfo(mapping.root_path).canonicalFilePath() != mapping.root_path)
        return reject(error, QStringLiteral("初始化共享授权已失效。"));
    const auto index_root = QDir(m_directory).absolutePath();
    if (index_root.compare(mapping.root_path, Qt::CaseInsensitive) == 0 || index_root.startsWith(mapping.root_path + '/', Qt::CaseInsensitive))
        return reject(error, QStringLiteral("初始化索引必须位于共享范围之外。"));
    if (m_thread.joinable()) m_thread.join();
    auto work = std::make_shared<Work>();
    work->mapping = mapping;
    work->prepare = prepare;
    bool bytes_ok = false, file_ok = false;
    work->max_bytes = prepare["max_bytes"].toString().toULongLong(&bytes_ok);
    work->max_file_bytes = prepare["max_file_bytes"].toString().toULongLong(&file_ok);
    const auto source = prepare["source_relative"].toString();
    if (!bytes_ok || !file_ok || !work->max_bytes || !work->max_file_bytes ||
        !prepare["categories"].toArray().contains("source") ||
        (!source.isEmpty() && !safe_path(mapping.root_path, source)))
        return reject(error, QStringLiteral("初始化范围或接收预算无效。"));
    if (!source.isEmpty()) work->mapping.root_path = QDir(mapping.root_path).filePath(source);
    work->snapshot = QUuid::createUuid().toString(QUuid::WithoutBraces);
    work->directory = QDir(m_directory).filePath(work->snapshot);
    if (!QDir().mkpath(QDir(work->directory).filePath("keys"))) return reject(error, QStringLiteral("无法保存初始化索引。"));
    m_work = work;
    m_thread = std::thread([work] {
        const auto finish = [&](const QString& error) { work->error = error; work->done = true; };
        try {
        QFile records(QDir(work->directory).filePath("unsorted")), offsets(QDir(work->directory).filePath("offsets"));
        if (!records.open(QIODevice::WriteOnly) || !offsets.open(QIODevice::WriteOnly)) { finish(QStringLiteral("无法保存初始化索引。")); return; }
        namespace fs = std::filesystem;
        std::error_code ec;
        const auto root = path_from_utf8(work->mapping.root_path.toUtf8().toStdString());
        fs::recursive_directory_iterator it(root, fs::directory_options::none, ec), end;
        const auto rules = core::default_exclusion_rules();
        while (!ec && it != end) {
            if (work->cancelled) { finish(QStringLiteral("初始化已取消。")); return; }
            const auto relative = path_to_utf8(it->path().lexically_relative(root));
            const QString path = QString::fromUtf8(relative.data(), static_cast<qsizetype>(relative.size()));
            if (core::is_excluded(relative, rules)) { it.disable_recursion_pending(); ++work->excluded; }
            else {
                if (it.depth() >= 64 || !safe_path(work->mapping.root_path, path)) { finish(QStringLiteral("初始化路径不兼容或含符号链接：%1").arg(path)); return; }
                const auto status = it->symlink_status(ec);
                if (ec) break;
                if (fs::is_regular_file(status)) {
                    if (!work->prepare["categories"].toArray().contains(category(path))) { ++work->excluded; it.increment(ec); continue; }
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
                    const auto stamp = QByteArray::number(before.lastModified().toMSecsSinceEpoch() * 1000000);
                    if (keyfile.write(stamp) != stamp.size() || !keyfile.flush()) { finish(QStringLiteral("初始化元数据保存失败。")); return; }
                    QFile file(before.filePath());
                    if (!file.open(QIODevice::ReadOnly)) { finish(QStringLiteral("初始化文件不可读：%1").arg(path)); return; }
                    core::Sha256 hash;
                    quint64 read = 0;
                    while (!file.atEnd()) {
                        if (work->cancelled) { finish(QStringLiteral("初始化已取消。")); return; }
                        const auto bytes = file.read(256 * 1024);
                        if (bytes.isEmpty() || static_cast<quint64>(bytes.size()) > size - read) { finish(QStringLiteral("初始化源内容变化：%1").arg(path)); return; }
                        hash.update(bytes.constData(), static_cast<std::size_t>(bytes.size())); read += static_cast<quint64>(bytes.size());
                    }
                    const QFileInfo after(before.filePath());
                    if (read != size || before.size() != after.size() || before.lastModified() != after.lastModified() || !safe_path(work->mapping.root_path, path)) { finish(QStringLiteral("初始化源内容变化：%1").arg(path)); return; }
                    QJsonObject item{{"path", path}, {"size_bytes", QString::number(size)},
                        {"digest", "sha256:" + QString::fromStdString(core::to_lower_hex(hash.finish()))},
                        {"category", category(path)}, {"object_id", QString::fromStdString(core::sha256_hex(relative))}, {"entry_id", "0"}};
                    const auto line = QJsonDocument(item).toJson(QJsonDocument::Compact) + '\n';
                    if (line.size() >= 32768 || records.write(line) != line.size()) { finish(QStringLiteral("初始化索引存储失败。")); return; }
                    ++work->entries; work->bytes += size;
                } else if (fs::is_directory(status)) {
                    const auto key = QString::fromStdString(core::sha256_hex(core::fold_for_comparison(relative, core::PathRules::windows())));
                    const auto keys = QDir(work->directory).filePath("keys/" + key.left(2));
                    if (!QDir().mkpath(keys)) { finish(QStringLiteral("初始化目录索引不可写。")); return; }
                    QFile marker(QDir(keys).filePath(key));
                    if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) { finish(QStringLiteral("初始化路径层次或大小写冲突：%1").arg(path)); return; }
                } else { finish(QStringLiteral("初始化包含不支持的内容：%1").arg(path)); return; }
            }
            it.increment(ec);
        }
        if (ec || !records.flush()) { finish(QStringLiteral("初始化扫描或索引保存失败。")); return; }
        records.close(); offsets.close();
        QString index_digest;
        if (!sort_index(work->directory, work->cancelled, &index_digest)) { finish(QStringLiteral("初始化排序失败、路径冲突或已取消。")); return; }
        QJsonObject scope{{"source_relative", work->prepare["source_relative"]}, {"categories", work->prepare["categories"]}, {"mapping_id", work->mapping.mapping_id}, {"root_id", work->mapping.root_id}};
        auto categories = scope["categories"].toArray();
        QStringList sorted_categories; for (const auto& value : categories) sorted_categories.append(value.toString());
        sorted_categories.sort(); categories = {}; for (const auto& value : sorted_categories) categories.append(value); scope["categories"] = categories;
        QJsonObject metadata{{"job_id", work->prepare["job_id"]}, {"scope_digest", digest_json(scope)}, {"index_digest", index_digest}, {"peer", work->mapping.peer}, {"root_id", work->mapping.root_id}, {"mapping_id", work->mapping.mapping_id},
            {"root_path", mapping_root(work->mapping.root_path, work->prepare["source_relative"].toString())}, {"source_path", work->mapping.root_path}, {"authorized_ns", QString::number(work->mapping.authorized_ns)},
            {"snapshot_id", work->snapshot}, {"total_files", QString::number(work->entries.load())}, {"total_bytes", QString::number(work->bytes.load())},
            {"excluded_entries", QString::number(work->excluded.load())}};
        if (work->cancelled || !save_object(QDir(work->directory).filePath("complete.json"), metadata)) { finish(QStringLiteral("初始化已取消或索引保存失败。")); return; }
        finish({});
        } catch (const std::exception&) { finish(QStringLiteral("初始化扫描失败，未发布不完整索引。")); }
    });
    return true;
}
bool NativeBootstrapSource::page(const NativeShareMapping& mapping, const QString& snapshot,
                                quint64 cursor, QJsonObject* output, QString* error) const {
    if (!mapping.active || snapshot.isEmpty() || QUuid(snapshot).isNull() || QUuid(snapshot).toString(QUuid::WithoutBraces) != snapshot)
        return reject(error, QStringLiteral("初始化快照或授权已失效。"));
    if (m_work && snapshot == m_work->snapshot) {
        if (m_work->mapping.peer != mapping.peer || m_work->mapping.root_id != mapping.root_id || m_work->mapping.mapping_id != mapping.mapping_id || mapping_root(m_work->mapping.root_path, m_work->prepare["source_relative"].toString()) != mapping.root_path || m_work->mapping.authorized_ns != mapping.authorized_ns || (m_work->cancelled && !m_work->done))
            return reject(error, QStringLiteral("初始化授权已失效或任务已取消。"));
        if (!m_work->done) { *output = QJsonObject{{"state", "scanning"}, {"snapshot_id", snapshot}, {"scanned_entries", QString::number(m_work->entries.load())}}; return true; }
        if (!m_work->error.isEmpty()) return reject(error, m_work->error);
    }
    const auto directory = QDir(m_directory).filePath(snapshot);
    QFile metadata(QDir(directory).filePath("complete.json"));
    if (!metadata.open(QIODevice::ReadOnly) || metadata.size() > 16384) return reject(error, QStringLiteral("初始化快照不存在或尚未完成。"));
    const auto object = QJsonDocument::fromJson(metadata.readAll()).object();
    if (object["peer"].toString() != mapping.peer || object["mapping_id"].toString() != mapping.mapping_id || object["root_id"].toString() != mapping.root_id || object["root_path"].toString() != mapping.root_path || object["authorized_ns"].toString() != QString::number(mapping.authorized_ns)) return reject(error, QStringLiteral("初始化快照授权不匹配。"));
    const auto count = object["total_files"].toString().toULongLong();
    if (cursor > count || cursor % kPage != 0) return reject(error, QStringLiteral("初始化分页位置无效。"));
    QJsonArray entries;
    quint64 next = cursor;
    for (; next < count && next - cursor < kPage; ++next) { QJsonObject item; if (!read_record(directory, next, &item)) return reject(error, QStringLiteral("初始化索引损坏。")); entries.append(item); }
    *output = object; output->remove("peer"); output->remove("root_path"); output->remove("authorized_ns"); output->remove("source_path");
    output->insert("state", "ready"); output->insert("cursor", QString::number(cursor)); output->insert("next_cursor", QString::number(next)); output->insert("more", next < count); output->insert("entries", entries);
    return true;
}
bool NativeBootstrapSource::entry(const NativeShareMapping& mapping, const QString& snapshot, quint64 index,
                                 ManifestEntry* output, QString* error) const {
    QJsonObject page_object;
    if (!page(mapping, snapshot, (index / kPage) * kPage, &page_object, error) || page_object["state"] != "ready") return reject(error, QStringLiteral("初始化快照尚未就绪。"));
    const auto entries = page_object["entries"].toArray();
    if (index % kPage >= static_cast<quint64>(entries.size())) return reject(error, QStringLiteral("初始化文件索引无效。"));
    const auto item = entries[static_cast<int>(index % kPage)].toObject();
    output->path = item["path"].toString().toStdString(); output->size_bytes = item["size_bytes"].toString().toULongLong();
    output->digest = item["digest"].toString().mid(7).toStdString();
    const auto key = QString::fromStdString(core::sha256_hex(core::fold_for_comparison(output->path, core::PathRules::windows())));
    QFile stamp(QDir(m_directory).filePath(snapshot + "/keys/" + key.left(2) + "/" + key));
    if (!stamp.open(QIODevice::ReadOnly) || stamp.size() > 32) return reject(error, QStringLiteral("初始化源元数据不可用。"));
    bool ok = false; output->mtime_ns = stamp.readAll().toULongLong(&ok);
    if (!ok) return reject(error, QStringLiteral("初始化源元数据损坏。"));
    return true;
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
