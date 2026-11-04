#pragma once
#include "runtime/native_share.hpp"
#include <QJsonObject>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>

namespace stsync::desktop {
// Independent bootstrap index. Only a completed index is readable. The index
// contains no live credentials and never becomes a daily-sync manifest.
class NativeBootstrapSource {
public:
    explicit NativeBootstrapSource(QString directory);
    ~NativeBootstrapSource();
    bool start(const NativeShareMapping& mapping, const QJsonObject& prepare, QString* error);
    void cancel();
    // Removes only owned, incomplete snapshots whose process lease is free.
    bool cleanup_incomplete(QString* error);
    bool busy() const;
    QString snapshot() const;
    bool page(const NativeShareMapping& mapping, const QString& snapshot,
              quint64 cursor, QJsonObject* output, QString* error) const;
    bool entry(const NativeShareMapping& mapping, const QString& snapshot,
               quint64 index, ManifestEntry* output, QString* error) const;
    bool open_snapshot(const NativeShareMapping& mapping, const QString& snapshot,
                       quint64 index, QFile* output, QString* error) const;
    // Local preparation details; never includes absolute source paths.
    bool summary(const NativeShareMapping& mapping, const QString& snapshot,
                 QJsonObject* output, QString* error) const;
    // Wire-compatible path validation, independent of filesystem availability.
    static bool snapshot_space_sufficient(qint64 available, quint64 next_file_bytes);
    static bool valid_relative_path(const QString& path);
    static bool unchanged(const NativeShareMapping& mapping, const ManifestEntry& entry);
private:
    friend struct NativeBootstrapSourceTestAccess;
    // Per-instance fault injection; ordinary callers cannot alter the scan.
    std::function<void(const QString&)> m_before_source_verification;
    struct Work;
    QString m_directory;
    std::shared_ptr<Work> m_work;
    std::thread m_thread;
};
} // namespace stsync::desktop
