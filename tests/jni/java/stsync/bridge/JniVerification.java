package stsync.bridge;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.stream.Stream;

// Minimal JVM verification program for the ST-Sync JNI bridge.
//
// It loads the freshly built stsync_jni library and checks, in this order:
//   * protocol version, fixed limits and fixed names reported by the bridge;
//   * frame header round trip plus truncation / bad magic / unknown type /
//     unknown flags / bad version / bad length rejection, and payload limits;
//   * JSON and control message canonical round trip against every file under
//     tests/fixtures/protocol, including the 64-bit values that no JSON number
//     implementation may lose;
//   * every case of tests/fixtures/judgement/cases.json, field by field;
//   * consensus advancement, which must move the baseline only for the items
//     that were confirmed and verified.
//
// Exit code 0 means every check passed; 1 means at least one failed.
public final class JniVerification {

    private static final List<String> FAILURES = new ArrayList<>();
    private static final Set<String> CASE_NAMES = new HashSet<>();

    private static int passed;
    private static int failed;
    private static String currentSection = "";
    private static int sectionPassed;
    private static int sectionFailed;

    private JniVerification() {
    }

    public static void main(String[] args) throws Exception {
        Path library = null;
        Path fixtures = null;
        for (int index = 0; index < args.length; ++index) {
            switch (args[index]) {
                case "--dll":
                    library = Paths.get(args[++index]);
                    break;
                case "--fixtures":
                    fixtures = Paths.get(args[++index]);
                    break;
                default:
                    System.err.println("usage: JniVerification --dll <stsync_jni.dll> "
                            + "--fixtures <tests/fixtures>");
                    System.exit(2);
                    return;
            }
        }
        if (library == null || fixtures == null) {
            System.err.println("usage: JniVerification --dll <stsync_jni.dll> "
                    + "--fixtures <tests/fixtures>");
            System.exit(2);
            return;
        }

        System.out.println("JNI verification for ST-Sync");
        System.out.println("java          : " + System.getProperty("java.version") + " / "
                + System.getProperty("java.vendor"));
        System.out.println("file.encoding : " + System.getProperty("file.encoding"));
        System.out.println("jnu.encoding  : " + System.getProperty("sun.jnu.encoding"));
        System.out.println("fixtures      : " + fixtures.toAbsolutePath());
        NativeLoader.load(library);

        runMetadataChecks();
        runFrameChecks();
        runJsonAndMessageChecks(fixtures);
        runMaterialChecks(fixtures);
        runJudgementChecks(fixtures);
        runConsensusChecks();

        flushSection();
        System.out.println();
        System.out.println("summary: " + passed + " checks passed, " + failed + " failed");
        if (!FAILURES.isEmpty()) {
            System.out.println("failed checks:");
            for (String failure : FAILURES) {
                System.out.println("  - " + failure);
            }
        }
        System.out.println(failed == 0 ? "RESULT: PASS" : "RESULT: FAIL");
        System.exit(failed == 0 ? 0 : 1);
    }

    // ------------------------------------------------------------------
    // Checks
    // ------------------------------------------------------------------

    private static void runMetadataChecks() {
        section("protocol identity and fixed limits");
        System.out.println("    nativeBuildInfo : " + StsyncBridge.nativeBuildInfo());
        check(StsyncBridge.nativeBuildInfo() != null
                && StsyncBridge.nativeBuildInfo().contains("protocol 1.0"),
                "nativeBuildInfo reports the protocol version");
        checkEquals(StsyncBridge.protocolMajor(), 1, "protocol major");
        checkEquals(StsyncBridge.protocolMinor(), 0, "protocol minor");
        checkEquals(StsyncBridge.protocolVersion(), "1.0", "protocol version text");
        checkEquals(StsyncBridge.headerVersion(), 1, "header version");
        checkEquals(StsyncBridge.headerSize(), 32, "header size");
        checkEquals(StsyncBridge.knownFlagMask(), 0x1F, "known flag mask");

        checkEquals(StsyncBridge.maxControlPayload(), 256 * 1024, "max control payload");
        checkEquals(StsyncBridge.maxFileChunkPayload(), 1024 * 1024, "max file chunk payload");
        checkEquals(StsyncBridge.maxManifestEntriesPerMessage(), 512, "max manifest entries");
        checkEquals(StsyncBridge.maxPathBytes(), 4096, "max path bytes");
        checkEquals(StsyncBridge.maxJsonDepth(), 32, "max json depth");
        checkEquals(StsyncBridge.maxJsonStringBytes(), 64 * 1024, "max json string bytes");
        checkEquals(StsyncBridge.maxConcurrentStreams(), 4, "max concurrent streams");
        checkEquals(StsyncBridge.maxInflightBytes(), 4L * 1024 * 1024, "max inflight bytes");
        checkEquals(StsyncBridge.ackTimeoutMs(), 15000, "ack timeout");
        checkEquals(StsyncBridge.inactivityTimeoutMs(), 60000, "inactivity timeout");

        checkEquals(StsyncBridge.maxPayloadFor(12), 256L * 1024, "control message payload bound");
        checkEquals(StsyncBridge.maxPayloadFor(9), 1024L * 1024, "file chunk payload bound");
        checkEquals(StsyncBridge.maxPayloadFor(0), 0L, "invalid type payload bound");

        final String[] capabilities = StsyncBridge.knownCapabilities();
        checkEquals(capabilities.length, 17, "known capability count");
        boolean sorted = true;
        boolean unique = true;
        for (int index = 1; index < capabilities.length; ++index) {
            sorted &= capabilities[index - 1].compareTo(capabilities[index]) < 0;
        }
        for (int left = 0; left < capabilities.length; ++left) {
            for (int right = left + 1; right < capabilities.length; ++right) {
                unique &= !capabilities[left].equals(capabilities[right]);
            }
        }
        check(sorted, "known capabilities are sorted byte-wise");
        check(unique, "known capabilities are unique");
        final Set<String> capabilitySet = new HashSet<>(Arrays.asList(capabilities));
        check(capabilitySet.contains("instance.bootstrap.v1"), "instance.bootstrap.v1 is known");
        check(capabilitySet.contains("instance.bootstrap.v2"), "instance.bootstrap.v2 is known");
        check(capabilitySet.contains("protocol.native"), "protocol.native is known");
        check(capabilitySet.contains("content.deploy"), "content.deploy is known");
        check(capabilitySet.contains("privilege.helper"), "privilege.helper is known");
        check(capabilitySet.contains("sync.paired.apply.v1"), "sync.paired.apply.v1 is known");
        check(capabilitySet.contains("sync.paired.whole.v1"), "sync.paired.whole.v1 is known");

        final String[] messageTypes = StsyncBridge.messageTypeNames();
        checkEquals(messageTypes.length, 21, "message type name count");
        checkEquals(StsyncBridge.messageTypeName(0), "invalid", "message type 0 name");
        checkEquals(StsyncBridge.messageTypeName(9), "file_chunk", "message type 9 name");
        checkEquals(StsyncBridge.messageTypeName(12), "task_status", "message type 12 name");
        checkEquals(StsyncBridge.messageTypeName(20), "save_report", "message type 20 name");
        checkEquals(StsyncBridge.messageTypeFromKind("hello"), 1, "kind hello");
        checkEquals(StsyncBridge.messageTypeFromKind("manifest_response"), 7, "kind manifest_response");
        checkEquals(StsyncBridge.messageTypeFromKind("save_report"), 20, "kind save_report");
        checkEquals(StsyncBridge.messageTypeFromKind("bogus"), -1, "unknown kind is rejected");

        final String[] taskStates = StsyncBridge.taskStateNames();
        checkEquals(taskStates.length, 13, "task state name count");
        checkEquals(taskStates[6], "deploying", "task state 6 name");
        checkEquals(taskStates[9], "completed", "task state 9 name");
        checkEquals(taskStates[12], "needs_recovery", "task state 12 name");

        final String[] instanceStates = StsyncBridge.instanceStateNames();
        checkEquals(instanceStates.length, 10, "instance state name count");
        checkEquals(instanceStates[5], "running", "instance state 5 name");
        checkEquals(instanceStates[9], "host_unavailable", "instance state 9 name");

        final String[] errorCategories = StsyncBridge.errorCategoryNames();
        checkEquals(errorCategories.length, 19, "error category name count");
        checkEquals(errorCategories[1], "invalid_frame", "error category 1 name");
        checkEquals(errorCategories[6], "pairing_required", "error category 6 name");
        checkEquals(errorCategories[13], "content_mismatch", "error category 13 name");

        checkEquals(StsyncBridge.entryState("unknown"), 0, "entry state unknown");
        checkEquals(StsyncBridge.entryState("present"), 1, "entry state present");
        checkEquals(StsyncBridge.entryState("absent"), 2, "entry state absent");
        checkEquals(StsyncBridge.entryState("deleted"), 2, "entry state deleted");
        checkEquals(StsyncBridge.entryState("bogus"), -1, "unknown entry state is rejected");
    }

    private static void runFrameChecks() {
        section("frame header and payload");
        final long payloadLength = 0x0102030405060708L;
        final byte[] header = StsyncBridge.encodeHeader(1, 12, 0x0009, 32, 0x01020304, 0x05060708,
                payloadLength, 0xDEADBEEF);
        check(header != null && header.length == 32, "encoded header is 32 bytes");
        if (header == null || header.length != 32) {
            check(false, "encoded header unavailable: " + lastError());
            return;
        }
        check(header[0] == 'S' && header[1] == 'T' && header[2] == 'S' && header[3] == 'Y',
                "magic is 'STSY'");
        checkEquals(readU16(header, 4), 1, "byte 4 header version");
        checkEquals(readU16(header, 6), 12, "byte 6 message type");
        checkEquals(readU16(header, 8), 9, "byte 8 flags");
        checkEquals(readU16(header, 10), 32, "byte 10 header length");
        checkEquals(readU32(header, 12), 0x01020304L, "byte 12 stream id");
        checkEquals(readU32(header, 16), 0x05060708L, "byte 16 sequence");
        checkEquals(readU64(header, 20), payloadLength, "byte 20 payload length");
        checkEquals(readU32(header, 28), 0xDEADBEEFL, "byte 28 payload crc");

        final long[] decoded = StsyncBridge.decodeHeader(header);
        check(decoded != null && decoded.length == 8, "decoded header has 8 fields");
        if (decoded != null && decoded.length == 8) {
            checkEquals(decoded[0], 1L, "decoded header version");
            checkEquals(decoded[1], 12L, "decoded message type");
            checkEquals(decoded[2], 9L, "decoded flags");
            checkEquals(decoded[3], 32L, "decoded header length");
            checkEquals(decoded[4], 0x01020304L, "decoded stream id");
            checkEquals(decoded[5], 0x05060708L, "decoded sequence");
            checkEquals(decoded[6], payloadLength, "decoded payload length");
            checkEquals(decoded[7], 0xDEADBEEFL, "decoded payload crc");
        }

        expectHeaderRejected(Arrays.copyOf(header, 31), "too_short", "truncated header");
        expectHeaderRejected(Arrays.copyOf(header, 0), "too_short", "empty header");
        final byte[] badMagic = header.clone();
        badMagic[0] = 'X';
        expectHeaderRejected(badMagic, "bad_magic", "bad magic");
        expectHeaderRejected(StsyncBridge.encodeHeader(2, 12, 0x0009, 32, 1, 1, 0, 0),
                "bad_header_version", "bad header version");
        expectHeaderRejected(StsyncBridge.encodeHeader(1, 999, 0x0009, 32, 1, 1, 0, 0),
                "unknown_message_type", "unknown message type");
        expectHeaderRejected(StsyncBridge.encodeHeader(1, 12, 0x8000, 32, 1, 1, 0, 0),
                "unknown_flags", "unknown flags");
        expectHeaderRejected(StsyncBridge.encodeHeader(1, 12, 0x0009, 31, 1, 1, 0, 0),
                "bad_header_length", "bad header length");

        // A zero header length means "the fixed header size" on the wire.
        final byte[] defaultLength = StsyncBridge.encodeHeader(1, 12, 0x0009, 0, 1, 1, 0, 0);
        check(defaultLength != null && readU16(defaultLength, 10) == 32,
                "header length 0 encodes the fixed 32 bytes");

        checkEquals(StsyncBridge.crc32("123456789".getBytes(StandardCharsets.UTF_8)), 0xCBF43926,
                "crc32 of the reference vector");
        checkEquals(StsyncBridge.crc32(new byte[0]), 0, "crc32 of an empty payload");

        final byte[] payload = "{\"kind\":\"ping\"}".getBytes(StandardCharsets.UTF_8);
        final int crc = StsyncBridge.crc32(payload);
        final long[] good = StsyncBridge.decodeHeader(
                StsyncBridge.encodeHeader(1, 16, 0x0009, 32, 3, 7, payload.length, crc));
        check(good != null, "ping header decodes");
        checkEquals(StsyncBridge.validatePayload(good, payload), 0, "payload accepted with a matching crc");

        final byte[] tampered = payload.clone();
        tampered[tampered.length - 2] ^= 0x01;
        check(StsyncBridge.validatePayload(good, tampered) != 0, "tampered payload is rejected");
        checkEquals(StsyncBridge.lastFrameErrorName(), "crc_mismatch", "tampered payload frame error");

        final long[] oversized = StsyncBridge.decodeHeader(
                StsyncBridge.encodeHeader(1, 12, 0x0009, 32, 3, 7, 256L * 1024 + 1, 0));
        check(oversized != null, "oversized payload length still decodes as a header");
        check(StsyncBridge.validatePayload(oversized, payload) != 0, "oversized payload is rejected");
        checkEquals(StsyncBridge.lastFrameErrorName(), "payload_too_large", "oversized payload frame error");

        final long[] lengthMismatch = StsyncBridge.decodeHeader(
                StsyncBridge.encodeHeader(1, 12, 0x0009, 32, 3, 7, payload.length + 4, crc));
        check(lengthMismatch != null, "length mismatch header decodes");
        check(StsyncBridge.validatePayload(lengthMismatch, payload) != 0,
                "declared and actual payload length must match");
        checkEquals(StsyncBridge.lastFrameErrorName(), "payload_too_large",
                "length mismatch frame error");

        checkEquals(StsyncBridge.validatePayload(null, payload), 1, "null header argument is reported");
        checkEquals(StsyncBridge.lastErrorName(), "null_argument", "null header status");
        check(StsyncBridge.decodeHeader(null) == null, "null header array is rejected");
        checkEquals(StsyncBridge.lastErrorName(), "null_argument", "null header array status");
    }

    private static void runJsonAndMessageChecks(Path fixtures) throws IOException {
        section("control messages and shared protocol fixtures");
        final Map<String, Object> c = Json.asObject(Json.parse(Files.readString(fixtures.resolve("identity/confirmation.json"), StandardCharsets.UTF_8)));
        final String a = Json.string(c, "initiator_pin"), b = Json.string(c, "responder_pin");
        final String s = Json.string(c, "session"), r = Json.string(c, "request"), n = Json.string(c, "nonce");
        final String code = StsyncBridge.confirmationCode(a, b, s, r, n);
        checkEquals(code, Json.string(c, "expected"), "shared confirmation code");
        check(StsyncBridge.nativePathAllowed("角色卡/样本.png"), "native path keeps Chinese");
        for (String path : new String[]{"../x", "/x", "C:/x", "NUL.txt", "a\\b", ".stsync/x", "a/.git/x", "node_modules/x", "a//b"})
            check(!StsyncBridge.nativePathAllowed(path), "native path rejects " + path);

        check(!code.equals(StsyncBridge.confirmationCode(b, a, s, r, n)), "confirmation binds certificate order");
        check(!code.equals(StsyncBridge.confirmationCode(a, b, s, r, n + "x")), "confirmation binds nonce");
        check(StsyncBridge.confirmationCode(a, a, s, r, n) == null, "confirmation rejects self");
        check(StsyncBridge.confirmationCode(a, b, "", r, n) == null, "confirmation rejects missing session");

        final Path directory = fixtures.resolve("protocol");
        final List<Path> files = new ArrayList<>();
        try (Stream<Path> stream = Files.list(directory)) {
            stream.filter(path -> path.getFileName().toString().endsWith(".json"))
                    .sorted(Comparator.comparing(path -> path.getFileName().toString()))
                    .forEach(files::add);
        }
        checkEquals(files.size(), 16, "protocol fixture count");

        for (Path file : files) {
            final String name = file.getFileName().toString();
            final String raw = new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
            final String expected = trimRight(raw);
            final byte[] expectedBytes = expected.getBytes(StandardCharsets.UTF_8);
            final String canonical = StsyncBridge.normalizeControlMessage(expectedBytes);
            if (canonical == null) {
                check(false, name + " canonical round trip failed: " + lastError());
                continue;
            }
            check(canonical.equals(expected), name + " canonical text matches the fixture");
            check(Arrays.equals(canonical.getBytes(StandardCharsets.UTF_8), expectedBytes),
                    name + " canonical bytes match the fixture byte for byte");
            final Map<String, Object> document = Json.asObject(Json.parse(expected));
            final String kind = Json.string(document, "kind");
            check(kind != null && !kind.isEmpty(), name + " carries a kind");
            check(kind != null && StsyncBridge.messageTypeFromKind(kind) > 0,
                    name + " kind maps to a message type");
            checkEquals(StsyncBridge.protocolVersion(), document.get("protocol"),
                    name + " carries the bridge protocol version");
        }

        // Bootstrap must be routed before the legacy typed recoder. Every
        // extension field and the standard error category must survive JNI.
        final Path bootstrapDirectory = fixtures.resolve("bootstrap/messages");
        final List<Path> bootstrapFiles;
        try (Stream<Path> stream = Files.list(bootstrapDirectory)) {
            bootstrapFiles = stream.filter(path -> path.toString().endsWith(".json")).sorted().toList();
        }
        checkEquals(bootstrapFiles.size(), 14, "bootstrap fixture count");
        for (Path file : bootstrapFiles) {
            final String expected = Files.readString(file, StandardCharsets.UTF_8).stripTrailing();
            final String actual = StsyncBridge.normalizeControlMessage(expected.getBytes(StandardCharsets.UTF_8));
            checkEquals(actual, expected, "bootstrap JNI exact round trip: " + file.getFileName());
            final String invalidVersion = expected.replace("\"version\":1", "\"version\":2");
            check(StsyncBridge.normalizeControlMessage(invalidVersion.getBytes(StandardCharsets.UTF_8)) == null,
                    "bootstrap JNI rejects unsupported version: " + file.getFileName());
        }
        final String bootstrapPage = Files.readString(bootstrapDirectory.resolve("page.json"), StandardCharsets.UTF_8);
        check(StsyncBridge.normalizeControlMessage(bootstrapPage.replace("\"op\":\"page\"", "\"op\":\"ready\"")
                .getBytes(StandardCharsets.UTF_8)) == null, "bootstrap JNI rejects operation/frame mismatch");
        final String legacyError = Files.readString(directory.resolve("error_content_mismatch.json"), StandardCharsets.UTF_8).stripTrailing();
        check(StsyncBridge.normalizeControlMessage((legacyError.substring(0, legacyError.length() - 1) + ",\"bootstrap\":null}")
                .getBytes(StandardCharsets.UTF_8)) == null, "invalid extension cannot fall back to legacy error");

        // The product scope response has no legacy manifest entries or sequence.
        final String scopeResponse = "{\"bootstrap_scope\":{\"label\":\"电脑已授权目录（捕获前仍须确认完整实例）\",\"mapping_id\":\"mapping-1\",\"nonce\":\"12345678-abcd\",\"op\":\"scope\",\"root_id\":\"root-1\",\"version\":1},\"kind\":\"manifest_response\",\"protocol\":\"1.0\",\"request_id\":\"request-1\",\"session_id\":\"session-1\"}";
        final String scopeQuery = "{\"bootstrap_scope\":{\"nonce\":\"12345678-abcd\",\"op\":\"query\",\"version\":1},\"kind\":\"manifest_request\",\"protocol\":\"1.0\",\"request_id\":\"request-1\",\"session_id\":\"session-1\"}";
        for (String valid : List.of(scopeResponse, scopeQuery)) {
            checkEquals(StsyncBridge.normalizeControlMessage(valid.getBytes(StandardCharsets.UTF_8)), valid,
                    "bootstrap scope exact JNI round trip");
        }
        for (String invalid : List.of(
                scopeResponse.replace("manifest_response", "task_status"),
                scopeResponse.replace("\"version\":1", "\"version\":2"),
                scopeResponse.replace("\"version\":1", "\"version\":\"1\""),
                scopeResponse.replace("\"op\":\"scope\"", "\"op\":\"query\""),
                scopeResponse.replace("12345678-abcd", "bad nonce"),
                scopeResponse.replace("12345678-abcd", "n".repeat(129)),
                scopeResponse.replace("\"root_id\":\"root-1\",", ""),
                scopeResponse.replace("\"root_id\":\"root-1\"", "\"root_id\":7"),
                scopeResponse.replace("mapping-1", "m".repeat(129)),
                scopeResponse.replace("电脑已授权目录（捕获前仍须确认完整实例）", "x".repeat(257)),
                scopeResponse.replace("\"version\":1", "\"version\":1,\"extra\":true"),
                scopeResponse.replace("\"kind\":", "\"bootstrap\":null,\"kind\":"),
                scopeResponse.replace("\"kind\":", "\"entries\":[],\"kind\":"),
                scopeQuery.replace("manifest_request", "manifest_response"))) {
            check(StsyncBridge.normalizeControlMessage(invalid.getBytes(StandardCharsets.UTF_8)) == null,
                    "bootstrap scope malformed field/frame rejected");
        }

        // 64-bit values: decimal strings inside a message must survive exactly.
        final Path manifestFile = directory.resolve("manifest_batch.json");
        final String manifestRaw = trimRight(new String(Files.readAllBytes(manifestFile),
                StandardCharsets.UTF_8));
        final String manifestCanonical = StsyncBridge.normalizeControlMessage(
                manifestRaw.getBytes(StandardCharsets.UTF_8));
        check(manifestCanonical != null, "manifest_batch normalizes");
        if (manifestCanonical != null) {
            check(manifestCanonical.contains("\"size_bytes\":\"9007199254740993\""),
                    "manifest size_bytes 9007199254740993 is preserved");
            check(manifestCanonical.contains("\"mtime_ns\":\"1760000000123456789\""),
                    "manifest mtime_ns 1760000000123456789 is preserved");
            final Map<String, Object> document = Json.asObject(Json.parse(manifestCanonical));
            final List<Object> entries = Json.asArray(document.get("entries"));
            checkEquals(entries.size(), 2, "manifest entry count");
            final Map<String, Object> locked = Json.asObject(entries.get(0));
            checkEquals(locked.get("size_bytes"), "9007199254740993", "manifest entry size as a string");
            checkEquals(locked.get("mtime_ns"), "1760000000123456789", "manifest entry mtime as a string");
            checkEquals(locked.get("digest"), "sha256:" + "a".repeat(64), "manifest digest");
            final Map<String, Object> removed = Json.asObject(entries.get(1));
            checkEquals(removed.get("present"), Boolean.FALSE, "manifest removed entry is not present");
            checkEquals(removed.get("path"), "\u65e7\u7684\u8d44\u6599/\u6e05\u7406.json",
                    "manifest path keeps its UTF-8 text");
            checkEquals(removed.get("size_bytes"), "0", "manifest removed entry size is zero");
        }

        // Canonical writer: sorted keys, compact separators, order kept in arrays.
        final String unsorted = "{\"b\":1,\"a\":[2,{\"d\":4,\"c\":3}]}";
        checkEquals(StsyncBridge.canonicalizeJson(unsorted.getBytes(StandardCharsets.UTF_8)),
                "{\"a\":[2,{\"c\":3,\"d\":4}],\"b\":1}", "canonical writer sorts object keys");
        checkEquals(StsyncBridge.canonicalizeJson("[3,1,2]".getBytes(StandardCharsets.UTF_8)),
                "[3,1,2]", "canonical writer keeps array order");
        checkEquals(StsyncBridge.canonicalizeJson(
                        "{\"s\":\"\\u89d2\\u8272\\u5361\"}".getBytes(StandardCharsets.UTF_8)),
                "{\"s\":\"\u89d2\u8272\u5361\"}", "canonical writer keeps UTF-8 text");

        // Bare JSON integers beyond double precision must not be rounded.
        final String bigNumbers = "{\"huge\":1760000000123456789,\"big\":9007199254740993}";
        final String canonicalNumbers = StsyncBridge.canonicalizeJson(
                bigNumbers.getBytes(StandardCharsets.UTF_8));
        check(canonicalNumbers != null, "big integer literal canonicalizes");
        if (canonicalNumbers != null) {
            check(canonicalNumbers.contains("\"big\":9007199254740993"),
                    "bare 9007199254740993 is preserved exactly");
            check(canonicalNumbers.contains("\"huge\":1760000000123456789"),
                    "bare 1760000000123456789 is preserved exactly");
            check(!canonicalNumbers.contains("9.007199254740992E15")
                            && !canonicalNumbers.contains("9007199254740992"),
                    "no double rounding happened");
        }
        checkEquals(StsyncBridge.canonicalizeJson(
                        "{\"size_bytes\":\"9007199254740993\"}".getBytes(StandardCharsets.UTF_8)),
                "{\"size_bytes\":\"9007199254740993\"}",
                "decimal string form of a 64-bit value is preserved");

        // Rejections.
        check(StsyncBridge.canonicalizeJson("{\"a\":".getBytes(StandardCharsets.UTF_8)) == null,
                "truncated JSON is rejected");
        checkEquals(StsyncBridge.lastErrorName(), "json_rejected", "truncated JSON status");
        check(StsyncBridge.lastErrorDetail().contains("offset"), "JSON error reports an offset");

        final byte[] invalidUtf8 = {'{', '"', 'k', '"', ':', '"', (byte) 0xFF, (byte) 0xFE, '"', '}'};
        check(StsyncBridge.canonicalizeJson(invalidUtf8) == null, "invalid UTF-8 is rejected");
        check(StsyncBridge.lastErrorCode() != 0, "invalid UTF-8 reports a non-zero status");

        final StringBuilder deep = new StringBuilder();
        for (int index = 0; index < 40; ++index) {
            deep.append('[');
        }
        deep.append('1');
        for (int index = 0; index < 40; ++index) {
            deep.append(']');
        }
        check(StsyncBridge.canonicalizeJson(deep.toString().getBytes(StandardCharsets.UTF_8)) == null,
                "JSON deeper than the fixed limit is rejected");

        check(StsyncBridge.normalizeControlMessage(
                        "{\"kind\":\"bogus\"}".getBytes(StandardCharsets.UTF_8)) == null,
                "unknown control kind is rejected");
        checkEquals(StsyncBridge.lastErrorName(), "message_rejected", "unknown kind status");
        check(StsyncBridge.normalizeControlMessage("{\"kind\":\"hello\"}"
                        .getBytes(StandardCharsets.UTF_8)) == null,
                "incomplete typed message is rejected");
        checkEquals(StsyncBridge.lastErrorName(), "message_rejected", "incomplete message status");
    }

    private static void runMaterialChecks(Path fixtures) throws IOException {
        section("shared material adapters");
        final Path settings = fixtures.resolve("materials/settings");
        final String baseline = Files.readString(settings.resolve("baseline.json"), StandardCharsets.UTF_8);
        final String target = Files.readString(settings.resolve("target.json"), StandardCharsets.UTF_8);
        final String incoming = Files.readString(settings.resolve("incoming.json"), StandardCharsets.UTF_8);
        final String mergedText = StsyncBridge.mergeTavernSettings(baseline, target, incoming, "{}");
        check(mergedText != null, "settings three-way merge returns a report");
        if (mergedText != null) {
            final Map<String, Object> report = Json.asObject(Json.parse(mergedText));
            checkEquals(report.get("valid"), Boolean.TRUE, "settings merge validates all JSON objects");
            checkEquals(report.get("ready"), Boolean.TRUE, "independent settings fields merge without a conflict");
            final String merged = Json.string(report, "merged_json");
            check(merged.contains("targetOnly") && merged.contains("incomingOnly"),
                    "independent settings additions are both retained");
            check(merged.contains("target-secret") && !merged.contains("incoming-secret"),
                    "target credentials are retained");
        }

        final String conflict = StsyncBridge.mergeTavernSettings(
                "{\"shared\":{\"voice\":\"base\"}}",
                "{\"shared\":{\"voice\":\"desktop\"}}",
                "{\"shared\":{\"voice\":\"phone\"}}", "{}");
        final Map<String, Object> conflictReport = Json.asObject(Json.parse(conflict));
        checkEquals(conflictReport.get("ready"), Boolean.FALSE,
                "same-field changes require an explicit decision");
        final List<Object> conflicts = Json.asArray(conflictReport.get("conflicts"));
        checkEquals(Json.string(Json.asObject(conflicts.get(0)), "path"), "/shared/voice",
                "settings conflict identifies the exact field path");
        final String resolved = StsyncBridge.mergeTavernSettings(
                "{\"shared\":{\"voice\":\"base\"}}",
                "{\"shared\":{\"voice\":\"desktop\"}}",
                "{\"shared\":{\"voice\":\"phone\"}}",
                "{\"/shared/voice\":\"incoming\"}");
        final Map<String, Object> resolvedReport = Json.asObject(Json.parse(resolved));
        checkEquals(resolvedReport.get("ready"), Boolean.TRUE, "explicit settings decision resolves conflict");

        final String group = Files.readString(fixtures.resolve("materials/group/group.json"), StandardCharsets.UTF_8);
        final String groupPlan = StsyncBridge.planGroupBundle("groups/g1.json", group,
                "[\"characters/alice.png\",\"group chats/c1.jsonl\"]",
                "[\"groups/g1.json\",\"characters/bob.png\",\"group chats/c2.jsonl\"]");
        final Map<String, Object> readyGroup = Json.asObject(Json.parse(groupPlan));
        checkEquals(readyGroup.get("valid"), Boolean.TRUE, "group references are parsed");
        checkEquals(readyGroup.get("ready"), Boolean.TRUE, "all member and chat paths resolve");
        final String pendingGroup = StsyncBridge.planGroupBundle("groups/g1.json", group,
                "[\"characters/alice.png\"]", "[\"groups/g1.json\"]");
        final Map<String, Object> pending = Json.asObject(Json.parse(pendingGroup));
        checkEquals(pending.get("ready"), Boolean.FALSE, "missing group dependencies remain pending");
    }

    private static void runJudgementChecks(Path fixtures) throws IOException {
        section("shared judgement cases");
        final Path casesFile = fixtures.resolve("judgement").resolve("cases.json");
        final String text = new String(Files.readAllBytes(casesFile), StandardCharsets.UTF_8);
        final Map<String, Object> root = Json.asObject(Json.parse(text));
        final List<Object> cases = Json.asArray(root.get("cases"));
        // The fixture is the shared sample and therefore authoritative for the
        // count; every case it contains is judged below.
        System.out.println("    cases.json holds " + cases.size() + " cases");
        check(cases.size() >= 14, "judgement cases are present (found " + cases.size() + ")");

        int caseIndex = 0;
        for (Object item : cases) {
            ++caseIndex;
            final Map<String, Object> entry = Json.asObject(item);
            final String name = Json.string(entry, "name");
            CASE_NAMES.add(name);
            final Map<String, Object> baseline = Json.asObject(entry.get("baseline"));
            final Map<String, Object> local = Json.asObject(entry.get("local"));
            final Map<String, Object> remote = Json.asObject(entry.get("remote"));
            final Map<String, Object> expect = Json.asObject(entry.get("expect"));
            final boolean merge = Json.bool(expect, "merge_capability", false);

            final String judged = StsyncBridge.judgeItem(
                    snapshotState(baseline), snapshotSize(baseline), snapshotDigest(baseline),
                    snapshotState(local), snapshotSize(local), snapshotDigest(local),
                    snapshotState(remote), snapshotSize(remote), snapshotDigest(remote),
                    merge, true);
            if (judged == null) {
                check(false, "case " + caseIndex + " '" + name + "': " + lastError());
                continue;
            }
            final Map<String, Object> actual = Json.asObject(Json.parse(judged));
            checkEquals(actual.get("action"), expect.get("action"), name + " action");
            checkEquals(actual.get("direction"), expect.get("direction"), name + " direction");
            checkEquals(actual.get("local_change"), expect.get("local_change"), name + " local_change");
            checkEquals(actual.get("remote_change"), expect.get("remote_change"), name + " remote_change");
            checkEquals(actual.get("reason"), expect.get("reason"), name + " reason");
            checkEquals(actual.get("requires_decision"), expect.get("requires_decision"),
                    name + " requires_decision");
            if (merge) {
                checkEquals(actual.get("merge_available"), Boolean.TRUE, name + " merge_available");
            }
        }

        check(CASE_NAMES.contains("both_modified_merge_reported"), "merge case is present");
        check(CASE_NAMES.contains("delete_versus_modify_conflict"), "delete/modify case is present");
        check(CASE_NAMES.contains("both_deleted_confirmed"), "both deleted case is present");

        // A bad digest must be reported instead of silently comparing as equal.
        check(StsyncBridge.judgeItem(1, 1, "not-a-digest", 1, 1, "", 1, 1, "", false, true) == null,
                "malformed digest is rejected");
        checkEquals(StsyncBridge.lastErrorName(), "invalid_argument", "malformed digest status");
        check(StsyncBridge.judgeItem(7, 1, "", 0, 0, "", 0, 0, "", false, true) == null,
                "unknown entry state code is rejected");
    }

    private static void runConsensusChecks() {
        section("consensus advancement");
        final String pair = "desktop|android";
        final String mapping = "mapping-0001";
        final String emptyBaseline = "{\"device_pair\":" + Json.quote(pair)
                + ",\"mapping_id\":" + Json.quote(mapping) + ",\"revision\":\"0\",\"entries\":{}}";
        final String mixedResult = "{\"device_pair\":" + Json.quote(pair)
                + ",\"generation\":\"3\",\"mapping_id\":" + Json.quote(mapping)
                + ",\"task_id\":\"task-0001\",\"items\":["
                + item("a.txt", "deployed", "present", 10, digest('a'))
                + "," + item("b.txt", "verified", "present", 20, digest('b'))
                + "," + item("c.txt", "failed", "present", 30, digest('c'))
                + "," + item("d.txt", "pending", "present", 40, digest('d'))
                + "," + item("e.txt", "received", "present", 50, digest('e'))
                + "," + item("f.txt", "linked", "present", 60, digest('f'))
                + "]}";

        final String advanced = StsyncBridge.applyTaskResult(emptyBaseline, mixedResult, false, true);
        check(advanced != null, "consensus result is produced");
        if (advanced == null) {
            check(false, "consensus failed: " + lastError());
            return;
        }
        check(advanced.startsWith("{\"changes\":"), "consensus output is canonical JSON");
        final Map<String, Object> document = Json.asObject(Json.parse(advanced));
        checkEquals(document.get("revision"), "1", "baseline revision advanced once");
        final Map<String, Object> entries = Json.asObject(document.get("entries"));
        check(entries.containsKey("a.txt"), "deployed item advanced the baseline");
        check(!entries.containsKey("b.txt"), "verified item did not advance without the option");
        check(!entries.containsKey("c.txt"), "failed item did not advance the baseline");
        check(!entries.containsKey("d.txt"), "pending item did not advance the baseline");
        check(!entries.containsKey("e.txt"), "received item did not advance the baseline");
        check(entries.containsKey("f.txt"), "linked item advanced the baseline");
        checkEquals(Json.asObject(entries.get("a.txt")).get("digest"), "sha256:" + digest('a'),
                "advanced entry keeps the confirmed digest");

        final List<Object> changes = Json.asArray(document.get("changes"));
        checkEquals(changes.size(), 6, "one change entry per item");
        for (Object change : changes) {
            final Map<String, Object> record = Json.asObject(change);
            final String path = Json.string(record, "path");
            final String reason = Json.string(record, "reason");
            if ("b.txt".equals(path)) {
                checkEquals(reason, "not_confirmed:verified", "verified item reports its reason");
            } else if ("c.txt".equals(path)) {
                checkEquals(reason, "not_confirmed:failed", "failed item reports its reason");
            } else if ("d.txt".equals(path)) {
                checkEquals(reason, "not_confirmed:pending", "pending item reports its reason");
            } else if ("e.txt".equals(path)) {
                checkEquals(reason, "not_confirmed:received", "received item reports its reason");
            }
        }

        // advance_on_verified moves the verified item too.
        final String withVerified = StsyncBridge.applyTaskResult(emptyBaseline, mixedResult, true, true);
        check(withVerified != null, "consensus with advance_on_verified is produced");
        if (withVerified != null) {
            final Map<String, Object> verified = Json.asObject(Json.parse(withVerified));
            final Map<String, Object> verifiedEntries = Json.asObject(verified.get("entries"));
            check(verifiedEntries.containsKey("b.txt"), "verified item advanced with the option");
            checkEquals(verified.get("revision"), "1", "verified-only advance bumps once");
        }

        // Idempotence: replaying the same result against the baseline it produced,
// with the same options, changes nothing.
        final String replay = StsyncBridge.applyTaskResult(withVerified, mixedResult, true, true);
        check(replay != null, "replayed result is accepted");
        if (replay != null) {
            final Map<String, Object> replayed = Json.asObject(Json.parse(replay));
            checkEquals(replayed.get("revision"), "1", "replay does not advance the baseline");
            final List<Object> replayChanges = Json.asArray(replayed.get("changes"));
            int alreadyMatches = 0;
            for (Object change : replayChanges) {
                if ("already_matches".equals(Json.string(Json.asObject(change), "reason"))) {
                    ++alreadyMatches;
                }
            }
            check(alreadyMatches >= 2, "replay reports already_matches for confirmed items");
        }

        // A deleted confirmation clears an existing baseline entry.
        final String presentBaseline = "{\"device_pair\":" + Json.quote(pair)
                + ",\"mapping_id\":" + Json.quote(mapping) + ",\"revision\":\"4\",\"entries\":{\"g.txt\":{"
                + "\"digest\":\"" + digest('1') + "\",\"last_task_id\":\"task-0000\","
                + "\"revision\":\"4\",\"size_bytes\":\"120\",\"state\":\"present\"}}}";
        final String deleteResult = "{\"device_pair\":" + Json.quote(pair)
                + ",\"generation\":\"4\",\"mapping_id\":" + Json.quote(mapping)
                + ",\"task_id\":\"task-0002\",\"items\":["
                + item("g.txt", "deployed", "absent", 0, "") + "]}";
        final String cleared = StsyncBridge.applyTaskResult(presentBaseline, deleteResult, false, true);
        check(cleared != null, "delete confirmation is accepted");
        if (cleared != null) {
            final Map<String, Object> clearedDocument = Json.asObject(Json.parse(cleared));
            final List<Object> clearedChanges = Json.asArray(clearedDocument.get("changes"));
            checkEquals(Json.string(Json.asObject(clearedChanges.get(0)), "outcome"), "cleared",
                    "deleted confirmation clears the entry");
            final Map<String, Object> clearedEntry =
                    Json.asObject(Json.asObject(clearedDocument.get("entries")).get("g.txt"));
            checkEquals(clearedEntry.get("state"), "deleted", "cleared entry state is deleted");
        }

        // A deployed item without a content identity cannot advance.
        final String noIdentity = "{\"device_pair\":" + Json.quote(pair)
                + ",\"generation\":\"5\",\"mapping_id\":" + Json.quote(mapping)
                + ",\"task_id\":\"task-0003\",\"items\":["
                + item("h.txt", "deployed", "present", 70, "") + "]}";
        final String rejectedIdentity = StsyncBridge.applyTaskResult(emptyBaseline, noIdentity, false, true);
        check(rejectedIdentity != null, "identity-less result is accepted");
        if (rejectedIdentity != null) {
            final Map<String, Object> rejected = Json.asObject(Json.parse(rejectedIdentity));
            checkEquals(rejected.get("revision"), "0", "identity-less item does not advance the baseline");
            final List<Object> rejectedChanges = Json.asArray(rejected.get("changes"));
            checkEquals(Json.string(Json.asObject(rejectedChanges.get(0)), "reason"),
                    "missing_content_identity", "identity-less item reports its reason");
        }

        // Device pair and mapping id mismatches reject the whole result set.
        final String otherPair = mixedResult.replace(pair, "desktop|other");
        final String pairMismatch = StsyncBridge.applyTaskResult(emptyBaseline, otherPair, true, true);
        check(pairMismatch != null, "device pair mismatch is accepted as a rejected result");
        if (pairMismatch != null) {
            final Map<String, Object> rejected = Json.asObject(Json.parse(pairMismatch));
            checkEquals(rejected.get("revision"), "0", "device pair mismatch does not advance");
            final List<Object> rejectedChanges = Json.asArray(rejected.get("changes"));
            boolean allRejected = !rejectedChanges.isEmpty();
            for (Object change : rejectedChanges) {
                allRejected &= "device_pair_mismatch".equals(
                        Json.string(Json.asObject(change), "reason"));
                allRejected &= "rejected".equals(Json.string(Json.asObject(change), "outcome"));
            }
            check(allRejected, "every item is rejected on a device pair mismatch");
        }
        final String pairMismatchAllowed = StsyncBridge.applyTaskResult(emptyBaseline, otherPair, false, false);
        check(pairMismatchAllowed != null, "mismatch check can be disabled");
        if (pairMismatchAllowed != null) {
            checkEquals(Json.asObject(Json.parse(pairMismatchAllowed)).get("revision"), "1",
                    "disabled mismatch check allows advancement");
        }
        final String mappingMismatch = StsyncBridge.applyTaskResult(
                emptyBaseline, mixedResult.replace(mapping, "mapping-9999"), false, true);
        check(mappingMismatch != null, "mapping mismatch is accepted as a rejected result");
        if (mappingMismatch != null) {
            final List<Object> rejectedChanges =
                    Json.asArray(Json.asObject(Json.parse(mappingMismatch)).get("changes"));
            checkEquals(Json.string(Json.asObject(rejectedChanges.get(0)), "reason"), "mapping_mismatch",
                    "mapping mismatch reason");
        }

        // Malformed inputs are reported, never thrown.
        check(StsyncBridge.applyTaskResult("{}", "{}", false, true) != null,
                "empty baseline and result are accepted");
        check(StsyncBridge.applyTaskResult("{", mixedResult, false, true) == null,
                "malformed baseline is rejected");
        checkEquals(StsyncBridge.lastErrorName(), "json_rejected", "malformed baseline status");
        check(StsyncBridge.applyTaskResult(emptyBaseline,
                        "{\"items\":[{\"outcome\":\"teleported\",\"path\":\"x\"}]}", false, true) == null,
                "unknown verification outcome is rejected");
        checkEquals(StsyncBridge.lastErrorName(), "invalid_argument", "unknown outcome status");
        check(StsyncBridge.applyTaskResult(emptyBaseline,
                        "{\"items\":[{\"outcome\":\"deployed\",\"path\":\"x\",\"state\":\"ghost\"}]}",
                        false, true) == null,
                "unknown snapshot state is rejected");
    }

    // ------------------------------------------------------------------
    // Helpers
    // ------------------------------------------------------------------

    private static void section(String title) {
        flushSection();
        currentSection = title;
        System.out.println();
        System.out.println("[" + title + "]");
    }

    private static void flushSection() {
        if (!currentSection.isEmpty()) {
            System.out.println("    -> " + sectionPassed + " passed, " + sectionFailed + " failed");
        }
        currentSection = "";
        sectionPassed = 0;
        sectionFailed = 0;
    }

    private static void check(boolean condition, String label) {
        if (condition) {
            ++passed;
            ++sectionPassed;
            return;
        }
        ++failed;
        ++sectionFailed;
        FAILURES.add(label);
        System.out.println("    FAIL " + label);
        if (StsyncBridge.lastErrorCode() != 0) {
            System.out.println("         last native error record: " + lastError());
        }
    }

    private static void checkEquals(Object actual, Object expected, String label) {
        if (Objects.equals(actual, expected)) {
            check(true, label);
            return;
        }
        check(false, label + " [expected=" + expected + ", actual=" + actual + "]");
    }

    private static String lastError() {
        return StsyncBridge.lastErrorName() + " (" + StsyncBridge.lastErrorCategoryName() + "): "
                + StsyncBridge.lastErrorDetail();
    }

    private static void expectHeaderRejected(byte[] header, String frameError, String label) {
        final long[] decoded = StsyncBridge.decodeHeader(header);
        if (decoded != null) {
            check(false, label + " [expected a rejection, got a decoded header]");
            return;
        }
        checkEquals(StsyncBridge.lastFrameErrorName(), frameError, label + " frame error");
        checkEquals(StsyncBridge.lastErrorName(), "frame_rejected", label + " status");
        checkEquals(StsyncBridge.lastErrorCategoryName(), "invalid_frame", label + " error category");
    }

    private static int readU16(byte[] data, int offset) {
        return ((data[offset] & 0xFF) << 8) | (data[offset + 1] & 0xFF);
    }

    private static long readU32(byte[] data, int offset) {
        return ((long) (data[offset] & 0xFF) << 24) | ((long) (data[offset + 1] & 0xFF) << 16)
                | ((long) (data[offset + 2] & 0xFF) << 8) | (data[offset + 3] & 0xFF);
    }

    private static long readU64(byte[] data, int offset) {
        long value = 0;
        for (int index = 0; index < 8; ++index) {
            value = (value << 8) | (data[offset + index] & 0xFFL);
        }
        return value;
    }

    private static String trimRight(String text) {
        int end = text.length();
        while (end > 0) {
            final char character = text.charAt(end - 1);
            if (character == '\n' || character == '\r' || character == ' ') {
                --end;
                continue;
            }
            break;
        }
        return text.substring(0, end);
    }

    private static int snapshotState(Map<String, Object> snapshot) {
        final String state = Json.string(snapshot, "state");
        return StsyncBridge.entryState(state == null ? "unknown" : state);
    }

    private static long snapshotSize(Map<String, Object> snapshot) {
        return Json.number(snapshot, "size", 0L);
    }

    private static String snapshotDigest(Map<String, Object> snapshot) {
        final String digest = Json.string(snapshot, "digest");
        if (digest != null && !digest.isEmpty()) {
            return digest;
        }
        final String repeat = Json.string(snapshot, "digest_repeat");
        if (repeat != null && !repeat.isEmpty()) {
            return repeat.substring(0, 1).repeat(64);
        }
        return "";
    }

    private static String digest(char character) {
        return String.valueOf(character).repeat(64);
    }

    private static String item(String path, String outcome, String state, long size, String digest) {
        return "{\"detail\":\"\",\"digest\":" + Json.quote(digest) + ",\"outcome\":" + Json.quote(outcome)
                + ",\"path\":" + Json.quote(path) + ",\"size\":" + size
                + ",\"state\":" + Json.quote(state) + "}";
    }
}
