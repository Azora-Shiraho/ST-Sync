#include "runtime/native_task_store.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <algorithm>

namespace stsync::desktop {
namespace {

bool fail(QString* error, const QString& message) {
    if (error != nullptr) *error = message;
    return false;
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

bool NativeTaskStore::load(QString* error) {
    m_records.clear();
    m_loaded = false;
    m_error.clear();
    QFile file(m_file);
    if (!file.exists()) {
        m_loaded = true;
        return true;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        m_error = QStringLiteral("无法读取任务记录，请检查文件夹权限。");
        return fail(error, m_error);
    }
    const QByteArray bytes = file.readAll();
    file.close();
    QJsonParseError parse_error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
        m_error = QStringLiteral("任务记录已损坏，请检查任务记录文件夹。");
        return fail(error, m_error);
    }
    const QJsonValue tasks = document.object().value(QStringLiteral("tasks"));
    if (tasks.isArray()) {
        for (const QJsonValue& item : tasks.toArray()) {
            if (!item.isObject()) continue;
            const QJsonObject object = item.toObject();
            NativeTaskRecord record;
            record.task_id = object.value(QStringLiteral("task_id")).toString();
            record.peer = object.value(QStringLiteral("peer")).toString();
            record.direction = object.value(QStringLiteral("direction")).toString();
            record.mapping_id = object.value(QStringLiteral("mapping_id")).toString();
            record.root_id = object.value(QStringLiteral("root_id")).toString();
            record.path = object.value(QStringLiteral("path")).toString();
            record.digest = object.value(QStringLiteral("digest")).toString();
            record.staged_content_path =
                object.value(QStringLiteral("staged_content_path")).toString();
            record.state = object.value(QStringLiteral("state")).toString();
            if (!read_decimal_uint64(object, "size_bytes", &record.size_bytes) ||
                !read_decimal_uint64(object, "transferred_bytes", &record.transferred_bytes) ||
                !read_decimal_uint64(object, "generation", &record.generation) ||
                !read_decimal_uint64(object, "updated_utc", &record.updated_utc)) {
                continue;
            }
            if (!record.valid()) continue;
            m_records.push_back(std::move(record));
        }
    }
    m_loaded = true;
    return true;
}

void NativeTaskStore::prune() {
    if (m_records.size() <= m_max_records) return;
    // Only terminal records are candidates: an in-progress receipt is never
    // dropped, even when the store is above its nominal bound.
    QVector<int> terminal;
    terminal.reserve(m_records.size());
    for (int index = 0; index < m_records.size(); ++index) {
        if (m_records[index].state != QStringLiteral("pending")) terminal.push_back(index);
    }
    std::sort(terminal.begin(), terminal.end(), [this](int left, int right) {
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

bool NativeTaskStore::save(QString* error) {
    if (!QDir().mkpath(m_directory)) {
        m_error = QStringLiteral("无法创建任务记录位置，请检查文件夹权限。");
        return fail(error, m_error);
    }
    QLockFile lock(m_file + QStringLiteral(".lock"));
    lock.setStaleLockTime(0);
    if (!lock.tryLock(1000)) {
        m_error = QStringLiteral("任务记录正在被其他操作更新，请稍后重试。");
        return fail(error, m_error);
    }
    QJsonArray tasks;
    for (const NativeTaskRecord& record : m_records) {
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
        m_error = QStringLiteral("无法保存任务记录，请检查存储空间和文件夹权限。");
        return fail(error, m_error);
    }
    m_loaded = true;
    return true;
}

bool NativeTaskStore::upsert(const NativeTaskRecord& record, QString* error) {
    if (!record.valid()) {
        return fail(error, QStringLiteral("任务记录字段无效。"));
    }
    if (!m_loaded && !load(error)) return false;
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
    prune();
    return save(error);
}

bool NativeTaskStore::find(const QString& task_id, NativeTaskRecord* record) const {
    if (record == nullptr || task_id.isEmpty()) return false;
    for (const NativeTaskRecord& item : m_records) {
        if (item.task_id == task_id) {
            *record = item;
            return true;
        }
    }
    return false;
}

QVector<NativeTaskRecord> NativeTaskStore::query(const QString& peer, const QStringList& task_ids,
                                                 const QString& direction, int limit) const {
    QVector<NativeTaskRecord> result;
    if (!m_loaded || peer.isEmpty() || limit <= 0) return result;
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
