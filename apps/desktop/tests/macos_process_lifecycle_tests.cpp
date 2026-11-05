// Native Darwin lifecycle acceptance cases. These are intentionally empty on
// other platforms: a Linux build/run is not evidence of macOS process support.
#if defined(__APPLE__)
#include <test_support.hpp>
#include "runtime/process_handle.hpp"
#include "runtime/managed_process_probe.hpp"
#include "runtime/verification_policy.hpp"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace stsync::desktop;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
volatile std::sig_atomic_t terminate_requested = 0;
void on_term(int) { terminate_requested = 1; }
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
bool until(const std::function<bool()>& done, int milliseconds = 4000) {
    const auto deadline=Clock::now()+std::chrono::milliseconds(milliseconds);
    do {
        if(done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while(Clock::now()<deadline);
    return done();
}

// All children are this binary in a dedicated bounded fixture mode. Cleanup
// remains valid even if the production identity probe or stop implementation is
// broken: waitpid establishes that the PID is still our unreaped direct child
// before the final fallback signal. No arbitrary PID or process group is used.
struct OwnedChild {
    std::shared_ptr<ProcessHandle> handle;
    RunRecordIdentity original;
    explicit OwnedChild(std::shared_ptr<ProcessHandle> value) : handle(std::move(value)) {
        require(handle!=nullptr,"start_process did not return a child handle");
        original=handle->child().identity;
        require(original.pid!=0,"launched fixture has no PID");
    }
    OwnedChild(const OwnedChild&)=delete;
    OwnedChild& operator=(const OwnedChild&)=delete;
    ~OwnedChild() {
        // The stale-generation test alters only this fixture's receipt view.
        const_cast<ChildProcess&>(handle->child()).identity=original;
        const auto pid=static_cast<pid_t>(original.pid);
        int status=0; pid_t observed;
        do { observed=waitpid(pid,&status,WNOHANG); } while(observed<0 && errno==EINTR);
        if(observed==0) {
            // Own, unreaped child: cannot have been replaced by PID reuse.
            kill(pid,SIGKILL);
            const bool reaped=until([&] {
                const auto result=waitpid(pid,&status,WNOHANG);
                return result==pid || (result<0 && errno==ECHILD);
            },3000);
            if(!reaped) STSYNC_FAIL("macOS fixture cleanup did not reap its child within 3 seconds");
        }
    }
    void check_reaped() {
        int status=0; errno=0;
        const auto result=waitpid(static_cast<pid_t>(original.pid),&status,WNOHANG);
        STSYNC_CHECK(result==-1 && errno==ECHILD);
    }
};
struct Fixture {
    QTemporaryDir temporary;
    fs::path ready;
    explicit Fixture(const char* name) {
        require(temporary.isValid(),"no temporary fixture directory");
        ready=path_from_utf8(temporary.path().toStdString())/name;
    }
    std::shared_ptr<ProcessHandle> launch(const char* mode) {
        require(!verification::is_offline(),"native macOS lifecycle cases require process execution, not offline simulation");
        ProcessStartRequest request;
        request.executable=path_from_utf8(QCoreApplication::applicationFilePath().toStdString());
        request.arguments={"--macos-process-fixture",mode,path_to_utf8(ready)};
        request.working_directory=ready.parent_path();
        const auto started=start_process(request);
        require(started.ok(),started.error.c_str());
        return started.handle;
    }
    void await_ready(OwnedChild& child) {
        require(until([&] { return fs::exists(ready); }),"fixture did not signal readiness within 4 seconds");
        require(child.original.platform=="macos","start_process did not record macOS identity");
        require(child.original.creation_time_ticks!=0,"start_process did not record creation generation");
        require(probe_managed_process(child.original)==ManagedProcessState::MatchingLive,"ready fixture not identified as live");
    }
};
} // namespace

// Called before Qt initialization and before the test harness in this binary.
int run_macos_process_fixture(int argc,char** argv) {
    if(argc<2 || std::string(argv[1])!="--macos-process-fixture") return -1;
    if(argc!=4) return 90;
    const std::string mode=argv[2];
    if(mode!="graceful" && mode!="ignore-term" && mode!="natural") return 90;
    terminate_requested=0;
    std::signal(SIGALRM,SIG_DFL); alarm(10); // Independent hard lifetime bound.
    std::signal(SIGTERM,mode=="ignore-term" ? SIG_IGN : on_term);
    { std::ofstream ready(argv[3],std::ios::binary); ready << "ready\n"; if(!ready.good()) return 93; }
    const auto deadline=Clock::now()+std::chrono::seconds(8);
    if(mode=="natural") {
        // Parent first verifies the live identity, then releases natural exit.
        // This handshake avoids assuming scheduler latency is below a sleep.
        const auto release=fs::path(argv[3]).string()+".exit";
        while(!fs::exists(release) && Clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if(!fs::exists(release)) return 95;
        std::this_thread::sleep_for(std::chrono::milliseconds(30)); return 37;
    }
    while(!terminate_requested && Clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return terminate_requested ? 0 : 94;
}

STSYNC_TEST(macos_process_graceful_stop_records_identity_and_reaps_child) {
    Fixture f("graceful.ready"); OwnedChild child(f.launch("graceful")); f.await_ready(child);
    STSYNC_CHECK(child.handle->request_stop(3000));
    STSYNC_CHECK(!child.handle->is_running()); STSYNC_CHECK_EQ(child.handle->exit_code(),0);
    STSYNC_CHECK(wait_for_exit(child.original,100)); child.check_reaped();
}
STSYNC_TEST(macos_process_force_stop_ignoring_term_reaps_child) {
    Fixture f("ignore.ready"); OwnedChild child(f.launch("ignore-term")); f.await_ready(child);
    STSYNC_CHECK(!child.handle->request_stop(50)); STSYNC_CHECK(child.handle->is_running());
    STSYNC_CHECK(child.handle->force_stop()); STSYNC_CHECK(!child.handle->is_running());
    STSYNC_CHECK(wait_for_exit(child.original,100)); child.check_reaped();
}
STSYNC_TEST(macos_process_natural_exit_preserves_exit_code_and_reaps_child) {
    Fixture f("natural.ready"); OwnedChild child(f.launch("natural")); f.await_ready(child);
    { std::ofstream release(f.ready.string()+".exit"); release << "exit\n"; require(release.good(),"cannot release natural-exit fixture"); }
    require(until([&] { return !child.handle->is_running(); }),"natural child exit not observed within 4 seconds");
    STSYNC_CHECK_EQ(child.handle->exit_code(),37); STSYNC_CHECK(wait_for_exit(child.original,100)); child.check_reaped();
}
STSYNC_TEST(macos_process_unknown_wait_is_not_exit_and_stale_generation_never_signals) {
    Fixture f("identity.ready"); OwnedChild child(f.launch("graceful")); f.await_ready(child);
    auto unknown=child.original; unknown.platform="unsupported-fixture-platform";
    STSYNC_CHECK(probe_managed_process(unknown)==ManagedProcessState::Unknown);
    STSYNC_CHECK(!wait_for_exit(unknown,20));
    unknown=child.original; unknown.creation_time_ticks=0;
    STSYNC_CHECK(probe_managed_process(unknown)==ManagedProcessState::Unknown);
    STSYNC_CHECK(!wait_for_exit(unknown,20));
    auto stale=child.original; ++stale.creation_time_ticks;
    STSYNC_CHECK(probe_managed_process(stale)==ManagedProcessState::ProvenGone);
    // Alter only the recorded generation, never the direct child PID. The
    // handle must reject both signal paths while the actual child stays alive.
    const_cast<ChildProcess&>(child.handle->child()).identity=stale;
    STSYNC_CHECK(!child.handle->request_stop(50)); STSYNC_CHECK(!child.handle->force_stop());
    STSYNC_CHECK(probe_managed_process(child.original)==ManagedProcessState::MatchingLive);
    const_cast<ChildProcess&>(child.handle->child()).identity=child.original;
    STSYNC_CHECK(child.handle->request_stop(3000)); child.check_reaped();
}
STSYNC_TEST(macos_process_capture_timeout_confirms_owned_exit_and_reaps_child) {
    Fixture f("capture.ready"); OwnedChild child(f.launch("ignore-term")); f.await_ready(child);
    const auto result=child.handle->wait_for_completion(25);
    STSYNC_CHECK(result.started && result.timed_out && !result.ok());
    STSYNC_CHECK(result.failure.find("已确认主进程退出")!=std::string::npos);
    STSYNC_CHECK(result.exit_code>=0);
    STSYNC_CHECK(!child.handle->is_running()); child.check_reaped();
}
#endif // __APPLE__
