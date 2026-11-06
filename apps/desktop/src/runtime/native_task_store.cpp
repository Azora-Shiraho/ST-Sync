#include "runtime/native_task_store.hpp"
#include "runtime/native_store_lock.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QSet>
#include <algorithm>

namespace stsync::desktop {
namespace {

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

}  // namespace

bool is_native_task_state(const QString& state) {
    return state == QStringLiteral("pending") || state == QStringLiteral("verified") ||
           state == QStringLiteral("complete") || state == QStringLiteral("failed") ||
           state == QStringLiteral("interrupted");
}

bool NativeTaskRecord::valid() const {
    return !task_id.isEmpty() && task_id.size() <= 128 && !peer.isEmpty() && !direction.isEmpty() &&
           (direction == QStringLiteral("receive") || direction == QStringLiteral("serve")) &&
           is_native_task_state(state) && digest.size() <= 71 && path.size() <= 4096;
}

NativeTaskStore::NativeTaskStore(QString directory, int max_records)
    : m_directory(std::move(directory)),
      m_file(QDir(m_directory).absoluteFilePath(QStringLiteral("tasks.json"))),
      m_max_records(max_records > 0 ? max_records : 4096) {}

QString NativeTaskStore::record_key(const NativeTaskRecord& record) const {
    return record.direction + QLatin1Char(':') + record.task_id;
}

bool NativeTaskStore::set_error(QString* error, const QString& message) const {
    std::lock_guard<std::mutex> guard(m_error_mutex);
    m_error = message;
    if (error) *error = message;
    return message.isEmpty();
}

QString NativeTaskStore::error() const {
    std::lock_guard<std::mutex> guard(m_error_mutex);
    return m_error;
}

bool NativeTaskStore::load(QString* error) {
    QVector<NativeTaskRecord> records;
    return read(&records, error);
}

bool NativeTaskStore::usable() const {
    QVector<NativeTaskRecord> records;
    return read(&records, nullptr);
}

int NativeTaskStore::size() const {
    QVector<NativeTaskRecord> records;
    return read(&records, nullptr) ? static_cast<int>(records.size()) : 0;
}

NativeTaskDisplaySnapshot NativeTaskStore::display_snapshot(const QString& receive_peer,
                                                           const QString& serve_peer) const {
    NativeTaskDisplaySnapshot result;
    QVector<NativeTaskRecord> records;
    result.available = read(&records, &result.error);
    if (!result.available) return result;
    result.total_records = static_cast<int>(records.size());
    std::sort(records.begin(), records.end(), [](const auto& left, const auto& right) {
        if (left.updated_utc != right.updated_utc) return left.updated_utc > right.updated_utc;
        return left.task_id < right.task_id;
    });
    for (const auto& record : records) {
        // Match query's limit-before-state-filter semantics for the staged list.
        if (!receive_peer.isEmpty() && record.peer == receive_peer &&
            record.direction == QStringLiteral("receive") && result.received.size() < 256)
            result.received.push_back(record);
        if (!serve_peer.isEmpty() && record.peer == serve_peer &&
            record.direction == QStringLiteral("serve") && result.served.isEmpty())
            result.served.push_back(record);
    }
    return result;
}

bool NativeTaskStore::read(QVector<NativeTaskRecord>* records, QString* error) const {
    QString detail;
    auto lock = lock_native_store(m_file, &detail);
    if (!lock) return set_error(error, detail);
    return read_locked(records, error);
}

bool NativeTaskStore::read_locked(QVector<NativeTaskRecord>* records, QString* error) const {
    records->clear();
    QFile file(m_file);
    if (!file.exists()) return set_error(error, {});
    if (!file.open(QIODevice::ReadOnly))
        return set_error(error, QStringLiteral("无法读取任务记录，请检查文件夹权限。"));
    const QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError)
        return set_error(error, QStringLiteral("任务记录读取中断。"));
    QJsonParseError parse_error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !document.isObject() ||
        document.object().value(QStringLiteral("version")).toInt() != 1 ||
        !document.object().value(QStringLiteral("tasks")).isArray())
        return set_error(error, QStringLiteral("任务记录已损坏，请检查任务记录文件夹。"));
    QVector<NativeTaskRecord> loaded;
    QSet<QString> keys;
    for (const QJsonValue& item : document.object().value(QStringLiteral("tasks")).toArray()) {
        const QJsonObject object = item.toObject();
        NativeTaskRecord record;
        record.task_id = object.value(QStringLiteral("task_id")).toString();
        record.peer = object.value(QStringLiteral("peer")).toString();
        record.direction = object.value(QStringLiteral("direction")).toString();
        record.mapping_id = object.value(QStringLiteral("mapping_id")).toString();
        record.root_id = object.value(QStringLiteral("root_id")).toString();
        record.path = object.value(QStringLiteral("path")).toString();
        record.digest = object.value(QStringLiteral("digest")).toString();
        record.staged_content_path = object.value(QStringLiteral("staged_content_path")).toString();
        record.state = object.value(QStringLiteral("state")).toString();
        if (!item.isObject() || !read_decimal_uint64(object, "size_bytes", &record.size_bytes) ||
            !read_decimal_uint64(object, "transferred_bytes", &record.transferred_bytes) ||
            !read_decimal_uint64(object, "generation", &record.generation) ||
            !read_decimal_uint64(object, "updated_utc", &record.updated_utc) ||
            !record.valid() || keys.contains(record_key(record)))
            return set_error(error, QStringLiteral("任务记录条目无效，请检查任务记录文件夹。"));
        keys.insert(record_key(record));
        loaded.push_back(std::move(record));
    }
    *records = std::move(loaded);
    return set_error(error, {});
}

void NativeTaskStore::prune(QVector<NativeTaskRecord>* records) const {
    auto& m_records = *records;
    if (m_records.size() <= m_max_records) return;
    // Only terminal records are candidates: an in-progress receipt is never
    // dropped, even when the store is above its nominal bound.
    QVector<int> terminal;
    terminal.reserve(m_records.size());
    for (int index = 0; index < m_records.size(); ++index) {
        if (m_records[index].state != QStringLiteral("pending")) terminal.push_back(index);
    }
    std::sort(terminal.begin(), terminal.end(), [&m_records](int left, int right) {
        return m_records[left].updated_utc < m_records[right].updated_utc;
    });
    int remove = m_records.size() - m_max_records;
    QVector<bool> drop(m_records.size(), false);
    for (int cursor = 0; cursor < terminal.size() && remove > 0; ++cursor, --remove) {
        drop[terminal[cursor]] = true;
    }
    QVector<NativeTaskRecord> kept;
    kept.reserve(m_records.size());
    for (int index = 0; index < m_records.size(); ++index) {
        if (!drop[index]) kept.push_back(m_records[index]);
    }
    m_records = std::move(kept);
}

bool NativeTaskStore::save_locked(const QVector<NativeTaskRecord>& records, QString* error) const {
    QJsonArray tasks;
    for (const NativeTaskRecord& record : records) {
        QJsonObject object;
        object.insert(QStringLiteral("task_id"), record.task_id);
        object.insert(QStringLiteral("peer"), record.peer);
        object.insert(QStringLiteral("direction"), record.direction);
        object.insert(QStringLiteral("mapping_id"), record.mapping_id);
        object.insert(QStringLiteral("root_id"), record.root_id);
        object.insert(QStringLiteral("path"), record.path);
        object.insert(QStringLiteral("digest"), record.digest);
        if (!record.staged_content_path.isEmpty()) {
            object.insert(QStringLiteral("staged_content_path"), record.staged_content_path);
        }
        object.insert(QStringLiteral("state"), record.state);
        object.insert(QStringLiteral("size_bytes"), decimal_uint64(record.size_bytes));
        object.insert(QStringLiteral("transferred_bytes"),
                      decimal_uint64(record.transferred_bytes));
        object.insert(QStringLiteral("generation"), decimal_uint64(record.generation));
        object.insert(QStringLiteral("updated_utc"), decimal_uint64(record.updated_utc));
        tasks.append(object);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("tasks"), tasks);
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
    QSaveFile output(m_file);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() ||
        !output.commit()) {
        return set_error(error, QStringLiteral("无法保存任务记录，请检查存储空间和文件夹权限。"));
    }
    return set_error(error, {});
}

bool NativeTaskStore::upsert(const NativeTaskRecord& record, QString* error) {
    if (!record.valid()) {
        return set_error(error, QStringLiteral("任务记录字段无效。"));
    }
    QString detail;
    auto lock = lock_native_store(m_file, &detail);
    if (!lock) return set_error(error, detail);
    QVector<NativeTaskRecord> m_records;
    if (!read_locked(&m_records, error)) return false;
    const QString key = record_key(record);
    bool replaced = false;
    for (NativeTaskRecord& existing : m_records) {
        if (record_key(existing) == key) {
            existing = record;
            replaced = true;
            break;
        }
    }
    if (!replaced) m_records.push_back(record);
    prune(&m_records);
    return save_locked(m_records, error);
}

bool NativeTaskStore::find(const QString& task_id, NativeTaskRecord* record) const {
    if (record == nullptr || task_id.isEmpty()) return false;
    QVector<NativeTaskRecord> m_records;
    if (!read(&m_records, nullptr)) return false;
    for (const NativeTaskRecord& item : m_records) {
        if (item.task_id == task_id) {
            *record = item;
            return true;
        }
    }
    return false;
}

QVector<NativeTaskRecord> NativeTaskStore::query(const QString& peer, const QStringList& task_ids,
                                                 const QString& direction, int limit, QString* error) const {
    QVector<NativeTaskRecord> result;
    if (error) error->clear();
    if (peer.isEmpty() || limit <= 0) return result;
    QVector<NativeTaskRecord> m_records;
    if (!read(&m_records, error)) return result;
    for (const NativeTaskRecord& item : m_records) {
        if (item.peer != peer) continue;
        if (!direction.isEmpty() && item.direction != direction) continue;
        if (!task_ids.isEmpty() && !task_ids.contains(item.task_id)) continue;
        result.push_back(item);
    }
    std::sort(result.begin(), result.end(), [](const NativeTaskRecord& left,
                                               const NativeTaskRecord& right) {
        if (left.updated_utc != right.updated_utc) return left.updated_utc > right.updated_utc;
        return left.task_id < right.task_id;
    });
    if (result.size() > limit) result.resize(limit);
    return result;
}

}  // namespace stsync::desktop
