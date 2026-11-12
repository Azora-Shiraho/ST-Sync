#include <unistd.h>
#include <sys/socket.h>
#include <poll.h>
#include <fcntl.h>
#include <cerrno>
#include <chrono>
#include <mutex>
#include <atomic>
#include <string>
#include <vector>
#include <cstdlib>

// One embedded runtime per dedicated service process. No endpoint is published
// through a filesystem path or TCP socket; only this native owner holds the peer.
namespace {
constexpr size_t kFrameLimit = 4096;
std::mutex channelMutex, readMutex, writeMutex;
int parentFd = -1;
std::string pendingLine;
std::atomic<bool> runtimeStarted{false};
std::atomic<bool> privateBootstrapReady{false};
// Stable JNI state values: 0 NOT_STARTED, 1 STARTING, 2 READY, 3 CLOSED.
std::atomic<int> privateState{0};
std::atomic<bool> privateRunActive{false};
void closePrivateChannel() {
    std::lock_guard<std::mutex> lock(channelMutex);
    privateState.store(3);
    privateBootstrapReady.store(false);
    if (parentFd >= 0) {
        // shutdown wakes concurrent readers/writers holding duplicated handles.
        shutdown(parentFd, SHUT_RDWR);
        close(parentFd);
        parentFd = -1;
    }
}
bool markPrivateChannelReady() {
    std::lock_guard<std::mutex> lock(channelMutex);
    if (privateState.load() != 1 || parentFd < 0) return false;
    privateBootstrapReady.store(true); privateState.store(2); return true;
}
int duplicatePrivateChannel() {
    std::lock_guard<std::mutex> lock(channelMutex);
    return parentFd < 0 ? -1 : fcntl(parentFd, F_DUPFD_CLOEXEC, 3);
}
int createPrivateChannel() {
    std::lock_guard<std::mutex> lock(channelMutex);
    if (parentFd >= 0 || privateState.load() == 3) return -1;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) return -1;
    parentFd = pair[0];
    return pair[1]; // Transferred to Node's real IPC bootstrap, not shared Java IO.
}
using Clock = std::chrono::steady_clock;
int waitReady(int fd, short events, Clock::time_point end) {
    for (;;) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count();
        if (remaining <= 0) return 0;
        pollfd item{fd, events, 0};
        const int result = poll(&item, 1, static_cast<int>(remaining));
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) return result;
        if (item.revents & events) return 1;
        if (item.revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
    }
}
bool sendPrivateFrame(const std::string& frame, int timeoutMs) {
    if (frame.empty() || frame.size() > kFrameLimit || timeoutMs < 1 || timeoutMs > 30000 ||
        frame.find('\n') != std::string::npos || frame.find('\r') != std::string::npos ||
        frame.find('\0') != std::string::npos) return false;
    std::lock_guard<std::mutex> serial(writeMutex);
    const int fd = duplicatePrivateChannel();
    if (fd < 0) return false;
    const std::string line = frame + '\n';
    const auto end = Clock::now() + std::chrono::milliseconds(timeoutMs);
    size_t offset = 0;
    bool good = true;
    while (offset < line.size()) {
        if (waitReady(fd, POLLOUT, end) != 1) { good = false; break; }
        const ssize_t size = send(fd, line.data() + offset, line.size() - offset, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (size < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (size <= 0) { good = false; break; }
        offset += static_cast<size_t>(size);
    }
    close(fd);
    if (!good) closePrivateChannel(); // A partially delivered frame must never be reused.
    return good;
}
bool sendReadyPrivateFrame(const std::string& frame, int timeoutMs) {
    // A successful write means queued protocol bytes, not an application ACK.
    return privateBootstrapReady.load() && sendPrivateFrame(frame, timeoutMs);
}
// 1=complete frame, 0=bounded timeout, -1=closed/error/oversized frame.
int readPrivateFrame(std::string& output, int timeoutMs) {
    if (timeoutMs < 1 || timeoutMs > 30000) return -1;
    std::lock_guard<std::mutex> serial(readMutex);
    const int fd = duplicatePrivateChannel();
    if (fd < 0) { pendingLine.clear(); return -1; }
    const auto end = Clock::now() + std::chrono::milliseconds(timeoutMs);
    int result = -1;
    for (;;) {
        const int ready = waitReady(fd, POLLIN, end);
        if (ready == 0) { result = 0; break; }
        if (ready < 0) break;
        char ch;
        const ssize_t size = recv(fd, &ch, 1, MSG_DONTWAIT);
        if (size < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (size <= 0) break;
        if (ch == '\n') {
            if (pendingLine.empty()) break;
            output.swap(pendingLine); pendingLine.clear(); result = 1; break;
        }
        if (ch == '\0' || ch == '\r' || pendingLine.size() >= kFrameLimit) break;
        pendingLine.push_back(ch);
    }
    close(fd);
    if (result < 0) { pendingLine.clear(); closePrivateChannel(); }
    return result;
}
}

#ifndef STSYNC_CHANNEL_PORTABLE_TEST
#include <jni.h>
#include <node.h>
#include <signal.h>

extern "C" JNIEXPORT void JNICALL Java_stsync_android_EmbeddedNode_requestStop(JNIEnv*, jobject) {
    kill(getpid(), SIGTERM);
}
extern "C" JNIEXPORT jboolean JNICALL Java_stsync_android_EmbeddedNode_terminatePrivate(JNIEnv*, jobject, jboolean force) {
    // Never signal during preparation, after return, or in normal/tool mode.
    if (!privateRunActive.load()) return JNI_FALSE;
    return kill(getpid(), force ? SIGKILL : SIGTERM) == 0 ? JNI_TRUE : JNI_FALSE;
}
extern "C" JNIEXPORT jint JNICALL Java_stsync_android_EmbeddedNode_privateChannelState(JNIEnv*, jobject) { return privateState.load(); }
extern "C" JNIEXPORT void JNICALL Java_stsync_android_EmbeddedNode_closePrivate(JNIEnv*, jobject) {
    closePrivateChannel();
}
extern "C" JNIEXPORT jboolean JNICALL Java_stsync_android_EmbeddedNode_sendPrivateBytes(JNIEnv* env, jobject, jbyteArray value, jint timeoutMs) {
    if (!value) return JNI_FALSE;
    const auto size = env->GetArrayLength(value);
    if (size < 1 || static_cast<size_t>(size) > kFrameLimit) return JNI_FALSE;
    std::string data(static_cast<size_t>(size), '\0');
    env->GetByteArrayRegion(value, 0, size, reinterpret_cast<jbyte*>(data.data()));
    if (env->ExceptionCheck()) return JNI_FALSE;
    return sendReadyPrivateFrame(data, timeoutMs) ? JNI_TRUE : JNI_FALSE;
}
extern "C" JNIEXPORT jbyteArray JNICALL Java_stsync_android_EmbeddedNode_readPrivateBytes(JNIEnv* env, jobject, jint timeoutMs) {
    std::string frame;
    const int result = readPrivateFrame(frame, timeoutMs);
    if (result == 0) return nullptr;
    if (result < 0) {
        const auto type = env->FindClass("java/io/IOException");
        if (type) env->ThrowNew(type, "Private Node channel closed or invalid");
        return nullptr;
    }
    const auto bytes = env->NewByteArray(static_cast<jsize>(frame.size()));
    if (bytes) env->SetByteArrayRegion(bytes, 0, static_cast<jsize>(frame.size()), reinterpret_cast<const jbyte*>(frame.data()));
    return bytes;
}
static jint runNode(JNIEnv* env, jstring root, jstring script, bool privateMode) {
    // Node's process initialization and environment mutation are single-use here.
    if (!root || !script || runtimeStarted.exchange(true)) return -1;
    if (privateMode) {
        int expected = 0;
        if (!privateState.compare_exchange_strong(expected, 1)) return -1;
        privateRunActive.store(true);
    }
    struct PrivateRunCleanup {
        bool active;
        ~PrivateRunCleanup() { if (active) { privateRunActive.store(false); closePrivateChannel(); } }
    } cleanup{privateMode};
    // Never inherit caller-controlled IPC in ordinary or private mode.
    const bool polluted = getenv("NODE_CHANNEL_FD") || getenv("NODE_CHANNEL_SERIALIZATION_MODE");
    unsetenv("NODE_CHANNEL_FD"); unsetenv("NODE_CHANNEL_SERIALIZATION_MODE");
    unsetenv("STSYNC_OFFLINE_PRIVATE_PARENT");
    if (polluted) return -1;
    const char* directory = env->GetStringUTFChars(root, nullptr);
    if (!directory) return -1;
    std::string working(directory); env->ReleaseStringUTFChars(root, directory);
    const char* source = env->GetStringUTFChars(script, nullptr);
    if (!source) return -1;
    std::string entry(source); env->ReleaseStringUTFChars(script, source);
    if (chdir(working.c_str()) != 0) return -1;
    setenv("HOME", working.c_str(), 1); setenv("TMPDIR", working.c_str(), 1);
    setenv("STSYNC_NODE_ENTRY", entry.c_str(), 1);
    int nodeFd = -1;
    if (privateMode) {
        nodeFd = createPrivateChannel();
        if (nodeFd < 0) return -1;
        const auto number = std::to_string(nodeFd);
        if (setenv("NODE_CHANNEL_FD", number.c_str(), 1) || setenv("NODE_CHANNEL_SERIALIZATION_MODE", "json", 1)) {
            close(nodeFd); closePrivateChannel(); unsetenv("NODE_CHANNEL_FD"); unsetenv("NODE_CHANNEL_SERIALIZATION_MODE"); return -1;
        }
    }
    const std::vector<std::string> arguments{"node", "require(process.env.STSYNC_NODE_ENTRY)"};
    const auto initialization = node::InitializeOncePerProcess(arguments);
    if (initialization->early_return()) {
        if (nodeFd >= 0) close(nodeFd);
        closePrivateChannel(); unsetenv("NODE_CHANNEL_FD"); unsetenv("NODE_CHANNEL_SERIALIZATION_MODE");
        return initialization->exit_code();
    }
    std::vector<std::string> errors;
    const auto flags = static_cast<node::EnvironmentFlags::Flags>(node::EnvironmentFlags::kDefaultFlags & ~node::EnvironmentFlags::kOwnsProcessState);
    auto setup = node::CommonEnvironmentSetup::Create(initialization->platform(), &errors, initialization->args(), initialization->exec_args(), flags);
    if (!setup) {
        if (nodeFd >= 0) close(nodeFd);
        closePrivateChannel(); unsetenv("NODE_CHANNEL_FD"); unsetenv("NODE_CHANNEL_SERIALIZATION_MODE");
        node::TearDownOncePerProcess(); return 1;
    }
    int exitCode = 1;
    {
        v8::Locker locker(setup->isolate()); v8::Isolate::Scope isolateScope(setup->isolate());
        v8::HandleScope handles(setup->isolate()); v8::Context::Scope context(setup->context());
        // Real embedding bootstrap consumes NODE_CHANNEL_FD before this script.
        const std::string check = privateMode ?
            "if (!process.connected || !process.channel || typeof process.send !== 'function') throw Error('native-ipc-bootstrap-failed');" :
            "if (process.channel || process.send) throw Error('unexpected-native-ipc');";
        const auto loaded = node::LoadEnvironment(setup->env(), check +
            "const publicRequire = require('node:module').createRequire(process.cwd() + '/');"
            "globalThis.require = publicRequire;"
            "require('node:vm').runInThisContext(process.argv[1]);");
        // Once LoadEnvironment starts, Node owns its fd. Do not close a possibly
        // reused numeric fd here, including on partial bootstrap failure.
        unsetenv("NODE_CHANNEL_FD"); unsetenv("NODE_CHANNEL_SERIALIZATION_MODE");
        if (!loaded.IsEmpty()) { if (privateMode) {
                if (!markPrivateChannelReady()) { node::Stop(setup->env()); }
            }
            exitCode = node::SpinEventLoop(setup->env()).FromMaybe(1); node::Stop(setup->env()); }
    }
    closePrivateChannel(); setup.reset(); node::TearDownOncePerProcess();
    return exitCode;
}
extern "C" JNIEXPORT jint JNICALL Java_stsync_android_EmbeddedNode_run(JNIEnv* env, jobject, jstring root, jstring script) { return runNode(env, root, script, false); }
extern "C" JNIEXPORT jint JNICALL Java_stsync_android_EmbeddedNode_runPrivate(JNIEnv* env, jobject, jstring root, jstring script) { return runNode(env, root, script, true); }
#endif
