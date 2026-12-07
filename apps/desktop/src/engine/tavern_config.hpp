#pragma once

#include <filesystem>
#include <string>

namespace stsync::desktop {

// Official SillyTavern config.yaml fields managed across 5 structured groups.
struct TavernConfigValues {
    // 1. 扩展与插件
    bool extensions_enabled{true};          // extensions.enabled (fallback: legacy enableExtensions)
    bool extensions_auto_update{true};      // extensions.autoUpdate
    bool enable_server_plugins{false};      // enableServerPlugins
    bool enable_server_plugins_auto_update{true};  // enableServerPluginsAutoUpdate

    // 2. 访问与网络（本机运行项）
    int port{8000};                         // port
    bool listen{false};                     // listen
    bool browser_launch_enabled{true};      // browserLaunch.enabled
    bool enable_cors_proxy{false};          // enableCorsProxy
    bool request_proxy_enabled{false};      // requestProxy.enabled
    std::string request_proxy_url;          // requestProxy.url
    bool ssl_enabled{false};                // ssl.enabled
    std::string ssl_cert_path{"./certs/cert.pem"};      // ssl.certPath
    std::string ssl_key_path{"./certs/privkey.pem"};    // ssl.keyPath

    // 3. 安全与账号
    bool whitelist_mode{true};              // whitelistMode
    bool enable_forwarded_whitelist{true};  // enableForwardedWhitelist
    bool basic_auth_mode{false};            // basicAuthMode
    std::string basic_auth_username{"user"};      // basicAuthUser.username
    std::string basic_auth_password{"password"};  // basicAuthUser.password
    bool enable_user_accounts{false};       // enableUserAccounts
    bool enable_discreet_login{false};      // enableDiscreetLogin
    bool allow_keys_exposure{false};        // allowKeysExposure

    // 4. 性能与缩略图
    bool lazy_load_characters{false};       // performance.lazyLoadCharacters
    bool use_disk_cache{true};              // performance.useDiskCache
    std::string memory_cache_capacity{"100mb"};  // performance.memoryCacheCapacity
    bool thumbnails_enabled{true};          // thumbnails.enabled
    int thumbnails_quality{95};             // thumbnails.quality (1-100)
    std::string thumbnails_format{"jpg"};   // thumbnails.format ("jpg" | "png")

    // 5. 自动备份
    int number_of_backups{50};              // backups.common.numberOfBackups
    bool chat_backup_enabled{true};         // backups.chat.enabled
    bool chat_backup_check_integrity{true}; // backups.chat.checkIntegrity
    int chat_backup_max_total{-1};          // backups.chat.maxTotalBackups (-1 = unlimited)

    bool operator==(const TavernConfigValues& other) const = default;
};

struct TavernConfigLoadResult {
    bool ok{false};
    bool file_existed{false};
    TavernConfigValues values{};
    std::string raw_text;
    std::string error;
};

// Loads config.yaml from `config_path` and extracts the managed fields.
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
