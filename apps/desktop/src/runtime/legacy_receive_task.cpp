#include "runtime/legacy_receive_task.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QUuid>
#include <algorithm>
#include "stsync/core/sha256.hpp"

namespace stsync::desktop {
namespace {

QString task_root(const QString& space) {
    return QDir(space).absoluteFilePath(QStringLiteral(".stsync/legacy-receive"));
}

bool valid_id(const QString& id) {
    const QUuid uuid(id);
    return !uuid.isNull() && uuid.toString(QUuid::WithoutBraces) == id;
}

QString record_path(const QString& space, const QString& id) {
    return task_root(space) + QLatin1Char('/') + id + QStringLiteral("/task.json");
}

bool save_task(const QString& space, const LegacyReceiveTask& task, QString* error) {
    QJsonObject record;
    record.insert("version", 1);
    record.insert("id", task.id);
    record.insert("endpoint", task.endpoint.toString(QUrl::FullyEncoded));
    record.insert("mapping", task.mapping_id);
    record.insert("path", QString::fromStdString(task.entry.path));
    record.insert("bytes", QString::number(task.entry.size_bytes));
    record.insert("digest", QString::fromStdString(task.entry.digest));
    record.insert("received", task.received);
    QSaveFile file(record_path(space, task.id));
    file.setDirectWriteFallback(false);
    const auto bytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        if (error) *error = QStringLiteral("接收任务记录保存失败，保留待恢复状态");
        return false;
    }
    return true;
}

bool verified_file(const QString& path, const ManifestEntry& entry,
                   const std::function<bool()>& cancelled) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || static_cast<std::uint64_t>(file.size()) != entry.size_bytes)
        return false;
    core::Sha256 hash;
    while (!file.atEnd()) {
        if (cancelled && cancelled()) return false;
        const auto bytes = file.read(256 * 1024);
        if (bytes.isEmpty() && file.error() != QFileDevice::NoError) return false;
        hash.update(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    }
    return core::to_lower_hex(hash.finish()) == entry.digest;
}

}  // namespace

bool load_legacy_receive_task(const QString& data_space, const QString& id,
                              LegacyReceiveTask* task, QString* error) {
    const auto fail = [&] {
        if (error) *error = QStringLiteral("接收任务记录无效或损坏");
        return false;
    };
    if (!task || !valid_id(id) || data_space.isEmpty()) return fail();
    QFile file(record_path(data_space, id));
    if (!file.open(QIODevice::ReadOnly) || file.size() > 64 * 1024) return fail();
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(file.readAll(), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject()) return fail();
    const auto object = document.object();
    bool numeric = false;
    const auto size = object.value("bytes").toString().toULongLong(&numeric);
    const auto endpoint = QUrl(object.value("endpoint").toString(), QUrl::StrictMode);
    if (object.value("version").toInt() != 1 || object.value("id").toString() != id ||
        !numeric || !object.value("received").isBool() || !endpoint.isValid() ||
        endpoint.host().isEmpty() || !endpoint.userInfo().isEmpty() || endpoint.hasQuery() ||
        endpoint.hasFragment() || (endpoint.scheme() != "http" && endpoint.scheme() != "https"))
        return fail();
    // Reuse the bounded manifest parser to validate path, size and digest.
    QJsonObject line;
    line.insert("p", object.value("path"));
    line.insert("s", static_cast<double>(size));
    line.insert("m", 0);
    line.insert("h", object.value("digest"));
    const auto manifest = parse_legacy_manifest(QJsonDocument(line).toJson(QJsonDocument::Compact), "task");
    if (!manifest.ok() || manifest.entries.size() != 1) return fail();
    task->id = id;
    task->endpoint = endpoint;
    task->mapping_id = object.value("mapping").toString();
    task->entry = manifest.entries.front();
    task->received = object.value("received").toBool();
    return true;
}

QList<LegacyReceiveTask> legacy_receive_tasks(const QString& data_space) {
    QList<LegacyReceiveTask> tasks;
    if (data_space.isEmpty()) return tasks;
    const QDir root(task_root(data_space));
    for (const auto& id : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name)) {
        LegacyReceiveTask task;
        if (load_legacy_receive_task(data_space, id, &task, nullptr)) tasks.append(task);
    }
    return tasks;
}

bool receive_legacy_batch(LegacyHttpClient& client, const QUrl& endpoint,
                          const LegacyInspection& inspection, const std::vector<ManifestEntry>& entries,
                          const QString& data_space, QString* error,
                          const std::function<bool()>& cancelled,
                          const std::function<void(std::size_t, std::size_t, std::uint64_t, std::uint64_t)>& progress) {
    const auto fail = [&](const QString& message) { if (error) *error = message; return false; };
    if (entries.empty() || data_space.isEmpty() || !QFileInfo(data_space).isAbsolute() ||
        !inspection.ok || !inspection.capabilities.file_read || !client.authenticated_for(endpoint))
        return fail(QStringLiteral("批量接收条件无效"));
    const auto source = endpoint.adjusted(QUrl::NormalizePathSegments | QUrl::StripTrailingSlash);
    const auto mapping = QString::fromStdString(inspection.manifest.mapping_id);
    std::vector<std::string> paths;
    for (const auto& entry : entries) {
        const auto* current = inspection.manifest.find(entry.path);
        if (!current || current->digest != entry.digest || current->size_bytes != entry.size_bytes ||
            std::find(paths.begin(), paths.end(), entry.path) != paths.end())
            return fail(QStringLiteral("批量接收项与清单不符或存在重复路径"));
        paths.push_back(entry.path);
    }
    const auto existing = legacy_receive_tasks(data_space);
    QList<QString> ids;
    for (const auto& entry : entries) {
        if (cancelled && cancelled()) return fail(QStringLiteral("批量接收已取消"));
        QString id;
        for (const auto& task : existing) {
            if (task.endpoint == source && task.mapping_id == mapping && task.entry.path == entry.path &&
                task.entry.digest == entry.digest && task.entry.size_bytes == entry.size_bytes) {
                id = task.id; break;
            }
        }
        if (id.isEmpty()) {
            LegacyReceiveTask task;
            task.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            task.endpoint = source;
            task.mapping_id = mapping;
            task.entry = entry;
            if (!QDir().mkpath(task_root(data_space) + '/' + task.id))
                return fail(QStringLiteral("无法建立批量接收暂存目录"));
            if (!save_task(data_space, task, error)) return false;
            id = task.id;
        }
        ids.append(id);
    }
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (!receive_legacy_task(client, endpoint, inspection, entries[i], data_space,
            ids[static_cast<qsizetype>(i)], nullptr, nullptr, error, cancelled,
            [&](std::uint64_t done, std::uint64_t total) {
                if (progress) progress(i, entries.size(), done, total);
            })) return false;
        if (progress) progress(i + 1, entries.size(), 0, 0);
    }
    return true;
}

bool receive_legacy_task(LegacyHttpClient& client, const QUrl& endpoint,
                         const LegacyInspection& inspection, const ManifestEntry& entry,
                         const QString& data_space, const QString& resume_id,
                         QString* task_id, QString* output, QString* error,
                         const std::function<bool()>& cancelled,
                         const std::function<void(std::uint64_t, std::uint64_t)>& progress) {
    if (error) error->clear();
    const auto fail = [&](const QString& message) { if (error) *error = message; return false; };
    if (data_space.isEmpty() || !QFileInfo(data_space).isAbsolute() ||
        !inspection.ok || !inspection.capabilities.file_read || !client.authenticated_for(endpoint))
        return fail(QStringLiteral("资料空间或节点读取能力无效"));
    const auto* current = inspection.manifest.find(entry.path);
    if (!current || current->digest != entry.digest || current->size_bytes != entry.size_bytes)
        return fail(QStringLiteral("接收项与当前清单不符，请重新核对节点"));
    LegacyReceiveTask task;
    task.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    task.endpoint = endpoint.adjusted(QUrl::NormalizePathSegments | QUrl::StripTrailingSlash);
    task.mapping_id = QString::fromStdString(inspection.manifest.mapping_id);
    task.entry = entry;
    if (!resume_id.isEmpty()) {
        LegacyReceiveTask previous;
        if (!load_legacy_receive_task(data_space, resume_id, &previous, error)) return false;
        if (previous.endpoint != task.endpoint || previous.mapping_id != task.mapping_id ||
            previous.entry.path != entry.path || previous.entry.digest != entry.digest ||
            previous.entry.size_bytes != entry.size_bytes)
            return fail(QStringLiteral("恢复来源或内容身份已变化，请创建新任务"));
        task = previous;
    }
    if (task_id) *task_id = task.id;
    const QString directory = task_root(data_space) + QLatin1Char('/') + task.id;
    const QString destination = directory + QStringLiteral("/content");
    if (output) *output = destination;
    if (cancelled && cancelled()) return fail(QStringLiteral("接收已取消"));
    if (!QDir().mkpath(directory)) return fail(QStringLiteral("无法建立接收任务暂存目录"));
    task.received = false;
    if (!save_task(data_space, task, error)) return false;
    // A completed payload with a lost final receipt can be confirmed locally.
    // Interrupted QSaveFile payloads are retried from byte zero after re-authentication.
    if (!verified_file(destination, entry, cancelled) &&
        !client.fetch_verified(entry, destination, error, cancelled, progress)) return false;
    if (cancelled && cancelled()) return fail(QStringLiteral("接收已取消"));
    task.received = true;
    return save_task(data_space, task, error);
}

}  // namespace stsync::desktop
