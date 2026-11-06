#pragma once

// Sync controller: previews and executes one mapping on the desktop side.
//
// The controller owns everything that outlives a single page: the baseline of
// each mapping, the current preview, the running task and the recovery pass. It
// runs the engine on a worker thread, so a scan over a large user directory keeps
// the window responsive, and it reports progress and cancellation the same way
// the other long tasks do. Only the baseline is written here; user content is
// written exclusively by the executor in the engine layer.
//
// The Qt free engine supplies the facts and the decisions; this class only
// arranges threads, signals and the lifetime of the results. Every engine value
// the interface needs is reachable while the controller is not busy, so the page
// never reads a structure another thread is filling.

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "engine/baseline_store.hpp"
#include "engine/executor.hpp"
#include "engine/manifest.hpp"
#include "engine/sync_session.hpp"
#include "sync/diff_model.hpp"

namespace stsync::desktop {

// What a preview is built from. All paths are absolute UTF-8.
//
//   sourceRoot  this end's mapping root  (data space + mapping source_relative)
//   targetRoot  the peer's mapping root  (a second local directory, or a
//               directory materialized from the connection)
//   remoteRoot  optional: collect the peer manifest from this directory instead
//               of targetRoot. Empty means targetRoot.
//   skipPeer    true means "preview this end only": the peer manifest is empty,
//               so every local path appears as a one-sided addition.
struct SyncPreviewRequest {
    core::MappingRange mappingRange;
    QStringList managedInstanceRoots;
    QString mappingId;
    QString devicePair;
    QString sourceRoot;
    QString targetRoot;
    QString dataSpaceRoot;
    QString remoteRoot;
    bool skipPeer{false};
};

// The page binds its displayed rows to the published preview revision. The
// controller refuses stale/partial decisions or different roots, then performs
// a single cancellable read-only preflight on the worker before any write.
// The executor retains its own write-time safety checks.
struct SyncExecuteRequest {
    QString mappingId;
    QString devicePair;
    QString sourceRoot;
    QString targetRoot;
    QString dataSpaceRoot;
    QString remoteRoot;
    bool skipPeer{false};
    QString taskId;
    std::uint64_t previewRevision{0};
    QVector<DiffRecord> decisions;  // path and decision of every row of the preview
};

struct SyncExecuteSummary {
    QString taskId;
    bool ok{false};
    bool cancelled{false};
    QString failure;
    int copied{0};
    int deleted{0};
    int confirmed{0};
    int skipped{0};
    int failed{0};
    QString journal;
    QStringList failedPaths;
    int baselineAdvanced{0};
    int baselineRejected{0};
};

class SyncController : public QObject {
    Q_OBJECT

public:
    explicit SyncController(QObject* parent = nullptr);
    ~SyncController() override;

    // Data space of the current profile. The baseline store is re-created when it
    // changes. Returns false while a job is running or publishing its result.
    bool set_data_space(const QString& dataSpaceRoot);
    QString data_space() const;

    bool busy() const { return m_busy; }
    void cancel();
    bool cancel_requested() const { return m_cancelRequested; }

    // Recovery pass over the unfinished journals of the data space. Runs on the
    // calling thread because it must finish before any new task writes.
    QStringList recover_pending();

    void start_preview(const SyncPreviewRequest& request);
    void start_execution(const SyncExecuteRequest& request);

    // Published preview state never aliases the worker snapshot. Terminal
    // signals publish it before busyChanged(false), which permits idle reentry.
    bool has_preview() const { return m_hasSession; }
    QString preview_mapping_id() const;
    int preview_item_count() const;
    QStringList preview_problems() const;
    QStringList preview_exclusions() const;
    std::vector<DiffRecord> preview_records() const;
    // Counts of the plan, recomputed from the current decisions.
    int preview_executable_count() const;
    int preview_pending_count() const;
    int preview_conflict_count() const;
    int preview_managed_program_count() const;

    // Applies one decision so the plan carried by the controller matches the
    // table. The page then asks for fresh records.
    bool decide(const QString& path, core::DecisionChoice choice, const QString& targetName = {});
    int decide_batch(const QStringList& paths, core::DecisionChoice choice);

    // Identity of the published preview and its decisions. Execution must carry
    // this revision; requests captured before a new preview/decision are rejected.
    std::uint64_t preview_revision() const { return m_previewRevision; }

    // The baseline of the current mapping, for tests and diagnostics.
    const core::Baseline& baseline() const { return m_baseline; }

signals:
    void previewStarted(const QString& mappingId);
    // Published on this object's thread at 50 ms intervals, with each scan
    // phase's latest value flushed before the terminal signal.
    void previewProgress(int visited, const QString& current);
    void previewReady(const QString& mappingId, int itemCount);
    void previewFailed(const QString& error);
    void executionStarted(const QString& taskId);
    void executionVerificationProgress(int done, int total, const QString& path);
    void executionBlocked(const QStringList& changedPaths);
    void executionProgress(int done, int total, const QString& path);
    void executionFinished(const SyncExecuteSummary& summary);
    void executionFailed(const QString& error);
    void recoveryFinished(const QStringList& notes);
    void busyChanged(bool busy);
    void baselineChanged(const QString& mappingId);

private:
    struct Job;

    // The job owns the worker, the engine arguments and the results. The
    // controller keeps the only reference; the completion call runs on this
    // object's thread and deletes the job after its results are published.
    void start_job(Job* job);
    void complete(Job* job);
    // Drains at most the two scan phases on this object's thread.
    bool publish_preview_progress(Job* job);
    // Creates the baseline store for the current data space when it is missing.
    void ensure_store();
    void set_busy(bool busy);

    std::filesystem::path m_dataSpaceRoot;
    std::unique_ptr<BaselineStore> m_store;
    SyncSession m_session;
    SyncPreviewRequest m_previewRequest;
    std::uint64_t m_previewRevision{0};
    core::Baseline m_baseline;
    bool m_hasSession{false};
    bool m_busy{false};
    bool m_cancelRequested{false};
    Job* m_active{nullptr};
    std::uint64_t m_jobGeneration{0};
    QTimer m_previewProgressTimer;
};

}  // namespace stsync::desktop
