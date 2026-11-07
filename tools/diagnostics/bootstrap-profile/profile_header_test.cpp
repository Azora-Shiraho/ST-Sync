#include "bootstrap_profile.hpp"
#include <thread>
#include <stdexcept>
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error("Profile test failed: " #condition); } while (false)
namespace bp = stsync::desktop::bootstrap_profile;
int main() {
    CHECK(bp::active == nullptr);
    { bp::Span inactive(bp::Bucket::Scan); }
    {
        bp::Profile profile;
        {
            bp::Checkpoint stage(1, 17);
            bp::Span query(bp::Bucket::StorageQuery);
            bp::Span ctor(bp::Bucket::StorageConstruct);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ctor.stop(); ctor.stop();
            bp::timed(bp::Bucket::StorageRefresh, [] { return 7; });
        }
        { bp::Checkpoint denied(10, 23); }
        CHECK(profile.stages[1].calls == 1);
        CHECK(profile.stage_requested_bytes[1] == 17);
        CHECK(profile.stage_queries_ns[1] > 0);
        CHECK(profile.stages[10].calls == 1);
        CHECK(profile.stage_queries_ns[10] == 0);
        CHECK(profile.buckets[static_cast<std::size_t>(bp::Bucket::StorageConstruct)].calls == 1);
        try { bp::timed(bp::Bucket::Verify, [] { throw std::runtime_error("test"); }); } catch (const std::runtime_error&) {}
        CHECK(profile.buckets[static_cast<std::size_t>(bp::Bucket::Verify)].calls == 1);
        bp::timed(bp::Bucket::Sort, [] {});
        for (int i = 0; i < 512; ++i) bp::file_done();
        CHECK(profile.files == 512);
        std::thread other([] { CHECK(bp::active == nullptr); }); other.join();
    }
    CHECK(bp::active == nullptr);
}
