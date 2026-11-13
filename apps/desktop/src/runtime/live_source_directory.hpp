#pragma once
#include <filesystem>
#include <memory>
#include <optional>
#include "runtime/source_directory_identity.hpp"

namespace stsync::desktop {
// Object-identity custody only: this does not freeze directory contents or
// exclude application/external writers, and must never authorize publication.
// Native OS headers and handles stay out of this public runtime header.
class LiveSourceDirectory final {
public:
    LiveSourceDirectory(const LiveSourceDirectory&) = delete;
    LiveSourceDirectory& operator=(const LiveSourceDirectory&) = delete;
    ~LiveSourceDirectory();
    static std::shared_ptr<const LiveSourceDirectory> capture(const std::filesystem::path& path);
    bool matches(const std::filesystem::path& path) const;
    // Actual retained Windows handle identity; never an identity supplied by a
    // pathname or peer. Unsupported platforms return no Windows identity.
    std::optional<snapshot::SourceDirectoryIdentity> native_identity() const;
private:
    struct Impl;
    explicit LiveSourceDirectory(const std::filesystem::path& path);
    std::unique_ptr<Impl> impl_;
};
}
