#pragma once
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
#include "windows_flat_candidate_gate.hpp"
#endif
#if defined(STSYNC_BOOTSTRAP_TEST_BUILD) && defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD)
#error "Production and fixture bootstrap definitions must not be combined."
#endif
#include "runtime/native_share.hpp"
#include <QJsonObject>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>

namespace stsync::desktop {
class ManagedSourcePause;
// Independent bootstrap index. Only a completed index is readable. The index
// contains no live credentials and never becomes a daily-sync manifest.
class NativeBootstrapSource {
public:
    explicit NativeBootstrapSource(QString directory);
    ~NativeBootstrapSource();
    // Production requests require a current, correctly scoped managed lease.
    // That lease does not exclude external writers, so requests currently fail
    // before creating staging or starting a copy. There is no freeze issuer yet.
    bool start(ManagedSourcePause& pause, const NativeShareMapping& mapping,
               const QJsonObject& prepare, QString* error);
    bool authorize_publication(ManagedSourcePause& pause, const NativeShareMapping& mapping,
                               const QJsonObject& prepare, QString* error) const;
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
#ifdef STSYNC_BOOTSTRAP_TEST_BUILD
    friend struct NativeBootstrapSourceTestAccess;
    // Only fixture tests may exercise the unfrozen copy engine. A completed
    // private copy is never a publication authority or an OS snapshot.
    bool build_validation_copy(const NativeShareMapping& mapping, const QJsonObject& prepare, QString* error);
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
    // Explicit per-call fixture choice. Ordinary builders remain the baseline.
    bool build_validation_copy_impl(const NativeShareMapping& mapping, const QJsonObject& prepare,
                                    QString* error, bool windows_flat_source);
#endif
    using ResourceFeed = std::function<bool(const std::function<bool(std::string_view)>&)>;
    ResourceFeed m_resource_feed;
    // Per-instance fault injection; ordinary callers cannot alter the scan.
    std::function<void(const QString&)> m_before_source_verification;
    std::function<bool(const QString&, const QString&, quint64)> m_storage_checkpoint;
    std::function<void(const QString&)> m_before_completion_claim;
    std::function<void(const QString&)> m_after_completion_claim;
#endif
    struct Work;
    QString m_directory;
    std::shared_ptr<Work> m_work;
    std::thread m_thread;
};
} // namespace stsync::desktop
