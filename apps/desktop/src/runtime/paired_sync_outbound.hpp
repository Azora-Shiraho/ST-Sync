#pragma once

#include "runtime/paired_sync_journal.hpp"

namespace stsync::desktop {

// One authenticated desktop->phone file transaction. The coordinator provides
// the current connection envelope and detached fresh observations. It owns
// deadlines/retries. No new write can be initiated while pending recovery.
class PairedSyncOutbound {
public:
    enum class Phase { kIdle, kStaging, kApplying, kQuerying, kRecovering, kProven, kBlocked };
    struct Advance {
        std::optional<protocol::PairedSyncMessage> next;
        std::optional<protocol::PairedSyncMessage> applied;
    };

    explicit PairedSyncOutbound(PairedSyncJournal& journal) : m_journal(journal) {}
    std::optional<protocol::PairedSyncMessage> start(PairedSyncJournal::Pending operation,
                                                  const protocol::ControlEnvelope& envelope,
                                                  QString* error);
    std::optional<protocol::PairedSyncMessage> resume(const QString& authorized_peer,
        const QString& active_scope, const protocol::ControlEnvelope& envelope, QString* error);
    Advance response(const QString& authenticated_peer, const protocol::PairedSyncMessage& response,
                     QString* error);
    void interrupted();
    // Use only after both sides were read back and the shared history is saved.
    bool finish_after_history(QString* error);
    Phase phase() const { return m_phase; }
    const std::optional<PairedSyncJournal::Pending>& operation() const { return m_operation; }
    const std::optional<protocol::PairedSyncMessage>& last_request() const { return m_request; }

private:
    std::optional<protocol::PairedSyncMessage> request(protocol::PairedSyncOp op,
        const protocol::ControlEnvelope& envelope, Phase phase, QString* error);
    PairedSyncJournal& m_journal;
    Phase m_phase{Phase::kIdle};
    std::optional<PairedSyncJournal::Pending> m_operation;
    std::optional<protocol::PairedSyncMessage> m_request;
};

}  // namespace stsync::desktop
