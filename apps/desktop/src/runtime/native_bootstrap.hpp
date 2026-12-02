#pragma once
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
#include "windows_flat_candidate_gate.hpp"
#endif
#if defined(STSYNC_BOOTSTRAP_TEST_BUILD) && defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD)
#error "Production and fixture bootstrap definitions must not be combined."
#endif
#include "runtime/native_share.hpp"
#include <QJsonObject>
#include <QByteArray>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <string_view>

namespace stsync::desktop {
class ManagedSourcePause;
class ManagedLiveSourceHold;
class ManagedSnapshotVerifier;
class PreparedOwnedHelper;
// Independent bootstrap index. Only a completed index is readable. The index
// contains no live credentials and never becomes a daily-sync manifest.
class NativeBootstrapSource {
public:
    explicit NativeBootstrapSource(QString directory);
    ~NativeBootstrapSource();
    // The caller retains a stopped-server lease. This thread-safe predicate
    // must remain true for the entire capture; this method never stops a server.
    bool start_stopped_directory(const NativeShareMapping& mapping,
        const QJsonObject& prepare, std::function<bool()> stopped_current, QString* error);
    // Production requests require a current, correctly scoped managed lease.
    // That lease does not exclude external writers, so requests currently fail
    // before creating staging or starting a copy. There is no freeze issuer yet.
    bool start(ManagedSourcePause& pause, const NativeShareMapping& mapping,
               const QJsonObject& prepare, QString* error);
    // Capture resource input is created internally from the owned helper only.
    // It does not authorize publication of a captured private index.
    bool start_captured(ManagedLiveSourceHold& hold, const NativeShareMapping& mapping,
                        const QJsonObject& prepare, const QString& recovery_parent_path, QString* error,
                        std::shared_ptr<PreparedOwnedHelper> prepared_helper = {});
    // Live in-memory provenance from the authenticated held export only.
    // This getter does not confer publication authority and never trusts disk.
    bool captured_browser_state(const NativeShareMapping& mapping, const QString& snapshot,
                                QJsonObject* output, QString* error) const;
    enum class SealStatus { Pending, Ready, Rejected };
    SealStatus poll_captured_seal(ManagedLiveSourceHold& hold, const NativeShareMapping& mapping,
                                 const QJsonObject& prepare, QString* error);
    bool authorize_captured_publication(ManagedLiveSourceHold& hold, const NativeShareMapping& mapping,
                                        const QJsonObject& prepare, QString* error) const;
    bool authorize_publication(ManagedSourcePause& pause, const NativeShareMapping& mapping,
                               const QJsonObject& prepare, QString* error) const;
    void cancel();
    // Requests cancellation; deletes only this instance's finished owned index.
    // An active worker or unknown ownership is never deleted.
    bool discard_current_private_index(QString* error);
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
    bool open_snapshot_for_request(const NativeShareMapping& mapping, const QString& snapshot,
                                   quint64 index, const QJsonObject& expected_entry,
                                   QFile* output, ManifestEntry* out_entry, QString* error) const;
    // Local preparation details; never includes absolute source paths.
    bool summary(const NativeShareMapping& mapping, const QString& snapshot,
                 QJsonObject* output, QString* error) const;
    // Wire-compatible path validation, independent of filesystem availability.
    static bool snapshot_space_sufficient(qint64 available, quint64 next_file_bytes);
    static bool valid_relative_path(const QString& path);
    static bool unchanged(const NativeShareMapping& mapping, const ManifestEntry& entry);
private:
    using ResourceFeed = std::function<bool(const std::function<bool(std::string_view)>&)>;
    bool build_private_index(const NativeShareMapping&, const QJsonObject&, ResourceFeed, QString* error,
                             bool windows_flat_source = false,
                             std::shared_ptr<std::atomic_bool> capture_cancel = {},
                             std::function<bool()> resource_current = {}, bool native_capture = false, QByteArray browser_state = {},
                             std::shared_ptr<ManagedSnapshotVerifier> program_verifier = {}, std::shared_ptr<QString> resource_error = {});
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
    ResourceFeed m_resource_feed;
    // Per-instance fault injection; ordinary callers cannot alter the scan.
    std::function<void(const QString&)> m_before_source_verification;
    std::function<bool(const QString&, const QString&, quint64)> m_storage_checkpoint;
    std::function<void(const QString&)> m_before_completion_claim;
    std::function<void(const QString&)> m_after_completion_claim;
#endif
    struct Work;
    QString m_directory;
    bool m_discard_requested = false;
    std::shared_ptr<Work> m_work;
    std::thread m_thread;
    mutable QString m_cached_snapshot;
    mutable QString m_cached_grant_token;
    mutable QString m_cached_peer;
    mutable QString m_cached_mapping_id;
    mutable QString m_cached_root_id;
    mutable QString m_cached_root_path;
    mutable qint64 m_cached_authorized_ns = 0;
    mutable quint64 m_cached_count = 0;
};
} // namespace stsync::desktop
