#pragma once

#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>
#include <mutex>

namespace stsync::desktop {

// §14.5/§14.7: one local task receipt. The record state is the local receipt
// state (pending/verified/complete/failed/interrupted), not the transfer state
// enumeration carried by task_status; the two answer different questions.
struct NativeTaskRecord {
    QString task_id;
    QString peer;        // paired device the record is bound to
    QString direction;   // "receive" (this node received) or "serve" (this node served)
    QString mapping_id;
    QString root_id;
    QString path;
    QString digest;      // "sha256:<hex>" or empty
    QString staged_content_path;  // local-only path to a verified receive buffer
    QString state;
    quint64 size_bytes{0};
    quint64 transferred_bytes{0};
    quint64 generation{0};
    quint64 updated_utc{0};  // UTC Unix epoch nanoseconds

    bool valid() const;
};

// Read-only presentation data, never authority for execution or receipt reuse.
// All fields come from one locked read. Failure returns no historical content.
struct NativeTaskDisplaySnapshot {
    bool available{false};
    QString error;
    int total_records{0};
    QVector<NativeTaskRecord> received;
    QVector<NativeTaskRecord> served;
};

// Persisted task records for both directions. Writes are atomic and serialized
// through a lock file; a session keeps working after an interrupted transfer
// because the records survive process exit and reconnection.
class NativeTaskStore {
public:
    explicit NativeTaskStore(QString directory, int max_records = 4096);
    bool load(QString* error);
    bool upsert(const NativeTaskRecord& record, QString* error);
    bool find(const QString& task_id, NativeTaskRecord* record) const;
    // §14.7 query: newest first and bounded; never changes persisted records.
    QVector<NativeTaskRecord> query(const QString& peer, const QStringList& task_ids,
                                    const QString& direction, int limit, QString* error = nullptr) const;
    // Call off the GUI thread. Execution must still use fresh query/find reads.
    NativeTaskDisplaySnapshot display_snapshot(const QString& receive_peer,
                                               const QString& serve_peer) const;
    bool usable() const;
    QString error() const;
    int size() const;
    QString record_path() const { return m_file; }

private:
    bool read(QVector<NativeTaskRecord>* records, QString* error) const;
    bool read_locked(QVector<NativeTaskRecord>* records, QString* error) const;
    bool save_locked(const QVector<NativeTaskRecord>& records, QString* error) const;
    void prune(QVector<NativeTaskRecord>* records) const;
    bool set_error(QString* error, const QString& message) const;
    QString record_key(const NativeTaskRecord& record) const;
    QString m_directory;
    QString m_file;
    int m_max_records;
    mutable std::mutex m_error_mutex;
    mutable QString m_error;
};

// True for the record states §14.7 defines.
bool is_native_task_state(const QString& state);

}  // namespace stsync::desktop
