#include "runtime/paired_sync_run.hpp"
#include "runtime/paired_sync_whole_scope.hpp"
#include "stsync/material/paired_account_path.hpp"

#include <limits>
#include <map>
#include <utility>

namespace stsync::desktop {
namespace p = stsync::protocol;
namespace c = stsync::core;
namespace {

bool fail(QString* error, const QString& message) {
    if (error) *error = message;
    return false;
}

bool whole_paths(const PairedManifest& manifest) {
    if (manifest.portablePolicy != kPairedPortablePolicy || manifest.heldItems > 50'000) return false;
    for (const auto& entry : manifest.entries) {
        const auto route = material::paired_account_path(entry.path);
        if (!route || route->route == material::PairedMaterialRoute::kPrivate) return false;
    }
    for (const auto& prefix : manifest.excludedPrefixes) {
        if (!fromWholeDataWirePath(prefix)) return false;
    }
    return true;
}

bool copy_action(PairedPlanAction action) {
    return action == PairedPlanAction::kToPc || action == PairedPlanAction::kToPhone;
}

bool same_precondition(const c::EntrySnapshot& observed, const c::EntrySnapshot& planned) {
    // Only a certain absence satisfies the new-target CAS. An unknown
    // observation never counts as absent and cannot authorize a create.
    return (observed.state == c::EntryState::kDeleted && planned.state == c::EntryState::kDeleted) ||
        c::same_observed_content(observed, planned);
}

std::optional<p::PairedSyncContent> wire_content(const c::EntrySnapshot& value) {
    if (!value.has_identity()) return std::nullopt;
    return p::PairedSyncContent{value.content.size_bytes, value.content.digest.qualified()};
}

PairedSyncJournal::Job job_key(const PairedSyncRun::Config& config, const std::string& scope) {
    return {config.authenticatedPeer, QString::fromStdString(config.pair), QString::fromStdString(scope),
        QString::fromStdString(config.baselineMapping), QString::fromStdString(config.jobId), config.generation};
}

QString exact_baseline(const c::Baseline& baseline) {
    return QString::fromStdString(c::ContentDigest::from_bytes(
        p::write_canonical(baseline_to_json(baseline))).hex);
}

QString final_observation(const PairedSyncPlan& plan, const PairedManifest& pc, const PairedManifest& phone) {
    p::JsonArray rows;
    const auto state = [](const c::EntrySnapshot& entry) {
        if (!entry.has_identity()) return p::JsonValue::null();
        return p::JsonValue::array({p::JsonValue::string(entry.content.digest.qualified()),
            p::JsonValue::string(std::to_string(entry.content.size_bytes))});
    };
    for (const auto& item : plan.items) {
        rows.push_back(p::JsonValue::array({p::JsonValue::string(item.path), state(item.local), state(item.remote)}));
    }
    p::JsonArray exclusions;
    const std::set<std::string, std::less<>> sorted(pc.excludedPrefixes.begin(), pc.excludedPrefixes.end());
    for (const auto& path : sorted) exclusions.push_back(p::JsonValue::string(path));
    return QString::fromStdString(c::ContentDigest::from_bytes(p::write_canonical(
        p::JsonValue::array({p::JsonValue::string(pc.portablePolicy), p::JsonValue::array(std::move(rows)),
            p::JsonValue::array(std::move(exclusions)), p::JsonValue::integer(pc.heldItems),
            p::JsonValue::integer(phone.heldItems)}))).hex);
}

bool can_copy_bytes(std::string_view path) {
    const auto route = material::paired_account_path(path);
    return route && route->route == material::PairedMaterialRoute::kCopy;
}

}  // namespace

PairedSyncRun::PairedSyncRun(PairedSyncJournal& journal, BaselineStore& baselineStore)
    : m_journal(journal), m_store(baselineStore) {}

bool PairedSyncRun::start(Config config, PairedManifest computer, PairedManifest phone,
                          bool wholeInstanceCoverageProven, SupportedPath allowed, QString* error) {
    if (error) error->clear();
    if (m_active || (m_state != State::kIdle && m_state != State::kCompleted &&
        m_state != State::kPartial && m_state != State::kInterrupted))
        return fail(error, QStringLiteral("同步任务仍在进行"));
    if (!wholeInstanceCoverageProven || !allowed || !whole_paths(computer) || !whole_paths(phone))
        return fail(error, QStringLiteral("整实例同步范围不可用"));
    QString journalError;
    if (m_journal.pending(&journalError) || !journalError.isEmpty())
        return fail(error, journalError.isEmpty() ? QStringLiteral("请先恢复上次同步") : journalError);
    if (config.generation == 0 || config.jobId.empty() || config.authenticatedPeer.isEmpty() ||
        config.baselineMapping.empty()) return fail(error, QStringLiteral("同步任务绑定无效"));
    auto scope = paired_sync_scope_id(config.pair, config.roots);
    if (scope.empty() || m_store.scope_id() != scope)
        return fail(error, QStringLiteral("同步历史范围不匹配"));
    std::string readError;
    auto baseline = m_store.load(config.baselineMapping, config.pair, &readError);
    if (!readError.empty()) return fail(error, QStringLiteral("无法读取同步历史"));
    if (baseline.scope_id != scope)
        return fail(error, QStringLiteral("同步历史范围不匹配"));
    const PairedPlanBinding bind{
        config.baselineMapping, config.pair, scope, config.roots.computer_read_root, config.roots.phone_read_root};
    auto plan = planPairedSync(bind, computer, phone, baseline);
    if (!plan.ok()) return fail(error, QStringLiteral("同步清单未通过复核"));

    std::set<std::string, std::less<>> selected;
    bool needsChoices = false;
    for (const auto& item : plan.items) {
        if (item.action == PairedPlanAction::kUnchanged || item.action == PairedPlanAction::kHeldDeletion ||
            !can_copy_bytes(item.path) || !allowed(item.path)) continue;
        selected.insert(item.path);
        needsChoices |= item.action == PairedPlanAction::kConflict;
    }
    if (!needsChoices && !pairedProjectionFits(plan, baseline,
            [&selected](auto path) { return selected.contains(path); }))
        return fail(error, QStringLiteral("同步范围超出限制（ST-E4006）"));

    m_selected = std::move(selected);
    m_config = std::move(config);
    m_scope = std::move(scope);
    m_baseline = std::move(baseline);
    m_plan = std::move(plan);
    m_allowed = std::move(allowed);
    m_finished.clear();
    m_partial = computer.heldItems != 0 || phone.heldItems != 0;
    m_recoveryOnly = false;
    for (const auto& item : m_plan.items)
        if (item.action == PairedPlanAction::kHeldDeletion ||
            (item.action != PairedPlanAction::kUnchanged && !m_selected.contains(item.path))) m_partial = true;
    refreshState();
    return true;
}

std::optional<p::PairedSyncMessage> PairedSyncRun::resumePending(Config config,
    const p::ControlEnvelope& envelope, bool wholeInstanceCoverageProven, QString* error) {
    if (error) error->clear();
    if (!wholeInstanceCoverageProven || (m_state != State::kIdle && m_state != State::kInterrupted)) {
        fail(error, QStringLiteral("同步恢复范围不可用"));
        return std::nullopt;
    }
    QString journalError;
    const auto original = m_journal.pending(&journalError);
    const auto scope = paired_sync_scope_id(config.pair, config.roots);
    if (!original || scope.empty() || m_store.scope_id() != scope ||
        original->scope != QString::fromStdString(scope) || original->peer != config.authenticatedPeer ||
        original->request.binding.job_id != config.jobId || original->request.binding.generation != config.generation ||
        !can_copy_bytes(original->request.binding.path) ||
        (m_active && m_active->request.binding != original->request.binding)) {
        fail(error, journalError.isEmpty() ? QStringLiteral("同步恢复绑定不符") : journalError);
        return std::nullopt;
    }
    std::string ioError;
    auto baseline = m_store.load(config.baselineMapping, config.pair, &ioError);
    if (!ioError.empty() || baseline.scope_id != scope) {
        fail(error, QStringLiteral("同步历史范围不匹配"));
        return std::nullopt;
    }
    auto query = original->request;
    query.op = p::PairedSyncOp::kQuery;
    query.envelope = envelope;
    query.envelope.task_id = query.binding.operation_id;
    if (!p::validate_paired_sync(query)) {
        fail(error, QStringLiteral("同步恢复绑定无效"));
        return std::nullopt;
    }
    m_recoveryOnly = !m_active || m_recoveryOnly;
    m_scope = scope;
    m_config = std::move(config);
    m_baseline = std::move(baseline);
    m_active = original;
    m_expectedReply = query;
    m_state = State::kInterrupted;
    return query;
}

std::vector<std::string> PairedSyncRun::conflicts() const {
    std::vector<std::string> paths;
    for (const auto& item : m_plan.items)
        if (item.action == PairedPlanAction::kConflict && m_selected.contains(item.path))
            paths.push_back(item.path);
    return paths;
}

bool PairedSyncRun::choose(std::string_view planId,
                           const std::vector<std::pair<std::string,bool>>& choices, QString* error) {
    if (error) error->clear();
    if (m_state != State::kConflicts || planId != m_config.jobId || m_active) return false;
    auto candidate = m_plan;
    const auto paths = conflicts();
    if (paths.size() != choices.size()) return false;
    std::set<std::string, std::less<>> pending(paths.begin(), paths.end());
    for (const auto& [path, pc] : choices)
        if (!pending.erase(path) || !resolvePairedConflict(candidate, path, pc)) return false;
    if (!pairedProjectionFits(candidate, m_baseline,
            [this](auto path) { return m_selected.contains(path); }))
        return fail(error, QStringLiteral("同步范围超出限制（ST-E4006）"));
    m_plan = std::move(candidate);
    refreshState();
    return true;
}

const PairedPlannedItem* PairedSyncRun::nextItem() const {
    if (!m_allowed) return nullptr;
    for (const auto& item : m_plan.items)
        if (copy_action(item.action) && !m_finished.contains(item.path) && m_selected.contains(item.path)) return &item;
    return nullptr;
}

void PairedSyncRun::refreshState() {
    if (!conflicts().empty()) m_state = State::kConflicts;
    else if (nextItem()) m_state = State::kAutomatic;
    else m_state = State::kAwaitingReadback;
}

std::optional<PairedSyncJournal::Pending> PairedSyncRun::beginItem(std::string_view operationId,
    const p::ControlEnvelope& envelope, const c::EntrySnapshot& computer,
    const c::EntrySnapshot& phone, QString* error) {
    if (error) error->clear();
    const auto* item = nextItem();
    if (m_active || m_state != State::kAutomatic || !item || !m_allowed(item->path) ||
        !same_precondition(computer, item->local) || !same_precondition(phone, item->remote)) {
        fail(error, QStringLiteral("同步计划已变化"));
        return std::nullopt;
    }
    const bool pc = item->action == PairedPlanAction::kToPc;
    const auto& r = m_config.roots;
    p::PairedSyncMessage request;
    request.op = p::PairedSyncOp::kApply;
    request.envelope = envelope;
    request.envelope.task_id = operationId;
    request.binding = {std::string(operationId), m_config.jobId, m_config.generation,
        pc ? r.phone_mapping : r.computer_mapping, pc ? r.phone_read_root : r.computer_read_root,
        pc ? r.computer_mapping : r.phone_mapping, pc ? r.computer_write_root : r.phone_write_root,
        item->path, wire_content(pc ? computer : phone), wire_content(pc ? phone : computer)};
    if (!p::validate_paired_sync(request)) {
        fail(error, QStringLiteral("同步文件绑定无效"));
        return std::nullopt;
    }
    const auto* prior = m_baseline.find(item->path);
    m_expectedReply = request;
    m_active = PairedSyncJournal::Pending{
        m_config.authenticatedPeer, QString::fromStdString(m_scope),
        prior ? prior->revision : 0, pc, std::move(request)};
    return m_active;
}

bool PairedSyncRun::finishItem(const p::PairedSyncMessage& request,
    const p::PairedSyncMessage& receipt, const c::EntrySnapshot& computer, const c::EntrySnapshot& phone,
    bool destinationProofDurable, bool peerHistoryDurable, QString* error) {
    if (error) error->clear();
    if (!m_active || !m_expectedReply || m_active->request.binding != request.binding ||
        m_expectedReply->op != request.op || m_expectedReply->envelope.session_id != request.envelope.session_id ||
        m_expectedReply->envelope.request_id != request.envelope.request_id || !peerHistoryDurable)
        return fail(error, QStringLiteral("双方结果尚未确认"));
    QString journalError;
    const auto pending = m_journal.pending(&journalError);
    if (!pending || pending->peer != m_active->peer || pending->scope != m_active->scope ||
        pending->expected_revision != m_active->expected_revision ||
        pending->target_is_local != m_active->target_is_local || pending->request.binding != request.binding)
        return fail(error, QStringLiteral("提交恢复记录不匹配"));
    std::string ioError;
    auto baseline = m_store.load(m_config.baselineMapping, m_config.pair, &ioError);
    if (!ioError.empty()) return fail(error, QStringLiteral("无法读取同步历史"));
    const PairedSyncHistoryTicket ticket{
        m_config.pair, m_scope, m_config.baselineMapping, m_config.roots,
        m_active->expected_revision, request, m_active->target_is_local};
    const auto outcome = confirm_paired_write(baseline, ticket, receipt, computer, phone, destinationProofDurable);
    if (outcome != PairedSyncHistoryResult::kAdvanced && outcome != PairedSyncHistoryResult::kAlreadyConfirmed)
        return fail(error, QStringLiteral("两端同步结果不符"));
    if (outcome == PairedSyncHistoryResult::kAdvanced && !m_store.save(baseline, &ioError))
        return fail(error, QStringLiteral("无法保存同步历史"));
    if (!m_journal.clear_pending(*pending, error)) return false;
    m_baseline = std::move(baseline);
    m_finished.insert(request.binding.path);
    m_active.reset();
    m_expectedReply.reset();
    if (m_recoveryOnly) m_state = State::kPartial;
    else refreshState();
    return true;
}

bool PairedSyncRun::finishRun(const PairedManifest& pc, const PairedManifest& phone,
                             bool wholeInstanceCoverageProven, bool peerHistoryDurable, QString* error) {
    if (error) error->clear();
    if (m_active || m_state != State::kAwaitingReadback || !wholeInstanceCoverageProven || !peerHistoryDurable ||
        !whole_paths(pc) || !whole_paths(phone))
        return fail(error, QStringLiteral("同步结果仍待核对"));
    const PairedPlanBinding bind{
        m_config.baselineMapping, m_config.pair, m_scope,
        m_config.roots.computer_read_root, m_config.roots.phone_read_root};
    std::string currentError;
    const auto current = m_store.load(m_config.baselineMapping, m_config.pair, &currentError);
    if (!currentError.empty() || exact_baseline(current) != exact_baseline(m_baseline))
        return fail(error, QStringLiteral("同步历史已变化"));
    const auto fresh = planPairedSync(bind, pc, phone, current);
    if (!fresh.ok()) return fail(error, QStringLiteral("无法复核完整清单"));
    m_partial |= pc.heldItems != 0 || phone.heldItems != 0;
    c::TaskResultSet observed;
    observed.task_id = m_config.jobId;
    observed.mapping_id = m_config.baselineMapping;
    observed.device_pair = m_config.pair;
    observed.generation = m_config.generation;
    for (const auto& item : fresh.items) {
        if (item.action != PairedPlanAction::kUnchanged) {
            m_partial = true;
            continue;
        }
        if (item.local.has_identity() && c::same_observed_content(item.local, item.remote)) {
            if (can_copy_bytes(item.path) && m_allowed && m_allowed(item.path))
                observed.items.push_back({item.path, c::VerificationOutcome::kVerified, item.local, {}});
            else m_partial = true;
        }
    }
    // This is independently observed equality from two complete scopes, not
    // the legacy transport's generation-zero verified staging result.
    auto baseline = m_baseline;
    c::ConsensusOptions confirmed;
    confirmed.advance_on_verified = true;
    c::apply_task_result(baseline, observed, confirmed);
    const PairedSyncJournal::JobResult result{job_key(m_config, m_scope),
        exact_baseline(m_baseline), exact_baseline(baseline), final_observation(fresh, pc, phone), m_partial};
    if (!m_journal.seal_job(result, [&] {
        std::string ioError;
        const auto stored = m_store.load(m_config.baselineMapping, m_config.pair, &ioError);
        if (!ioError.empty() || exact_baseline(stored) != result.historyBefore) return false;
        if (result.historyBefore != result.historyAfter && !m_store.save(baseline, &ioError)) return false;
        const auto readback = m_store.load(m_config.baselineMapping, m_config.pair, &ioError);
        return ioError.empty() && exact_baseline(readback) == result.historyAfter;
    }, error)) return false;
    m_baseline = std::move(baseline);
    m_state = m_partial ? State::kPartial : State::kCompleted;
    return true;
}

std::optional<PairedSyncJournal::JobResult> PairedSyncRun::finalResult(
    const Config& config, bool wholeInstanceCoverageProven, QString* error) const {
    if (error) error->clear();
    const auto scope = paired_sync_scope_id(config.pair, config.roots);
    if (!wholeInstanceCoverageProven || scope.empty() || m_store.scope_id() != scope) {
        fail(error, QStringLiteral("同步恢复范围不可用"));
        return std::nullopt;
    }
    return m_journal.job_result(job_key(config, scope), [&] {
        std::string ioError;
        const auto baseline = m_store.load(config.baselineMapping, config.pair, &ioError);
        if (!ioError.empty()) {
            fail(error, QStringLiteral("无法读取同步历史"));
            return QString{};
        }
        return exact_baseline(baseline);
    }, error);
}

void PairedSyncRun::interrupted() {
    if (m_state == State::kCompleted || m_state == State::kIdle) return;
    // No target operation is allowed before its pending record is persisted.
    // Only a verified absence of that record can release an unarmed item; a
    // failed journal read cannot distinguish it from a possibly applied item.
    if (m_active) {
        QString journalError;
        if (!m_journal.pending(&journalError) && journalError.isEmpty()) m_active.reset();
    }
    m_expectedReply.reset();
    m_state = State::kInterrupted;
}

}  // namespace stsync::desktop
