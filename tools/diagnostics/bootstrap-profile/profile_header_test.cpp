#include "bootstrap_profile.hpp"
#include <thread>
#include <stdexcept>
#include <memory>
#include <type_traits>
#include <vector>
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error("Profile test failed: " #condition); } while (false)
namespace bp = stsync::desktop::bootstrap_profile;
// Exercise wrapper evaluation/lifetimes only, not Qt or filesystem semantics.
bool synthetic_path(int failure) {
    bp::SafePathSpan parent;
    if (!bp::timed_safe_path_part(bp::SafePathPart::Validate, [&] { return failure != 1; })) return false;
    for (const auto& component : bp::timed_safe_path_part(bp::SafePathPart::Split, [] { return std::vector<int>{1, 2}; })) {
        CHECK(bp::timed_safe_path_part(bp::SafePathPart::Join, [&]() -> const int& { return component; }) == component);
        if (bp::timed_safe_path_part(bp::SafePathPart::IsSymlink, [&] { return failure == 2; }) ||
            bp::timed_safe_path_part(bp::SafePathPart::Canonical, [&] {
                if (failure == 4) throw std::runtime_error("path child");
                return failure == 3 ? 0 : component;
            }) != bp::timed_safe_path_part(bp::SafePathPart::Clean, [&] { return component; })) return false;
    }
    return true;
}
int main() {
    CHECK(bp::active == nullptr);
    { bp::Span inactive(bp::Bucket::Scan); }
    CHECK(bp::with_safe_path_context(bp::SafePathContext::Verify, [] { return synthetic_path(0); }));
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
            for (int failure = 0; failure != 4; ++failure) {
                CHECK(bp::with_safe_path_context(bp::SafePathContext::ScanBefore,
                    [&] { return synthetic_path(failure); }) == (failure == 0));
            }
            bp::with_safe_path_context(bp::SafePathContext::ScanBefore, [&] {
                try {
                    bp::with_safe_path_context(bp::SafePathContext::ScanAfter, [] { return synthetic_path(4); });
                } catch (const std::runtime_error&) {}
                CHECK(profile.safe_path_context == bp::SafePathContext::ScanBefore);
            });
            CHECK(profile.safe_path_context == bp::SafePathContext::Other);
            const auto& before = profile.safe_paths[static_cast<std::size_t>(bp::Region::Scan)]
                [static_cast<std::size_t>(bp::SafePathContext::ScanBefore)];
            CHECK(before.parent.calls == 4);
            CHECK(before.parts[static_cast<std::size_t>(bp::SafePathPart::Validate)].calls == 4);
            CHECK(before.parts[static_cast<std::size_t>(bp::SafePathPart::Split)].calls == 3);
            CHECK(before.parts[static_cast<std::size_t>(bp::SafePathPart::Join)].calls == 4);
            CHECK(before.parts[static_cast<std::size_t>(bp::SafePathPart::IsSymlink)].calls == 4);
            CHECK(before.parts[static_cast<std::size_t>(bp::SafePathPart::Canonical)].calls == 3);
            CHECK(before.parts[static_cast<std::size_t>(bp::SafePathPart::Clean)].calls == 3);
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
            CHECK(bp::with_safe_path_context(bp::SafePathContext::Verify, [] { return synthetic_path(0); }));
        }
        bp::set_region(bp::Region::Finalize);
        {
            bp::Span cleanup(bp::Bucket::Cleanup);
            bp::timed_operation(bp::Operation::IteratorNext, [] {});
            CHECK(!synthetic_path(1));
        }
        CHECK(profile.region == bp::Region::Finalize);
        {
            bp::SafePathSpan parent;
            int value = 2;
            auto reference = [&]() -> int& { return value; };
            static_assert(std::is_same_v<decltype(bp::timed_safe_path_part(bp::SafePathPart::Join, reference)), int&>);
            static_assert(std::is_same_v<decltype(bp::with_safe_path_context(bp::SafePathContext::Other, reference)), int&>);
            bp::timed_safe_path_part(bp::SafePathPart::Join, reference) = 5;
            CHECK(value == 5);
            auto owned = bp::timed_safe_path_part(bp::SafePathPart::Split, [] { return std::make_unique<int>(9); });
            CHECK(*owned == 9);
            bp::timed_safe_path_part(bp::SafePathPart::Clean, [&] { ++value; });
            CHECK(value == 6);
            { bp::SafePathPartSpan stopped(bp::SafePathPart::Validate); stopped.stop(); stopped.stop(); }
            parent.stop(); parent.stop();
        }
        for (int i = 0; i < 512; ++i) bp::file_done();
        CHECK(profile.files == 512);
        std::thread other([] {
            CHECK(bp::active == nullptr);
            bp::timed_operation(bp::Operation::BlobCommit, [] {});
            CHECK(bp::with_safe_path_context(bp::SafePathContext::ScanBefore, [] { return synthetic_path(0); }));
        }); other.join();
    }
    CHECK(bp::active == nullptr);
}
