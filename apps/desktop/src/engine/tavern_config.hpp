#pragma once

#include <filesystem>
#include <string>

namespace stsync::desktop {

// Managed subset of SillyTavern's config.yaml (11 high-frequency fields across 3 groups).
struct TavernConfigValues {
    // 插件与扩展
    bool enable_extensions{true};
    bool enable_server_plugins{false};
    bool enable_server_plugins_auto_update{true};

    // 访问与安全（本机运行项）
    int port{8000};
    bool listen{false};
    bool whitelist_mode{true};
    bool basic_auth_mode{false};
    bool enable_user_accounts{false};

    // 性能与备份
    bool lazy_load_characters{false};
    bool thumbnails_enabled{true};
    int number_of_backups{50};

    bool operator==(const TavernConfigValues& other) const = default;
};

struct TavernConfigLoadResult {
    bool ok{false};
    bool file_existed{false};
    TavernConfigValues values{};
    std::string raw_text;
    std::string error;
};

// Loads config.yaml from `config_path` and extracts the 11 managed fields.
// If the file does not exist yet, returns ok=true with file_existed=false and defaults.
TavernConfigLoadResult load_tavern_config(const std::filesystem::path& config_path);

// Losslessly applies changes between `baseline` and `updated` to `raw_text`,
// preserving all comments, formatting, line endings, and unmanaged keys.
std::string patch_tavern_config_yaml(const std::string& raw_text,
                                     const TavernConfigValues& baseline,
                                     const TavernConfigValues& updated);

// Creates `config.yaml.bak` (when `config_path` exists) and atomically writes
// the losslessly patched config.yaml.
bool save_tavern_config(const std::filesystem::path& config_path,
                        const TavernConfigValues& baseline,
                        const TavernConfigValues& updated,
                        std::string* error = nullptr);

// Creates `config.yaml.bak` (when `config_path` exists) and atomically writes
// raw YAML text after lightweight syntax sanity checks.
bool save_tavern_config_raw(const std::filesystem::path& config_path,
                            const std::string& raw_text,
                            std::string* error = nullptr);

}  // namespace stsync::desktop
