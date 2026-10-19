#pragma once

#include <QByteArray>
#include <QFile>
#include <QString>
#include <cstdint>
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
};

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
    QString record_path() const { return m_file; }

private:
    bool save(QString* error);
    QString m_directory;
    QString m_file;
    std::vector<NativeShareMapping> m_mappings;
    bool m_loaded{false};
};

// §14.2/§14.3: manifest collection reuses the engine scan and the shared default
// exclusion rules. Content reads stay inside the authorized root and reject
// symbolic link escapes, changed sizes and paths outside the manifest.
class NativeShareSource {
public:
    static bool scan(const NativeShareMapping& mapping, Manifest* manifest, QString* error);
    static bool open(const NativeShareMapping& mapping, const QString& relative_path,
                     const ManifestEntry& entry, QFile* file, QString* error);
    static bool read(QFile* file, quint64 offset, quint64 max_bytes, QByteArray* data,
                     QString* error);
};

}  // namespace stsync::desktop
