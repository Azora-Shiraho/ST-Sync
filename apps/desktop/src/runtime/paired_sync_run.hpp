#pragma once

#include <functional>
#include <optional>
#include <set>

#include "engine/baseline_store.hpp"
#include "engine/paired_sync_history.hpp"
#include "engine/paired_sync_plan.hpp"
#include "runtime/paired_sync_journal.hpp"

namespace stsync::desktop {

// State machine shared by the connected application owner and focused
// verification. It never substitutes eligibility or observations for transport.
class PairedSyncRun {
public:
    struct Config {
        PairedSyncRoots roots;
        std::string pair, baselineMapping, jobId;
        QString authenticatedPeer;
        std::uint64_t generation{0};
    };
    enum class State { kIdle, kAutomatic, kConflicts, kAwaitingReadback, kPartial, kInterrupted, kCompleted };
    using SupportedPath = std::function<bool(std::string_view)>;

    PairedSyncRun(PairedSyncJournal& journal, BaselineStore& baselineStore);
    // No file may become executable until both the owner and peer attest the
    // same whole-instance data contract. A known-user-only share is insufficient.
    bool start(Config config, PairedManifest computer, PairedManifest phone,
               bool wholeInstanceCoverageProven, SupportedPath allowed, QString* error);
    // A process restart may keep only one unresolved durable operation. It
    // can finish that exact operation, never complete the old plan by itself.
    std::optional<protocol::PairedSyncMessage> resumePending(Config config,
        const protocol::ControlEnvelope& envelope, bool wholeInstanceCoverageProven, QString* error);
    std::vector<std::string> conflicts() const;
    bool choose(std::string_view planId, const std::vector<std::pair<std::string,bool>>& choices,
                QString* error = nullptr);
    State state() const { return m_state; }
    const Config& config() const { return m_config; }
    const std::string& scopeId() const { return m_scope; }
    bool hasPartialItems() const { return m_partial; }
    const std::optional<PairedSyncJournal::Pending>& activeOperation() const { return m_active; }

    // Precondition readbacks must come from the current bound roots. An edited
    // file, replacement root, or missing observation is not a new conflict here:
    // this specific plan is invalid and caller must scan again.
    // Caller must persist the returned binding before any target mutation.
    std::optional<PairedSyncJournal::Pending> beginItem(std::string_view operationId,
        const protocol::ControlEnvelope& envelope, const core::EntrySnapshot& computer,
        const core::EntrySnapshot& phone, QString* error);
    const PairedPlannedItem* nextItem() const;

    // Called for a validated terminal destination reply (or locally verified
    // deployment receipt represented as a matching reply). The caller must
    // have independently authenticated/re-read both ends and any peer-side
    // durable history publication. A staged reply cannot use this route.
    bool finishItem(const protocol::PairedSyncMessage& request,
                    const protocol::PairedSyncMessage& receipt,
                    const core::EntrySnapshot& computer, const core::EntrySnapshot& phone,
                    bool destinationProofDurable, bool peerHistoryDurable, QString* error);
    // Verify *fresh* complete inventories again before reporting clean success.
    // Any held files or mismatched readbacks keep the run partial.
    bool finishRun(const PairedManifest& computer, const PairedManifest& phone,
                   bool wholeInstanceCoverageProven, bool peerHistoryDurable, QString* error);
    // Local, exact finalization lookup. A live peer receipt is independent
    // and is still required to advertise bilateral reachability.
    std::optional<PairedSyncJournal::JobResult> finalResult(
        const Config& config, bool wholeInstanceCoverageProven, QString* error) const;
    void interrupted();

private:
    void refreshState();
    PairedSyncJournal& m_journal;
    BaselineStore& m_store;
    Config m_config;
    std::string m_scope;
    SupportedPath m_allowed;
    std::set<std::string, std::less<>> m_selected;
    core::Baseline m_baseline;
    PairedSyncPlan m_plan;
    std::optional<PairedSyncJournal::Pending> m_active;
    std::optional<protocol::PairedSyncMessage> m_expectedReply;
    std::set<std::string, std::less<>> m_finished;
    bool m_partial{false};
    bool m_recoveryOnly{false};
    State m_state{State::kIdle};
};

}  // namespace stsync::desktop
