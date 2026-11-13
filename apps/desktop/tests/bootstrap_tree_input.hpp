#pragma once
#if !defined(STSYNC_BOOTSTRAP_TEST_BUILD) || defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD)
#error "Tree input is isolated fixture support, never production authority."
#endif
#include "bootstrap_source_session.hpp"
#include <vector>
namespace stsync::desktop::test {
// Saved historical bytes from a sequential Linux fixture read, NOT an atomic
// tree snapshot, source authority, application consistency or publication proof.
class BootstrapTreeInputForTest final {
public:
    struct File { std::string relative_path, bytes, digest; };
    static constexpr std::uint64_t maximum_bytes=8*1024*1024;
    static constexpr std::size_t maximum_entries=8192;
    static std::unique_ptr<BootstrapTreeInputForTest> capture(const std::filesystem::path&,
        const SourceFixtureBinding&,SourceReadStatus&,SourceReaderTestHooks hooks={});
    const std::vector<File>& files() const noexcept { return files_; }
    const std::vector<std::string>& directories() const noexcept { return directories_; }
    std::uint64_t total_bytes() const noexcept { return total_; }
    bool verify_scope(const SourceFixtureBinding&,SourceReadStatus&) const;
    // Disposable, caller-controlled fixture namespace only (no hostile writers).
    // Never overwrites an existing destination, never silently deletes partial
    // output on failure. Caller must discard a failed projection, not use it.
    bool materialize_new(const std::filesystem::path&,SourceReadStatus&) const;
private:
    BootstrapTreeInputForTest()=default;
    SourceFixtureBinding binding_;
    std::vector<File> files_;
    std::vector<std::string> directories_;
    std::uint64_t total_{};
};
}
