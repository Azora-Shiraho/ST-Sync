// DG1 scenario fixture generator.
//
// Creates the fixed material-space trees the DG1 acceptance run checks. Every
// scenario is one subdirectory below the root given by --root; nothing outside
// that root is ever written. Relative paths are printed as UTF-8 text, one per
// line, and the same list is stored in <root>/manifest.txt.
//
// Usage:
//   stsync_dg1_fixture [--root <directory>] [--clean] [--help]
//
//   --root   fixture root, default build/dg1-fixtures (relative to the current
//            directory)
//   --clean  remove a previous fixture root before writing. Only a directory
//            that carries the .dg1-fixture marker or is empty is removed; the
//            generator never deletes a directory it did not create.
//   --help   print this usage
//
// Scenarios: direct, launcher, renamed, deep, multi, chinese-long, casefold,
// extra, unreadable.
//
// The unreadable scenario uses a deny permission entry (icacls /deny for
// Everyone) and records whether that entry really made the directory unreadable
// on this machine; the recorded method and probe result are printed as well, so
// the acceptance report can state how the scenario was produced. The denial is
// removed again by --clean.

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
// windows.h defines min/max as macros, which would break std::max below.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "engine/toolchain.hpp"

namespace fs = std::filesystem;

using stsync::desktop::path_from_utf8;
using stsync::desktop::path_to_utf8;

namespace {

constexpr const char* kMarkerName = ".dg1-fixture";
constexpr const char* kMarkerText =
    "ST-Sync DG1 fixture root. Regenerate with: stsync_dg1_fixture --root <dir> --clean\n";

void enable_utf8_console() {
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
}

int run_hidden(const std::wstring& command) {
#if defined(_WIN32)
    return _wsystem(command.c_str());
#else
    const std::string narrow(command.begin(), command.end());
    return std::system(narrow.c_str());
#endif
}

bool contains(const std::vector<std::string>& values, const std::string& value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

// True when the directory can be listed and has at least one entry. A denied
// directory either reports an error or lists nothing.
bool can_list(const fs::path& directory) {
    std::error_code code;
    fs::directory_iterator iterator(directory, fs::directory_options::skip_permission_denied, code);
    if (code) {
        return false;
    }
    std::size_t count = 0;
    for (const fs::directory_entry& entry : iterator) {
        (void)entry;
        ++count;
    }
    return !code && count > 0;
}

struct Fixture {
    fs::path root;
    std::vector<std::string> paths;  // relative UTF-8 paths, '/'-separated
    std::vector<std::string> notes;  // Simplified Chinese manifest notes

    fs::path resolve(const std::string& relative) const {
        return root / path_from_utf8(relative);
    }

    void directory(const std::string& relative) {
        std::error_code code;
        fs::create_directories(resolve(relative), code);
        if (code) {
            throw std::runtime_error("无法创建目录：" + relative + "（" + code.message() + "）");
        }
        if (!contains(paths, relative)) {
            paths.push_back(relative);
        }
    }

    void file(const std::string& relative, const std::string& text) {
        const fs::path target = resolve(relative);
        std::error_code code;
        if (!target.parent_path().empty()) {
            fs::create_directories(target.parent_path(), code);
            if (code) {
                throw std::runtime_error("无法创建目录：" + relative + "（" + code.message() + "）");
            }
        }
        std::ofstream stream(target, std::ios::binary | std::ios::trunc);
        if (!stream) {
            throw std::runtime_error("无法写入文件：" + relative);
        }
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
        stream.flush();
        if (!stream) {
            throw std::runtime_error("写入文件失败：" + relative);
        }
        if (!contains(paths, relative)) {
            paths.push_back(relative);
        }
    }

    // Sets the modification time relative to now, so two identical files can
    // carry different timestamps without touching their contents.
    void set_time(const std::string& relative, std::chrono::seconds from_now) {
        std::error_code code;
        fs::last_write_time(resolve(relative), fs::file_time_type::clock::now() + from_now, code);
        if (code) {
            throw std::runtime_error("无法设置修改时间：" + relative + "（" + code.message() + "）");
        }
    }

    std::string absolute_utf8(const std::string& relative) const {
        return path_to_utf8(fs::absolute(resolve(relative)));
    }
};

// One tavern installation, identical in structure for every scenario so only the
// surrounding layout differs: entry file, official package manifest, served
// assets, run configuration and a user data root with two user directories.
void create_tavern(Fixture& fixture, const std::string& directory, const std::string& version) {
    fixture.directory(directory);
    fixture.file(directory + "/server.js",
                 "// SillyTavern server entry (DG1 fixture)\nconsole.log('st-sync fixture');\n");
    fixture.file(directory + "/package.json",
                 "{\n  \"name\": \"sillytavern\",\n  \"version\": \"" + version +
                     "\",\n  \"private\": true,\n  \"type\": \"module\"\n}\n");
    fixture.file(directory + "/config.yaml", "dataRoot: ./data\nport: 8000\n");
    fixture.file(directory + "/public/index.html", "<!doctype html>\n<title>fixture</title>\n");
    fixture.file(directory + "/public/scripts/example.js", "export const fixture = true;\n");
    fixture.file(directory + "/data/default-user/settings.json", "{\n  \"user\": \"default-user\"\n}\n");
    fixture.file(directory + "/data/第二个用户/聊天记录.json", "{\n  \"chat\": \"fixture\"\n}\n");
}

void create_direct(Fixture& fixture) {
    create_tavern(fixture, "direct", "1.19.0");
}

void create_launcher(Fixture& fixture) {
    // A material space that holds a launcher directory; the launcher itself
    // carries the batch entry at its root and owns the tavern below it.
    fixture.directory("launcher");
    fixture.file("launcher/启动器/Start.bat",
                 "@echo off\r\nrem SillyTavern Launcher entry (DG1 fixture)\r\n");
    create_tavern(fixture, "launcher/启动器/SillyTavern", "1.19.0");
}

void create_renamed(Fixture& fixture) {
    // The same content as `direct`, but no directory name hints at the tavern,
    // so detection can only work through the markers.
    create_tavern(fixture, "renamed/平静的角落", "1.19.0");
}

void create_deep(Fixture& fixture) {
    // Six levels below the scenario root; the scan depth is chosen by the caller.
    create_tavern(fixture, "deep/第一层/第二层/第三层/第四层/第五层/酒馆本体", "1.19.0");
}

void create_multi(Fixture& fixture) {
    // Two instances of different versions inside one material space.
    create_tavern(fixture, "multi/版本一", "1.19.0");
    create_tavern(fixture, "multi/版本二", "1.18.0");
}

void create_chinese_long(Fixture& fixture) {
    // Long Chinese components and emoji names, plus two files with identical
    // content and different modification times.
    const std::string base =
        "chinese-long/很长的中文目录名称用于验证路径编码与深层嵌套/"
        "第二层中文目录名称继续拉长路径长度/第三层中文目录名称/酒馆😀";
    create_tavern(fixture, base, "1.19.0");
    fixture.file(base + "/data/default-user/表情包🎉.txt", "表情包的占位内容。\n");
    fixture.file(base + "/data/default-user/😀表情目录/内容.txt", "表情目录的占位内容。\n");
    const std::string shared = "内容完全相同，只有修改时间不同。\n";
    fixture.file(base + "/data/default-user/相同内容-旧.txt", shared);
    fixture.file(base + "/data/default-user/相同内容-新.txt", shared);
    fixture.set_time(base + "/data/default-user/相同内容-旧.txt", std::chrono::hours(-3));
    fixture.set_time(base + "/data/default-user/相同内容-新.txt", std::chrono::hours(-1));
    fixture.notes.push_back(
        "chinese-long：两个文件内容完全相同、修改时间相差 2 小时，用于核对时间戳不参与内容身份。");
}

void create_casefold(Fixture& fixture) {
    // Two intended directory names that differ only in case. A case
    // insensitive volume can hold only one of them, so the generator records
    // what really exists; the mapping hint is checked without the file system.
    const std::string first = "casefold/Report";
    const std::string second = "casefold/report";
    fixture.directory(first);
    fixture.file(first + "/内容.txt", "大小写映射提示项的占位内容。\n");

    std::error_code code;
    const bool created = fs::create_directory(fixture.resolve(second), code);
    std::size_t entries = 0;
    std::vector<std::string> names;
    std::error_code list_code;
    if (fs::exists(fixture.resolve("casefold"), list_code)) {
        for (const fs::directory_entry& entry :
             fs::directory_iterator(fixture.resolve("casefold"), list_code)) {
            ++entries;
            names.push_back(path_to_utf8(entry.path().filename()));
        }
    }

    std::ostringstream note;
    note << "casefold：期望两个仅大小写不同的目录 Report 与 report；本机实际创建第二个目录="
         << (created ? "成功" : "未创建")
         << "，casefold 下的实际条目数=" << entries;
    if (created && !contains(names, second)) {
        note << "（取到了同名目录）";
    }
    if (entries >= 2) {
        note << "，磁盘上已存在仅大小写不同的两个目录。";
    } else {
        note << "，磁盘上只能存在一个，大小写提示项改由映射校验核对。";
    }
    fixture.notes.push_back(note.str());
}

void create_extra(Fixture& fixture) {
    // A clean tavern plus extra material, the documented default exclusion
    // directories, and one tavern that carries version management state (used
    // to record how the scan treats a managed directory).
    create_tavern(fixture, "extra/我的酒馆", "1.19.0");

    fixture.file("extra/附加资料/角色卡/爱丽丝.png", "PNG placeholder\n");
    fixture.file("extra/附加资料/角色卡/鲍勃.png", "PNG placeholder\n");
    fixture.file("extra/附加资料/世界书/共同.json", "{\n  \"entries\": []\n}\n");
    fixture.file("extra/附加资料/预设/叙事.json", "{\n  \"preset\": \"fixture\"\n}\n");
    fixture.file("extra/附加资料/.stsync/state.json", "{\n  \"device\": \"fixture\"\n}\n");
    fixture.file("extra/附加资料/_sync-report/last.json", "{\n  \"result\": \"fixture\"\n}\n");
    fixture.file("extra/附加资料/.git/config", "[core]\n\trepositoryformatversion = 0\n");
    fixture.file("extra/附加资料/node_modules/left-pad/index.js", "module.exports = 1;\n");
    fixture.file("extra/附加资料/__pycache__/x.pyc", "cache placeholder\n");
    fixture.file("extra/附加资料/.cache/tmp/data.bin", "cache placeholder\n");

    create_tavern(fixture, "extra/含版本管理的酒馆", "1.19.0");
    fixture.file("extra/含版本管理的酒馆/.git/config", "[core]\n\trepositoryformatversion = 0\n");
    fixture.notes.push_back(
        "extra：默认排除项放在附加资料目录内；含版本管理的酒馆用于记录带 .git 的实例在识别中的实际表现。");
}

// Creates the unreadable scenario and writes the method and probe result next to
// it, so the acceptance report can state how the scenario was produced.
void create_unreadable(Fixture& fixture) {
    const std::string denied = "unreadable/不可访问的目录";
    fixture.file(denied + "/秘密.txt", "需要权限才能读取的占位内容。\n");
    // A second placeholder that is readable by permissions: the acceptance runner
    // holds it open without sharing while it scans. On this machine that does not
    // stop directory enumeration, so the runner records it as an invalid
    // construction instead of drawing a conclusion from it.
    fixture.file("unreadable/被占用的目录/内容.txt", "运行时被占用才会不可读的占位内容。\n");

    const fs::path absolute = fs::absolute(fixture.resolve(denied));
    const std::wstring wide = absolute.wstring();
    const int exit_code =
        run_hidden(L"icacls \"" + wide + L"\" /deny *S-1-1-0:(RX) >nul 2>&1");
    const bool readable = can_list(absolute);

    const std::string method =
        "icacls /deny *S-1-1-0:(RX)（拒绝 Everyone 读取与执行权限）";
    std::ostringstream text;
    text << "生成方式=" << method << "\n";
    text << "acl命令=icacls \"" << path_to_utf8(absolute) << "\" /deny *S-1-1-0:(RX)\n";
    text << "acl退出码=" << exit_code << "\n";
    text << "读取探测=" << (readable ? "成功（目录仍可读）" : "失败（目录不可读）") << "\n";
    text << "恢复命令=icacls \"" << path_to_utf8(absolute) << "\" /remove:d *S-1-1-0\n";
    text << "占用占位=unreadable/被占用的目录（权限正常；运行器扫描时以无共享方式占用它，"
            "本机实测该方式不能阻止目录枚举，仅作构造记录）。\n";
    text << "说明=目录不可读时必须产生说明项而不是让扫描失败；样本清理前需要先执行恢复命令。\n";
    fixture.file("unreadable/说明.txt", text.str());

    std::ostringstream note;
    note << "unreadable：生成方式=" << method << "；退出码=" << exit_code
         << "；读取探测=" << (readable ? "成功（本机权限下未生效）" : "失败（不可读）") << "。";
    fixture.notes.push_back(note.str());
}

void reset_access(const fs::path& root) {
#if defined(_WIN32)
    run_hidden(L"icacls \"" + root.wstring() + L"\" /reset /T /C /Q >nul 2>&1");
#else
    (void)root;
#endif
}

void clean_root(const fs::path& root) {
    std::error_code code;
    if (!fs::exists(root, code)) {
        return;
    }
    if (!fs::is_directory(root, code)) {
        throw std::runtime_error("拒绝清理：路径不是目录：" + path_to_utf8(root));
    }

    const fs::path absolute = fs::absolute(root);
    if (!absolute.has_parent_path() || absolute.parent_path() == absolute) {
        throw std::runtime_error("拒绝清理盘符根目录：" + path_to_utf8(absolute));
    }
    std::error_code current_code;
    const fs::path current = fs::current_path(current_code);
    if (!current_code && fs::equivalent(absolute, current, current_code) && !current_code) {
        throw std::runtime_error("拒绝清理当前工作目录：" + path_to_utf8(absolute));
    }

    const bool empty = fs::is_empty(root, code) && !code;
    if (!empty && !fs::exists(root / kMarkerName, code)) {
        throw std::runtime_error("拒绝清理：目录不是本工具生成的样本根（缺少 " + std::string(kMarkerName) +
                                 "）：" + path_to_utf8(root));
    }

    reset_access(absolute);
    fs::remove_all(root, code);
    if (code) {
        throw std::runtime_error("无法清理样本根：" + path_to_utf8(root) + "（" + code.message() + "）");
    }
}

void write_manifest(const Fixture& fixture) {
    std::ostringstream text;
    text << "ST-Sync DG1 样本清单\n";
    text << "根目录=" << path_to_utf8(fs::absolute(fixture.root)) << "\n";
    text << "场景=direct, launcher, renamed, deep, multi, chinese-long, casefold, extra, unreadable\n";
    text << "路径清单（相对根目录，UTF-8，创建顺序）\n";
    std::set<std::string> seen;
    for (const std::string& relative : fixture.paths) {
        if (seen.insert(relative).second) {
            text << relative << "\n";
        }
    }
    text << "说明\n";
    for (const std::string& note : fixture.notes) {
        text << "- " << note << "\n";
    }
    text << "清理=stsync_dg1_fixture --root \"" << path_to_utf8(fs::absolute(fixture.root))
         << "\" --clean\n";

    std::ofstream stream(fixture.root / "manifest.txt", std::ios::binary | std::ios::trunc);
    if (!stream) {
        throw std::runtime_error("无法写入清单文件：" + path_to_utf8(fixture.root / "manifest.txt"));
    }
    const std::string body = text.str();
    stream.write(body.data(), static_cast<std::streamsize>(body.size()));
    stream.flush();
    if (!stream) {
        throw std::runtime_error("写入清单文件失败。");
    }
}

std::size_t longest_path_characters(const Fixture& fixture) {
    std::size_t longest = 0;
    for (const std::string& relative : fixture.paths) {
        const fs::path absolute = fs::absolute(fixture.resolve(relative));
#if defined(_WIN32)
        longest = std::max(longest, absolute.wstring().size());
#else
        longest = std::max(longest, absolute.string().size());
#endif
    }
    return longest;
}

void print_usage() {
    std::cout << "用法：stsync_dg1_fixture [--root <目录>] [--clean] [--help]\n"
                 "  --root   样本根目录，默认 build/dg1-fixtures（相对当前目录）\n"
                 "  --clean  覆盖前清理已有的样本根；只清理带 .dg1-fixture 标记或空目录\n"
                 "  --help   显示本说明\n"
                 "样本只写入 --root 指定的目录。相对路径以 UTF-8 文本打印。\n";
}

}  // namespace

// Arguments arrive as UTF-8 text, so every path below is built with
// path_from_utf8 and printed with path_to_utf8.
int run(const std::vector<std::string>& arguments) {
    std::string root_text = "build/dg1-fixtures";
    bool clean = false;
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        const std::string& argument = arguments[index];
        if (argument == "--help" || argument == "-h") {
            print_usage();
            return 0;
        }
        if (argument == "--clean") {
            clean = true;
            continue;
        }
        if (argument == "--root") {
            if (index + 1 >= arguments.size()) {
                std::cerr << "错误：--root 需要一个目录参数。\n";
                return 2;
            }
            root_text = arguments[++index];
            continue;
        }
        std::cerr << "错误：无法识别的参数：" << argument << "\n";
        print_usage();
        return 2;
    }

    try {
        Fixture fixture;
        fixture.root = path_from_utf8(root_text);

        std::error_code code;
        if (fs::exists(fixture.root, code) && !fs::is_directory(fixture.root, code)) {
            throw std::runtime_error("样本根已存在且不是目录：" + path_to_utf8(fixture.root));
        }
        if (fs::exists(fixture.root, code) && !clean && !fs::is_empty(fixture.root, code)) {
            throw std::runtime_error("样本根已存在；加 --clean 覆盖：" + path_to_utf8(fixture.root));
        }
        clean_root(fixture.root);

        fs::create_directories(fixture.root, code);
        if (code) {
            throw std::runtime_error("无法创建样本根：" + path_to_utf8(fixture.root) + "（" +
                                     code.message() + "）");
        }
        fixture.file(std::string(kMarkerName), kMarkerText);

        create_direct(fixture);
        create_launcher(fixture);
        create_renamed(fixture);
        create_deep(fixture);
        create_multi(fixture);
        create_chinese_long(fixture);
        create_casefold(fixture);
        create_extra(fixture);
        create_unreadable(fixture);

        write_manifest(fixture);

        const std::size_t longest = longest_path_characters(fixture);
        std::cout << "== ST-Sync DG1 样本生成器 ==\n";
        std::cout << "根目录：" << path_to_utf8(fs::absolute(fixture.root)) << "\n";
        std::cout << "场景：direct, launcher, renamed, deep, multi, chinese-long, casefold, extra, unreadable\n";
        std::cout << "条目数：" << fixture.paths.size() << "\n";
        std::cout << "最长路径字符数：" << longest << "\n";
        std::cout << "路径清单：\n";
        std::set<std::string> seen;
        for (const std::string& relative : fixture.paths) {
            if (seen.insert(relative).second) {
                std::cout << relative << "\n";
            }
        }
        std::cout << "说明：\n";
        for (const std::string& note : fixture.notes) {
            std::cout << "- " << note << "\n";
        }
        std::cout << "清单文件：" << path_to_utf8(fs::absolute(fixture.root / "manifest.txt")) << "\n";
        std::cout << "生成完成。\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "错误：" << error.what() << "\n";
        return 1;
    }
}

#if defined(_WIN32)

// The narrow argv of a Windows process is encoded in the active ANSI code page,
// which is not UTF-8 on this machine, so a root such as
// "D:\...\远程访问\...\dg1-fixtures" would arrive corrupted. The wide entry
// point keeps the command line intact; the arguments are converted to UTF-8 once
// and every filesystem path is then built with path_from_utf8.
int wmain(int argc, wchar_t** argv) {
    enable_utf8_console();
    std::vector<std::string> arguments;
    arguments.reserve(static_cast<std::size_t>(argc > 0 ? argc - 1 : 0));
    for (int index = 1; index < argc; ++index) {
        arguments.push_back(path_to_utf8(fs::path(argv[index])));
    }
    return run(arguments);
}

#else

int main(int argc, char** argv) {
    enable_utf8_console();
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    return run(arguments);
}

#endif
