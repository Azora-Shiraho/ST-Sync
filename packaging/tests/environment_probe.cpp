// Exercise the production tool locator with controlled PATH and known locations.
#include "engine/toolchain.hpp"
#include <iostream>

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const bool present = std::string(argv[1]) == "present";
    const auto allowed = stsync::desktop::path_from_utf8(argv[2]).lexically_normal().generic_u8string() + u8"/";
    for (const auto kind : {stsync::desktop::ToolKind::kGit,
                            stsync::desktop::ToolKind::kNode,
                            stsync::desktop::ToolKind::kNpm}) {
        stsync::desktop::ToolQuery query;
        query.kind = kind;
        if (!present) {
            // Do not let the host's installed Git satisfy a missing-tool fixture.
            const auto empty = stsync::desktop::path_from_utf8(argv[2]) / "not-installed";
            query.path_directories = {stsync::desktop::path_to_utf8(empty)};
            query.known_locations = {empty};
        }
        auto tool = stsync::desktop::locate_tool(query);
        if (tool.ok() != present) {
            std::cerr << "Unexpected presence: " << stsync::desktop::to_string(kind)
                      << '\t' << stsync::desktop::path_to_utf8(tool.executable) << '\n';
            return 3;
        }
        if (!present) {
            std::cout << stsync::desktop::to_string(kind) << "\tabsent\n";
            continue;
        }
        const auto path = stsync::desktop::path_to_utf8(tool.executable);
        if (tool.executable.lexically_normal().generic_u8string().rfind(allowed, 0) != 0) return 4;
        tool = stsync::desktop::probe_version(tool);
        if (!tool.version_error.empty() || tool.version.empty()) return 5;
        std::cout << stsync::desktop::to_string(kind) << '\t' << tool.version << '\t' << path << '\n';
    }
    return 0;
}
