package stsync.bridge

import android.content.Context
import android.content.res.AssetManager
import android.os.Build
import android.util.Log
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.nio.charset.StandardCharsets
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

// Device-side verification of the shared core through the JNI bridge.
//
// The shared fixtures of tests/fixtures are packaged as assets by the Gradle
// build and read here, so the phone checks exactly the same samples as the
// JVM verification program on the desktop. Every check appends a line to the
// report file and, on failure, to logcat; the summary is written last.
object OnDeviceCheck {

    const val LOG_TAG = "STSYNC-ONDEVICE"

    private const val PROTOCOL_DIR = "protocol"
    private const val JUDGEMENT_CASES = "judgement/cases.json"
    private const val REPORT_NAME = "on-device-check.txt"

    // Result of one run of the device-side verification.
    data class Summary(val passed: Int, val failed: Int, val failures: List<String>, val reportPath: String) {
        val total: Int get() = passed + failed
        val ok: Boolean get() = failed == 0
    }

    fun run(context: Context): Summary {
        val lines = mutableListOf<String>()
        val failures = mutableListOf<String>()
        var passed = 0

        fun record(message: String) {
            lines += message
        }
        fun check(condition: Boolean, what: String) {
            if (condition) {
                ++passed
            } else {
                failures += what
                lines += "FAIL $what"
                Log.w(LOG_TAG, "FAIL $what")
            }
        }
        fun checkEquals(actual: Any?, expected: Any?, what: String) {
            check(actual == expected, "$what (expected $expected, actual $actual)")
        }
        fun section(title: String) {
            record("")
            record("== $title ==")
            Log.i(LOG_TAG, "== $title ==")
        }

        record("# ST-Sync device-side verification")
        record("date: " + SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date()))
        record("device: " + Build.MANUFACTURER + " " + Build.MODEL + " (" + Build.DEVICE + ")")
        record("system: Android " + Build.VERSION.RELEASE + " api " + Build.VERSION.SDK_INT)
        record("abis: " + Build.SUPPORTED_ABIS.joinToString(","))
        record("page_size: " + pageSize())
        record("native: " + runCatching { StsyncBridge.nativeBuildInfo() }.getOrNull())

        val assets = context.assets
        runCatching { StsyncBridge.load() }.onFailure { error ->
            check(false, "native library loads: ${error.message ?: error.javaClass.simpleName}")
            return finish(context, lines, passed, failures)
        }

        metadataChecks(::check, ::checkEquals, ::section, ::record)
        frameChecks(::check, ::checkEquals, ::section, ::record)
        fixtureChecks(assets, ::check, ::checkEquals, ::section, ::record)
        judgementChecks(assets, ::check, ::checkEquals, ::section, ::record)
        consensusChecks(::check, ::checkEquals, ::section, ::record)

        record("")
        record("total: ${passed + failures.size}, passed: $passed, failed: ${failures.size}")
        return finish(context, lines, passed, failures)
    }

    private fun finish(context: Context, lines: List<String>, passed: Int, failures: List<String>): Summary {
        val report = File(context.filesDir, REPORT_NAME)
        report.writeText(lines.joinToString("\n") + "\n", StandardCharsets.UTF_8)
        val summary = "passed $passed, failed ${failures.size}"
        Log.i(LOG_TAG, "summary: $summary")
        Log.i(LOG_TAG, "report: ${report.absolutePath}")
        return Summary(passed, failures.size, failures.toList(), report.absolutePath)
    }

    private fun pageSize(): String = runCatching {
        val process = ProcessBuilder("getconf", "PAGE_SIZE").redirectErrorStream(true).start()
        process.inputStream.bufferedReader(StandardCharsets.UTF_8).readText().trim()
    }.getOrElse { "unknown" }

    // ------------------------------------------------------------------
    // Protocol identity and fixed limits
    // ------------------------------------------------------------------

    private fun metadataChecks(
        check: (Boolean, String) -> Unit,
        checkEquals: (Any?, Any?, String) -> Unit,
        section: (String) -> Unit,
        record: (String) -> Unit,
    ) {
        section("protocol identity and fixed limits")
        check(StsyncBridge.nativeBuildInfo().contains("protocol 1.0"), "build info reports protocol 1.0")
        checkEquals(StsyncBridge.protocolMajor(), 1, "protocol major")
        checkEquals(StsyncBridge.protocolMinor(), 0, "protocol minor")
        checkEquals(StsyncBridge.protocolVersion(), "1.0", "protocol version text")
        checkEquals(StsyncBridge.headerVersion(), 1, "header version")
        checkEquals(StsyncBridge.headerSize(), 32, "header size")
        checkEquals(StsyncBridge.knownFlagMask(), 0x1F, "known flag mask")

        checkEquals(StsyncBridge.maxControlPayload(), 256 * 1024, "max control payload")
        checkEquals(StsyncBridge.maxFileChunkPayload(), 1024 * 1024, "max file chunk payload")
        checkEquals(StsyncBridge.maxManifestEntriesPerMessage(), 512, "max manifest entries")
        checkEquals(StsyncBridge.maxPathBytes(), 4096, "max path bytes")
        checkEquals(StsyncBridge.maxJsonDepth(), 32, "max json depth")
        checkEquals(StsyncBridge.maxJsonStringBytes(), 64 * 1024, "max json string bytes")
        checkEquals(StsyncBridge.maxConcurrentStreams(), 4, "max concurrent streams")
        checkEquals(StsyncBridge.maxInflightBytes(), 4L * 1024 * 1024, "max inflight bytes")
        checkEquals(StsyncBridge.ackTimeoutMs(), 15000, "ack timeout")
        checkEquals(StsyncBridge.inactivityTimeoutMs(), 60000, "inactivity timeout")

        checkEquals(StsyncBridge.maxPayloadFor(12), 256L * 1024, "control payload bound")
        checkEquals(StsyncBridge.maxPayloadFor(9), 1024L * 1024, "file chunk payload bound")
        checkEquals(StsyncBridge.maxPayloadFor(0), 0L, "invalid type payload bound")

        val capabilities = StsyncBridge.knownCapabilities()
        checkEquals(capabilities.size, 14, "known capability count")
        var sorted = true
        for (index in 1 until capabilities.size) {
            sorted = sorted && capabilities[index - 1] < capabilities[index]
        }
        check(sorted, "capabilities sorted")
        check(capabilities.toSet().size == capabilities.size, "capabilities unique")
        check(capabilities.contains("instance.bootstrap.v1"), "instance.bootstrap.v1 is known")
        check(capabilities.contains("protocol.native"), "protocol.native is known")
        check(capabilities.contains("content.deploy"), "content.deploy is known")
        check(capabilities.contains("privilege.helper"), "privilege.helper is known")
        check(capabilities.contains("task.query"), "task.query is known")

        val messageTypes = StsyncBridge.messageTypeNames()
        checkEquals(messageTypes.size, 21, "message type name count")
        checkEquals(StsyncBridge.messageTypeName(0), "invalid", "message type 0 name")
        checkEquals(StsyncBridge.messageTypeName(9), "file_chunk", "message type 9 name")
        checkEquals(StsyncBridge.messageTypeName(12), "task_status", "message type 12 name")
        checkEquals(StsyncBridge.messageTypeName(20), "save_report", "message type 20 name")
        checkEquals(StsyncBridge.messageTypeFromKind("hello"), 1, "kind hello")
        checkEquals(StsyncBridge.messageTypeFromKind("manifest_response"), 7, "kind manifest_response")
        checkEquals(StsyncBridge.messageTypeFromKind("save_report"), 20, "kind save_report")
        checkEquals(StsyncBridge.messageTypeFromKind("bogus"), -1, "unknown kind rejected")

        val taskStates = StsyncBridge.taskStateNames()
        checkEquals(taskStates.size, 13, "task state name count")
        checkEquals(taskStates[6], "deploying", "task state 6 name")
        checkEquals(taskStates[9], "completed", "task state 9 name")
        checkEquals(taskStates[12], "needs_recovery", "task state 12 name")

        val instanceStates = StsyncBridge.instanceStateNames()
        checkEquals(instanceStates.size, 10, "instance state name count")
        checkEquals(instanceStates[5], "running", "instance state 5 name")
        checkEquals(instanceStates[9], "host_unavailable", "instance state 9 name")

        val errorCategories = StsyncBridge.errorCategoryNames()
        checkEquals(errorCategories.size, 19, "error category name count")
        checkEquals(errorCategories[1], "invalid_frame", "error category 1 name")
        checkEquals(errorCategories[6], "pairing_required", "error category 6 name")
        checkEquals(errorCategories[13], "content_mismatch", "error category 13 name")

        checkEquals(StsyncBridge.entryState("unknown"), 0, "entry state unknown")
        checkEquals(StsyncBridge.entryState("present"), 1, "entry state present")
        checkEquals(StsyncBridge.entryState("absent"), 2, "entry state absent")
        checkEquals(StsyncBridge.entryState("deleted"), 2, "entry state deleted")
        checkEquals(StsyncBridge.entryState("bogus"), -1, "unknown entry state rejected")

        record("build info: ${StsyncBridge.nativeBuildInfo()}")
    }

    // ------------------------------------------------------------------
    // Frame header and payload
    // ------------------------------------------------------------------

    private fun frameChecks(
        check: (Boolean, String) -> Unit,
        checkEquals: (Any?, Any?, String) -> Unit,
        section: (String) -> Unit,
        record: (String) -> Unit,
    ) {
        section("frame header and payload")
        val payloadLength = 0x0102030405060708L
        val header = StsyncBridge.encodeHeader(1, 12, 0x0009, 32, 0x01020304, 0x05060708, payloadLength,
            0xDEADBEEF.toInt())
        check(header != null && header.size == 32, "encoded header is 32 bytes")
        if (header == null || header.size != 32) {
            check(false, "encoded header unavailable: ${lastError()}")
            return
        }
        check(header[0] == 'S'.code.toByte() && header[1] == 'T'.code.toByte() &&
            header[2] == 'S'.code.toByte() && header[3] == 'Y'.code.toByte(), "magic is STSY")
        checkEquals(readU16(header, 4), 1, "byte 4 header version")
        checkEquals(readU16(header, 6), 12, "byte 6 message type")
        checkEquals(readU16(header, 8), 9, "byte 8 flags")
        checkEquals(readU16(header, 10), 32, "byte 10 header length")
        checkEquals(readU32(header, 12), 0x01020304L, "byte 12 stream id")
        checkEquals(readU32(header, 16), 0x05060708L, "byte 16 sequence")
        checkEquals(readU64(header, 20), payloadLength, "byte 20 payload length")
        checkEquals(readU32(header, 28), 0xDEADBEEFL, "byte 28 payload crc")

        val decoded = StsyncBridge.decodeHeader(header)
        check(decoded != null && decoded.size == 8, "decoded header has 8 fields")
        if (decoded != null && decoded.size == 8) {
            checkEquals(decoded[0], 1L, "decoded header version")
            checkEquals(decoded[1], 12L, "decoded message type")
            checkEquals(decoded[2], 9L, "decoded flags")
            checkEquals(decoded[3], 32L, "decoded header length")
            checkEquals(decoded[4], 0x01020304L, "decoded stream id")
            checkEquals(decoded[5], 0x05060708L, "decoded sequence")
            checkEquals(decoded[6], payloadLength, "decoded payload length")
            checkEquals(decoded[7], 0xDEADBEEFL, "decoded payload crc")
        }

        expectHeaderRejected(header.copyOf(31), "too_short", "truncated header", check, checkEquals)
        expectHeaderRejected(header.copyOf(0), "too_short", "empty header", check, checkEquals)
        val badMagic = header.copyOf()
        badMagic[0] = 'X'.code.toByte()
        expectHeaderRejected(badMagic, "bad_magic", "bad magic", check, checkEquals)
        expectHeaderRejected(StsyncBridge.encodeHeader(2, 12, 0x0009, 32, 1, 1, 0, 0),
            "bad_header_version", "bad header version", check, checkEquals)
        expectHeaderRejected(StsyncBridge.encodeHeader(1, 999, 0x0009, 32, 1, 1, 0, 0),
            "unknown_message_type", "unknown message type", check, checkEquals)
        expectHeaderRejected(StsyncBridge.encodeHeader(1, 12, 0x8000, 32, 1, 1, 0, 0),
            "unknown_flags", "unknown flags", check, checkEquals)
        expectHeaderRejected(StsyncBridge.encodeHeader(1, 12, 0x0009, 31, 1, 1, 0, 0),
            "bad_header_length", "bad header length", check, checkEquals)

        val defaultLength = StsyncBridge.encodeHeader(1, 12, 0x0009, 0, 1, 1, 0, 0)
        check(defaultLength != null && readU16(defaultLength, 10) == 32, "header length 0 encodes 32 bytes")

        checkEquals(StsyncBridge.crc32("123456789".toByteArray(StandardCharsets.UTF_8)), 0xCBF43926.toInt(),
            "crc32 reference vector")
        checkEquals(StsyncBridge.crc32(ByteArray(0)), 0, "crc32 empty payload")

        val payload = "{\"kind\":\"ping\"}".toByteArray(StandardCharsets.UTF_8)
        val crc = StsyncBridge.crc32(payload)
        val good = StsyncBridge.decodeHeader(StsyncBridge.encodeHeader(1, 16, 0x0009, 32, 3, 7, payload.size.toLong(), crc))
        check(good != null, "ping header decodes")
        checkEquals(StsyncBridge.validatePayload(good, payload), 0, "payload accepted with matching crc")

        val tampered = payload.copyOf()
        tampered[tampered.size - 2] = (tampered[tampered.size - 2].toInt() xor 0x01).toByte()
        check(StsyncBridge.validatePayload(good, tampered) != 0, "tampered payload rejected")
        checkEquals(StsyncBridge.lastFrameErrorName(), "crc_mismatch", "tampered payload frame error")

        val oversized = StsyncBridge.decodeHeader(
            StsyncBridge.encodeHeader(1, 12, 0x0009, 32, 3, 7, 256L * 1024 + 1, 0))
        check(oversized != null, "oversized payload length decodes as a header")
        check(StsyncBridge.validatePayload(oversized, payload) != 0, "oversized payload rejected")
        checkEquals(StsyncBridge.lastFrameErrorName(), "payload_too_large", "oversized payload frame error")

        val lengthMismatch = StsyncBridge.decodeHeader(
            StsyncBridge.encodeHeader(1, 12, 0x0009, 32, 3, 7, payload.size + 4L, crc))
        check(lengthMismatch != null, "length mismatch header decodes")
        check(StsyncBridge.validatePayload(lengthMismatch, payload) != 0, "declared and actual length must match")
        checkEquals(StsyncBridge.lastFrameErrorName(), "payload_too_large", "length mismatch frame error")

        checkEquals(StsyncBridge.validatePayload(null, payload), 1, "null header argument is reported")
        checkEquals(StsyncBridge.lastErrorName(), "null_argument", "null header status")
        check(StsyncBridge.decodeHeader(null) == null, "null header array rejected")
        checkEquals(StsyncBridge.lastErrorName(), "null_argument", "null header array status")
        record("crc32 reference ${Integer.toHexString(StsyncBridge.crc32("123456789".toByteArray()))}")
    }

    private fun expectHeaderRejected(
        header: ByteArray?,
        frameError: String,
        what: String,
        check: (Boolean, String) -> Unit,
        checkEquals: (Any?, Any?, String) -> Unit,
    ) {
        check(StsyncBridge.decodeHeader(header) == null, "$what is rejected")
        checkEquals(StsyncBridge.lastFrameErrorName(), frameError, "$what frame error")
    }

    // ------------------------------------------------------------------
    // Shared protocol fixtures
    // ------------------------------------------------------------------

    private fun fixtureChecks(
        assets: AssetManager,
        check: (Boolean, String) -> Unit,
        checkEquals: (Any?, Any?, String) -> Unit,
        section: (String) -> Unit,
        record: (String) -> Unit,
    ) {
        section("control messages and shared protocol fixtures")
        val c = JSONObject(assets.open("identity/confirmation.json").bufferedReader(Charsets.UTF_8).use { it.readText() })
        val a = c.getString("initiator_pin"); val b = c.getString("responder_pin")
        val s = c.getString("session"); val r = c.getString("request"); val n = c.getString("nonce")
        val code = StsyncBridge.confirmationCode(a, b, s, r, n)
        checkEquals(code, c.getString("expected"), "shared confirmation code")
        check(StsyncBridge.nativePathAllowed("角色卡/样本.png"), "native path keeps Chinese")
        for (path in listOf("../x", "/x", "C:/x", "NUL.txt", "a\\b", ".stsync/x", "a/.git/x", "node_modules/x", "a//b"))
            check(!StsyncBridge.nativePathAllowed(path), "native path rejects $path")

        check(code != StsyncBridge.confirmationCode(b, a, s, r, n), "confirmation binds certificate order")
        check(code != StsyncBridge.confirmationCode(a, b, s, r, n + "x"), "confirmation binds nonce")
        check(StsyncBridge.confirmationCode(a, a, s, r, n) == null, "confirmation rejects self")
        check(StsyncBridge.confirmationCode(a, b, "", r, n) == null, "confirmation rejects missing session")

        val names = (assets.list(PROTOCOL_DIR) ?: emptyArray())
            .filter { it.endsWith(".json") }
            .sorted()
        checkEquals(names.size, 16, "protocol fixture count")

        for (name in names) {
            val expected = readAsset(assets, "$PROTOCOL_DIR/$name").trimEnd()
            val expectedBytes = expected.toByteArray(StandardCharsets.UTF_8)
            val canonical = StsyncBridge.normalizeControlMessage(expectedBytes)
            if (canonical == null) {
                check(false, "$name canonical round trip failed: ${lastError()}")
                continue
            }
            checkEquals(canonical, expected, "$name canonical text matches the fixture")
            check(canonical.toByteArray(StandardCharsets.UTF_8).contentEquals(expectedBytes),
                "$name canonical bytes match the fixture byte for byte")
            val document = JSONObject(expected)
            val kind = document.optString("kind")
            check(kind.isNotEmpty(), "$name carries a kind")
            check(StsyncBridge.messageTypeFromKind(kind) > 0, "$name kind maps to a message type")
            checkEquals(StsyncBridge.protocolVersion(), document.opt("protocol"), "$name protocol version")
            record("$name: kind=$kind bytes=${expectedBytes.size}")
        }

        val bootstrapNames = (assets.list("bootstrap/messages") ?: emptyArray())
            .filter { it.endsWith(".json") }.sorted()
        checkEquals(bootstrapNames.size, 14, "bootstrap fixture count")
        for (name in bootstrapNames) {
            val expected = readAsset(assets, "bootstrap/messages/$name").trimEnd()
            val actual = StsyncBridge.normalizeControlMessage(expected.toByteArray(StandardCharsets.UTF_8))
            checkEquals(actual, expected, "bootstrap JNI exact round trip: $name")
            val invalid = expected.replace("\"version\":1", "\"version\":2")
            check(StsyncBridge.normalizeControlMessage(invalid.toByteArray(StandardCharsets.UTF_8)) == null,
                "bootstrap JNI rejects unsupported version: $name")
        }
        val bootstrapPage = readAsset(assets, "bootstrap/messages/page.json")
        check(StsyncBridge.normalizeControlMessage(bootstrapPage.replace("\"op\":\"page\"", "\"op\":\"ready\"")
            .toByteArray(StandardCharsets.UTF_8)) == null, "bootstrap JNI rejects operation/frame mismatch")
        val legacyError = readAsset(assets, "$PROTOCOL_DIR/error_content_mismatch.json").trimEnd()
        check(StsyncBridge.normalizeControlMessage((legacyError.dropLast(1) + ",\"bootstrap\":null}")
            .toByteArray(StandardCharsets.UTF_8)) == null, "invalid extension cannot fall back to legacy error")

        val manifest = readAsset(assets, "$PROTOCOL_DIR/manifest_batch.json").trimEnd()
        val manifestCanonical = StsyncBridge.normalizeControlMessage(manifest.toByteArray(StandardCharsets.UTF_8))
        check(manifestCanonical != null, "manifest_batch normalizes")
        if (manifestCanonical != null) {
            check(manifestCanonical.contains("\"size_bytes\":\"9007199254740993\""),
                "manifest size_bytes 9007199254740993 preserved")
            check(manifestCanonical.contains("\"mtime_ns\":\"1760000000123456789\""),
                "manifest mtime_ns 1760000000123456789 preserved")
            val document = JSONObject(manifestCanonical)
            val entries = document.getJSONArray("entries")
            checkEquals(entries.length(), 2, "manifest entry count")
            val locked = entries.getJSONObject(0)
            checkEquals(locked.opt("size_bytes"), "9007199254740993", "manifest entry size as string")
            checkEquals(locked.opt("mtime_ns"), "1760000000123456789", "manifest entry mtime as string")
            checkEquals(locked.opt("digest"), "sha256:" + "a".repeat(64), "manifest digest")
            val removed = entries.getJSONObject(1)
            checkEquals(removed.opt("present"), false, "manifest removed entry is not present")
            checkEquals(removed.opt("path"), "旧的资料/清理.json", "manifest path keeps UTF-8 text")
            checkEquals(removed.opt("size_bytes"), "0", "manifest removed entry size is zero")
        }

        checkEquals(StsyncBridge.canonicalizeJson("{\"b\":1,\"a\":[2,{\"d\":4,\"c\":3}]}".toByteArray()),
            "{\"a\":[2,{\"c\":3,\"d\":4}],\"b\":1}", "canonical writer sorts object keys")
        checkEquals(StsyncBridge.canonicalizeJson("[3,1,2]".toByteArray()), "[3,1,2]",
            "canonical writer keeps array order")
        checkEquals(StsyncBridge.canonicalizeJson("{\"s\":\"\\u89d2\\u8272\\u5361\"}".toByteArray()),
            "{\"s\":\"角色卡\"}", "canonical writer keeps UTF-8 text")

        val bigNumbers = "{\"huge\":1760000000123456789,\"big\":9007199254740993}"
        val canonicalNumbers = StsyncBridge.canonicalizeJson(bigNumbers.toByteArray())
        check(canonicalNumbers != null, "big integer literal canonicalizes")
        if (canonicalNumbers != null) {
            check(canonicalNumbers.contains("\"big\":9007199254740993"), "bare 9007199254740993 preserved")
            check(canonicalNumbers.contains("\"huge\":1760000000123456789"), "bare 1760000000123456789 preserved")
            check(!canonicalNumbers.contains("9.007199254740992E15") &&
                !canonicalNumbers.contains("9007199254740992"), "no double rounding happened")
        }
        checkEquals(StsyncBridge.canonicalizeJson("{\"size_bytes\":\"9007199254740993\"}".toByteArray()),
            "{\"size_bytes\":\"9007199254740993\"}", "decimal string form preserved")

        check(StsyncBridge.canonicalizeJson("{\"a\":".toByteArray()) == null, "truncated JSON rejected")
        checkEquals(StsyncBridge.lastErrorName(), "json_rejected", "truncated JSON status")
        check(StsyncBridge.lastErrorDetail().contains("offset"), "JSON error reports an offset")

        val invalidUtf8 = byteArrayOf('{'.code.toByte(), '"'.code.toByte(), 'k'.code.toByte(), '"'.code.toByte(),
            ':'.code.toByte(), '"'.code.toByte(), 0xFF.toByte(), 0xFE.toByte(), '"'.code.toByte(), '}'.code.toByte())
        check(StsyncBridge.canonicalizeJson(invalidUtf8) == null, "invalid UTF-8 rejected")
        check(StsyncBridge.lastErrorCode() != 0, "invalid UTF-8 reports a non-zero status")

        val deep = "[".repeat(40) + "1" + "]".repeat(40)
        check(StsyncBridge.canonicalizeJson(deep.toByteArray()) == null, "JSON deeper than the limit rejected")

        check(StsyncBridge.normalizeControlMessage("{\"kind\":\"bogus\"}".toByteArray()) == null,
            "unknown control kind rejected")
        checkEquals(StsyncBridge.lastErrorName(), "message_rejected", "unknown kind status")
        check(StsyncBridge.normalizeControlMessage("{\"kind\":\"hello\"}".toByteArray()) == null,
            "incomplete typed message rejected")
        checkEquals(StsyncBridge.lastErrorName(), "message_rejected", "incomplete message status")
    }

    // ------------------------------------------------------------------
    // Shared judgement cases
    // ------------------------------------------------------------------

    private fun judgementChecks(
        assets: AssetManager,
        check: (Boolean, String) -> Unit,
        checkEquals: (Any?, Any?, String) -> Unit,
        section: (String) -> Unit,
        record: (String) -> Unit,
    ) {
        section("shared judgement cases")
        val root = JSONObject(readAsset(assets, JUDGEMENT_CASES))
        val cases = root.getJSONArray("cases")
        record("cases.json holds ${cases.length()} cases")
        check(cases.length() >= 14, "judgement cases are present (found ${cases.length()})")

        val names = mutableSetOf<String>()
        for (index in 0 until cases.length()) {
            val entry = cases.getJSONObject(index)
            val name = entry.optString("name")
            names += name
            val baseline = entry.getJSONObject("baseline")
            val local = entry.getJSONObject("local")
            val remote = entry.getJSONObject("remote")
            val expect = entry.getJSONObject("expect")
            val merge = expect.optBoolean("merge_capability", false)

            val judged = StsyncBridge.judgeItem(
                snapshotState(baseline), snapshotSize(baseline), snapshotDigest(baseline),
                snapshotState(local), snapshotSize(local), snapshotDigest(local),
                snapshotState(remote), snapshotSize(remote), snapshotDigest(remote),
                merge, true)
            if (judged == null) {
                check(false, "case ${index + 1} '$name': ${lastError()}")
                continue
            }
            val actual = JSONObject(judged)
            checkEquals(actual.opt("action"), expect.opt("action"), "$name action")
            checkEquals(actual.opt("direction"), expect.opt("direction"), "$name direction")
            checkEquals(actual.opt("local_change"), expect.opt("local_change"), "$name local_change")
            checkEquals(actual.opt("remote_change"), expect.opt("remote_change"), "$name remote_change")
            checkEquals(actual.opt("reason"), expect.opt("reason"), "$name reason")
            checkEquals(actual.opt("requires_decision"), expect.opt("requires_decision"), "$name requires_decision")
            if (merge) {
                checkEquals(actual.opt("merge_available"), true, "$name merge_available")
            }
        }

        check(names.contains("both_modified_merge_reported"), "merge case is present")
        check(names.contains("delete_versus_modify_conflict"), "delete/modify case is present")
        check(names.contains("both_deleted_confirmed"), "both deleted case is present")

        check(StsyncBridge.judgeItem(1, 1, "not-a-digest", 1, 1, "", 1, 1, "", false, true) == null,
            "malformed digest rejected")
        checkEquals(StsyncBridge.lastErrorName(), "invalid_argument", "malformed digest status")
        check(StsyncBridge.judgeItem(7, 1, "", 0, 0, "", 0, 0, "", false, true) == null,
            "unknown entry state code rejected")
    }

    // ------------------------------------------------------------------
    // Consensus advancement
    // ------------------------------------------------------------------

    private fun consensusChecks(
        check: (Boolean, String) -> Unit,
        checkEquals: (Any?, Any?, String) -> Unit,
        section: (String) -> Unit,
        record: (String) -> Unit,
    ) {
        section("consensus advancement")
        val pair = "desktop|android"
        val mapping = "mapping-0001"
        val emptyBaseline = "{\"device_pair\":${quote(pair)},\"mapping_id\":${quote(mapping)}," +
            "\"revision\":\"0\",\"entries\":{}}"
        val mixedResult = "{\"device_pair\":${quote(pair)},\"generation\":\"3\",\"mapping_id\":${quote(mapping)}," +
            "\"task_id\":\"task-0001\",\"items\":[" +
            item("a.txt", "deployed", "present", 10, digest('a')) + "," +
            item("b.txt", "verified", "present", 20, digest('b')) + "," +
            item("c.txt", "failed", "present", 30, digest('c')) + "," +
            item("d.txt", "pending", "present", 40, digest('d')) + "," +
            item("e.txt", "received", "present", 50, digest('e')) + "," +
            item("f.txt", "linked", "present", 60, digest('f')) + "]}"

        val advanced = StsyncBridge.applyTaskResult(emptyBaseline, mixedResult, false, true)
        check(advanced != null, "consensus result is produced")
        if (advanced == null) {
            check(false, "consensus failed: ${lastError()}")
            return
        }
        check(advanced.startsWith("{\"changes\":"), "consensus output is canonical JSON")
        val document = JSONObject(advanced)
        checkEquals(document.opt("revision"), "1", "baseline revision advanced once")
        val entries = document.getJSONObject("entries")
        check(entries.has("a.txt"), "deployed item advanced the baseline")
        check(!entries.has("b.txt"), "verified item did not advance without the option")
        check(!entries.has("c.txt"), "failed item did not advance the baseline")
        check(!entries.has("d.txt"), "pending item did not advance the baseline")
        check(!entries.has("e.txt"), "received item did not advance the baseline")
        check(entries.has("f.txt"), "linked item advanced the baseline")
        checkEquals(entries.getJSONObject("a.txt").opt("digest"), "sha256:" + digest('a'),
            "advanced entry keeps the confirmed digest")

        val changes = document.getJSONArray("changes")
        checkEquals(changes.length(), 6, "one change entry per item")
        for (index in 0 until changes.length()) {
            val change = changes.getJSONObject(index)
            when (change.optString("path")) {
                "b.txt" -> checkEquals(change.opt("reason"), "not_confirmed:verified", "verified item reason")
                "c.txt" -> checkEquals(change.opt("reason"), "not_confirmed:failed", "failed item reason")
                "d.txt" -> checkEquals(change.opt("reason"), "not_confirmed:pending", "pending item reason")
                "e.txt" -> checkEquals(change.opt("reason"), "not_confirmed:received", "received item reason")
            }
        }

        val withVerified = StsyncBridge.applyTaskResult(emptyBaseline, mixedResult, true, true)
        check(withVerified != null, "consensus with advance_on_verified is produced")
        if (withVerified != null) {
            val verified = JSONObject(withVerified)
            check(verified.getJSONObject("entries").has("b.txt"), "verified item advanced with the option")
            checkEquals(verified.opt("revision"), "1", "verified-only advance bumps once")
        }

        val replay = withVerified?.let { StsyncBridge.applyTaskResult(it, mixedResult, true, true) }
        check(replay != null, "replayed result is accepted")
        if (replay != null) {
            val replayed = JSONObject(replay)
            checkEquals(replayed.opt("revision"), "1", "replay does not advance the baseline")
            val replayChanges = replayed.getJSONArray("changes")
            var alreadyMatches = 0
            for (index in 0 until replayChanges.length()) {
                if (replayChanges.getJSONObject(index).optString("reason") == "already_matches") {
                    ++alreadyMatches
                }
            }
            check(alreadyMatches >= 2, "replay reports already_matches")
        }

        val presentBaseline = "{\"device_pair\":${quote(pair)},\"mapping_id\":${quote(mapping)}," +
            "\"revision\":\"4\",\"entries\":{\"g.txt\":{\"digest\":\"${digest('1')}\"," +
            "\"last_task_id\":\"task-0000\",\"revision\":\"4\",\"size_bytes\":\"120\",\"state\":\"present\"}}}"
        val deleteResult = "{\"device_pair\":${quote(pair)},\"generation\":\"4\",\"mapping_id\":${quote(mapping)}," +
            "\"task_id\":\"task-0002\",\"items\":[" + item("g.txt", "deployed", "absent", 0, "") + "]}"
        val cleared = StsyncBridge.applyTaskResult(presentBaseline, deleteResult, false, true)
        check(cleared != null, "delete confirmation is accepted")
        if (cleared != null) {
            val clearedDocument = JSONObject(cleared)
            val clearedChanges = clearedDocument.getJSONArray("changes")
            checkEquals(clearedChanges.getJSONObject(0).opt("outcome"), "cleared",
                "deleted confirmation clears the entry")
            checkEquals(clearedDocument.getJSONObject("entries").getJSONObject("g.txt").opt("state"), "deleted",
                "cleared entry state is deleted")
        }

        val noIdentity = "{\"device_pair\":${quote(pair)},\"generation\":\"5\",\"mapping_id\":${quote(mapping)}," +
            "\"task_id\":\"task-0003\",\"items\":[" + item("h.txt", "deployed", "present", 70, "") + "]}"
        val rejectedIdentity = StsyncBridge.applyTaskResult(emptyBaseline, noIdentity, false, true)
        check(rejectedIdentity != null, "identity-less result is accepted")
        if (rejectedIdentity != null) {
            val rejected = JSONObject(rejectedIdentity)
            checkEquals(rejected.opt("revision"), "0", "identity-less item does not advance")
            checkEquals(rejected.getJSONArray("changes").getJSONObject(0).opt("reason"),
                "missing_content_identity", "identity-less item reason")
        }

        val otherPair = mixedResult.replace(pair, "desktop|other")
        val pairMismatch = StsyncBridge.applyTaskResult(emptyBaseline, otherPair, true, true)
        check(pairMismatch != null, "device pair mismatch is accepted as a rejected result")
        if (pairMismatch != null) {
            val rejected = JSONObject(pairMismatch)
            checkEquals(rejected.opt("revision"), "0", "device pair mismatch does not advance")
            val rejectedChanges = rejected.getJSONArray("changes")
            var allRejected = rejectedChanges.length() > 0
            for (index in 0 until rejectedChanges.length()) {
                val change = rejectedChanges.getJSONObject(index)
                allRejected = allRejected && change.optString("reason") == "device_pair_mismatch"
                allRejected = allRejected && change.optString("outcome") == "rejected"
            }
            check(allRejected, "every item is rejected on a device pair mismatch")
        }
        val pairMismatchAllowed = StsyncBridge.applyTaskResult(emptyBaseline, otherPair, false, false)
        check(pairMismatchAllowed != null, "mismatch check can be disabled")
        if (pairMismatchAllowed != null) {
            checkEquals(JSONObject(pairMismatchAllowed).opt("revision"), "1",
                "disabled mismatch check allows advancement")
        }
        val mappingMismatch = StsyncBridge.applyTaskResult(emptyBaseline,
            mixedResult.replace(mapping, "mapping-9999"), false, true)
        check(mappingMismatch != null, "mapping mismatch is accepted as a rejected result")
        if (mappingMismatch != null) {
            val changes = JSONObject(mappingMismatch).getJSONArray("changes")
            checkEquals(changes.getJSONObject(0).opt("reason"), "mapping_mismatch", "mapping mismatch reason")
        }

        check(StsyncBridge.applyTaskResult("{}", "{}", false, true) != null,
            "empty baseline and result are accepted")
        check(StsyncBridge.applyTaskResult("{", mixedResult, false, true) == null, "malformed baseline rejected")
        checkEquals(StsyncBridge.lastErrorName(), "json_rejected", "malformed baseline status")
        check(StsyncBridge.applyTaskResult(emptyBaseline,
            "{\"items\":[{\"outcome\":\"teleported\",\"path\":\"x\"}]}", false, true) == null,
            "unknown verification outcome rejected")
        checkEquals(StsyncBridge.lastErrorName(), "invalid_argument", "unknown outcome status")
        check(StsyncBridge.applyTaskResult(emptyBaseline,
            "{\"items\":[{\"outcome\":\"deployed\",\"path\":\"x\",\"state\":\"ghost\"}]}", false, true) == null,
            "unknown snapshot state rejected")
        record("consensus revision after mixed result: ${document.opt("revision")}")
    }

    // ------------------------------------------------------------------
    // Helpers
    // ------------------------------------------------------------------

    private fun readAsset(assets: AssetManager, path: String): String =
        assets.open(path).use { it.readBytes().toString(StandardCharsets.UTF_8) }

    private fun snapshotState(snapshot: JSONObject): Int =
        StsyncBridge.entryState(snapshot.optString("state", "unknown"))

    private fun snapshotSize(snapshot: JSONObject): Long = snapshot.optLong("size", 0L)

    private fun snapshotDigest(snapshot: JSONObject): String {
        val digest = snapshot.optString("digest")
        if (digest.isNotEmpty()) {
            return digest
        }
        val repeat = snapshot.optString("digest_repeat")
        return if (repeat.isNotEmpty()) repeat.substring(0, 1).repeat(64) else ""
    }

    private fun digest(character: Char): String = character.toString().repeat(64)

    private fun quote(text: String): String = JSONObject.quote(text)

    private fun item(path: String, outcome: String, state: String, size: Long, digest: String): String =
        "{\"detail\":\"\",\"digest\":${quote(digest)},\"outcome\":${quote(outcome)}," +
            "\"path\":${quote(path)},\"size\":$size,\"state\":${quote(state)}}"

    private fun lastError(): String =
        "${StsyncBridge.lastErrorName()} (${StsyncBridge.lastErrorCode()}): ${StsyncBridge.lastErrorDetail()}"

    private fun readU16(bytes: ByteArray, offset: Int): Int =
        ((bytes[offset].toInt() and 0xFF) shl 8) or (bytes[offset + 1].toInt() and 0xFF)

    private fun readU32(bytes: ByteArray, offset: Int): Long = (0 until 4).fold(0L) { value, index ->
        (value shl 8) or (bytes[offset + index].toLong() and 0xFF)
    }

    private fun readU64(bytes: ByteArray, offset: Int): Long = (0 until 8).fold(0L) { value, index ->
        (value shl 8) or (bytes[offset + index].toLong() and 0xFF)
    }
}
