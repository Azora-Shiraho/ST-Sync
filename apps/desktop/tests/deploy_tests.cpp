// Deployment gate and transactional deployment cases (DG6).
//
// These run without a window and only use dedicated temporary trees: the target
// material space is a fresh directory, so a real tavern directory is never
// touched. Every case removes its tree afterwards.

#include <test_support.hpp>

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "engine/baseline_store.hpp"
#include "engine/deploy_gate.hpp"
#include "engine/executor.hpp"
#include "engine/toolchain.hpp"
#include "engine/transaction.hpp"
#include "runtime/deployment_controller.hpp"
#include "runtime/tavern_card.hpp"
#include "stsync/core/consensus.hpp"
#include "stsync/core/sha256.hpp"

namespace {

namespace fs = std::filesystem;

using stsync::core::Baseline;
using stsync::core::BaselineEntry;
using stsync::core::ContentDigest;
using stsync::core::EntryState;
using stsync::desktop::DeployGateCheckKind;
using stsync::desktop::DeployGateCheckStatus;
using stsync::desktop::DeployGateDecision;
using stsync::desktop::DeployGateInput;
using stsync::desktop::DeployGateResult;
using stsync::desktop::DeployInstancePhase;
using stsync::desktop::DeploymentOptions;
using stsync::desktop::DeploymentReceipt;
using stsync::desktop::DeploymentSnapshotProvider;
using stsync::desktop::DeploymentStatus;
using stsync::desktop::InstanceSnapshot;
using stsync::desktop::MaintenancePauseConfirmation;
using stsync::desktop::RunIntent;
using stsync::desktop::SaveConfirmation;
using stsync::desktop::TargetSpaceFacts;
using stsync::desktop::TxEntry;
using stsync::desktop::TxHeader;
using stsync::desktop::TxPhase;
using stsync::desktop::append_tx_entry;
using stsync::desktop::append_tx_header;
using stsync::desktop::backup_path_for;
using stsync::desktop::deployment_journal_path;
using stsync::desktop::deployment_receipt_path;
using stsync::desktop::deployment_receipts;
using stsync::desktop::evaluate_deploy_gate;
using stsync::desktop::execute_deployment;
using stsync::desktop::load_deployment_receipt;
using stsync::desktop::observe_target_space;
using stsync::desktop::path_from_utf8;
using stsync::desktop::path_to_utf8;
using stsync::desktop::recover_deployment;
using stsync::desktop::recover_pending_deployments;
using stsync::desktop::staging_file_path;
using stsync::desktop::tx_backup_root;
using stsync::desktop::tx_journal_path;
using stsync::desktop::tx_staging_root;

std::string read_text(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return {};
    }
    std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    return text;
}

void append_png_chunk(QByteArray* png, const QByteArray& type, const QByteArray& data) {
    const auto size = static_cast<std::uint32_t>(data.size());
    png->append(static_cast<char>((size >> 24) & 0xff));
    png->append(static_cast<char>((size >> 16) & 0xff));
    png->append(static_cast<char>((size >> 8) & 0xff));
    png->append(static_cast<char>(size & 0xff));
    png->append(type);
    png->append(data);
    QByteArray crc_input = type + data;
    std::uint32_t crc = 0xffffffffu;
    for (const char value : crc_input) {
        crc ^= static_cast<std::uint8_t>(value);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1u) != 0u ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
        }
    }
    crc ^= 0xffffffffu;
    png->append(static_cast<char>((crc >> 24) & 0xff));
    png->append(static_cast<char>((crc >> 16) & 0xff));
    png->append(static_cast<char>((crc >> 8) & 0xff));
    png->append(static_cast<char>(crc & 0xff));
}

QString write_card_png(const QString& path, const QJsonObject& chara,
                       const std::optional<QJsonObject>& ccv3 = std::nullopt) {
    QByteArray png = QByteArray::fromHex("89504e470d0a1a0a");
    append_png_chunk(&png, QByteArrayLiteral("IHDR"), QByteArray(13, '\0'));
    const auto append_text = [&png](const char* keyword, const QJsonObject& card) {
        QByteArray metadata(keyword);
        metadata.append('\0');
        metadata.append(QJsonDocument(card).toJson(QJsonDocument::Compact).toBase64());
        append_png_chunk(&png, QByteArrayLiteral("tEXt"), metadata);
    };
    append_text("chara", chara);
    if (ccv3.has_value()) append_text("ccv3", *ccv3);
    append_png_chunk(&png, QByteArrayLiteral("IEND"), {});
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return {};
    if (file.write(png) != png.size()) return {};
    return path;
}

void write_text(const fs::path& file, const std::string& content) {
    std::error_code code;
    fs::create_directories(file.parent_path(), code);
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream << content;
}

bool file_equals(const fs::path& file, const std::string& expected) {
    std::error_code code;
    if (!fs::is_regular_file(file, code)) {
        return false;
    }
    return read_text(file) == expected;
}

class DeployFixture {
public:
    explicit DeployFixture(const std::string& name) {
        std::error_code code;
        m_root = fs::temp_directory_path(code) / path_from_utf8("sts-deploy-test-" + name);
        fs::remove_all(m_root, code);
        fs::create_directories(m_root, code);
        m_space = m_root / "material";
        m_staging = m_root / "staging";
        fs::create_directories(m_space, code);
        fs::create_directories(m_staging, code);
    }

    ~DeployFixture() {
        std::error_code code;
        fs::remove_all(m_root, code);
    }

    DeployFixture(const DeployFixture&) = delete;
    DeployFixture& operator=(const DeployFixture&) = delete;

    const fs::path& root() const { return m_root; }
    const fs::path& space() const { return m_space; }
    std::string space_utf8() const { return path_to_utf8(m_space); }
    fs::path target(const std::string& relative) const {
        return m_space / path_from_utf8(relative);
    }

    DeployGateInput input(const std::string& relative_path, const std::string& content,
                          const std::string& task_id = "task-deploy-1") {
        DeployGateInput value;
        value.task.task_id = task_id;
        value.task.device_pair = "device-a";
        value.task.mapping_id = "mapping-a";
        value.task.mapping_relative_root = "tavern";
        value.task.relative_path = relative_path;
        value.task.size_bytes = content.size();
        value.task.digest = stsync::core::sha256_hex(content);
        const fs::path staged = m_staging / path_from_utf8(task_id + ".bin");
        write_text(staged, content);
        value.task.staged_content_path = path_to_utf8(staged);
        value.task.verified_utc = "2026-10-19T10:00:00Z";

        value.association.valid = true;
        value.association.device_authorized = true;
        value.association.mapping_enabled = true;
        value.association.mapping_id = "mapping-a";

        value.target_space.root = space_utf8();
        value.target_space.exists = true;
        value.target_space.directory = true;
        value.target_space.writable = true;

        value.instance.phase = DeployInstancePhase::kMaintenancePaused;
        value.instance.process_live = false;
        value.instance.service_reachable = false;
        value.instance.generation = 7;
        value.instance.intent_version = 3;
        value.instance.intent = RunIntent::kStopped;

        value.save.present = true;
        value.save.saved = true;
        value.save.receipt_id = "save-1";
        value.save.task_id = task_id;
        value.save.confirmed_utc = "2026-10-19T10:05:00Z";

        value.pause.paused = true;
        value.pause.generation = 7;
        value.pause.intent_version = 3;
        value.pause.confirmed_utc = "2026-10-19T10:06:00Z";
        return value;
    }

private:
    fs::path m_root;
    fs::path m_space;
    fs::path m_staging;
};

Baseline make_baseline() {
    Baseline baseline;
    baseline.mapping_id = "mapping-a";
    baseline.device_pair = "device-a";
    return baseline;
}

BaselineEntry present_entry(const std::string& content, std::uint64_t revision = 1) {
    BaselineEntry entry;
    entry.state = EntryState::kPresent;
    entry.content.size_bytes = content.size();
    entry.content.digest = ContentDigest::from_hex(stsync::core::sha256_hex(content));
    entry.revision = revision;
    return entry;
}

DeploymentOptions options_for(const DeployFixture& fixture, Baseline* baseline) {
    DeploymentOptions options;
    options.data_space_root = fixture.space();
    options.baseline = baseline;
    return options;
}

const stsync::desktop::DeployGateCheck* check_of(const DeployGateResult& result,
                                                 DeployGateCheckKind kind) {
    return result.find(kind);
}

}  // namespace

STSYNC_TEST(tavern_character_card_validator_accepts_supported_specs) {
    QTemporaryDir temporary;
    STSYNC_CHECK(temporary.isValid());
    if (!temporary.isValid()) return;

    const QJsonObject v1{{"name", "Sample"}, {"description", ""},
                         {"personality", ""}, {"scenario", ""},
                         {"first_mes", ""}, {"mes_example", ""}};
    const QString v1_path = write_card_png(temporary.filePath("v1.png"), v1);
    STSYNC_CHECK(!v1_path.isEmpty());
    STSYNC_CHECK(stsync::desktop::is_supported_tavern_character_card_png(v1_path));

    const QJsonObject v2_data{
        {"name", "Sample"}, {"description", ""}, {"personality", ""},
        {"scenario", ""}, {"first_mes", ""}, {"mes_example", ""},
        {"creator_notes", ""}, {"system_prompt", ""},
        {"post_history_instructions", ""}, {"alternate_greetings", QJsonArray{}},
        {"tags", QJsonArray{}}, {"creator", ""}, {"character_version", ""},
        {"extensions", QJsonObject{}},
    };
    const QJsonObject v2{{"spec", "chara_card_v2"}, {"spec_version", "2.0"},
                         {"data", v2_data}};
    const QString v2_path = write_card_png(temporary.filePath("v2.png"), v2);
    STSYNC_CHECK(!v2_path.isEmpty());
    STSYNC_CHECK(stsync::desktop::is_supported_tavern_character_card_png(v2_path));

    const QJsonObject v3{{"spec", "chara_card_v3"}, {"spec_version", "3.0"},
                         {"data", QJsonObject{}}};
    const QString v3_path = write_card_png(temporary.filePath("v3.png"), {}, v3);
    STSYNC_CHECK(!v3_path.isEmpty());
    STSYNC_CHECK(stsync::desktop::is_supported_tavern_character_card_png(v3_path));
}

STSYNC_TEST(tavern_character_card_validator_rejects_generic_json_and_honors_ccv3_priority) {
    QTemporaryDir temporary;
    STSYNC_CHECK(temporary.isValid());
    if (!temporary.isValid()) return;

    const QJsonObject unrelated{{"name", "not a card"}, {"custom", true}};
    const QString unrelated_path = write_card_png(temporary.filePath("unrelated.png"), unrelated);
    STSYNC_CHECK(!unrelated_path.isEmpty());
    STSYNC_CHECK(!stsync::desktop::is_supported_tavern_character_card_png(unrelated_path));

    const QJsonObject v1{{"name", "Sample"}, {"description", ""},
                         {"personality", ""}, {"scenario", ""},
                         {"first_mes", ""}, {"mes_example", ""}};
    const QJsonObject invalid_v3{{"spec", "chara_card_v3"}, {"spec_version", "2.0"},
                                 {"data", QJsonObject{}}};
    const QString preferred_v3_path =
        write_card_png(temporary.filePath("preferred-v3.png"), v1, invalid_v3);
    STSYNC_CHECK(!preferred_v3_path.isEmpty());
    STSYNC_CHECK(!stsync::desktop::is_supported_tavern_character_card_png(preferred_v3_path));

    const QString damaged_path = write_card_png(temporary.filePath("damaged.png"), v1);
    QFile damaged_file(damaged_path);
    STSYNC_CHECK(damaged_file.open(QIODevice::ReadOnly));
    const QByteArray valid_png = damaged_file.readAll();
    damaged_file.close();
    const qsizetype text_type = valid_png.indexOf(QByteArrayLiteral("tEXt"));
    STSYNC_CHECK(text_type >= 4);
    if (text_type >= 4) {
        const auto byte = [&valid_png](qsizetype index) {
            return static_cast<std::uint32_t>(static_cast<unsigned char>(valid_png.at(index)));
        };
        const std::uint32_t length = (byte(text_type - 4) << 24) |
                                     (byte(text_type - 3) << 16) |
                                     (byte(text_type - 2) << 8) | byte(text_type - 1);
        const qsizetype crc_index = text_type + 4 + static_cast<qsizetype>(length);
        QByteArray damaged_png = valid_png;
        STSYNC_CHECK(crc_index < damaged_png.size());
        if (crc_index < damaged_png.size()) {
            damaged_png[crc_index] = static_cast<char>(damaged_png.at(crc_index) ^ 1);
            QFile output(temporary.filePath("damaged-crc.png"));
            STSYNC_CHECK(output.open(QIODevice::WriteOnly));
            STSYNC_CHECK_EQ(output.write(damaged_png), damaged_png.size());
            output.close();
            STSYNC_CHECK(!stsync::desktop::is_supported_tavern_character_card_png(
                temporary.filePath("damaged-crc.png")));
        }
    }
}

STSYNC_TEST(deploy_gate_blocks_missing_or_old_save_confirmation) {
    DeployFixture fixture("gate-save");
    DeployGateInput value = fixture.input("data/a.json", "{\"a\":1}");
    value.save = SaveConfirmation{};

    const DeployGateResult blocked = evaluate_deploy_gate(value);
    STSYNC_CHECK_EQ(blocked.decision, DeployGateDecision::kBlocked);
    const auto* check = check_of(blocked, DeployGateCheckKind::kSaveConfirmation);
    STSYNC_CHECK(check != nullptr);
    if (check != nullptr) {
        STSYNC_CHECK_EQ(check->status, DeployGateCheckStatus::kBlocked);
        STSYNC_CHECK(check->detail.find("保存") != std::string::npos);
    }
    STSYNC_CHECK(!blocked.summary.empty());
    STSYNC_CHECK(!blocked.next_step.empty());
    const auto* pause = check_of(blocked, DeployGateCheckKind::kMaintenancePause);
    STSYNC_CHECK(pause != nullptr);
    if (pause != nullptr) {
        STSYNC_CHECK_EQ(pause->status, DeployGateCheckStatus::kNotReached);
    }

    value.save.present = true;
    value.save.saved = true;
    value.save.task_id = value.task.task_id;
    value.save.confirmed_utc = "2026-10-19T09:00:00Z";
    const DeployGateResult stale = evaluate_deploy_gate(value);
    STSYNC_CHECK_EQ(stale.decision, DeployGateDecision::kBlocked);
    const auto* stale_check = check_of(stale, DeployGateCheckKind::kSaveConfirmation);
    STSYNC_CHECK(stale_check != nullptr);
    if (stale_check != nullptr) {
        STSYNC_CHECK(stale_check->detail.find("早于") != std::string::npos);
    }

    value.save.confirmed_utc = "2026-10-19T10:05:00Z";
    STSYNC_CHECK_EQ(evaluate_deploy_gate(value).decision, DeployGateDecision::kDeploy);
}

STSYNC_TEST(deploy_gate_requires_maintenance_pause_while_running) {
    DeployFixture fixture("gate-pause");
    DeployGateInput value = fixture.input("data/a.json", "data");
    value.instance.phase = DeployInstancePhase::kRunning;
    value.instance.process_live = true;
    value.instance.service_reachable = true;
    value.pause = MaintenancePauseConfirmation{};

    const DeployGateResult running = evaluate_deploy_gate(value);
    STSYNC_CHECK_EQ(running.decision, DeployGateDecision::kBlocked);
    const auto* check = check_of(running, DeployGateCheckKind::kMaintenancePause);
    STSYNC_CHECK(check != nullptr);
    if (check != nullptr) {
        STSYNC_CHECK_EQ(check->status, DeployGateCheckStatus::kBlocked);
        STSYNC_CHECK(check->detail.find("运行") != std::string::npos);
    }

    value.instance.phase = DeployInstancePhase::kMaintenancePaused;
    value.instance.process_live = false;
    value.instance.service_reachable = false;
    value.pause.paused = true;
    value.pause.generation = 6;
    value.pause.intent_version = 3;
    const DeployGateResult stale = evaluate_deploy_gate(value);
    STSYNC_CHECK_EQ(stale.decision, DeployGateDecision::kBlocked);
    const auto* stale_check = check_of(stale, DeployGateCheckKind::kMaintenancePause);
    STSYNC_CHECK(stale_check != nullptr);
    if (stale_check != nullptr) {
        STSYNC_CHECK(stale_check->detail.find("代次") != std::string::npos);
    }

    value.pause = MaintenancePauseConfirmation{};
    value.instance.phase = DeployInstancePhase::kStopped;
    STSYNC_CHECK_EQ(evaluate_deploy_gate(value).decision, DeployGateDecision::kDeploy);
}

STSYNC_TEST(deploy_gate_blocks_traversal_and_excluded_paths) {
    DeployFixture fixture("gate-paths");

    const DeployGateResult traversal = evaluate_deploy_gate(fixture.input("../outside.json", "x"));
    STSYNC_CHECK_EQ(traversal.decision, DeployGateDecision::kBlocked);
    const auto* path_check = check_of(traversal, DeployGateCheckKind::kRelativePath);
    STSYNC_CHECK(path_check != nullptr);
    if (path_check != nullptr) {
        STSYNC_CHECK_EQ(path_check->status, DeployGateCheckStatus::kBlocked);
    }

    const DeployGateResult default_excluded =
        evaluate_deploy_gate(fixture.input(".stsync/state.json", "x"));
    STSYNC_CHECK_EQ(default_excluded.decision, DeployGateDecision::kBlocked);
    const auto* exclusion = check_of(default_excluded, DeployGateCheckKind::kExclusion);
    STSYNC_CHECK(exclusion != nullptr);
    if (exclusion != nullptr) {
        STSYNC_CHECK_EQ(exclusion->status, DeployGateCheckStatus::kBlocked);
    }

    STSYNC_CHECK_EQ(evaluate_deploy_gate(fixture.input("node_modules/pkg/index.js", "x")).decision,
                    DeployGateDecision::kBlocked);

    DeployGateInput mapping_excluded = fixture.input("secret/key.txt", "x");
    mapping_excluded.mapping_exclusions = {"secret"};
    STSYNC_CHECK_EQ(evaluate_deploy_gate(mapping_excluded).decision,
                    DeployGateDecision::kBlocked);

    // Association failures are reported before the later checks run.
    DeployGateInput invalid_association = fixture.input("data/a.json", "x");
    invalid_association.association.valid = false;
    const DeployGateResult association = evaluate_deploy_gate(invalid_association);
    const auto* not_reached = check_of(association, DeployGateCheckKind::kExclusion);
    STSYNC_CHECK(not_reached != nullptr);
    if (not_reached != nullptr) {
        STSYNC_CHECK_EQ(not_reached->status, DeployGateCheckStatus::kNotReached);
    }
}

STSYNC_TEST(deploy_gate_blocks_unwritable_or_missing_target_space) {
    DeployFixture fixture("gate-target");
    DeployGateInput value = fixture.input("data/a.json", "data");
    value.target_space.writable = false;
    const DeployGateResult unwritable = evaluate_deploy_gate(value);
    STSYNC_CHECK_EQ(unwritable.decision, DeployGateDecision::kBlocked);
    const auto* check = check_of(unwritable, DeployGateCheckKind::kTargetSpace);
    STSYNC_CHECK(check != nullptr);
    if (check != nullptr) {
        STSYNC_CHECK(check->detail.find("不可写") != std::string::npos);
    }

    const TargetSpaceFacts missing =
        observe_target_space(path_to_utf8(fixture.root() / "missing"));
    STSYNC_CHECK(!missing.exists);
    STSYNC_CHECK(!missing.writable);
    value.target_space = missing;
    STSYNC_CHECK_EQ(evaluate_deploy_gate(value).decision, DeployGateDecision::kBlocked);

    const TargetSpaceFacts real = observe_target_space(fixture.space_utf8());
    STSYNC_CHECK(real.exists);
    STSYNC_CHECK(real.directory);
    STSYNC_CHECK(real.writable);
}

STSYNC_TEST(deployment_controller_writes_nothing_when_gate_blocks) {
    DeployFixture fixture("controller-blocked");
    DeployGateInput value = fixture.input("data/a.json", "new");
    value.save.present = false;

    const DeploymentReceipt receipt = execute_deployment(value, options_for(fixture, nullptr));
    STSYNC_CHECK_EQ(receipt.status, DeploymentStatus::kBlocked);
    STSYNC_CHECK(!fs::exists(fixture.target("tavern/data/a.json")));
    STSYNC_CHECK(!fs::exists(deployment_receipt_path(fixture.space(), value.task.task_id)));
    STSYNC_CHECK(!fs::exists(deployment_journal_path(fixture.space(), value.task.task_id)));
}

STSYNC_TEST(deployment_controller_deploys_backs_up_and_advances_consensus) {
    DeployFixture fixture("controller-success");
    const std::string old_content = "{\"user\":\"old\"}";
    write_text(fixture.target("tavern/data/a.json"), old_content);

    Baseline baseline = make_baseline();
    baseline.entries.emplace("data/a.json", present_entry(old_content));
    BaselineEntry untouched;
    untouched.state = EntryState::kPresent;
    untouched.content.size_bytes = 5;
    untouched.content.digest = ContentDigest::from_hex(stsync::core::sha256_hex("other"));
    untouched.revision = 9;
    baseline.entries.emplace("settings/other.json", untouched);
    baseline.revision = 2;

    DeployGateInput value = fixture.input("data/a.json", "{\"user\":\"new\"}");
    const DeploymentReceipt receipt = execute_deployment(value, options_for(fixture, &baseline));

    STSYNC_CHECK_EQ(receipt.status, DeploymentStatus::kDeployed);
    STSYNC_CHECK(receipt.committed);
    STSYNC_CHECK_EQ(receipt.items.size(), std::size_t{1});
    if (!receipt.items.empty()) {
        STSYNC_CHECK(receipt.items.front().post_verified);
        STSYNC_CHECK_EQ(receipt.items.front().digest, value.task.digest);
        STSYNC_CHECK(file_equals(path_from_utf8(receipt.items.front().backup_path), old_content));
    }
    STSYNC_CHECK(file_equals(fixture.target("tavern/data/a.json"), "{\"user\":\"new\"}"));

    const auto entry = baseline.entries.find("data/a.json");
    STSYNC_CHECK(entry != baseline.entries.end());
    if (entry != baseline.entries.end()) {
        STSYNC_CHECK_EQ(entry->second.state, EntryState::kPresent);
        STSYNC_CHECK_EQ(entry->second.content.digest.hex, value.task.digest);
        STSYNC_CHECK_EQ(entry->second.content.size_bytes, value.task.size_bytes);
    }
    const auto other = baseline.entries.find("settings/other.json");
    STSYNC_CHECK(other != baseline.entries.end());
    if (other != baseline.entries.end()) {
        STSYNC_CHECK_EQ(other->second.revision, std::uint64_t{9});
    }
    STSYNC_CHECK(baseline.entries.size() == std::size_t{2});
    STSYNC_CHECK(receipt.consensus_advanced);

    stsync::desktop::BaselineStore baseline_store(fixture.space());
    std::string baseline_error;
    const Baseline persisted = baseline_store.load("mapping-a", "device-a", &baseline_error);
    STSYNC_CHECK(baseline_error.empty());
    const auto persisted_entry = persisted.entries.find("data/a.json");
    STSYNC_CHECK(persisted_entry != persisted.entries.end());
    if (persisted_entry != persisted.entries.end()) {
        STSYNC_CHECK_EQ(persisted_entry->second.content.digest.hex, value.task.digest);
    }

    const auto loaded = load_deployment_receipt(fixture.space(), value.task.task_id);
    STSYNC_CHECK(loaded.has_value());
    if (loaded.has_value()) {
        STSYNC_CHECK_EQ(loaded->status, DeploymentStatus::kDeployed);
        STSYNC_CHECK_EQ(loaded->digest, value.task.digest);
        STSYNC_CHECK_EQ(loaded->source_task_id, value.task.task_id);
        STSYNC_CHECK_EQ(loaded->generation, value.instance.generation);
        STSYNC_CHECK_EQ(loaded->intent_version, value.instance.intent_version);
    }
    STSYNC_CHECK_EQ(deployment_receipts(fixture.space()).size(), std::size_t{1});
}

STSYNC_TEST(deployment_controller_detects_tampered_staging) {
    DeployFixture fixture("controller-tampered");
    write_text(fixture.target("tavern/data/a.json"), "existing");
    DeployGateInput value = fixture.input("data/a.json", "verified");
    write_text(path_from_utf8(value.task.staged_content_path), "tampered");

    Baseline baseline = make_baseline();
    baseline.entries.emplace("data/a.json", present_entry("existing"));
    const DeploymentReceipt receipt = execute_deployment(value, options_for(fixture, &baseline));
    STSYNC_CHECK_EQ(receipt.status, DeploymentStatus::kFailed);
    STSYNC_CHECK(file_equals(fixture.target("tavern/data/a.json"), "existing"));
    STSYNC_CHECK_EQ(baseline.entries.at("data/a.json").content.digest.hex,
                    stsync::core::sha256_hex("existing"));
    STSYNC_CHECK(!receipt.consensus_advanced);
}

STSYNC_TEST(deployment_controller_aborts_when_intent_version_changes) {
    DeployFixture fixture("controller-abort");
    const std::string old_content = "old";
    write_text(fixture.target("tavern/data/a.json"), old_content);
    DeployGateInput value = fixture.input("data/a.json", "new");
    Baseline baseline = make_baseline();
    baseline.entries.emplace("data/a.json", present_entry(old_content));

    InstanceSnapshot changed = value.instance;
    changed.intent_version = 4;
    int calls = 0;
    const DeploymentSnapshotProvider provider = [&value, &changed, &calls]() {
        ++calls;
        return calls == 1 ? value.instance : changed;
    };
    const DeploymentReceipt receipt =
        execute_deployment(value, options_for(fixture, &baseline), provider);

    STSYNC_CHECK_EQ(receipt.status, DeploymentStatus::kAborted);
    STSYNC_CHECK(receipt.aborted);
    STSYNC_CHECK(receipt.failure.find("意图版本") != std::string::npos);
    STSYNC_CHECK(file_equals(fixture.target("tavern/data/a.json"), old_content));
    STSYNC_CHECK_EQ(baseline.entries.at("data/a.json").content.digest.hex,
                    stsync::core::sha256_hex(old_content));
    STSYNC_CHECK(fs::exists(deployment_journal_path(fixture.space(), value.task.task_id)));

    const DeploymentReceipt recovery =
        recover_deployment(fixture.space(), value.task.task_id);
    STSYNC_CHECK_EQ(recovery.status, DeploymentStatus::kRecovered);
    STSYNC_CHECK(file_equals(fixture.target("tavern/data/a.json"), old_content));
    STSYNC_CHECK_EQ(baseline.entries.at("data/a.json").content.digest.hex,
                    stsync::core::sha256_hex(old_content));
}

STSYNC_TEST(deployment_controller_cancel_before_staging_leaves_target_untouched) {
    DeployFixture fixture("cancel-before-staging");
    write_text(fixture.target("tavern/data/a.json"), "old");
    auto value = fixture.input("data/a.json", "new");
    Baseline baseline = make_baseline();
    baseline.entries.emplace("data/a.json", present_entry("old"));
    const auto receipt = execute_deployment(value, options_for(fixture, &baseline),
        {}, {}, [] { return true; });
    STSYNC_CHECK_EQ(receipt.status, DeploymentStatus::kAborted);
    STSYNC_CHECK(!receipt.committed);
    STSYNC_CHECK(!receipt.consensus_advanced);
    STSYNC_CHECK(file_equals(fixture.target("tavern/data/a.json"), "old"));
    STSYNC_CHECK_EQ(baseline.entries.at("data/a.json").content.digest.hex,
                    stsync::core::sha256_hex("old"));
    STSYNC_CHECK_EQ(recover_deployment(fixture.space(), value.task.task_id).status,
                    DeploymentStatus::kRecovered);
}

STSYNC_TEST(deployment_controller_cancels_staged_write_and_recovers_for_retry) {
    for (const bool existing_target : {false, true}) {
        DeployFixture fixture(existing_target ? "cancel-existing" : "cancel-new");
        const std::string path = "data/a.json";
        const fs::path target = fixture.target("tavern/" + path);
        Baseline baseline = make_baseline();
        if (existing_target) {
            write_text(target, "old");
            baseline.entries.emplace(path, present_entry("old"));
        }
        stsync::desktop::BaselineStore store(fixture.space());
        std::string error;
        STSYNC_CHECK(store.save(baseline, &error));
        const auto revision = baseline.revision;
        DeployGateInput value = fixture.input(path, "new");
        bool cancel_requested = false;
        int snapshots = 0;
        const DeploymentSnapshotProvider provider = [&] {
            // The second snapshot runs after staging and before replacement.
            if (++snapshots == 2) cancel_requested = true;
            return value.instance;
        };
        const auto receipt = execute_deployment(value, options_for(fixture, &baseline),
            provider, {}, [&] { return cancel_requested; });
        STSYNC_CHECK_EQ(receipt.status, DeploymentStatus::kAborted);
        STSYNC_CHECK(receipt.aborted);
        STSYNC_CHECK(!receipt.committed);
        STSYNC_CHECK(!receipt.consensus_advanced);
        STSYNC_CHECK_EQ(baseline.revision, revision);
        STSYNC_CHECK_EQ(fs::exists(target), existing_target);
        if (existing_target) STSYNC_CHECK(file_equals(target, "old"));
        const auto persisted = store.load("mapping-a", "device-a", &error);
        STSYNC_CHECK(error.empty());
        STSYNC_CHECK_EQ(persisted.revision, revision);
        STSYNC_CHECK_EQ(persisted.entries.size(), baseline.entries.size());
        if (existing_target) {
            STSYNC_CHECK_EQ(persisted.entries.at(path).content.digest.hex,
                            stsync::core::sha256_hex("old"));
        }
        const auto journal = stsync::desktop::read_tx_journal(
            deployment_journal_path(fixture.space(), value.task.task_id));
        STSYNC_CHECK(journal.has_value());
        if (journal) {
            STSYNC_CHECK(!journal->finished);
            STSYNC_CHECK(!journal->entries.empty());
            if (!journal->entries.empty()) {
                STSYNC_CHECK_EQ(journal->entries.back().phase, TxPhase::kStaged);
            }
        }
        const auto saved = load_deployment_receipt(fixture.space(), value.task.task_id);
        STSYNC_CHECK(saved.has_value());
        if (saved) STSYNC_CHECK_EQ(saved->status, DeploymentStatus::kAborted);
        STSYNC_CHECK_EQ(execute_deployment(value, options_for(fixture, &baseline)).status,
                        DeploymentStatus::kNeedsRecovery);
        STSYNC_CHECK_EQ(recover_deployment(fixture.space(), value.task.task_id).status,
                        DeploymentStatus::kRecovered);
        STSYNC_CHECK_EQ(fs::exists(target), existing_target);
        if (existing_target) STSYNC_CHECK(file_equals(target, "old"));
        STSYNC_CHECK_EQ(baseline.revision, revision);
        // Recovery closes the old attempt; the UI retries with a fresh identity.
        STSYNC_CHECK_EQ(execute_deployment(value, options_for(fixture, &baseline)).status,
                        DeploymentStatus::kConflict);
        auto retry = fixture.input(path, "new", "task-deploy-1.deploy-1");
        retry.task.source_task_id = value.task.task_id;
        STSYNC_CHECK_EQ(execute_deployment(retry, options_for(fixture, &baseline)).status,
                        DeploymentStatus::kDeployed);
        STSYNC_CHECK(file_equals(target, "new"));
    }
}

STSYNC_TEST(deployment_controller_late_cancel_keeps_committed_result) {
    DeployFixture fixture("cancel-after-commit");
    auto value = fixture.input("data/a.json", "new");
    Baseline baseline = make_baseline();
    bool cancel_requested = false;
    int snapshots = 0;
    const DeploymentSnapshotProvider provider = [&] {
        // The third snapshot runs after replacement and digest verification.
        if (++snapshots == 3) cancel_requested = true;
        return value.instance;
    };
    const auto receipt = execute_deployment(value, options_for(fixture, &baseline),
        provider, {}, [&] { return cancel_requested; });
    STSYNC_CHECK(cancel_requested);
    STSYNC_CHECK_EQ(receipt.status, DeploymentStatus::kDeployed);
    STSYNC_CHECK(receipt.committed);
    STSYNC_CHECK(!receipt.aborted);
    STSYNC_CHECK(receipt.consensus_advanced);
    STSYNC_CHECK(file_equals(fixture.target("tavern/data/a.json"), "new"));
    STSYNC_CHECK_EQ(baseline.entries.at("data/a.json").content.digest.hex, value.task.digest);
}

STSYNC_TEST(deployment_controller_partial_batch_cancel_preserves_completed_item) {
    DeployFixture fixture("cancel-partial-batch");
    Baseline baseline = make_baseline();
    auto first = fixture.input("data/a.json", "first", "batch-first");
    STSYNC_CHECK_EQ(execute_deployment(first, options_for(fixture, &baseline)).status,
                    DeploymentStatus::kDeployed);
    const auto revision = baseline.revision;
    auto second = fixture.input("data/b.json", "second", "batch-second");
    bool cancel_requested = false;
    int snapshots = 0;
    const DeploymentSnapshotProvider provider = [&] {
        if (++snapshots == 2) cancel_requested = true;
        return second.instance;
    };
    const auto receipt = execute_deployment(second, options_for(fixture, &baseline),
        provider, {}, [&] { return cancel_requested; });
    STSYNC_CHECK_EQ(receipt.status, DeploymentStatus::kAborted);
    STSYNC_CHECK_EQ(recover_deployment(fixture.space(), second.task.task_id).status,
                    DeploymentStatus::kRecovered);
    STSYNC_CHECK(file_equals(fixture.target("tavern/data/a.json"), "first"));
    STSYNC_CHECK(!fs::exists(fixture.target("tavern/data/b.json")));
    STSYNC_CHECK_EQ(baseline.revision, revision);
    STSYNC_CHECK_EQ(baseline.entries.size(), std::size_t{1});
    const auto completed = load_deployment_receipt(fixture.space(), first.task.task_id);
    STSYNC_CHECK(completed.has_value());
    if (completed) STSYNC_CHECK_EQ(completed->status, DeploymentStatus::kDeployed);
    STSYNC_CHECK_EQ(execute_deployment(first, options_for(fixture, &baseline)).status,
                    DeploymentStatus::kAlreadyDeployed);
}

STSYNC_TEST(deployment_controller_is_idempotent_and_reports_conflict) {
    DeployFixture fixture("controller-idempotent");
    DeployGateInput value = fixture.input("data/a.json", "first");
    Baseline baseline = make_baseline();
    const DeploymentOptions options = options_for(fixture, &baseline);

    STSYNC_CHECK_EQ(execute_deployment(value, options).status, DeploymentStatus::kDeployed);
    const std::size_t baseline_size = baseline.entries.size();
    const std::string task_id = value.task.task_id;

    const DeploymentReceipt repeat = execute_deployment(value, options);
    STSYNC_CHECK_EQ(repeat.status, DeploymentStatus::kAlreadyDeployed);
    STSYNC_CHECK_EQ(baseline.entries.size(), baseline_size);
    STSYNC_CHECK(file_equals(fixture.target("tavern/data/a.json"), "first"));

    DeployGateInput different = fixture.input("data/a.json", "second", task_id);
    const DeploymentReceipt conflict = execute_deployment(different, options);
    STSYNC_CHECK_EQ(conflict.status, DeploymentStatus::kConflict);
    STSYNC_CHECK(file_equals(fixture.target("tavern/data/a.json"), "first"));
    STSYNC_CHECK_EQ(baseline.entries.size(), baseline_size);
}

STSYNC_TEST(deployment_controller_blocks_concurrent_local_edits) {
    DeployFixture fixture("controller-local-conflict");
    const std::string previous = "last shared version";
    const std::string local_edit = "local edit";
    const std::string received = "phone edit";
    write_text(fixture.target("tavern/data/a.json"), local_edit);
    DeployGateInput value = fixture.input("data/a.json", received);
    Baseline baseline = make_baseline();
    baseline.entries.emplace("data/a.json", present_entry(previous));

    const DeploymentReceipt receipt = execute_deployment(value, options_for(fixture, &baseline));

    STSYNC_CHECK_EQ(receipt.status, DeploymentStatus::kConflict);
    STSYNC_CHECK(receipt.failure.find("修改") != std::string::npos);
    STSYNC_CHECK(file_equals(fixture.target("tavern/data/a.json"), local_edit));
    STSYNC_CHECK(file_equals(path_from_utf8(value.task.staged_content_path), received));
    STSYNC_CHECK(baseline.entries.at("data/a.json").content.digest.hex ==
                 stsync::core::sha256_hex(previous));
    STSYNC_CHECK(!fs::exists(deployment_journal_path(fixture.space(), value.task.task_id)));
}

STSYNC_TEST(deployment_controller_blocks_delete_modify_conflict) {
    DeployFixture fixture("controller-delete-conflict");
    DeployGateInput value = fixture.input("data/a.json", "phone edit");
    Baseline baseline = make_baseline();
    baseline.entries.emplace("data/a.json", present_entry("last shared version"));

    const DeploymentReceipt receipt = execute_deployment(value, options_for(fixture, &baseline));

    STSYNC_CHECK_EQ(receipt.status, DeploymentStatus::kConflict);
    STSYNC_CHECK(receipt.failure.find("删除") != std::string::npos);
    STSYNC_CHECK(!fs::exists(fixture.target("tavern/data/a.json")));
    STSYNC_CHECK(file_equals(path_from_utf8(value.task.staged_content_path), "phone edit"));
    STSYNC_CHECK(!fs::exists(deployment_journal_path(fixture.space(), value.task.task_id)));
}

STSYNC_TEST(deployment_controller_keeps_distinct_character_cards) {
    DeployFixture fixture("controller-distinct-cards");
    const std::string first_card =
        "{\"name\":\"phone card\",\"extension_data\":{\"custom\":\"kept\"}}";
    const std::string second_card =
        "{\"name\":\"desktop card\",\"unknown_field\":[1,2,3]}";
    Baseline baseline = make_baseline();
    const DeploymentOptions options = options_for(fixture, &baseline);

    const auto first = fixture.input("characters/phone-card.json", first_card, "task-phone-card");
    const auto second =
        fixture.input("characters/desktop-card.json", second_card, "task-desktop-card");
    const DeploymentReceipt first_result = execute_deployment(first, options);
    const DeploymentReceipt second_result = execute_deployment(second, options);

    STSYNC_CHECK_EQ(first_result.status, DeploymentStatus::kDeployed);
    STSYNC_CHECK_EQ(second_result.status, DeploymentStatus::kDeployed);
    STSYNC_CHECK(file_equals(fixture.target("tavern/characters/phone-card.json"), first_card));
    STSYNC_CHECK(file_equals(fixture.target("tavern/characters/desktop-card.json"), second_card));
    STSYNC_CHECK(baseline.entries.contains("characters/phone-card.json"));
    STSYNC_CHECK(baseline.entries.contains("characters/desktop-card.json"));
}

STSYNC_TEST(deploy_recovery_restores_interrupted_transaction) {
    DeployFixture fixture("recover-interrupted");
    const std::string old_content = "original";
    const std::string relative = "tavern/data/a.json";
    write_text(fixture.target(relative), old_content);

    const std::string task_id = "task-recover";
    const std::string journal_id = task_id + "-deploy";
    const fs::path journal = tx_journal_path(fixture.space(), journal_id);
    TxHeader header;
    header.task_id = task_id;
    header.mapping_id = "mapping-a";
    header.device_pair = "device-a";
    header.target_root = fixture.space_utf8();
    header.created_utc = "2026-10-19T10:00:00Z";
    header.generation = 7;
    STSYNC_CHECK(append_tx_header(journal, header));

    const fs::path backup = backup_path_for(tx_backup_root(fixture.space(), journal_id), relative);
    write_text(backup, old_content);
    TxEntry backed_up;
    backed_up.path = relative;
    backed_up.action = "deploy_target";
    backed_up.phase = TxPhase::kBackedUp;
    backed_up.backup_path = path_to_utf8(backup);
    STSYNC_CHECK(append_tx_entry(journal, header, backed_up));

    const fs::path staged = staging_file_path(tx_staging_root(fixture.space(), journal_id), relative);
    write_text(staged, "new content");
    TxEntry staged_entry;
    staged_entry.path = relative;
    staged_entry.action = "deploy_target";
    staged_entry.phase = TxPhase::kStaged;
    staged_entry.staged_path = path_to_utf8(staged);
    staged_entry.digest = "digest";
    staged_entry.size_bytes = 11;
    STSYNC_CHECK(append_tx_entry(journal, header, staged_entry));

    std::error_code code;
    fs::remove(fixture.target(relative), code);

    const DeploymentReceipt recovery = recover_deployment(fixture.space(), task_id);
    STSYNC_CHECK_EQ(recovery.status, DeploymentStatus::kRecovered);
    STSYNC_CHECK(file_equals(fixture.target(relative), old_content));
    STSYNC_CHECK(!fs::exists(staged));
    const auto loaded = load_deployment_receipt(fixture.space(), task_id);
    STSYNC_CHECK(loaded.has_value());
    if (loaded.has_value()) {
        STSYNC_CHECK(loaded->recovered);
        STSYNC_CHECK_EQ(loaded->status, DeploymentStatus::kRecovered);
    }
}

STSYNC_TEST(deploy_recovery_preserves_target_changed_after_backup) {
    DeployFixture fixture("recover-target-changed");
    const std::string relative = "tavern/data/a.json";
    const std::string original = "original";
    const std::string concurrent = "concurrent edit";
    write_text(fixture.target(relative), original);

    const std::string task_id = "task-recover-target-changed";
    const std::string journal_id = task_id + "-deploy";
    const fs::path journal = tx_journal_path(fixture.space(), journal_id);
    TxHeader header;
    header.task_id = task_id;
    header.mapping_id = "mapping-a";
    header.device_pair = "device-a";
    header.target_root = fixture.space_utf8();
    STSYNC_CHECK(append_tx_header(journal, header));

    const fs::path backup = backup_path_for(tx_backup_root(fixture.space(), journal_id), relative);
    write_text(backup, original);
    TxEntry backed_up;
    backed_up.path = relative;
    backed_up.action = "deploy_target";
    backed_up.phase = TxPhase::kBackedUp;
    backed_up.backup_path = path_to_utf8(backup);
    STSYNC_CHECK(append_tx_entry(journal, header, backed_up));
    write_text(fixture.target(relative), concurrent);

    const DeploymentReceipt recovery = recover_deployment(fixture.space(), task_id);
    STSYNC_CHECK_EQ(recovery.status, DeploymentStatus::kNeedsRecovery);
    STSYNC_CHECK(file_equals(fixture.target(relative), concurrent));
    const auto record = stsync::desktop::read_tx_journal(journal);
    STSYNC_CHECK(record.has_value());
    if (record) STSYNC_CHECK(!record->finished);
}

STSYNC_TEST(deploy_recovery_skips_other_task_families) {
    DeployFixture fixture("recover-pending");

    const fs::path sync_journal = tx_journal_path(fixture.space(), "task-sync");
    TxHeader sync_header;
    sync_header.task_id = "task-sync";
    sync_header.mapping_id = "mapping-a";
    sync_header.device_pair = "device-a";
    sync_header.target_root = fixture.space_utf8();
    STSYNC_CHECK(append_tx_header(sync_journal, sync_header));
    TxEntry sync_entry;
    sync_entry.path = "tavern/data/a.json";
    sync_entry.action = "copy";
    sync_entry.phase = TxPhase::kFailed;
    STSYNC_CHECK(append_tx_entry(sync_journal, sync_header, sync_entry));

    const fs::path deploy_journal = tx_journal_path(fixture.space(), "task-pending-deploy");
    TxHeader deploy_header;
    deploy_header.task_id = "task-pending";
    deploy_header.mapping_id = "mapping-a";
    deploy_header.device_pair = "device-a";
    deploy_header.target_root = fixture.space_utf8();
    STSYNC_CHECK(append_tx_header(deploy_journal, deploy_header));

    // Startup runs the generic recovery first; it must preserve deployment
    // journals so their owning controller can produce the recovery receipt.
    const auto generic = stsync::desktop::recover_pending(fixture.space());
    STSYNC_CHECK_EQ(generic.size(), std::size_t{1});
    const auto pending = stsync::desktop::read_tx_journal(deploy_journal);
    STSYNC_CHECK(pending.has_value());
    if (pending) STSYNC_CHECK(!pending->finished);
    const std::vector<DeploymentReceipt> recovered = recover_pending_deployments(fixture.space());
    STSYNC_CHECK_EQ(recovered.size(), std::size_t{1});
    if (!recovered.empty()) {
        STSYNC_CHECK_EQ(recovered.front().task_id, std::string("task-pending"));
    }
    const auto sync_record = stsync::desktop::read_tx_journal(sync_journal);
    STSYNC_CHECK(sync_record.has_value());
    if (sync_record.has_value()) {
        STSYNC_CHECK(sync_record->finished);
    }
}

STSYNC_TEST(deployment_baseline_isolated_by_target_scope) {
    DeployFixture fixture("baseline-scope");
    stsync::desktop::BaselineStore user_a(fixture.space(), "profile-a/default-user/characters");
    stsync::desktop::BaselineStore user_b(fixture.space(), "profile-a/second-user/characters");
    std::string error;
    Baseline first = user_a.load("mapping-a", "device-a", &error);
    STSYNC_CHECK(error.empty());
    first.entries.emplace("characters/one.png", present_entry("user-a"));
    STSYNC_CHECK(user_a.save(first, &error));

    Baseline second = user_b.load("mapping-a", "device-a", &error);
    STSYNC_CHECK(error.empty());
    STSYNC_CHECK(second.entries.empty());
    STSYNC_CHECK_EQ(second.scope_id, std::string("profile-a/second-user/characters"));
    second.entries.emplace("characters/one.png", present_entry("user-b"));
    STSYNC_CHECK(user_b.save(second, &error));

    const Baseline reloaded_a = user_a.load("mapping-a", "device-a", &error);
    const Baseline reloaded_b = user_b.load("mapping-a", "device-a", &error);
    STSYNC_CHECK(error.empty());
    STSYNC_CHECK_EQ(reloaded_a.entries.at("characters/one.png").content.digest.hex,
                    stsync::core::sha256_hex("user-a"));
    STSYNC_CHECK_EQ(reloaded_b.entries.at("characters/one.png").content.digest.hex,
                    stsync::core::sha256_hex("user-b"));
    STSYNC_CHECK(user_a.baseline_path("mapping-a") != user_b.baseline_path("mapping-a"));
}
