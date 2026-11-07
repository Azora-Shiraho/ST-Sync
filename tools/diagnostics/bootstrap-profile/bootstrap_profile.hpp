#pragma once
#ifndef STSYNC_BOOTSTRAP_TEST_BUILD
#error "Profiling requires the isolated fixture build."
#endif
#ifdef STSYNC_BOOTSTRAP_PRODUCTION_BUILD
#error "Production and profiling definitions must not be combined."
#endif
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <utility>

// Fixed-size thread-local counters; no paths, payloads, locks or file output.
// Wall-time buckets are inclusive: do not sum nested buckets together.
namespace stsync::desktop::bootstrap_profile {
using Clock = std::chrono::steady_clock;
enum class Bucket : std::size_t { Scan, StorageQuery, StorageConstruct, StorageRefresh, Sort, Verify, Cleanup, Count };
inline constexpr std::array<const char*, static_cast<std::size_t>(Bucket::Count)> names{
    "scan", "storage_query", "storage_construct", "storage_refresh", "sort", "verify", "cleanup"
};
enum class Region : std::size_t { Setup, Scan, Sort, Verify, Finalize, Cleanup, Count };
inline constexpr std::array<const char*, static_cast<std::size_t>(Region::Count)> region_names{
    "setup", "scan", "sort", "verify", "finalize", "cleanup"
};
enum class Operation : std::size_t {
    SafePath, RelativePath, Exclusion, EntryStatus, IteratorOpen, IteratorNext,
    PathKey, SortKey, KeyMkdir, KeyOpen, KeyWrite, KeyFlush,
    BlobMkdir, BlobOpen, BlobWrite, BlobCommit, BlobPermissions,
    SourceOpen, SourceRead, SourceMetadata, PayloadHash,
    VerifyStampOpen, VerifyStampRead, DirectoryEmpty, CandidateStampSetup, CandidateStampRead, Count
};
inline constexpr std::array<const char*, static_cast<std::size_t>(Operation::Count)> operation_names{
    "safe_path", "relative_path", "exclusion", "entry_status", "iterator_open", "iterator_next",
    "path_key", "sort_key", "key_mkdir", "key_open", "key_write", "key_flush",
    "blob_mkdir", "blob_open", "blob_write", "blob_commit", "blob_permissions",
    "source_open", "source_read", "source_metadata", "payload_hash",
    "verify_stamp_open", "verify_stamp_read", "directory_empty", "candidate_stamp_setup", "candidate_stamp_read"
};
// Nested diagnostics only. Never add these to disjoint operation totals.
enum class SafePathContext : std::size_t { Other, ScanBefore, ScanAfter, Verify, Count };
inline constexpr std::array<const char*, static_cast<std::size_t>(SafePathContext::Count)> safe_path_context_names{
    "other", "scan_before", "scan_after", "verify"
};
enum class SafePathPart : std::size_t { Validate, Split, Join, IsSymlink, Canonical, Clean, Count };
inline constexpr std::array<const char*, static_cast<std::size_t>(SafePathPart::Count)> safe_path_part_names{
    "validate", "split", "join", "is_symlink", "canonical", "clean"
};
inline constexpr std::array<const char*, 12> checkpoints{
    "initial_metadata", "payload", "file_metadata", "directory_metadata", "exclusion_metadata",
    "sort_run", "sort_merge", "sort_merge_progress", "index_output", "summary", "completion", "unknown"
};
struct Counter { std::uint64_t calls{0}, ns{0}, max_ns{0}; };
struct SafePathCounters {
    Counter parent;
    std::array<Counter, safe_path_part_names.size()> parts{};
};
class Profile;
inline thread_local Profile* active = nullptr;
inline std::atomic<std::uint64_t> sequence{0};
inline std::uint64_t elapsed(Clock::time_point start) noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
}
class Profile {
public:
    std::array<Counter, names.size()> buckets{};
    std::array<Counter, checkpoints.size()> stages{};
    std::array<std::uint64_t, checkpoints.size()> stage_queries_ns{}, stage_requested_bytes{};
    std::array<std::array<Counter, operation_names.size()>, region_names.size()> operations{};
    std::array<std::array<SafePathCounters, safe_path_context_names.size()>, region_names.size()> safe_paths{};
    SafePathContext safe_path_context{SafePathContext::Other};
    Region region{Region::Setup};
    std::uint64_t files{0};
    Profile() noexcept : previous_(active), start_(Clock::now()), id_(++sequence) { active = this; progress("start"); }
    Profile(const Profile&) = delete;
    Profile& operator=(const Profile&) = delete;
    ~Profile() noexcept {
        std::fprintf(stderr, "STSYNC_BOOTSTRAP_PROFILE {\"id\":%llu,\"event\":\"done\",\"wall_ns\":%llu,\"files\":%llu,\"buckets\":{",
            ull(id_), ull(elapsed(start_)), ull(files));
        for (std::size_t i = 0; i < buckets.size(); ++i) {
            const auto& c = buckets[i];
            std::fprintf(stderr, "%s\"%s\":{\"calls\":%llu,\"ns\":%llu,\"max_ns\":%llu}",
                i ? "," : "", names[i], ull(c.calls), ull(c.ns), ull(c.max_ns));
        }
        std::fprintf(stderr, "},\"checkpoints\":{");
        for (std::size_t i = 0; i < stages.size(); ++i) {
            const auto& c = stages[i];
            std::fprintf(stderr, "%s\"%s\":{\"calls\":%llu,\"ns\":%llu,\"max_ns\":%llu,\"query_ns\":%llu,\"requested_bytes\":%llu}",
                i ? "," : "", checkpoints[i], ull(c.calls), ull(c.ns), ull(c.max_ns),
                ull(stage_queries_ns[i]), ull(stage_requested_bytes[i]));
        }
        std::fprintf(stderr, "},\"operations\":{");
        for (std::size_t region_index = 0; region_index < operations.size(); ++region_index) {
            std::fprintf(stderr, "%s\"%s\":{", region_index ? "," : "", region_names[region_index]);
            for (std::size_t op = 0; op < operation_names.size(); ++op) {
                const auto& c = operations[region_index][op];
                std::fprintf(stderr, "%s\"%s\":{\"calls\":%llu,\"ns\":%llu,\"max_ns\":%llu}",
                    op ? "," : "", operation_names[op], ull(c.calls), ull(c.ns), ull(c.max_ns));
            }
            std::fprintf(stderr, "}");
        }
        std::fprintf(stderr, "},\"safe_path_details\":{");
        for (std::size_t r = 0; r < safe_paths.size(); ++r) {
            std::fprintf(stderr, "%s\"%s\":{", r ? "," : "", region_names[r]);
            for (std::size_t context = 0; context < safe_path_context_names.size(); ++context) {
                const auto& group = safe_paths[r][context];
                const auto& parent = group.parent;
                std::fprintf(stderr, "%s\"%s\":{\"calls\":%llu,\"ns\":%llu,\"max_ns\":%llu,\"parts\":{",
                    context ? "," : "", safe_path_context_names[context], ull(parent.calls), ull(parent.ns), ull(parent.max_ns));
                for (std::size_t part = 0; part < safe_path_part_names.size(); ++part) {
                    const auto& counter = group.parts[part];
                    std::fprintf(stderr, "%s\"%s\":{\"calls\":%llu,\"ns\":%llu,\"max_ns\":%llu}",
                        part ? "," : "", safe_path_part_names[part], ull(counter.calls), ull(counter.ns), ull(counter.max_ns));
                }
                std::fprintf(stderr, "}}");
            }
            std::fprintf(stderr, "}");
        }
        std::fprintf(stderr, "}}\n"); std::fflush(stderr); active = previous_;
    }
    static void add(Counter& counter, std::uint64_t ns) noexcept {
        ++counter.calls; counter.ns += ns;
        if (ns > counter.max_ns) counter.max_ns = ns;
    }
    static unsigned long long ull(std::uint64_t n) noexcept { return static_cast<unsigned long long>(n); }
    std::uint64_t query_ns() const noexcept { return buckets[static_cast<std::size_t>(Bucket::StorageQuery)].ns; }
    void progress(const char* phase) const noexcept {
        std::fprintf(stderr, "STSYNC_BOOTSTRAP_PROFILE {\"id\":%llu,\"event\":\"%s\",\"wall_ns\":%llu,\"files\":%llu,\"query_calls\":%llu,\"query_ns\":%llu}\n",
            ull(id_), phase, ull(elapsed(start_)), ull(files),
            ull(buckets[static_cast<std::size_t>(Bucket::StorageQuery)].calls), ull(query_ns()));
        std::fflush(stderr);
    }
private:
    Profile* previous_; Clock::time_point start_; std::uint64_t id_;
};
class Span {
public:
    explicit Span(Bucket bucket) noexcept : profile_(active), bucket_(bucket), start_(profile_ ? Clock::now() : Clock::time_point{}) {
        if (!profile_) return;
        previous_region_ = profile_->region;
        if (bucket == Bucket::Scan) profile_->region = Region::Scan;
        else if (bucket == Bucket::Sort) profile_->region = Region::Sort;
        else if (bucket == Bucket::Verify) profile_->region = Region::Verify;
        else if (bucket == Bucket::Cleanup) profile_->region = Region::Cleanup;
    }
    Span(const Span&) = delete; Span& operator=(const Span&) = delete;
    ~Span() noexcept { stop(); }
    void stop() noexcept {
        if (profile_) {
            Profile::add(profile_->buckets[static_cast<std::size_t>(bucket_)], elapsed(start_));
            profile_->region = previous_region_;
            profile_ = nullptr;
        }
    }
private:
    Profile* profile_; Bucket bucket_; Clock::time_point start_; Region previous_region_{Region::Setup};
};
class OperationSpan {
public:
    explicit OperationSpan(Operation operation) noexcept : profile_(active), operation_(operation),
            region_(profile_ ? profile_->region : Region::Setup), start_(profile_ ? Clock::now() : Clock::time_point{}) {}
    OperationSpan(const OperationSpan&) = delete;
    OperationSpan& operator=(const OperationSpan&) = delete;
    ~OperationSpan() noexcept { stop(); }
    void stop() noexcept {
        if (profile_) {
            Profile::add(profile_->operations[static_cast<std::size_t>(region_)][static_cast<std::size_t>(operation_)], elapsed(start_));
            profile_ = nullptr;
        }
    }
private:
    Profile* profile_; Operation operation_; Region region_; Clock::time_point start_;
};
class SafePathContextScope {
public:
    explicit SafePathContextScope(SafePathContext context) noexcept : profile_(active) {
        if (profile_) { previous_ = profile_->safe_path_context; profile_->safe_path_context = context; }
    }
    SafePathContextScope(const SafePathContextScope&) = delete;
    SafePathContextScope& operator=(const SafePathContextScope&) = delete;
    ~SafePathContextScope() noexcept { if (profile_) profile_->safe_path_context = previous_; }
private:
    Profile* profile_; SafePathContext previous_{SafePathContext::Other};
};
class SafePathSpan {
public:
    // One elapsed sample feeds both parent views; children are strictly nested.
    explicit SafePathSpan() noexcept : profile_(active),
            region_(profile_ ? profile_->region : Region::Setup),
            context_(profile_ ? profile_->safe_path_context : SafePathContext::Other),
            start_(profile_ ? Clock::now() : Clock::time_point{}) {}
    SafePathSpan(const SafePathSpan&) = delete;
    SafePathSpan& operator=(const SafePathSpan&) = delete;
    ~SafePathSpan() noexcept { stop(); }
    void stop() noexcept {
        if (profile_) {
            const auto ns = elapsed(start_);
            Profile::add(profile_->safe_paths[static_cast<std::size_t>(region_)][static_cast<std::size_t>(context_)].parent, ns);
            Profile::add(profile_->operations[static_cast<std::size_t>(region_)][static_cast<std::size_t>(Operation::SafePath)], ns);
            profile_ = nullptr;
        }
    }
private:
    Profile* profile_; Region region_; SafePathContext context_; Clock::time_point start_;
};
class SafePathPartSpan {
public:
    explicit SafePathPartSpan(SafePathPart part) noexcept : profile_(active), part_(part),
            region_(profile_ ? profile_->region : Region::Setup),
            context_(profile_ ? profile_->safe_path_context : SafePathContext::Other),
            start_(profile_ ? Clock::now() : Clock::time_point{}) {}
    SafePathPartSpan(const SafePathPartSpan&) = delete;
    SafePathPartSpan& operator=(const SafePathPartSpan&) = delete;
    ~SafePathPartSpan() noexcept { stop(); }
    void stop() noexcept {
        if (profile_) {
            auto& group = profile_->safe_paths[static_cast<std::size_t>(region_)][static_cast<std::size_t>(context_)];
            Profile::add(group.parts[static_cast<std::size_t>(part_)], elapsed(start_));
            profile_ = nullptr;
        }
    }
private:
    Profile* profile_; SafePathPart part_; Region region_; SafePathContext context_; Clock::time_point start_;
};
class Checkpoint {
public:
    Checkpoint(std::size_t stage, std::uint64_t bytes) noexcept : profile_(active), start_(profile_ ? Clock::now() : Clock::time_point{}),
            index_(stage < checkpoints.size() ? stage : checkpoints.size() - 1) {
        if (!profile_) return;
        before_query_ = profile_->query_ns(); profile_->stage_requested_bytes[index_] += bytes;
        if (!profile_->stages[index_].calls) profile_->progress(checkpoints[index_]);
    }
    Checkpoint(const Checkpoint&) = delete; Checkpoint& operator=(const Checkpoint&) = delete;
    ~Checkpoint() noexcept {
        if (!profile_) return;
        Profile::add(profile_->stages[index_], elapsed(start_));
        profile_->stage_queries_ns[index_] += profile_->query_ns() - before_query_;
    }
private:
    Profile* profile_; Clock::time_point start_;
    std::size_t index_{checkpoints.size() - 1}; std::uint64_t before_query_{0};
};
template<class F> decltype(auto) timed(Bucket bucket, F&& f) { Span span(bucket); return std::forward<F>(f)(); }
template<class F> decltype(auto) timed_operation(Operation operation, F&& f) {
    OperationSpan span(operation); return std::forward<F>(f)();
}
template<class F> decltype(auto) timed_safe_path_part(SafePathPart part, F&& f) {
    SafePathPartSpan span(part); return std::forward<F>(f)();
}
template<class F> decltype(auto) with_safe_path_context(SafePathContext context, F&& f) {
    SafePathContextScope scope(context); return std::forward<F>(f)();
}
inline void set_region(Region region) noexcept { if (active) active->region = region; }
inline void file_done() noexcept {
    if (active && (++active->files == 1 || active->files % 256 == 0)) active->progress("scan_progress");
}
inline void phase(const char* name) noexcept { if (active) active->progress(name); }
} // namespace stsync::desktop::bootstrap_profile
