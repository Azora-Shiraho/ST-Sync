#pragma once

#include <filesystem>
#include <string>

namespace stsync::desktop {

// Official SillyTavern 1.19+ config.yaml fields managed across 7 structured groups.
struct TavernConfigValues {
    // 1. 扩展与插件
    bool extensions_enabled{true};                  // extensions.enabled (fallback: legacy enableExtensions)
    bool extensions_auto_update{true};              // extensions.autoUpdate
    bool extensions_models_auto_download{true};     // extensions.models.autoDownload
    bool enable_server_plugins{false};              // enableServerPlugins
    bool enable_server_plugins_auto_update{true};   // enableServerPluginsAutoUpdate
    std::string git_backend{"auto"};                // git.backend ("auto" | "system" | "builtin")

    // 2. 访问与网络（本机运行项）
    int port{8000};                                 // port
    bool listen{false};                             // listen
    bool browser_launch_enabled{true};              // browserLaunch.enabled
    bool enable_keep_alive{false};                  // enableKeepAlive
    bool enable_cors_proxy{false};                  // enableCorsProxy
    bool request_proxy_enabled{false};              // requestProxy.enabled
    std::string request_proxy_url;                  // requestProxy.url
    bool ssl_enabled{false};                        // ssl.enabled
    std::string ssl_cert_path{"./certs/cert.pem"};      // ssl.certPath
    std::string ssl_key_path{"./certs/privkey.pem"};    // ssl.keyPath

    // 3. 安全与账号
    bool whitelist_mode{true};                      // whitelistMode
    bool enable_forwarded_whitelist{true};          // enableForwardedWhitelist
    bool basic_auth_mode{false};                    // basicAuthMode
    std::string basic_auth_username{"user"};        // basicAuthUser.username
    std::string basic_auth_password{"password"};    // basicAuthUser.password
    bool enable_user_accounts{false};               // enableUserAccounts
    bool enable_discreet_login{false};              // enableDiscreetLogin
    int session_timeout{-1};                        // sessionTimeout (-1 = disabled, 0 = on close, >0 = seconds)
    bool allow_keys_exposure{false};                // allowKeysExposure

    // 4. 性能与缩略图
    bool lazy_load_characters{false};               // performance.lazyLoadCharacters
    bool use_disk_cache{true};                      // performance.useDiskCache
    std::string memory_cache_capacity{"100mb"};     // performance.memoryCacheCapacity
    bool request_compression_enabled{false};        // performance.requestCompression.enabled
    bool thumbnails_enabled{true};                  // thumbnails.enabled
    int thumbnails_quality{95};                     // thumbnails.quality (1-100)
    std::string thumbnails_format{"jpg"};           // thumbnails.format ("jpg" | "png")

    // 5. 自动备份
    bool allow_full_data_backup{true};              // backups.allowFullDataBackup
    int number_of_backups{50};                      // backups.common.numberOfBackups
    bool chat_backup_enabled{true};                 // backups.chat.enabled
    bool chat_backup_check_integrity{true};         // backups.chat.checkIntegrity
    int chat_backup_max_total{-1};                  // backups.chat.maxTotalBackups (-1 = unlimited)

    // 6. AI 接口专项（Claude / Gemini / OpenAI / Mistral / Ollama）
    bool claude_system_prompt_cache{false};         // claude.enableSystemPromptCache
    int claude_caching_at_depth{-1};                // claude.cachingAtDepth (-1 = disabled)
    bool claude_extended_ttl{false};                // claude.extendedTTL
    bool claude_adaptive_thinking{false};           // claude.enableAdaptiveThinking
    std::string gemini_api_version{"v1beta"};       // gemini.apiVersion ("v1beta" | "v1alpha")
    bool gemini_thought_signatures{true};           // gemini.thoughtSignatures
    bool gemini_system_prompt_cache{false};         // gemini.enableSystemPromptCache
    bool openai_randomize_user_id{false};           // openai.randomizeUserId
    bool mistral_enable_prefix{false};              // mistral.enablePrefix
    int ollama_keep_alive{-1};                      // ollama.keepAlive (-1 = forever, 0 = immediate)

    // 7. 日志与系统
    bool logging_access_log{true};                  // logging.enableAccessLog
    int logging_min_level{0};                       // logging.minLogLevel (0=DEBUG, 1=INFO, 2=WARN, 3=ERROR)
    bool skip_content_check{false};                 // skipContentCheck
    bool enable_downloadable_tokenizers{true};      // enableDownloadableTokenizers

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
TavernConfigLoadResult load_tavern_config(const std::filesystem::path& config_path);

// Losslessly applies changes between `baseline` and `updated` to `raw_text`,
// preserving all comments, formatting, line endings, and unmanaged keys.
std::string patch_tavern_config_yaml(const std::string& raw_text,
                                     const TavernConfigValues& baseline,
                                     const TavernConfigValues& updated);

// Validates YAML syntax (indentation, quotes, brackets, key-value / sequence grammar).
bool validate_tavern_config_yaml(const std::string& raw_text, std::string* error = nullptr);

// Creates `config.yaml.bak` (when `config_path` exists) and atomically writes
// the losslessly patched config.yaml.
bool save_tavern_config(const std::filesystem::path& config_path,
                        const TavernConfigValues& baseline,
                        const TavernConfigValues& updated,
                        std::string* error = nullptr);

// Validates YAML syntax, creates `config.yaml.bak`, and atomically writes raw YAML text.
bool save_tavern_config_raw(const std::filesystem::path& config_path,
                            const std::string& raw_text,
                            std::string* error = nullptr);

}  // namespace stsync::desktop
