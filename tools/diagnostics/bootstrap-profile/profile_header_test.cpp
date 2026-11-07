#include "bootstrap_profile.hpp"
#include <thread>
#include <stdexcept>
#include <memory>
#include <type_traits>
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error("Profile test failed: " #condition); } while (false)
namespace bp = stsync::desktop::bootstrap_profile;
int main() {
    CHECK(bp::active == nullptr);
    { bp::Span inactive(bp::Bucket::Scan); }
    {
        bp::Profile profile;
        {
            bp::Span initial_scan(bp::Bucket::Scan);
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
        {
            bp::Span scan(bp::Bucket::Scan);
            CHECK(profile.region == bp::Region::Scan);
            int calls = 0, value = 3;
            auto reference = [&]() -> decltype(auto) { ++calls; return (value); };
            static_assert(std::is_same_v<decltype(bp::timed_operation(bp::Operation::KeyOpen, reference)), int&>);
            bp::timed_operation(bp::Operation::KeyOpen, reference) = 9;
            CHECK(value == 9 && calls == 1);
            auto owned = bp::timed_operation(bp::Operation::SourceRead, [] { return std::make_unique<int>(7); });
            CHECK(*owned == 7);
            bp::timed_operation(bp::Operation::PayloadHash, [&] { ++calls; });
            CHECK(calls == 2);
            const auto denied = [&] { ++calls; return false; };
            const auto success = [&] { ++calls; return true; };
            CHECK(!bp::timed_operation(bp::Operation::KeyWrite, denied) ||
                  !bp::timed_operation(bp::Operation::BlobCommit, success));
            CHECK(calls == 3);
            CHECK(profile.operations[static_cast<std::size_t>(bp::Region::Scan)][static_cast<std::size_t>(bp::Operation::BlobCommit)].calls == 0);
            { bp::OperationSpan iterator(bp::Operation::IteratorOpen); iterator.stop(); iterator.stop(); }
            try { bp::timed_operation(bp::Operation::SourceOpen, [] { throw std::runtime_error("operation"); }); }
            catch (const std::runtime_error&) {}
            scan.stop(); scan.stop();
        }
        CHECK(profile.region == bp::Region::Setup);
        {
            bp::Span verify(bp::Bucket::Verify);
            bp::timed_operation(bp::Operation::SourceRead, [] {});
            bp::timed_operation(bp::Operation::CandidateStampSetup, [] { return std::make_unique<int>(1); });
            bp::timed_operation(bp::Operation::CandidateStampRead, [] { return true; });
        }
        bp::set_region(bp::Region::Finalize);
        {
            bp::Span cleanup(bp::Bucket::Cleanup);
            bp::timed_operation(bp::Operation::IteratorNext, [] {});
        }
        CHECK(profile.region == bp::Region::Finalize);
        for (int i = 0; i < 512; ++i) bp::file_done();
        CHECK(profile.files == 512);
        std::thread other([] {
            CHECK(bp::active == nullptr);
            bp::timed_operation(bp::Operation::BlobCommit, [] {});
        }); other.join();
    }
    CHECK(bp::active == nullptr);
}
