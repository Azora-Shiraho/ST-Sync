// Emits the canonical control-message fixtures under tests/fixtures/protocol.
//
// The fixtures are generated from the encoder so the shared samples and the
// implementation cannot drift apart. The protocol test re-parses every fixture
// and re-encodes it, which fails whenever an encoder change is not reflected in
// the checked-in samples.
//
// Usage: stsync_emit_protocol_fixtures <output-directory>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "stsync/protocol/messages.hpp"

namespace {

using namespace stsync::protocol;

std::string digest(char character) {
    return "sha256:" + std::string(64, character);
}

ControlEnvelope envelope(std::string request_id, std::string session_id, std::string task_id,
                         std::string instance_id = {}) {
    ControlEnvelope value;
    value.version = ProtocolVersion{};
    value.request_id = std::move(request_id);
    value.session_id = std::move(session_id);
    value.task_id = std::move(task_id);
    value.instance_id = std::move(instance_id);
    return value;
}

CapabilitySet desktop_capabilities() {
    CapabilitySet set;
    set.add(capability::kProtocolNative);
    set.add(capability::kIdentityCompare);
    set.add(capability::kFileReadManifest);
    set.add(capability::kFileReadContent);
    set.add(capability::kFileReceiveStage);
    set.add(capability::kContentDeploy);
    set.add(capability::kRunManage);
    set.add(capability::kSaveCoordinate);
    set.add(capability::kVersionDeploy);
    set.add(capability::kLinkMaterial);
    set.canonicalize();
    return set;
}

CapabilitySet android_capabilities() {
    CapabilitySet set;
    set.add(capability::kProtocolNative);
    set.add(capability::kIdentityCompare);
    set.add(capability::kFileReadManifest);
    set.add(capability::kFileReadContent);
    set.add(capability::kFileReceiveStage);
    set.add(capability::kContentDeploy);
    set.add(capability::kRunManage);
    set.add(capability::kSaveCoordinate);
    set.add(capability::kPrivilegeHelper);
    set.canonicalize();
    return set;
}

bool write_fixture(const std::filesystem::path& directory, const std::string& name,
                   const JsonValue& body) {
    const std::string text = canonical_payload(body) + "\n";
    const std::filesystem::path path = directory / (name + ".json");
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        std::cerr << "cannot write " << path << '\n';
        return false;
    }
    stream << text;
    std::cout << "wrote " << path.string() << " (" << text.size() << " bytes)\n";
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: stsync_emit_protocol_fixtures <output-directory>\n";
        return 2;
    }
    const std::filesystem::path directory = argv[1];
    std::filesystem::create_directories(directory);

    HelloMessage hello;
    hello.envelope = envelope("req-0001", "sess-0001", {});
    hello.device_id = "desktop-6f1c9a";
    hello.device_name = "书房电脑";
    hello.app_version = "0.1.0";
    hello.platform = "windows";
    hello.nonce = "nonce-desktop-0001";
    hello.run_intent_revision = 3;
    hello.capabilities = desktop_capabilities();

    HelloAckMessage ack;
    ack.envelope = envelope("req-0001", "sess-0001", {});
    ack.device_id = "android-2b77e4";
    ack.device_name = "随身手机";
    ack.app_version = "0.1.0";
    ack.platform = "android";
    ack.accepted_nonce = "nonce-desktop-0001";
    ack.pairing_required = false;
    ack.run_intent_revision = 1;
    ack.capabilities = android_capabilities();
    ack.required_capabilities.add(capability::kContentDeploy);
    ack.required_capabilities.add(capability::kSaveCoordinate);
    ack.required_capabilities.canonicalize();

    CapabilityReportMessage report;
    report.envelope = envelope("req-0007", "sess-0001", {});
    report.revision = 7;
    report.capabilities = android_capabilities();
    report.required_capabilities.add(capability::kContentDeploy);
    report.required_capabilities.canonicalize();

    ErrorMessage pairing;
    pairing.envelope = envelope("req-0002", "sess-0001", {});
    pairing.category = ErrorCategory::kPairingRequired;
    pairing.detail = "设备尚未完成配对，请确认双方指纹";

    ErrorMessage mismatch;
    mismatch.envelope = envelope("req-0003", "sess-0001", "task-0001");
    mismatch.category = ErrorCategory::kContentMismatch;
    mismatch.retryable = true;
    mismatch.detail = "接收文件哈希与清单不一致，将重新传输该文件块";

    TaskStatusMessage status;
    status.envelope = envelope("req-0004", "sess-0001", "task-0001", "instance-0001");
    status.mapping_id = "mapping-0001";
    status.state = TaskState::kDeploying;
    status.progress_percent = 42;
    status.transferred_bytes = 44040192;
    status.total_bytes = 104857600;
    status.generation = 4;
    status.run_intent_revision = 3;
    status.detail = "正在写入角色卡资料";

    TaskResultMessage result;
    result.envelope = envelope("req-0005", "sess-0001", "task-0001", "instance-0001");
    result.mapping_id = "mapping-0001";
    result.state = TaskState::kCompleted;
    result.verified_items = 128;
    result.failed_items = 0;
    result.skipped_items = 2;
    result.pending_items = 0;
    result.generation = 4;
    result.detail = "已完成并通过校验";

    ManifestBatchMessage manifest;
    manifest.envelope = envelope("req-0006", "sess-0001", "task-0001", "instance-0001");
    manifest.mapping_id = "mapping-0001";
    manifest.root_id = "root-desktop-0001";
    manifest.sequence = 12;
    manifest.more = true;

    ManifestEntry card;
    card.path = "角色卡/爱丽丝.png";
    card.present = true;
    card.size_bytes = 9007199254740993ull;  // beyond double precision on purpose
    card.digest = digest('a');
    card.mtime_ns = 1760000000123456789ull;
    manifest.entries.push_back(card);

    ManifestEntry removed;
    removed.path = "旧的资料/清理.json";
    removed.present = false;
    manifest.entries.push_back(removed);

    bool ok = true;
    ok = write_fixture(directory, "hello", to_json(hello)) && ok;
    ok = write_fixture(directory, "hello_ack", to_json(ack)) && ok;
    const auto session = envelope("req-0001", "sess-0001", {});
    ok = write_fixture(directory, "pair_request", to_json(session, MessageType::kPairRequest)) && ok;
    ok = write_fixture(directory, "pair_confirm", to_json(session, MessageType::kPairConfirm)) && ok;
    ok = write_fixture(directory, "ping", to_json(session, MessageType::kPing)) && ok;
    ok = write_fixture(directory, "pong", to_json(session, MessageType::kPong)) && ok;
    ok = write_fixture(directory, "capability_report", to_json(report)) && ok;
    ok = write_fixture(directory, "error_pairing_required", to_json(pairing)) && ok;
    ok = write_fixture(directory, "error_content_mismatch", to_json(mismatch)) && ok;
    ok = write_fixture(directory, "task_status", to_json(status)) && ok;
    ok = write_fixture(directory, "task_result", to_json(result)) && ok;
    ok = write_fixture(directory, "manifest_batch", to_json(manifest)) && ok;

    ok = write_fixture(directory, "native_manifest_request", to_json(session, MessageType::kManifestRequest)) && ok;
    for (const auto type : {MessageType::kFileRequest, MessageType::kFileEnd}) {
        auto fileEnvelope = session; fileEnvelope.task_id = "native-task-0001";
        auto file = to_json(fileEnvelope, type).as_object();
        file.emplace_back("mapping_id", JsonValue::string("mapping-0001"));
        file.emplace_back("root_id", JsonValue::string("root-grant-0001"));
        file.emplace_back("path", JsonValue::string("角色卡/样本.png"));
        file.emplace_back("digest", JsonValue::string(digest('a')));
        file.emplace_back("size_bytes", JsonValue::string("1234"));
        file.emplace_back("stream_id", JsonValue::integer(1));
        ok = write_fixture(directory, type == MessageType::kFileRequest ? "native_file_request" : "native_file_end", JsonValue::object(std::move(file))) && ok;
    }

    TaskStatusMessage chunk;
    chunk.envelope = session; chunk.envelope.task_id = "native-task-0001";
    chunk.mapping_id = "mapping-0001"; chunk.state = TaskState::kPreTransfer;
    chunk.transferred_bytes = 65536; chunk.total_bytes = 131072; chunk.progress_percent = 50;
    ok = write_fixture(directory, "native_chunk_ack", to_json(chunk)) && ok;

    return ok ? 0 : 1;
}
