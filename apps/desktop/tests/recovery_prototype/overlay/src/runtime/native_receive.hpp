#pragma once
#include "engine/recovery_barrier.hpp"

#include <QSaveFile>
#include <QLockFile>
#include <QString>
#include <memory>
#include <functional>
#include "engine/manifest.hpp"
#include "stsync/core/sha256.hpp"

namespace stsync::desktop {
// A content-addressed receipt bound to peer, mapping and grant generation.
// Only staging is writable. No deployment or consensus operation is exposed.
class NativeReceive {
public:
    bool begin(const QString& space, const QString& peer, const QString& mapping,
        const QString& root, const ManifestEntry& entry, QString* error,
        const std::function<bool()>& cancelled = {},
        const std::function<void(quint64, quint64)>& progress = {});
    bool append(const QByteArray& bytes, QString* error);
    bool finish(QString* error, const std::function<bool()>& cancelled = {});
    bool complete() const { return m_complete; }
    quint64 bytes() const { return m_bytes; }
    QString path() const { return m_content; }
    QString id() const { return m_id; }
private:
    RecoveryBarrier::Lease m_recoveryLease;
    bool receipt(bool received, QString* error);
    QString m_peer, m_mapping, m_root, m_content, m_record, m_id;
    ManifestEntry m_entry;
    std::unique_ptr<QLockFile> m_lock;
    std::unique_ptr<QSaveFile> m_output;
    stsync::core::Sha256 m_hash;
    quint64 m_bytes{0};
    bool m_complete{false};
};
}
