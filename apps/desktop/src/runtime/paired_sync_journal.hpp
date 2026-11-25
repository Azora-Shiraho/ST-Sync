#pragma once

#include <QString>
#include <cstdint>
#include <optional>
#include <functional>

#include "stsync/protocol/paired_sync.hpp"

namespace stsync::desktop {

// Desktop coordinator custody for the in-flight apply only. An interrupted
// operation must not be replaced by a new UUID/generation before its durable
// outcome has been queried (or deliberately retained for manual recovery).
class PairedSyncJournal {
public:
    struct Pending {
        QString peer;
        QString scope;
        std::uint64_t expected_revision{0};
        bool target_is_local{false};
        protocol::PairedSyncMessage request;
    };
    struct Job {
        QString peer, pair, scope, mapping, jobId;
        std::uint64_t generation{0};
        bool operator==(const Job&) const = default;
    };
    struct JobResult {
        Job job;
        QString historyBefore, historyAfter, observation;
        bool partial{false};
        bool operator==(const JobResult&) const = default;
    };
    // Persists local finalization separately from individual file apply.
    // The callback must compare the exact baseline under this journal lock,
    // and may only publish the baseline bound by the two fingerprints.
    bool seal_job(const JobResult&, const std::function<bool()>& publish, QString* error) const;
    // Exact lookup. A prepared-but-unsealed result can be recovered
    // only when the persisted baseline already equals that intent's target.
    std::optional<JobResult> job_result(const Job&, const std::function<QString()>& persistedHistory,
                                         QString* error) const;
    explicit PairedSyncJournal(QString directory);
    std::optional<std::uint64_t> reserve_generation(QString* error) const;
    // One pending apply across the desktop coordinator. An exact repeated
    // save succeeds; an unrelated write cannot overwrite pending recovery.
    bool store_pending(const Pending& pending, QString* error) const;
    std::optional<Pending> pending(QString* error) const;
    // The caller may clear only after authoritative outcome and history save.
    bool clear_pending(const Pending& expected, QString* error) const;
private:
    QString m_directory;
};

}  // namespace stsync::desktop
