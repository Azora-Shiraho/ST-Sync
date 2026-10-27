package stsync.bridge;

// Native declarations of the ST-Sync JNI bridge.
//
// This class is the JVM-side mirror of the Kotlin object with the same package
// and name under apps/android/app/src/main/kotlin/stsync/bridge. Both must
// declare exactly the same static native methods: the exported C++ symbols are
// Java_stsync_bridge_StsyncBridge_<method>.
//
// The class holds no protocol constant. Versions, limits, capability names,
// message/state/error names and entry state codes are all asked of the native
// core and protocol libraries, so the two ends cannot drift apart.
//
// Failure convention: a null reference, 0 or -1 return value marks a failure;
// the reason is read from the lastError* / lastFrameError* accessors, which do
// not clear the record. Every other method starts from a clean record.
public final class StsyncBridge {

    private StsyncBridge() {
    }

    // Build and protocol identity.
    public static native String nativeBuildInfo();

    public static native int protocolMajor();

    public static native int protocolMinor();

    public static native String protocolVersion();

    public static native int headerVersion();

    public static native int headerSize();

    public static native int knownFlagMask();

    // Fixed limits.
    public static native int maxControlPayload();

    public static native int maxFileChunkPayload();

    public static native int maxManifestEntriesPerMessage();

    public static native int maxPathBytes();

    public static native int maxJsonDepth();

    public static native int maxJsonStringBytes();

    public static native int maxConcurrentStreams();

    public static native long maxInflightBytes();

    public static native int ackTimeoutMs();

    public static native int inactivityTimeoutMs();

    // Fixed names. The arrays are indexed by the numeric enum value; index 0 is
    // the invalid/absent entry.
    public static native String[] knownCapabilities();

    public static native String[] messageTypeNames();

    public static native String[] taskStateNames();

    public static native String[] instanceStateNames();

    public static native String[] errorCategoryNames();

    public static native String messageTypeName(int type);

    public static native int messageTypeFromKind(String kind);

    // Entry state code: 0 unknown, 1 present, 2 absent/deleted, -1 unrecognised.
    public static native int entryState(String stateName);

    public static native long maxPayloadFor(int type);

    // Frame header: 32 bytes big-endian on the wire.
    public static native byte[] encodeHeader(int headerVersion, int type, int flags, int headerLength,
                                             int streamId, int sequence, long payloadLength,
                                             int payloadCrc32);

    // Returns eight fields in this order:
    // headerVersion, type, flags, headerLength, streamId, sequence,
    // payloadLength, payloadCrc32. Null marks a rejected header.
    public static native long[] decodeHeader(byte[] header);

    // Returns 0 (ok) or a bridge status code; the frame error is available from
    // lastFrameErrorName().
    public static native int validatePayload(long[] header, byte[] payload);

    public static native int crc32(byte[] data);

    // JSON: parse and re-encode with the protocol's canonical writer.
    public static native String canonicalizeJson(byte[] json);

    public static native String mergeTavernSettings(String baselineJson, String targetJson,
                                                     String incomingJson, String resolutionsJson);

    public static native String planGroupBundle(String groupPath, String groupJson,
                                                 String targetPathsJson, String stagedPathsJson);

    // Control message: parse, check the kind against the frame type, validate the
    // typed model and re-encode canonically. 64-bit fields survive as decimal
    // strings.
    public static native String normalizeControlMessage(byte[] payload);
    public static native boolean nativePathAllowed(String path);
    public static native String confirmationCode(String initiator, String responder, String session,
                                                 String request, String nonce);

    // Three-state judgement. Digests are 64 lowercase hexadecimal characters or
    // an empty string; sizes are byte counts.
    public static native String judgeItem(int baselineState, long baselineSize, String baselineDigest,
                                          int localState, long localSize, String localDigest,
                                          int remoteState, long remoteSize, String remoteDigest,
                                          boolean hasMergeCapability,
                                          boolean allowSameNameKeepBoth);

    // Consensus: advances the baseline only by the confirmed and verified items.
    // Input and output use the bridge JSON schemas documented in jni/README.md.
    public static native String applyTaskResult(String baselineJson, String resultJson,
                                                boolean advanceOnVerified,
                                                boolean requireMatchingDevicePair);

    // Error record of the last call (not cleared by these accessors).
    public static native int lastErrorCode();

    public static native String lastErrorName();

    public static native String lastErrorDetail();

    public static native int lastErrorCategory();

    public static native String lastErrorCategoryName();

    public static native int lastFrameError();

    public static native String lastFrameErrorName();

    public static native void clearLastError();
}
