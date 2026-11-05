#pragma once

#include <QByteArray>
#include <QFile>
#include <QLockFile>
#include <QString>
#include <cstdint>
#include <memory>
#include <vector>

#include "engine/manifest.hpp"

namespace stsync::desktop {

// §14.2: one shared directory bound to one paired device. The absolute path and
// the grant time stay on this machine; the wire only carries mapping_id,
// root_id and relative paths.
struct NativeShareMapping {
    QString peer;         // paired device identifier
    QString mapping_id;   // stable mapping identity, kept across re-grants
    QString root_id;      // identity of the current grant / directory
    QString root_path;    // canonical absolute directory, never sent to the peer
    qint64 authorized_ns{0};
    bool active{false};
    QString grant_token;  // local-only grant epoch; empty for legacy persisted records
};

// A short-lived publication permit. Its lock serializes a bounded local queue
// operation with grant/revoke across objects and processes. Release before
// application callbacks; it cannot retract bytes already queued or transmitted.
class NativeShareAuthorization {
public:
    const NativeShareMapping& mapping() const { return m_mapping; }
private:
    friend class NativeShareStore;
    NativeShareMapping m_mapping;
    std::unique_ptr<QLockFile> m_lock;
};

bool same_native_share_grant(const NativeShareMapping& left, const NativeShareMapping& right);

// Persisted per-device share records. Granting again keeps the mapping identity
// and rotates the root identity when the directory changes; revoking makes every
// later manifest and file request fail immediately.
class NativeShareStore {
public:
    explicit NativeShareStore(QString directory);
    bool load(QString* error);
    bool grant(const QString& peer, const QString& root_path, NativeShareMapping* mapping,
               QString* error);
    bool revoke(const QString& peer, QString* error);
    bool mapping(const QString& peer, NativeShareMapping* mapping) const;
    bool any_active() const;
    // Refresh from disk under the shared lock; no cached grant is authority.
    // Nonblocking: contention or unreadable/malformed records deny publication.
    std::unique_ptr<NativeShareAuthorization> authorize(const QString& peer, QString* error) const;
    QString record_path() const { return m_file; }

private:
    bool read_locked(std::vector<NativeShareMapping>* mappings, QString* error) const;
    bool save_locked(const std::vector<NativeShareMapping>& mappings, QString* error) const;
    QString m_directory;
    QString m_file;

};

// §14.2/§14.3: manifest collection reuses the engine scan and the shared default
// exclusion rules. Content reads stay inside the authorized root and reject
// symbolic link escapes, changed sizes and paths outside the manifest.
class NativeShareSource {
public:
    static bool scan(const NativeShareMapping& mapping, Manifest* manifest, QString* error,
                     const ManifestProgressFn& progress = {}, const ScanCancelFn& cancelled = {});
    static bool open(const NativeShareMapping& mapping, const QString& relative_path,
                     const ManifestEntry& entry, QFile* file, QString* error);
    static bool read(QFile* file, quint64 offset, quint64 max_bytes, QByteArray* data,
                     QString* error);
};

// Read-only background job. It captures values, never a session/store/socket.
// Cancellation/destruction does not join on the GUI thread; the worker retains
// its state until the next bounded read boundary. At most two jobs run globally.
class NativeShareScan {
public:
    NativeShareScan();
    ~NativeShareScan();
    NativeShareScan(const NativeShareScan&) = delete;
    NativeShareScan& operator=(const NativeShareScan&) = delete;
    bool start(const NativeShareMapping& mapping, QString* error);
    void cancel();
    bool done() const;
    std::size_t visited() const;
    bool take_result(Manifest* manifest, QString* error);
private:
    struct Work;
    std::shared_ptr<Work> m_work;
    bool m_taken{false};
};

}  // namespace stsync::desktop
