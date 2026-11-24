#include "runtime/paired_sync_outbound.hpp"

namespace stsync::desktop {
namespace p = stsync::protocol;

std::optional<p::PairedSyncMessage> PairedSyncOutbound::request(
    p::PairedSyncOp op, const p::ControlEnvelope& envelope, Phase phase, QString* error) {
    if (!m_operation) return std::nullopt;
    auto next = m_operation->request;
    next.op = op;
    next.envelope = envelope;
    next.envelope.task_id = next.binding.operation_id;
    if (!p::validate_paired_sync(next)) {
        if (error) *error = QStringLiteral("同步提交绑定无效");
        m_phase = Phase::kBlocked;
        return std::nullopt;
    }
    m_request = next;
    m_phase = phase;
    return next;
}

std::optional<p::PairedSyncMessage> PairedSyncOutbound::start(
    PairedSyncJournal::Pending operation, const p::ControlEnvelope& envelope, QString* error) {
    QString storage;
    if (error) error->clear();
    if (m_phase != Phase::kIdle || operation.target_is_local ||
        operation.request.op != p::PairedSyncOp::kApply ||
        m_journal.pending(&storage) || !storage.isEmpty()) {
        if (error) *error = storage.isEmpty() ? QStringLiteral("请先恢复上次同步") : storage;
        return std::nullopt;
    }
    operation.request.envelope = envelope;
    operation.request.envelope.task_id = operation.request.binding.operation_id;
    m_operation = std::move(operation);
    return request(p::PairedSyncOp::kStage, envelope, Phase::kStaging, error);
}

std::optional<p::PairedSyncMessage> PairedSyncOutbound::resume(const QString& peer,
    const QString& scope, const p::ControlEnvelope& envelope, QString* error) {
    QString storage;
    auto pending = m_journal.pending(&storage);
    if (error) error->clear();
    if (!storage.isEmpty() || !pending || pending->target_is_local ||
        pending->peer != peer || pending->scope != scope) {
        if (error) *error = storage.isEmpty() ? QStringLiteral("恢复范围不一致") : storage;
        return std::nullopt;
    }
    m_operation = std::move(*pending);
    return request(p::PairedSyncOp::kQuery, envelope, Phase::kQuerying, error);
}

PairedSyncOutbound::Advance PairedSyncOutbound::response(
    const QString& peer, const p::PairedSyncMessage& reply, QString* error) {
    if (error) error->clear();
    if (!m_request || !m_operation || peer != m_operation->peer ||
        !p::paired_sync_receipt_matches(*m_request, reply)) return {};
    const auto sent = *m_request;
    const auto phase = m_phase;
    m_request.reset();  // stale/replayed responses cannot move the same phase twice
    if (reply.status == p::PairedSyncStatus::kApplied) {
        if (phase != Phase::kApplying && phase != Phase::kQuerying) {
            // An "applied" claim during new staging never completes a new job.
            m_phase = Phase::kBlocked;
            if (error) *error = QStringLiteral("无法确认同步结果");
            return {};
        }
        m_phase = Phase::kProven;
        return {std::nullopt, reply};
    }
    if (phase == Phase::kStaging && reply.status == p::PairedSyncStatus::kStaged) {
        if (!m_journal.store_pending(*m_operation, error)) {
            m_phase = Phase::kBlocked;
            return {};
        }
        return {request(p::PairedSyncOp::kApply, sent.envelope, Phase::kApplying, error), {}};
    }
    if (phase == Phase::kQuerying && (reply.status == p::PairedSyncStatus::kStaged ||
        reply.status == p::PairedSyncStatus::kInterrupted)) {
        // Restore idempotently under the SAME job, generation, CAS and op ID.
        return {request(p::PairedSyncOp::kApply, sent.envelope, Phase::kApplying, error), {}};
    }
    if (phase == Phase::kQuerying && reply.status == p::PairedSyncStatus::kMissing) {
        // Missing trusted journal evidence cannot be treated as proof that a
        // prior rename did not commit. Preserve pending state; do not blind-write.
        m_phase = Phase::kBlocked;
        if (error) *error = QStringLiteral("无法确认上次提交");
        return {};
    }
    if (phase == Phase::kStaging && reply.status == p::PairedSyncStatus::kInterrupted) {
        // Initial stage is read-only on the destination. The caller can poll
        // this same operation later without replacing a target.
        return {request(p::PairedSyncOp::kStage, sent.envelope, Phase::kStaging, error), {}};
    }
    m_phase = phase == Phase::kApplying ? Phase::kRecovering : Phase::kBlocked;
    if (error) *error = QStringLiteral("同步未完成");
    return {};
}

void PairedSyncOutbound::interrupted() {
    m_request.reset();
    if (m_phase == Phase::kApplying || m_phase == Phase::kQuerying || m_phase == Phase::kProven) {
        m_phase = Phase::kRecovering;
    } else {
        m_operation.reset();
        m_phase = Phase::kIdle;
    }
}

bool PairedSyncOutbound::finish_after_history(QString* error) {
    if (m_phase != Phase::kProven || !m_operation || !m_journal.clear_pending(*m_operation,error))
        return false;
    m_operation.reset();
    m_request.reset();
    m_phase = Phase::kIdle;
    return true;
}

}  // namespace stsync::desktop
