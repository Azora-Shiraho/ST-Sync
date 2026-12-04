#include "stsync/material/paired_native_inventory.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <utility>

#include "stsync/core/relative_path.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/utf8.hpp"
#include "stsync/material/paired_preferences.hpp"
#include "stsync/protocol/json.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#if defined(__ANDROID__)
#include <linux/fs.h>
#include <sys/syscall.h>
#endif
#include <unistd.h>
#endif

namespace stsync::material {
namespace {
namespace fs = std::filesystem;
namespace j = stsync::protocol;
using Obs = PairedInventoryObservation;
using Err = PairedInventoryError;
using Route = PairedMaterialRoute;
constexpr std::uint64_t kMaxFile = 8ull * 1024 * 1024 * 1024;
constexpr std::uint64_t kMaxAggregate = 64ull * 1024 * 1024 * 1024;
constexpr std::size_t kMaxAccountRows = 4096;
constexpr std::size_t kMaxAccountRecord = 512 * 1024;
constexpr std::size_t kMaxAccountBytes = 16 * 1024 * 1024;
constexpr std::size_t kMaxConfig = 16 * 1024 * 1024;

#ifdef _WIN32
std::string utf8(const fs::path& path) {
    auto name = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(name.data()), name.size());
}
#endif

fs::path native_path(std::string_view text) {
    return fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(text.data()),text.size()));
}

bool valid_relative(std::string_view path) {
    if (path.size() > 4091) return false;
    const auto checked = core::normalize_relative_path(path, core::PathRules::windows());
    return checked.ok() && checked.path.value == path;
}

bool private_name(std::string_view name, bool include_cache = false) {
    const auto folded = core::fold_for_comparison(name, core::PathRules::windows());
    if (include_cache) {
        return folded == ".stsync";
    }
    return folded.starts_with('.') || folded == "_storage" || folded == "backups" ||
           folded == "vectors" || folded == "thumbnails" || folded == "node_modules";
}

#ifdef _WIN32
struct Id {
    DWORD volume{}, high{}, low{};
    bool operator==(const Id&) const = default;
};
struct Handle {
    HANDLE value{INVALID_HANDLE_VALUE};
    explicit Handle(HANDLE handle) : value(handle) {}
    Handle(const Handle&) = delete;
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
#else
struct Id {
    dev_t volume{};
    ino_t number{};
    bool operator==(const Id&) const = default;
};
struct Handle {
    int value{-1};
    explicit Handle(int fd) : value(fd) {}
    Handle(const Handle&) = delete;
    ~Handle() { if (value >= 0) ::close(value); }
};
#endif

struct Stat {
    Id id;
    std::uint64_t size{}, mtime{}, ctime{};
    std::uint32_t links{};
    bool directory{false};
    bool operator==(const Stat&) const = default;
};

std::optional<Stat> observe(const Handle& handle) {
#ifdef _WIN32
    BY_HANDLE_FILE_INFORMATION i{};
    if (GetFileType(handle.value) != FILE_TYPE_DISK ||
        !GetFileInformationByHandle(handle.value, &i) ||
        (i.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return std::nullopt;
    const auto combine = [](DWORD high, DWORD low) {
        return (static_cast<std::uint64_t>(high) << 32) | low;
    };
    FILE_BASIC_INFO times{};
    if (!GetFileInformationByHandleEx(handle.value, FileBasicInfo, &times, sizeof(times))) return std::nullopt;
    return Stat{{i.dwVolumeSerialNumber,i.nFileIndexHigh,i.nFileIndexLow},
        combine(i.nFileSizeHigh,i.nFileSizeLow),static_cast<std::uint64_t>(times.LastWriteTime.QuadPart),
        static_cast<std::uint64_t>(times.ChangeTime.QuadPart),i.nNumberOfLinks,
        (i.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0};
#else
    struct stat i{};
    if (::fstat(handle.value, &i) != 0 || (!S_ISDIR(i.st_mode) && !S_ISREG(i.st_mode)) ||
        i.st_size < 0 || !i.st_nlink) return std::nullopt;
#if defined(__APPLE__)
    const auto mt = i.st_mtimespec, ct = i.st_ctimespec;
#else
    const auto mt = i.st_mtim, ct = i.st_ctim;
#endif
    const auto ns = [](auto value) {
        return static_cast<std::uint64_t>(value.tv_sec) * 1'000'000'000ull + value.tv_nsec;
    };
    return Stat{{i.st_dev,i.st_ino},static_cast<std::uint64_t>(i.st_size),ns(mt),ns(ct),
        static_cast<std::uint32_t>(i.st_nlink),S_ISDIR(i.st_mode)};
#endif
}

#ifdef _WIN32
bool exact_windows_path(const Handle& handle, const fs::path& expected) {
    constexpr DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
    const auto needed = GetFinalPathNameByHandleW(handle.value,nullptr,0,flags);
    if (!needed || needed > 32768) return false;
    std::wstring name(needed,L'\0');
    const auto got = GetFinalPathNameByHandleW(handle.value,name.data(),needed,flags);
    if (!got || got >= needed) return false;
    name.resize(got);
    // DOS-name query gives the actual spelling (including case and long
    // names). Never accept case-folded equivalence as evidence of two items.
    const std::wstring prefix{L'\\',L'\\',L'?',L'\\'};
    if (!name.starts_with(prefix) || name.size() < 7 || name[5] != L':') return false;
    auto actual = fs::path(name.substr(4)).lexically_normal();
    auto want = expected.lexically_normal();
    actual.make_preferred(); want.make_preferred();
    return actual.native() == want.native();
}
#endif

struct Node {
    fs::path path;
    std::shared_ptr<Handle> handle;
    Stat stat;
};

std::optional<Node> open_node(const fs::path& path, const Node* parent, bool directory,
                              [[maybe_unused]] bool search_only = false) {
#ifdef _WIN32
    (void)parent;
    auto handle = std::make_shared<Handle>(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | (directory ? FILE_SHARE_WRITE : 0),
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_FLAG_SEQUENTIAL_SCAN), nullptr));
#else
    auto flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK | (directory ? O_DIRECTORY : 0);
#if defined(__ANDROID__)
    // Android's app UID can traverse, but cannot list, system-owned ancestors
    // such as /data and /data/user/0. Retain a no-follow search handle there;
    // the data root and mutation directories still use ordinary read handles.
    if (directory && search_only) flags = O_PATH | O_NOFOLLOW | O_CLOEXEC | O_DIRECTORY;
#endif
    auto handle = std::make_shared<Handle>(parent ? ::openat(parent->handle->value, path.filename().c_str(), flags)
                                                : ::open(path.c_str(),flags));
#endif
    const auto stamp = observe(*handle);
    if (!stamp || stamp->directory != directory) return std::nullopt;
#ifdef _WIN32
    if (GetDriveTypeW(path.root_path().c_str()) != DRIVE_FIXED || !exact_windows_path(*handle,path)) return std::nullopt;
#endif
    if (!directory && stamp->links != 1) return std::nullopt;
    return Node{path,std::move(handle),*stamp};
}

std::optional<std::vector<Node>> root_chain(std::string_view root) {
    if (root.empty() || root.size() > 4096 || !core::utf8::is_well_formed(root) ||
        root.find('\0') != root.npos) return std::nullopt;
    auto absolute = native_path(root);
    absolute.make_preferred();
    if (!absolute.is_absolute() || absolute == absolute.root_path() || absolute.lexically_normal() != absolute)
        return std::nullopt;
    std::vector<Node> chain;
    auto path = absolute.root_path();
    auto start = open_node(path,nullptr,true,true);
    if (!start) return std::nullopt;
    chain.push_back(std::move(*start));
    for (const auto& part : absolute.relative_path()) {
        if (part.empty() || part == "." || part == ".." || chain.size() > 64) return std::nullopt;
        path /= part;
        auto next = open_node(path,&chain.back(),true,path != absolute);
        if (!next) return std::nullopt;
        chain.push_back(std::move(*next));
    }
    return chain;
}

bool names_match(const std::vector<Node>& chain) {
    for (std::size_t i=0;i<chain.size();++i) {
        auto next = open_node(chain[i].path,i ? &chain[i-1] : nullptr,true,i + 1 < chain.size());
        if (!next || next->stat.id != chain[i].stat.id) return false;
    }
    return true;
}

// Lists one held directory. Refuse aliases or special files rather than
// following them. POSIX enumeration is relative to the pinned descriptor.
std::optional<std::vector<std::pair<std::string,bool>>> children(const Node& dir,
    std::size_t limit, bool& exceeded) {
    std::vector<std::pair<std::string,bool>> out;
#ifdef _WIN32
    std::error_code ec;
    for (fs::directory_iterator cur(dir.path,ec),end; !ec && cur != end; cur.increment(ec)) {
        if (out.size() == limit) { exceeded=true; return std::nullopt; }
        const auto attrs = GetFileAttributesW(cur->path().c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return std::nullopt;
        out.emplace_back(utf8(cur->path().filename()), (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0);
    }
    if (ec) return std::nullopt;
#else
    const int fd = ::openat(dir.handle->value, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    DIR* opened = ::fdopendir(fd);
    if (!opened) { ::close(fd); return std::nullopt; }
    struct Closer { DIR* dir; ~Closer() { ::closedir(dir); } } holder{opened};
    for (;;) {
        errno = 0;
        const auto* item = ::readdir(opened);
        if (!item) { if (errno) return std::nullopt; break; }
        std::string name(item->d_name);
        if (name == "." || name == "..") continue;
        if (out.size() == limit) { exceeded=true;return std::nullopt; }
        struct stat st{};
        if (::fstatat(dir.handle->value,name.c_str(),&st,AT_SYMLINK_NOFOLLOW) != 0 ||
            (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))) return std::nullopt;
        out.emplace_back(std::move(name),S_ISDIR(st.st_mode));
    }
#endif
    const auto final = observe(*dir.handle);
    if (!final || *final != dir.stat) return std::nullopt;
    std::sort(out.begin(),out.end());
    return out;
}

bool permitted_operation(std::string_view value) {
    return value.size()==36 && std::all_of(value.begin(),value.end(),[](char c) {
        return (c>='0'&&c<='9')||(c>='a'&&c<='f')||c=='-';
    });
}

enum class Presence { kMissing, kFile, kUnknown };
Presence presence(const Node& parent,const fs::path& path) {
#ifdef _WIN32
    (void)parent;
    const auto attrs=GetFileAttributesW(path.c_str());
    if (attrs==INVALID_FILE_ATTRIBUTES) return GetLastError()==ERROR_FILE_NOT_FOUND?Presence::kMissing:Presence::kUnknown;
    if (attrs&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)) return Presence::kUnknown;
#else
    struct stat info{};
    if (::fstatat(parent.handle->value,path.filename().c_str(),&info,AT_SYMLINK_NOFOLLOW)!=0)
        return errno==ENOENT?Presence::kMissing:Presence::kUnknown;
    if (!S_ISREG(info.st_mode)||info.st_nlink!=1) return Presence::kUnknown;
#endif
    return Presence::kFile;
}

bool flush_directory(const Node& dir) {
#ifdef _WIN32
    // Windows publication uses MOVEFILE_WRITE_THROUGH; opening a directory for
    // FlushFileBuffers itself is not supported consistently.
    (void)dir;
    return true;
#else
    return ::fsync(dir.handle->value)==0;
#endif
}
bool make_child_directory(const Node& parent, const fs::path& path) {
    if (presence(parent,path)!=Presence::kMissing) return false;
#ifdef _WIN32
    return CreateDirectoryW(path.c_str(),nullptr)!=0;
#else
    return ::mkdirat(parent.handle->value,path.filename().c_str(),0700)==0;
#endif
}
class Temporary {
public:
    Temporary(const Node& parent,fs::path path)
        :parent_(parent),path_(std::move(path)) {
#ifdef _WIN32
        handle_=std::make_shared<Handle>(CreateFileW(path_.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_WRITE_THROUGH,nullptr));
        owned_=handle_->value!=INVALID_HANDLE_VALUE;
#else
        handle_=std::make_shared<Handle>(::openat(parent_.handle->value,path_.filename().c_str(),
            O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
        owned_=handle_->value>=0;
#endif
    }
    ~Temporary() {
        handle_.reset();
        if (owned_) {
#ifdef _WIN32
            DeleteFileW(path_.c_str());
#else
            ::unlinkat(parent_.handle->value,path_.filename().c_str(),0);
#endif
        }
    }
    Temporary(const Temporary&)=delete;
    bool ready() const { return owned_ && static_cast<bool>(handle_); }
    bool append(std::string_view data) {
        if (!ready()) return false;
        while (!data.empty()) {
#ifdef _WIN32
            DWORD count=0;
            if (!WriteFile(handle_->value,data.data(),
                static_cast<DWORD>(std::min<std::size_t>(data.size(),1u<<20)),&count,nullptr)||!count)
                return false;
#else
            const auto count=::write(handle_->value,data.data(),std::min<std::size_t>(data.size(),1u<<20));
            if (count<0 && errno==EINTR) continue;
            if (count<=0) return false;
#endif
            data.remove_prefix(static_cast<std::size_t>(count));
        }
        return true;
    }
    bool sync() {
        if (!ready())return false;
#ifdef _WIN32
        if (!FlushFileBuffers(handle_->value)) return false;
#else
        if (::fsync(handle_->value)!=0)return false;
#endif
        handle_.reset();
        return true;
    }
    bool publish(const fs::path& path,bool replace) {
        if (!owned_||handle_) return false;
#ifdef _WIN32
        const auto flags=MOVEFILE_WRITE_THROUGH|(replace?MOVEFILE_REPLACE_EXISTING:0);
        if (!MoveFileExW(path_.c_str(),path.c_str(),flags)) return false;
        owned_=false;
#else
        if (replace) {
            if (::renameat(parent_.handle->value,path_.filename().c_str(),
                           parent_.handle->value,path.filename().c_str())!=0)return false;
            owned_=false;
        } else {
#if defined(__ANDROID__)
            // Android app sandboxes can reject hard links even for owned files.
            // Publish the sibling atomically, still refusing any existing name.
            if (::syscall(SYS_renameat2,parent_.handle->value,path_.filename().c_str(),
                          parent_.handle->value,path.filename().c_str(),RENAME_NOREPLACE)!=0)return false;
#else
            if (::linkat(parent_.handle->value,path_.filename().c_str(),
                         parent_.handle->value,path.filename().c_str(),0)!=0)return false;
            if (::unlinkat(parent_.handle->value,path_.filename().c_str(),0)!=0)return false;
#endif
            owned_=false;
        }
#endif
        return flush_directory(parent_);
    }
private:
    Node parent_;
    fs::path path_;
    std::shared_ptr<Handle> handle_;
    bool owned_=false;
};

class Tree {
public:
    static std::optional<Tree> open(std::string_view root, const PairedNativeCurrent& current, std::string* reason = nullptr) {
        if (!current || !current()) { if (reason) *reason = "auth_invalid"; return std::nullopt; }
        auto chain = root_chain(root);
        if (!chain) { if (reason) *reason = "root_chain_failed:" + std::string(root); return std::nullopt; }
        if (!names_match(*chain)) { if (reason) *reason = "names_match_failed"; return std::nullopt; }
        if (!current()) { if (reason) *reason = "auth_changed"; return std::nullopt; }
        return Tree{std::move(*chain), current};
    }

    bool current() const {
        return authorization_() && names_match(chain_) && authorization_();
    }

    std::optional<PairedAccountRoster> roster(std::string* reason = nullptr) const {
        if (!current()) { if (reason) *reason = "roster_auth_invalid"; return {}; }
        auto registry = open_node(chain_.back().path / "_storage",&chain_.back(),true);
        if (!registry || registry->stat.id.volume != chain_.back().stat.id.volume) {
            if (reason) *reason = "storage_dir_missing_or_invalid";
            return {};
        }
        bool limit = false;
        const auto items = children(*registry,kMaxAccountRows,limit);
        if (!items) { if (reason) *reason = limit ? "storage_limit" : "storage_list_failed"; return {}; }
        std::size_t size = 0;
        std::set<std::string> handles;
        for (const auto& [name,dir] : *items) {
            if (dir || name.size() != 64 || !std::all_of(name.begin(),name.end(),[](char ch) {
                return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
            })) {
                if (reason) *reason = "unexpected_storage_entry:" + name;
                return {};
            }
            std::string readWhy;
            const auto datum = read("_storage/" + name,kMaxAccountRecord,true,nullptr,{},&readWhy);
            if (!datum || datum->text.size() > kMaxAccountBytes - size ||
                !core::utf8::is_well_formed(datum->text)) {
                if (reason) *reason = "storage_read_failed:" + name + "(" + readWhy + ")";
                return {};
            }
            size += datum->text.size();
            auto row = j::parse_json(datum->text,nullptr,{kMaxAccountRecord,32,kMaxAccountRecord});
            if (!row || !row->is_object()) { if (reason) *reason = "storage_json_invalid:" + name; return {}; }
            std::set<std::string_view> fields;
            for (const auto& [key,unused] : row->as_object())
                if (!fields.insert(key).second) { if (reason) *reason = "storage_dup_key"; return {}; }
            const auto* key = row->find("key");
            if (!key || !key->is_string() || core::sha256_hex(key->as_string()) != name) {
                if (reason) *reason = "storage_key_hash_mismatch:" + name;
                return {};
            }
            if (!key->as_string().starts_with("user:")) continue;
            const auto* ttl = row->find("ttl");
            const auto* value = row->find("value");
            if ((ttl && !(ttl->is_bool() && !ttl->as_bool())) || !value || !value->is_object()) {
                if (reason) *reason = "storage_value_invalid";
                return {};
            }
            const auto owner = key->as_string().substr(5);
            std::size_t matches=0;
            for (const auto& [field,item] : value->as_object()) {
                if (field != "handle") continue;
                if (!item.is_string() || item.as_string() != owner) {
                    if (reason) *reason = "storage_handle_mismatch";
                    return {};
                }
                ++matches;
            }
            if (matches != 1 || !paired_account_handle(owner) || !handles.emplace(owner).second) {
                if (reason) *reason = "storage_handle_invalid:" + std::string(owner);
                return {};
            }
        }
        const auto then = observe(*registry->handle);
        const auto now = open_node(registry->path,&chain_.back(),true);
        if (!then || *then != registry->stat || !now || now->stat != registry->stat || handles.empty() || !current()) {
            if (reason) *reason = handles.empty() ? "no_user_accounts" : "storage_changed_during_scan";
            return {};
        }
        return PairedAccountRoster{std::vector<std::string>(handles.begin(),handles.end())};
    }

    struct Read { core::ContentId id; std::string text; };
    std::optional<Read> read(std::string_view relative, std::uint64_t maximum, bool collect,
                             Err* error = nullptr, const PairedNativeSink& sink = {},
                             std::string* why = nullptr) const {
        if (!valid_relative(relative)) { if (why) *why = "invalid_rel"; return {}; }
        if (!authorization_()) { if (why) *why = "auth0"; return {}; }
        auto lineage=chain_;
        const auto path=native_path(relative);
        auto cursor=chain_.back().path;
        for (auto it=path.begin(); it!=path.end(); ++it) {
            cursor /= *it;
            if (std::next(it)==path.end()) break;
            auto next = open_node(cursor,&lineage.back(),true);
            if (!next || next->stat.id.volume != chain_.back().stat.id.volume) {
                if (why) *why = "open_parent"; return {};
            }
            lineage.push_back(std::move(*next));
        }
        auto f=open_node(cursor,&lineage.back(),false);
        if (!f || f->stat.id.volume != chain_.back().stat.id.volume || !names_match(lineage)) {
            if (why) *why = !f ? "open_file" : "vol_or_lineage"; return {};
        }
        if (f->stat.size > maximum) { if (error) *error=Err::kBound; if (why) *why = "too_big"; return {}; }
        Read result;
        core::Sha256 sha;
        std::array<char,65536> block{};
        std::uint64_t total=0;
        for (unsigned beat=0;; ++beat) {
            if (beat % 16 == 0 && !authorization_()) { if (why) *why = "auth_loop"; return {}; }
#ifdef _WIN32
            DWORD count=0;
            if (!ReadFile(f->handle->value,block.data(),static_cast<DWORD>(block.size()),&count,nullptr)) {
                if (why) *why = "readfile"; return {};
            }
#else
            const auto count=::read(f->handle->value,block.data(),block.size());
            if (count < 0) { if (errno==EINTR) continue; return {}; }
#endif
            if (!count) break;
            const auto bytes=static_cast<std::size_t>(count);
            if (bytes > maximum - total) { if (error) *error=Err::kBound; if (why) *why = "bound"; return {}; }
            sha.update(block.data(),bytes);
            if (collect) result.text.append(block.data(),bytes);
            if (sink && !sink(std::string_view(block.data(),bytes))) { if (why) *why = "sink"; return {}; }
            total+=bytes;
        }
        const auto end=observe(*f->handle);
        const auto visible=open_node(cursor,&lineage.back(),false);
        if (!authorization_() || !end || *end!=f->stat || !visible || visible->stat!=f->stat ||
            total!=f->stat.size || !names_match(lineage) || !authorization_()) {
            if (why) *why = !end ? "end_obs" : (*end!=f->stat ? "end_stat" : (!visible ? "vis_open" : (visible->stat!=f->stat ? "vis_stat" : "post_check")));
            return {};
        }
        result.id={total,core::ContentDigest::from_hex(core::to_lower_hex(sha.finish())),f->stat.mtime};
        return result;
    }

    std::optional<std::vector<Node>> parent_chain(std::string_view relative, bool create_missing = false) const {
        if (!valid_relative(relative)||!current())return {};
        auto chain=chain_;
        auto path=chain.back().path;
        bool has_account=false;
        for (const auto& segment:native_path(relative).parent_path()) {
            path/=segment;
            auto child=open_node(path,&chain.back(),true);
            // Never create an account root or replace a file, alias or redirect.
            // Only new files in an already matched account can need new folders.
            if (!child && create_missing && has_account && authorization_() && names_match(chain) &&
                authorization_() && make_child_directory(chain.back(),path)) {
                child=open_node(path,&chain.back(),true);
                if (!child || !flush_directory(chain.back())) return {};
            }
            if (!child||child->stat.id.volume!=chain_.back().stat.id.volume) return {};
            chain.push_back(std::move(*child));
            has_account=true;
        }
        if (!names_match(chain) || !authorization_()) return {};
        return chain;
    }

    bool enumerate(std::vector<Obs>& output, Err& error, bool include_cache = false) const {
        return walk(chain_.back(),{},output, error,0, include_cache) && current();
    }

private:
    Tree(std::vector<Node> chain, PairedNativeCurrent current)
        :chain_(std::move(chain)),authorization_(std::move(current)) {}
    bool walk(const Node& directory, const std::string& prefix, std::vector<Obs>& output, Err& error,
              unsigned depth, bool include_cache) const {
        if (depth > 32 || output.size() > 50'000) { error=Err::kBound;return false; }
        if (!authorization_()) return false;
        bool exceeds=false;
        auto items=children(directory,50'000-output.size(),exceeds);
        if (!items) { if (exceeds) error=Err::kBound; return false; }
        for (const auto& [name,dir] : *items) {
            if (private_name(name, include_cache)) continue;
            auto relative=prefix.empty()?name:prefix+"/"+name;
            if (!valid_relative(relative)) { error=Err::kUnsafeName; return false; }
            if (output.size() == 50'000) { error=Err::kBound;return false; }
            output.push_back({relative,dir?Obs::Kind::kDirectory:Obs::Kind::kRegular});
            if (dir) {
                auto next=open_node(directory.path/native_path(name),&directory,true);
                if (!next || next->stat.id.volume!=chain_.back().stat.id.volume ||
                    !walk(*next,relative,output,error,depth+1, include_cache)) return false;
            }
        }
        const auto confirmed=observe(*directory.handle);
        return confirmed && *confirmed==directory.stat && authorization_();
    }
    std::vector<Node> chain_;
    PairedNativeCurrent authorization_;
};

std::optional<PairedPreferenceKind> preference(Route route) {
    if (route==Route::kSettings) return PairedPreferenceKind::kSettings;
    if (route==Route::kOpenAiPreset) return PairedPreferenceKind::kOpenAiPreset;
    return {};
}
} // namespace

std::optional<PairedAccountRoster> native_paired_roster(
    std::string_view root,const PairedNativeCurrent& current,std::string* reason) {
    const auto tree=Tree::open(root,current,reason);
    return tree?tree->roster(reason):std::nullopt;
}

PairedInventoryResult native_paired_inventory(std::string_view root,
    const PairedAccountRoster& expected,const std::vector<std::string>& matched,
    const PairedNativeCurrent& current, bool include_cache) {
    const auto tree=Tree::open(root,current);
    if (!tree || tree->roster()!=expected ||
        !std::all_of(matched.begin(),matched.end(),[&](const std::string& h) {
            return std::find(expected.handles.begin(),expected.handles.end(),h)!=expected.handles.end();
        })) return {{},Err::kChanged};
    std::vector<Obs> observed;
    Err failure=Err::kChanged;
    if (!tree->enumerate(observed,failure,include_cache)) return {{},failure};
    std::uint64_t budget=0;
    auto result=assemble_paired_inventory(true,matched,observed,{
        [&](const PairedAccountPath& item)->std::optional<core::ContentId> {
            const auto file=tree->read(item.logical.substr(5),std::min(kMaxFile,kMaxAggregate-budget),false,&failure);
            if (!file) return {};
            budget+=file->id.size_bytes;
            return file->id;
        }, [&](const PairedAccountPath& item)->std::optional<std::string> {
            const auto file=tree->read(item.logical.substr(5),kMaxConfig,true,&failure);
            return file?std::optional{file->text}:std::nullopt;
        },current}, include_cache);
    if (!result.inventory && failure==Err::kBound) return {{},failure};
    if (!result.inventory) return result;
    std::vector<Obs> post;
    if (!tree->enumerate(post,failure,include_cache) || post.size()!=observed.size() ||
        !std::equal(post.begin(),post.end(),observed.begin(),[](const Obs& a,const Obs& b) {
            return a.kind==b.kind && a.rootRelativePath==b.rootRelativePath;
        }) || tree->roster()!=expected) return {{},failure};
    return result;
}

std::optional<core::ContentId> native_paired_identity(
    std::string_view root,std::string_view logical,const PairedNativeCurrent& current) {
    const auto path=paired_account_path(logical, true);
    if (!path) return {};
    if (preference(path->route)) {
        const auto data=native_paired_projected_document(root,logical,current);
        if (!data) return {};
        return core::ContentId{data->size(),core::ContentDigest::from_bytes(*data),0};
    }
    if (path->route!=Route::kCopy && path->route!=Route::kGroup) return {};
    const auto tree=Tree::open(root,current);
    const auto file=tree?tree->read(logical.substr(5),kMaxFile,false):std::nullopt;
    return file?std::optional{file->id}:std::nullopt;
}

std::optional<std::string> native_paired_projected_document(
    std::string_view root,std::string_view logical,const PairedNativeCurrent& current) {
    const auto path=paired_account_path(logical);
    const auto kind=path?preference(path->route):std::nullopt;
    if (!kind) return {};
    const auto tree=Tree::open(root,current);
    const auto file=tree?tree->read(logical.substr(5),kMaxConfig,true):std::nullopt;
    return file?project_paired_preferences(*kind,file->text):std::nullopt;
}

std::optional<PairedLocalPreference> native_paired_local_preference(
    std::string_view root,std::string_view logical,const PairedNativeCurrent& current) {
    const auto path=paired_account_path(logical);
    const auto kind=path?preference(path->route):std::nullopt;
    if (!kind) return {};
    const auto tree=Tree::open(root,current);
    auto file=tree?tree->read(logical.substr(5),kMaxConfig,true):std::nullopt;
    if (!file) return {};
    auto profile=project_paired_preferences(*kind,file->text);
    if (!profile) return {};
    return PairedLocalPreference{file->id,std::move(file->text),std::move(*profile)};
}

bool native_paired_stream(std::string_view root,std::string_view logical,
    const core::ContentId& expected,const PairedNativeCurrent& current,const PairedNativeSink& sink) {
    const auto path=paired_account_path(logical, true);
    if (!path || !sink || !current || !expected.has_identity() || !current()) return false;
    if (preference(path->route)) {
        const auto data=native_paired_projected_document(root,logical,current);
        if (!data || !core::ContentId{data->size(),core::ContentDigest::from_bytes(*data),0}.same_content(expected))
            return false;
        return current() && sink(*data) && current();
    }
    if (path->route!=Route::kCopy && path->route!=Route::kGroup) return false;
    const auto tree=Tree::open(root,current);
    if (!tree || expected.size_bytes>kMaxFile) return false;
    const auto read=tree->read(logical.substr(5),expected.size_bytes,false,nullptr,sink);
    return read && read->id.same_content(expected) && tree->current();
}

bool native_paired_target_names(const std::vector<std::string>& logicalPaths) {
#ifdef _WIN32
    // Case-insensitive ordinal comparison errs on the safe side even on a
    // case-sensitive NTFS directory. Existing aliases are separately refused
    // by exact native pathname/identity checks at write time.
    struct Ordinal {
        bool operator()(const std::wstring& left,const std::wstring& right)const {
            const auto result=CompareStringOrdinal(left.data(),static_cast<int>(left.size()),
                right.data(),static_cast<int>(right.size()),TRUE);
            return result?result==CSTR_LESS_THAN:left<right;
        }
    };
    std::map<std::wstring,std::wstring,Ordinal> nodes;
    for(const auto& logical:logicalPaths){
        if(!paired_account_path(logical, true))return false;
        fs::path at;
        for(const auto& piece:native_path(logical)){
            at/=piece;
            const auto key=at.native();
            const auto [it,inserted]=nodes.emplace(key,key);
            if(!inserted&&key!=it->second)return false;
        }
    }
#else
    for(const auto& logical:logicalPaths)if(!paired_account_path(logical, true))return false;
#endif
    return true;
}

bool native_paired_read_stage(std::string_view absolute,std::uint64_t limit,
    const PairedNativeCurrent& current,const PairedNativeSink& sink) {
    if (!sink||absolute.empty()||!core::utf8::is_well_formed(absolute)||absolute.find('\0')!=absolute.npos)
        return false;
    const auto path=native_path(absolute);
    if (!path.is_absolute()||path.lexically_normal()!=path||path.filename().empty())return false;
    const auto u8root=path.parent_path().generic_u8string(), u8leaf=path.filename().generic_u8string();
    const std::string root(reinterpret_cast<const char*>(u8root.data()),u8root.size());
    const std::string leaf(reinterpret_cast<const char*>(u8leaf.data()),u8leaf.size());
    const auto vault=Tree::open(root,current);
    return vault&&vault->read(leaf,limit,false,nullptr,sink).has_value();
}

std::optional<core::ContentId> native_paired_raw_identity(std::string_view root,
    std::string_view logical,const PairedNativeCurrent& current) {
    const auto path=paired_account_path(logical, true);
    if(!path||path->route==Route::kPrivate||path->route==Route::kHeld)return {};
    const auto tree=Tree::open(root,current);
    const auto bytes=tree?tree->read(logical.substr(5),kMaxFile,false):std::nullopt;
    return bytes?std::optional{bytes->id}:std::nullopt;
}

PairedCommitStatus native_paired_commit(const PairedNativeWrite& request,
    const PairedNativeCurrent& current,const PairedNativeProducer& produce,const PairedArm& arm) {
    using Status=PairedCommitStatus;
    const auto route=paired_account_path(request.path, true);
    if (!route||!current||!produce||!arm||!permitted_operation(request.operationId)||
        !request.incomingPortable.has_identity()||request.incomingPortable.size_bytes>kMaxFile||
        (request.expectedPortable && !request.expectedPortable->has_identity())) return Status::kHeld;
    const auto kind=preference(route->route);
    if (route->route!=Route::kCopy && (!kind&&(route->route!=Route::kGroup||!request.groupPlanDurable)))
        return Status::kHeld;
    const auto root=Tree::open(request.absoluteDataRoot,current);
    const auto vault=Tree::open(request.absoluteBackupRoot,current);
    if (!root||!vault) return Status::kHeld;
    const std::filesystem::path dataRoot=native_path(request.absoluteDataRoot);
    const std::filesystem::path backupRoot=native_path(request.absoluteBackupRoot);
    const auto nested=[](const fs::path& a,const fs::path& b) {
        return std::mismatch(a.begin(),a.end(),b.begin(),b.end()).first==a.end();
    };
    if (nested(dataRoot,backupRoot)||nested(backupRoot,dataRoot)) return Status::kHeld;
    const auto relative=std::string_view(request.path).substr(5);
    const auto backupParent=vault->parent_chain("local.bak");
    if (!backupParent) return Status::kHeld;
    const auto parent=root->parent_chain(relative,route->route==Route::kCopy&&!request.expectedPortable);
    if (!parent) return Status::kHeld;
    const auto file=parent->back().path/native_path(relative).filename();
    const auto beforePresence=presence(parent->back(),file);
    if (beforePresence==Presence::kUnknown||
        (beforePresence==Presence::kMissing)==static_cast<bool>(request.expectedPortable))
        return Status::kHeld;
    std::optional<core::ContentId> rawBefore;
    std::optional<std::string> merged;
    if (kind) {
        if (beforePresence!=Presence::kFile||request.incomingPortable.size_bytes>4096) return Status::kHeld;
        const auto found=root->read(relative,kMaxConfig,true);
        if (!found) return Status::kHeld;
        const auto profile=project_paired_preferences(*kind,found->text);
        if (!profile||!core::ContentId{profile->size(),core::ContentDigest::from_bytes(*profile),0}
            .same_content(*request.expectedPortable)) return Status::kHeld;
        rawBefore=found->id;
        std::string portable;
        if (!produce([&](std::string_view segment) {
            if (segment.size()>request.incomingPortable.size_bytes-portable.size()) return false;
            portable+=segment;
            return true;
        })||!core::ContentId{portable.size(),core::ContentDigest::from_bytes(portable),0}
            .same_content(request.incomingPortable)) return Status::kHeld;
        merged=apply_paired_preferences(*kind,found->text,portable);
        if (!merged) return Status::kHeld;
    } else if (beforePresence==Presence::kFile) {
        const auto found=root->read(relative,kMaxFile,false);
        if (!found||!found->id.same_content(*request.expectedPortable)) return Status::kHeld;
        rawBefore=found->id;
    }
    if(rawBefore && (merged?core::ContentId{merged->size(),core::ContentDigest::from_bytes(*merged),0}
                .same_content(*rawBefore):rawBefore->same_content(request.incomingPortable))) {
        const auto second=root->read(relative,rawBefore->size_bytes,false);
        if (!second||!second->id.same_content(*rawBefore)||!current()||
            !arm({request.path,rawBefore,*rawBefore})) return Status::kHeld;
        return Status::kApplied;
    }
    const auto nonce=std::to_string(std::random_device{}())+"-"+std::to_string(std::random_device{}());
    const auto candidatePath=parent->back().path/native_path(".stsync-"+request.operationId+"-"+nonce+".pending");
    if (!names_match(*parent)||!current()) return Status::kHeld;
    Temporary candidate(parent->back(),candidatePath);
    if (!candidate.ready()) return Status::kHeld;
    core::Sha256 hasher;
    const auto cap=merged ? merged->size() : request.incomingPortable.size_bytes;
    const PairedNativeSink append=[&](std::string_view segment) {
        if (segment.size()>cap-hasher.total_bytes()||!current()||!candidate.append(segment)) return false;
        hasher.update(segment);
        return true;
    };
    if (!(merged?append(*merged):produce(append))||!candidate.sync()) return Status::kHeld;
    const core::ContentId after{hasher.total_bytes(),core::ContentDigest::from_hex(core::to_lower_hex(hasher.finish())),0};
    if (!merged&&!after.same_content(request.incomingPortable)) return Status::kHeld;
    const auto armed=PairedNativeIntent{request.path,rawBefore,after};
    // Persist before any backup/target publication. If journaling fails, the
    // sibling temporary is discarded. Exact retry may reuse existing backup.
    if (!current()||!arm(armed))return Status::kHeld;
    if (rawBefore) {
        const auto leaf=request.operationId+".bak";
        const auto path=backupParent->back().path/native_path(leaf);
        const auto saved=vault->read(leaf,kMaxFile,false);
        if (saved) {
            if (!saved->id.same_content(*rawBefore)) return Status::kInterrupted;
        } else {
            Temporary backup(backupParent->back(),backupParent->back().path/native_path(".stsync-"+request.operationId+"-"+nonce+".backup-pending"));
            if (!backup.ready()) return Status::kInterrupted;
            const auto copied=root->read(relative,rawBefore->size_bytes,false,nullptr,
                [&](std::string_view chunk){return current()&&backup.append(chunk);});
            if (!copied||!copied->id.same_content(*rawBefore)||!backup.sync()||
                !names_match(*backupParent)||!current()||!backup.publish(path,false)) return Status::kInterrupted;
        }
    }
    if (!names_match(*parent)||!current())return Status::kInterrupted;
    if (rawBefore) {
        const auto later=root->read(relative,rawBefore->size_bytes,false);
        if (!later||!later->id.same_content(*rawBefore))return Status::kInterrupted;
    } else if (presence(parent->back(),file)!=Presence::kMissing)return Status::kInterrupted;
    if (!names_match(*parent)||!current()||!candidate.publish(file,static_cast<bool>(rawBefore)))
        return Status::kInterrupted;
    const auto verified=root->read(relative,after.size_bytes,false);
    return verified&&verified->id.same_content(after)&&current()?Status::kApplied:Status::kInterrupted;
}

} // namespace stsync::material
