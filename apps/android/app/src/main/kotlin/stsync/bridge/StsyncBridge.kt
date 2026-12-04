package stsync.bridge

// JNI declarations of the shared ST-Sync core and protocol libraries.
//
// Every function is @JvmStatic in an object, so the JVM sees static native
// methods on stsync.bridge.StsyncBridge and resolves them through the exported
// symbols Java_stsync_bridge_StsyncBridge_<name>. The JVM verification program
// under tests/jni/java declares the same static methods in a Java class with the
// same package and name.
//
// This file holds no protocol constant: versions, limits, names and state codes
// are queried from the native side, which owns them.
object StsyncBridge {

    // Loads the JNI bridge packaged by the Android build.
    fun load() {
        System.loadLibrary("stsync_jni")
    }

    @JvmStatic
    external fun nativeBuildInfo(): String

    @JvmStatic
    external fun protocolMajor(): Int

    @JvmStatic
    external fun protocolMinor(): Int

    @JvmStatic
    external fun protocolVersion(): String

    @JvmStatic
    external fun headerVersion(): Int

    @JvmStatic
    external fun headerSize(): Int

    @JvmStatic
    external fun knownFlagMask(): Int

    @JvmStatic
    external fun maxControlPayload(): Int

    @JvmStatic
    external fun maxFileChunkPayload(): Int

    @JvmStatic
    external fun maxManifestEntriesPerMessage(): Int

    @JvmStatic
    external fun maxPathBytes(): Int

    @JvmStatic
    external fun maxJsonDepth(): Int

    @JvmStatic
    external fun maxJsonStringBytes(): Int

    @JvmStatic
    external fun maxConcurrentStreams(): Int

    @JvmStatic
    external fun maxInflightBytes(): Long

    @JvmStatic
    external fun ackTimeoutMs(): Int

    @JvmStatic
    external fun inactivityTimeoutMs(): Int

    @JvmStatic
    external fun knownCapabilities(): Array<String>

    @JvmStatic
    external fun messageTypeNames(): Array<String>

    @JvmStatic
    external fun taskStateNames(): Array<String>

    @JvmStatic
    external fun instanceStateNames(): Array<String>

    @JvmStatic
    external fun errorCategoryNames(): Array<String>

    @JvmStatic
    external fun messageTypeName(type: Int): String

    @JvmStatic
    external fun messageTypeFromKind(kind: String): Int

    // 0 unknown, 1 present, 2 absent/deleted, -1 unrecognised.
    @JvmStatic
    external fun entryState(stateName: String): Int

    @JvmStatic
    external fun maxPayloadFor(type: Int): Long

    @JvmStatic
    external fun encodeHeader(headerVersion: Int, type: Int, flags: Int, headerLength: Int,
                              streamId: Int, sequence: Int, payloadLength: Long,
                              payloadCrc32: Int): ByteArray?

    // Eight fields: headerVersion, type, flags, headerLength, streamId, sequence,
    // payloadLength, payloadCrc32. Null marks a rejected header.
    @JvmStatic
    external fun decodeHeader(header: ByteArray?): LongArray?

    // 0 means accepted; 6 (frame_rejected) means the payload was rejected and the
    // reason is available from lastFrameErrorName().
    @JvmStatic
    external fun validatePayload(header: LongArray?, payload: ByteArray?): Int

    @JvmStatic
    external fun crc32(data: ByteArray?): Int

    @JvmStatic
    external fun canonicalizeJson(json: ByteArray?): String?

    @JvmStatic
    external fun nativePairedRoster(dataRoot: String, authorized: java.util.function.BooleanSupplier): String?

    @JvmStatic
    external fun nativePairedInventory(dataRoot: String, roster: String, matched: String,
                                       authorized: java.util.function.BooleanSupplier,
                                       includeCache: Boolean = false): String?

    @JvmStatic
    external fun nativePairedInventoryId(pcMapping: String, pcRoot: String, phoneMapping: String, phoneRoot: String,
                                         phone: Boolean, matched: String, rows: String, held: Int): String?

    @JvmStatic
    external fun nativePairedRoute(path: String): Int

    @JvmStatic
    external fun nativePairedRawId(dataRoot: String, path: String,
                                    authorized: java.util.function.BooleanSupplier): String?

    @JvmStatic
    external fun nativePairedStream(dataRoot: String, path: String, size: Long, digest: String,
                                      authorized: java.util.function.BooleanSupplier,
                                      sink: java.util.function.Consumer<ByteArray>): Boolean

    @JvmStatic
    external fun nativePairedCommit(dataRoot: String, path: String, oldSize: Long, oldDigest: String,
                                      size: Long, digest: String, stage: String, backups: String,
                                      operation: String, group: Boolean,
                                      authorized: java.util.function.BooleanSupplier,
                                      arm: java.util.function.Predicate<String>): Int

    @JvmStatic
    external fun nativePairedGroupProof(path: String, groupJson: String, expected: String,
                                         target: String, stages: String): String?

    // Paired settings are a distinct typed transfer, never the raw file.
    // Callers must bind the logical path to the pinned account and root.
    @JvmStatic
    external fun projectPairedPreferences(path: String, localJson: ByteArray): ByteArray?

    @JvmStatic
    external fun applyPairedPreferences(path: String, targetJson: ByteArray,
                                        portable: ByteArray): ByteArray?

    @JvmStatic
    external fun mergeTavernSettings(baselineJson: String, targetJson: String,
                                     incomingJson: String, resolutionsJson: String): String?

    @JvmStatic
    external fun planGroupBundle(groupPath: String, groupJson: String,
                                 targetPathsJson: String, stagedPathsJson: String): String?

    @JvmStatic
    external fun normalizeControlMessage(payload: ByteArray?): String?

    @JvmStatic
    external fun nativePathAllowed(path: String): Boolean

    @JvmStatic
    external fun confirmationCode(initiator: String, responder: String, session: String,
                                  request: String, nonce: String): String?

    @JvmStatic
    external fun judgeItem(baselineState: Int, baselineSize: Long, baselineDigest: String,
                           localState: Int, localSize: Long, localDigest: String,
                           remoteState: Int, remoteSize: Long, remoteDigest: String,
                           hasMergeCapability: Boolean, allowSameNameKeepBoth: Boolean): String?

    @JvmStatic
    external fun applyTaskResult(baselineJson: String, resultJson: String,
                                 advanceOnVerified: Boolean,
                                 requireMatchingDevicePair: Boolean): String?

    @JvmStatic
    external fun lastErrorCode(): Int

    @JvmStatic
    external fun lastErrorName(): String

    @JvmStatic
    external fun lastErrorDetail(): String

    @JvmStatic
    external fun lastErrorCategory(): Int

    @JvmStatic
    external fun lastErrorCategoryName(): String

    @JvmStatic
    external fun lastFrameError(): Int

    @JvmStatic
    external fun lastFrameErrorName(): String

    @JvmStatic
    external fun clearLastError()
}
