#pragma once

// Deploy gate: the decision between "verified staging" and "runtime material
// deployment".
//
// A verified staging task is not a deployment. Before any runtime material is
// replaced, the gate proves item by item that the association is still valid,
// the path stays inside the mapped range, the target can hold the content, the
// user answered the save confirmation for this task, and the instance is paused
// (or stopped) by a pause that belongs to the observed launch generation and
// intent version. The gate is Qt free and read-only: it decides and explains,
// the deployment controller performs the writes.
//
// The decision is only a snapshot of the run intent. A deployment re-checks the
// launch generation and the intent version before, between and after the writes;
// check_run_intent_unchanged is that check.

#include <cstdint>
#include <string>
#include <vector>

#include "engine/run_state.hpp"
#include "stsync/core/relative_path.hpp"

namespace stsync::desktop {

enum class DeployGateCheckKind : std::uint8_t {
    kAssociation = 0,      // device, mapping and association verification
    kRelativePath,         // normalisation, traversal, target root placement
    kExclusion,            // default rules and mapping exclusions
    kTargetCompatibility,  // target path rules and their advisories
    kTargetSpace,          // target material space root exists and is writable
    kStagedContent,        // the verified staging content is still present
    kSaveConfirmation,     // the user saved and confirmed after this task
    kMaintenancePause,     // the instance is stopped under a matching pause
    kRunIntentBaseline,    // generation and intent version stamped for re-check
};

const char* to_string(DeployGateCheckKind kind);

enum class DeployGateCheckStatus : std::uint8_t {
    kPassed = 0,
    kBlocked,
    kNotReached,  // an earlier check blocked, so this one was not evaluated
};

const char* to_string(DeployGateCheckStatus status);

struct DeployGateCheck {
    DeployGateCheckKind kind{DeployGateCheckKind::kAssociation};
    DeployGateCheckStatus status{DeployGateCheckStatus::kNotReached};
    std::string detail;     // Simplified Chinese: what was observed
    std::string next_step;  // Simplified Chinese: what the user can do now
};

enum class DeployGateDecision : std::uint8_t {
    kDeploy = 0,
    kBlocked,
};

const char* to_string(DeployGateDecision decision);

// One verified staging task: the identity the receive task recorded, the mapping
// range it belongs to, and the complete verified content. The content path is
// never the target path and is only read.
struct StagedDeployTask {
    std::string task_id;
    std::string source_task_id;  // original receive task when this is a retry attempt
    std::string scope_id;        // local target identity used by the material baseline
    std::string device_pair;  // source device identity
    std::string mapping_id;
    std::string mapping_relative_root;  // mapping target root inside the material space
    std::string relative_path;          // '/'-separated path inside the mapping
    std::uint64_t size_bytes{0};
    std::string digest;  // lowercase hexadecimal SHA-256
    std::string staged_content_path;  // absolute UTF-8 path of the verified content
    std::string verified_utc;         // when the content finished verifying
};

// The association verification result for this device and mapping, supplied by
// the caller. The gate still checks the path and the target itself.
struct DeployAssociation {
    bool valid{false};
    bool device_authorized{true};
    bool mapping_enabled{true};
    std::string mapping_id;  // empty means the caller only reports valid
    std::string detail;      // Simplified Chinese when valid is false
};

// Observed facts about the target material space root. observe_target_space()
// produces them with a non-destructive probe; a case may pass known facts when
// the host cannot make a directory unwritable.
struct TargetSpaceFacts {
    std::string root;  // absolute UTF-8 path
    bool exists{false};
    bool directory{false};
    bool writable{false};
    std::string detail;  // Simplified Chinese when the root is not usable
};

// Probes the target material space root. Only a probe file inside the sync
// metadata directory is created and removed; user content is never read or
// written.
TargetSpaceFacts observe_target_space(const std::string& absolute_root);

// Instance states that matter to the deployment. The meaning mirrors
// InstanceState in runtime/tavern_runner.hpp; it is repeated here because the
// engine layer must stay Qt free. Keep the two in step.
enum class DeployInstancePhase : std::uint8_t {
    kUnconfigured = 0,
    kPreparing,
    kStopped,
    kStarting,
    kRunning,
    kMaintenancePaused,
    kStopping,
    kFaulted,
    kHostUnavailable,
};

const char* to_string(DeployInstancePhase phase);

struct InstanceSnapshot {
    DeployInstancePhase phase{DeployInstancePhase::kUnconfigured};
    bool process_live{false};
    bool service_reachable{false};
    std::uint64_t generation{0};      // launch generation
    std::uint64_t intent_version{0};  // user start/stop intent revision
    RunIntent intent{RunIntent::kStopped};
    std::string detail;  // optional observation note, Simplified Chinese
};

// The save confirmation the user produced for this task. A missing receipt, a
// receipt that belongs to another task, or a receipt older than the verified
// staging content cannot prove that the delivered content was saved.
struct SaveConfirmation {
    bool present{false};
    bool saved{false};
    std::string receipt_id;
    std::string task_id;        // empty means the receipt is not bound to a task
    std::string confirmed_utc;  // canonical UTC timestamp
};

// The maintenance pause confirmation. It is only valid for the launch generation
// and intent version it was made under.
struct MaintenancePauseConfirmation {
    bool paused{false};
    std::uint64_t generation{0};
    std::uint64_t intent_version{0};
    std::string confirmed_utc;  // canonical UTC timestamp
};

// The run intent the deployment is bound to. A deployment stops as soon as the
// instance no longer matches it.
struct RunIntentStamp {
    std::uint64_t generation{0};
    std::uint64_t intent_version{0};
    RunIntent intent{RunIntent::kStopped};
    DeployInstancePhase phase{DeployInstancePhase::kUnconfigured};
    bool paused{false};
    std::string captured_utc;
};

struct DeployGateInput {
    StagedDeployTask task;
    DeployAssociation association;
    TargetSpaceFacts target_space;
    InstanceSnapshot instance;
    SaveConfirmation save;
    MaintenancePauseConfirmation pause;
    // Rules of the target file system; Windows by default because the material
    // space of this end is addressed by the desktop application.
    core::PathRules target_rules{core::PathRules::windows()};
    // Mapping exclusions, in mapping or material space coordinates. They are
    // normalised with the mapping root before use.
    std::vector<std::string> mapping_exclusions;
};

struct DeployGateResult {
    DeployGateDecision decision{DeployGateDecision::kBlocked};
    std::vector<DeployGateCheck> checks;
    std::vector<std::string> warnings;  // Simplified Chinese, non-blocking
    std::string summary;                // Simplified Chinese, user facing
    std::string next_step;              // Simplified Chinese, user facing
    // Resolved identities for the controller; empty when the gate blocked before
    // they could be validated.
    std::string mapping_relative_root;
    std::string relative_path;
    std::string target_relative_path;  // inside the material space, '/'-separated
    std::string target_absolute_path;
    RunIntentStamp stamp;

    bool deployable() const { return decision == DeployGateDecision::kDeploy; }
    const DeployGateCheck* find(DeployGateCheckKind kind) const;
};

// Evaluates every check in a fixed order. The first blocking check stops the
// later ones, which are reported as kNotReached with the pending reason, so the
// caller gets one actionable blocking reason instead of a wall of failures.
DeployGateResult evaluate_deploy_gate(const DeployGateInput& input);

// True when the instance still matches the stamp: same launch generation, same
// intent version, same intent and same observable phase. A change means the
// deployment must stop and the user has to confirm again.
bool check_run_intent_unchanged(const RunIntentStamp& stamp, const InstanceSnapshot& current,
                                std::string* detail);

}  // namespace stsync::desktop
