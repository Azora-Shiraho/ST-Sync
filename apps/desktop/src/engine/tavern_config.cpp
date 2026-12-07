#include "engine/tavern_config.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <sstream>
#include <string_view>
#include <vector>

namespace stsync::desktop {
namespace {

struct LineRecord {
    std::string text;      // line content without \r or \n
    std::string newline;   // "\r\n", "\n", or ""
};

std::vector<LineRecord> split_lines(const std::string& input) {
    std::vector<LineRecord> out;
    std::size_t pos = 0;
    while (pos < input.size()) {
        std::size_t nl = input.find('\n', pos);
        if (nl == std::string::npos) {
            out.push_back({input.substr(pos), ""});
            break;
        }
        if (nl > pos && input[nl - 1] == '\r') {
            out.push_back({input.substr(pos, nl - 1 - pos), "\r\n"});
        } else {
            out.push_back({input.substr(pos, nl - pos), "\n"});
        }
        pos = nl + 1;
    }
    return out;
}

std::string join_lines(const std::vector<LineRecord>& lines) {
    std::string out;
    for (const auto& line : lines) {
        out += line.text;
        out += line.newline;
    }
    return out;
}

std::string detect_newline(const std::vector<LineRecord>& lines) {
    for (const auto& line : lines) {
        if (!line.newline.empty()) return line.newline;
    }
    return "\n";
}

std::size_t leading_spaces(std::string_view line) {
    std::size_t i = 0;
    while (i < line.size() && line[i] == ' ') ++i;
    return i;
}

std::string_view trim_sv(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

struct ParsedKeyLine {
    bool valid{false};
    std::size_t indent{0};
    std::string key;
    std::string value;            // trimmed value without inline comment
    std::string trailing_comment; // leading whitespace + "#..."
};

ParsedKeyLine parse_key_line(std::string_view line) {
    ParsedKeyLine res;
    const std::size_t indent = leading_spaces(line);
    if (indent >= line.size() || line[indent] == '#' || line[indent] == '-') {
        return res;
    }
    // Find the key's separating colon outside quotes.
    bool in_s = false;
    bool in_d = false;
    std::size_t colon = std::string_view::npos;
    for (std::size_t i = indent; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch == '\'' && !in_d) {
            in_s = !in_s;
        } else if (ch == '"' && !in_s && (i == indent || line[i - 1] != '\\')) {
            in_d = !in_d;
        } else if (ch == ':' && !in_s && !in_d) {
            if (i + 1 == line.size() || line[i + 1] == ' ' || line[i + 1] == '\t') {
                colon = i;
                break;
            }
        }
    }
    if (colon == std::string_view::npos || colon == indent) {
        return res;
    }
    res.valid = true;
    res.indent = indent;
    res.key = std::string(trim_sv(line.substr(indent, colon - indent)));

    std::string_view rest = (colon + 1 < line.size()) ? line.substr(colon + 1) : std::string_view{};
    bool in_single = false;
    bool in_double = false;
    std::size_t comment_pos = std::string_view::npos;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const char ch = rest[i];
        if (ch == '\'' && !in_double) {
            in_single = !in_single;
        } else if (ch == '"' && !in_single && (i == 0 || rest[i - 1] != '\\')) {
            in_double = !in_double;
        } else if (ch == '#' && !in_single && !in_double && (i == 0 || rest[i - 1] == ' ' || rest[i - 1] == '\t')) {
            std::size_t ws = i;
            while (ws > 0 && (rest[ws - 1] == ' ' || rest[ws - 1] == '\t')) --ws;
            comment_pos = ws;
            break;
        }
    }
    if (comment_pos != std::string_view::npos) {
        res.trailing_comment = std::string(rest.substr(comment_pos));
        rest = rest.substr(0, comment_pos);
    }
    res.value = std::string(trim_sv(rest));
    return res;
}

std::string unquote_scalar(std::string_view raw) {
    std::string v(trim_sv(raw));
    if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\''))) {
        v = v.substr(1, v.size() - 2);
    }
    return v;
}

std::string format_yaml_string(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 2);
    out.push_back('"');
    for (char ch : value) {
        if (ch == '\\' || ch == '"') {
            out.push_back('\\');
        }
        out.push_back(ch);
    }
    out.push_back('"');
    return out;
}

bool parse_bool_value(std::string_view raw, bool& out) {
    std::string v = unquote_scalar(raw);
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? (c - 'A' + 'a') : c);
    });
    if (v == "true" || v == "yes" || v == "on") {
        out = true;
        return true;
    }
    if (v == "false" || v == "no" || v == "off") {
        out = false;
        return true;
    }
    return false;
}

bool parse_int_value(std::string_view raw, int& out) {
    std::string v = unquote_scalar(raw);
    if (v.empty()) return false;
    int parsed = 0;
    const auto r = std::from_chars(v.data(), v.data() + v.size(), parsed);
    if (r.ec == std::errc{} && r.ptr == v.data() + v.size()) {
        out = parsed;
        return true;
    }
    return false;
}

struct LookupResult {
    int line_index{-1};
    int matched_depth{0};
    int section_end_index{-1};
    std::size_t section_indent{0};
};

LookupResult find_yaml_path(const std::vector<LineRecord>& lines,
                            const std::vector<std::string_view>& path) {
    LookupResult result;
    std::vector<std::pair<std::size_t, std::string>> stack;

    for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
        const ParsedKeyLine parsed = parse_key_line(lines[static_cast<std::size_t>(i)].text);
        if (!parsed.valid) {
            continue;
        }
        while (!stack.empty() && parsed.indent <= stack.back().first) {
            stack.pop_back();
        }
        stack.push_back({parsed.indent, parsed.key});

        int depth = 0;
        while (depth < static_cast<int>(path.size()) && depth < static_cast<int>(stack.size()) &&
               stack[static_cast<std::size_t>(depth)].second == path[static_cast<std::size_t>(depth)]) {
            ++depth;
        }
        if (depth == static_cast<int>(path.size()) && stack.size() == path.size()) {
            result.line_index = i;
            result.matched_depth = depth;
            return result;
        }
        if (depth > 0 && depth >= result.matched_depth &&
            static_cast<int>(stack.size()) >= depth) {
            if (depth > result.matched_depth) {
                result.matched_depth = depth;
                result.section_indent = stack[static_cast<std::size_t>(depth - 1)].first;
            }
            result.section_end_index = i;
        }
    }
    return result;
}

void set_yaml_value(std::vector<LineRecord>& lines,
                    const std::vector<std::string_view>& path,
                    const std::string& formatted_value,
                    const std::string& nl) {
    const LookupResult found = find_yaml_path(lines, path);
    if (found.line_index >= 0) {
        auto& rec = lines[static_cast<std::size_t>(found.line_index)];
        const ParsedKeyLine parsed = parse_key_line(rec.text);
        std::string updated(parsed.indent, ' ');
        updated += parsed.key;
        updated += ": ";
        updated += formatted_value;
        if (!parsed.trailing_comment.empty()) {
            updated += parsed.trailing_comment;
        }
        rec.text = std::move(updated);
        return;
    }

    std::vector<LineRecord> to_insert;
    std::size_t base_indent = (found.matched_depth > 0) ? (found.section_indent + 2) : 0;
    for (int d = found.matched_depth; d < static_cast<int>(path.size()); ++d) {
        std::string line(base_indent, ' ');
        line += std::string(path[static_cast<std::size_t>(d)]);
        if (d + 1 == static_cast<int>(path.size())) {
            line += ": ";
            line += formatted_value;
        } else {
            line += ":";
        }
        to_insert.push_back({std::move(line), nl});
        base_indent += 2;
    }

    if (found.matched_depth > 0 && found.section_end_index >= 0) {
        const auto pos = static_cast<std::size_t>(found.section_end_index);
        if (lines[pos].newline.empty()) {
            lines[pos].newline = nl;
        }
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(pos + 1),
                     to_insert.begin(), to_insert.end());
    } else {
        if (!lines.empty() && lines.back().newline.empty()) {
            lines.back().newline = nl;
        }
        lines.insert(lines.end(), to_insert.begin(), to_insert.end());
    }
}

bool write_file_atomic_with_backup(const std::filesystem::path& config_path,
                                   const std::string& content,
                                   std::string* error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (config_path.empty()) {
        if (error) *error = "config.yaml 路径为空。";
        return false;
    }
    if (config_path.has_parent_path()) {
        fs::create_directories(config_path.parent_path(), ec);
        if (ec) {
            if (error) *error = "无法创建配置目录：" + ec.message();
            return false;
        }
    }
    if (fs::exists(config_path, ec) && !ec) {
        fs::path backup_path = config_path;
        backup_path += ".bak";
        fs::copy_file(config_path, backup_path, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            if (error) *error = "无法写入备份文件 config.yaml.bak：" + ec.message();
            return false;
        }
    }

    fs::path tmp_path = config_path;
    tmp_path += ".tmp";
    {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error) *error = "无法创建临时配置文件。";
            return false;
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) {
            if (error) *error = "写入临时配置文件失败。";
            return false;
        }
    }

    ec.clear();
    fs::rename(tmp_path, config_path, ec);
    if (ec) {
        std::error_code copy_ec;
        fs::copy_file(tmp_path, config_path, fs::copy_options::overwrite_existing, copy_ec);
        std::error_code rm_ec;
        fs::remove(tmp_path, rm_ec);
        if (copy_ec) {
            if (error) *error = "保存 config.yaml 失败：" + copy_ec.message();
            return false;
        }
    }
    return true;
}

bool is_block_scalar_indicator(std::string_view value) {
    if (value.empty()) return false;
    const char first = value.front();
    return first == '|' || first == '>';
}

}  // namespace

bool validate_tavern_config_yaml(const std::string& raw_text, std::string* error) {
    if (raw_text.find('\0') != std::string::npos) {
        if (error) *error = "原始 YAML 包含非法空字符，未保存。";
        return false;
    }
    if (trim_sv(raw_text).empty()) {
        if (error) *error = "YAML 内容不能为空。";
        return false;
    }

    const auto lines = split_lines(raw_text);
    bool in_block_scalar = false;
    std::size_t block_scalar_indent = 0;
    std::vector<char> flow_stack;  // tracks '[' and '{' across lines
    std::vector<std::size_t> indent_stack;
    bool has_any_entry = false;

    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::size_t line_no = i + 1;
        const std::string& raw = lines[i].text;
        const std::string_view trimmed = trim_sv(raw);

        // Blank lines or full-line comments
        if (trimmed.empty() || trimmed.front() == '#') {
            continue;
        }

        // Check leading tabs
        std::size_t indent = 0;
        for (char ch : raw) {
            if (ch == ' ') {
                ++indent;
            } else if (ch == '\t') {
                if (error) {
                    *error = "第 " + std::to_string(line_no) + " 行使用了 Tab 缩进，YAML 仅支持空格缩进。";
                }
                return false;
            } else {
                break;
            }
        }

        // Inside a YAML block scalar (| or >), lines indented deeper than parent are literal text.
        if (in_block_scalar) {
            if (indent > block_scalar_indent) {
                continue;
            }
            in_block_scalar = false;
        }

        if (trimmed == "---" || trimmed == "...") {
            continue;
        }

        // Scan quotes and flow brackets outside comments on this line.
        bool in_single = false;
        bool in_double = false;
        for (std::size_t c = indent; c < raw.size(); ++c) {
            const char ch = raw[c];
            if (in_single) {
                if (ch == '\'') {
                    if (c + 1 < raw.size() && raw[c + 1] == '\'') {
                        ++c;  // escaped single quote ''
                    } else {
                        in_single = false;
                    }
                }
                continue;
            }
            if (in_double) {
                if (ch == '\\' && c + 1 < raw.size()) {
                    ++c;
                } else if (ch == '"') {
                    in_double = false;
                }
                continue;
            }
            if (ch == '#' && (c == indent || raw[c - 1] == ' ' || raw[c - 1] == '\t')) {
                break;  // rest of line is comment
            }
            if (ch == '\'') {
                in_single = true;
            } else if (ch == '"') {
                in_double = true;
            } else if (ch == '[' || ch == '{') {
                flow_stack.push_back(ch);
            } else if (ch == ']' || ch == '}') {
                const char expected = (ch == ']') ? '[' : '{';
                if (flow_stack.empty() || flow_stack.back() != expected) {
                    if (error) {
                        *error = "第 " + std::to_string(line_no) + " 行存在多余或不匹配的闭合括号 '" +
                                 std::string(1, ch) + "'。";
                    }
                    return false;
                }
                flow_stack.pop_back();
            }
        }
        if (in_single) {
            if (error) *error = "第 " + std::to_string(line_no) + " 行存在未闭合的单引号。";
            return false;
        }
        if (in_double) {
            if (error) *error = "第 " + std::to_string(line_no) + " 行存在未闭合的双引号。";
            return false;
        }

        // If we are inside an open multiline flow collection ([...] or {...}), skip block key/list grammar.
        if (!flow_stack.empty()) {
            has_any_entry = true;
            continue;
        }

        // Block sequence item: "-" or "- ..."
        if (trimmed.front() == '-') {
            if (trimmed.size() > 1 && trimmed[1] != ' ' && trimmed[1] != '\t') {
                if (error) {
                    *error = "第 " + std::to_string(line_no) + " 行列表项 '-' 后必须有空格。";
                }
                return false;
            }
            has_any_entry = true;
            continue;
        }

        // Otherwise, must be a valid mapping line ("key:" or "key: value").
        const ParsedKeyLine parsed = parse_key_line(raw);
        if (!parsed.valid || parsed.key.empty()) {
            if (error) {
                *error = "第 " + std::to_string(line_no) + " 行语法无效：缺少冒号分隔符或键名为空。";
            }
            return false;
        }

        // Verify dedent lands on a previously seen indentation level (or 0).
        while (!indent_stack.empty() && indent < indent_stack.back()) {
            indent_stack.pop_back();
        }
        if (!indent_stack.empty() && indent != indent_stack.back() && indent < indent_stack.back()) {
            if (error) {
                *error = "第 " + std::to_string(line_no) + " 行缩进层级与上下文不对齐。";
            }
            return false;
        }
        if (indent_stack.empty() || indent > indent_stack.back()) {
            indent_stack.push_back(indent);
        }

        if (is_block_scalar_indicator(parsed.value)) {
            in_block_scalar = true;
            block_scalar_indent = indent;
        }
        has_any_entry = true;
    }

    if (!flow_stack.empty()) {
        if (error) {
            *error = std::string("存在未闭合的括号 '") + flow_stack.back() + "'。";
        }
        return false;
    }
    if (!has_any_entry) {
        if (error) *error = "YAML 中未检测到有效的配置项。";
        return false;
    }
    return true;
}

TavernConfigLoadResult load_tavern_config(const std::filesystem::path& config_path) {
    TavernConfigLoadResult result;
    if (config_path.empty()) {
        result.error = "未定位到酒馆实例目录。";
        return result;
    }
    std::error_code ec;
    if (!std::filesystem::exists(config_path, ec) || ec) {
        result.ok = true;
        result.file_existed = false;
        return result;
    }

    std::ifstream in(config_path, std::ios::binary);
    if (!in) {
        result.error = "无法读取 config.yaml，请检查文件权限。";
        return result;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    result.raw_text = ss.str();
    result.file_existed = true;
    result.ok = true;

    const auto lines = split_lines(result.raw_text);
    auto read_bool = [&](const std::vector<std::string_view>& path, bool& target) -> bool {
        const auto found = find_yaml_path(lines, path);
        if (found.line_index >= 0) {
            const auto parsed = parse_key_line(lines[static_cast<std::size_t>(found.line_index)].text);
            return parse_bool_value(parsed.value, target);
        }
        return false;
    };
    auto read_int = [&](const std::vector<std::string_view>& path, int& target, int min_v, int max_v) -> bool {
        const auto found = find_yaml_path(lines, path);
        if (found.line_index >= 0) {
            const auto parsed = parse_key_line(lines[static_cast<std::size_t>(found.line_index)].text);
            int val = target;
            if (parse_int_value(parsed.value, val)) {
                target = std::clamp(val, min_v, max_v);
                return true;
            }
        }
        return false;
    };
    auto read_string = [&](const std::vector<std::string_view>& path, std::string& target) -> bool {
        const auto found = find_yaml_path(lines, path);
        if (found.line_index >= 0) {
            const auto parsed = parse_key_line(lines[static_cast<std::size_t>(found.line_index)].text);
            target = unquote_scalar(parsed.value);
            return true;
        }
        return false;
    };

    // 1. 扩展与插件
    if (!read_bool({"extensions", "enabled"}, result.values.extensions_enabled)) {
        read_bool({"enableExtensions"}, result.values.extensions_enabled);
    }
    read_bool({"extensions", "autoUpdate"}, result.values.extensions_auto_update);
    read_bool({"extensions", "models", "autoDownload"}, result.values.extensions_models_auto_download);
    read_bool({"enableServerPlugins"}, result.values.enable_server_plugins);
    read_bool({"enableServerPluginsAutoUpdate"}, result.values.enable_server_plugins_auto_update);
    if (read_string({"git", "backend"}, result.values.git_backend)) {
        if (result.values.git_backend != "system" && result.values.git_backend != "builtin") {
            result.values.git_backend = "auto";
        }
    }

    // 2. 访问与网络
    read_int({"port"}, result.values.port, 1, 65535);
    read_bool({"listen"}, result.values.listen);
    if (!read_bool({"browserLaunch", "enabled"}, result.values.browser_launch_enabled)) {
        read_bool({"autorun"}, result.values.browser_launch_enabled);
    }
    read_bool({"enableKeepAlive"}, result.values.enable_keep_alive);
    read_bool({"enableCorsProxy"}, result.values.enable_cors_proxy);
    read_bool({"requestProxy", "enabled"}, result.values.request_proxy_enabled);
    read_string({"requestProxy", "url"}, result.values.request_proxy_url);
    read_bool({"ssl", "enabled"}, result.values.ssl_enabled);
    read_string({"ssl", "certPath"}, result.values.ssl_cert_path);
    read_string({"ssl", "keyPath"}, result.values.ssl_key_path);

    // 3. 安全与账号
    read_bool({"whitelistMode"}, result.values.whitelist_mode);
    read_bool({"enableForwardedWhitelist"}, result.values.enable_forwarded_whitelist);
    read_bool({"basicAuthMode"}, result.values.basic_auth_mode);
    read_string({"basicAuthUser", "username"}, result.values.basic_auth_username);
    read_string({"basicAuthUser", "password"}, result.values.basic_auth_password);
    read_bool({"enableUserAccounts"}, result.values.enable_user_accounts);
    read_bool({"enableDiscreetLogin"}, result.values.enable_discreet_login);
    read_int({"sessionTimeout"}, result.values.session_timeout, -1, 31536000);
    read_bool({"allowKeysExposure"}, result.values.allow_keys_exposure);

    // 4. 性能与缩略图
    read_bool({"performance", "lazyLoadCharacters"}, result.values.lazy_load_characters);
    read_bool({"performance", "useDiskCache"}, result.values.use_disk_cache);
    read_string({"performance", "memoryCacheCapacity"}, result.values.memory_cache_capacity);
    read_bool({"performance", "requestCompression", "enabled"}, result.values.request_compression_enabled);
    read_bool({"thumbnails", "enabled"}, result.values.thumbnails_enabled);
    read_int({"thumbnails", "quality"}, result.values.thumbnails_quality, 1, 100);
    if (read_string({"thumbnails", "format"}, result.values.thumbnails_format)) {
        if (result.values.thumbnails_format != "png") {
            result.values.thumbnails_format = "jpg";
        }
    }

    // 5. 自动备份
    read_bool({"backups", "allowFullDataBackup"}, result.values.allow_full_data_backup);
    read_int({"backups", "common", "numberOfBackups"}, result.values.number_of_backups, 0, 1000);
    read_bool({"backups", "chat", "enabled"}, result.values.chat_backup_enabled);
    read_bool({"backups", "chat", "checkIntegrity"}, result.values.chat_backup_check_integrity);
    read_int({"backups", "chat", "maxTotalBackups"}, result.values.chat_backup_max_total, -1, 10000);

    // 6. AI 接口专项
    read_bool({"claude", "enableSystemPromptCache"}, result.values.claude_system_prompt_cache);
    read_int({"claude", "cachingAtDepth"}, result.values.claude_caching_at_depth, -1, 100);
    read_bool({"claude", "extendedTTL"}, result.values.claude_extended_ttl);
    read_bool({"claude", "enableAdaptiveThinking"}, result.values.claude_adaptive_thinking);
    if (read_string({"gemini", "apiVersion"}, result.values.gemini_api_version)) {
        if (result.values.gemini_api_version != "v1alpha") {
            result.values.gemini_api_version = "v1beta";
        }
    }
    read_bool({"gemini", "thoughtSignatures"}, result.values.gemini_thought_signatures);
    read_bool({"gemini", "enableSystemPromptCache"}, result.values.gemini_system_prompt_cache);
    read_bool({"openai", "randomizeUserId"}, result.values.openai_randomize_user_id);
    read_bool({"mistral", "enablePrefix"}, result.values.mistral_enable_prefix);
    read_int({"ollama", "keepAlive"}, result.values.ollama_keep_alive, -1, 86400);

    // 7. 日志与系统
    read_bool({"logging", "enableAccessLog"}, result.values.logging_access_log);
    read_int({"logging", "minLogLevel"}, result.values.logging_min_level, 0, 3);
    read_bool({"skipContentCheck"}, result.values.skip_content_check);
    read_bool({"enableDownloadableTokenizers"}, result.values.enable_downloadable_tokenizers);

    return result;
}

std::string patch_tavern_config_yaml(const std::string& raw_text,
                                     const TavernConfigValues& baseline,
                                     const TavernConfigValues& updated) {
    auto lines = split_lines(raw_text);
    const std::string nl = detect_newline(lines);
    const auto bool_str = [](bool v) -> std::string { return v ? "true" : "false"; };

    // 1. 扩展与插件
    if (baseline.extensions_enabled != updated.extensions_enabled) {
        if (find_yaml_path(lines, {"extensions", "enabled"}).line_index >= 0) {
            set_yaml_value(lines, {"extensions", "enabled"}, bool_str(updated.extensions_enabled), nl);
        } else if (find_yaml_path(lines, {"enableExtensions"}).line_index >= 0) {
            set_yaml_value(lines, {"enableExtensions"}, bool_str(updated.extensions_enabled), nl);
        } else {
            set_yaml_value(lines, {"extensions", "enabled"}, bool_str(updated.extensions_enabled), nl);
        }
    }
    if (baseline.extensions_auto_update != updated.extensions_auto_update) {
        set_yaml_value(lines, {"extensions", "autoUpdate"}, bool_str(updated.extensions_auto_update), nl);
    }
    if (baseline.extensions_models_auto_download != updated.extensions_models_auto_download) {
        set_yaml_value(lines, {"extensions", "models", "autoDownload"},
                       bool_str(updated.extensions_models_auto_download), nl);
    }
    if (baseline.enable_server_plugins != updated.enable_server_plugins) {
        set_yaml_value(lines, {"enableServerPlugins"}, bool_str(updated.enable_server_plugins), nl);
    }
    if (baseline.enable_server_plugins_auto_update != updated.enable_server_plugins_auto_update) {
        set_yaml_value(lines, {"enableServerPluginsAutoUpdate"},
                       bool_str(updated.enable_server_plugins_auto_update), nl);
    }
    if (baseline.git_backend != updated.git_backend) {
        const std::string val = (updated.git_backend == "system" || updated.git_backend == "builtin")
                                    ? updated.git_backend : "auto";
        set_yaml_value(lines, {"git", "backend"}, val, nl);
    }

    // 2. 访问与网络
    if (baseline.port != updated.port) {
        set_yaml_value(lines, {"port"}, std::to_string(std::clamp(updated.port, 1, 65535)), nl);
    }
    if (baseline.listen != updated.listen) {
        set_yaml_value(lines, {"listen"}, bool_str(updated.listen), nl);
    }
    if (baseline.browser_launch_enabled != updated.browser_launch_enabled) {
        if (find_yaml_path(lines, {"browserLaunch", "enabled"}).line_index >= 0 ||
            find_yaml_path(lines, {"autorun"}).line_index < 0) {
            set_yaml_value(lines, {"browserLaunch", "enabled"}, bool_str(updated.browser_launch_enabled), nl);
        } else {
            set_yaml_value(lines, {"autorun"}, bool_str(updated.browser_launch_enabled), nl);
        }
    }
    if (baseline.enable_keep_alive != updated.enable_keep_alive) {
        set_yaml_value(lines, {"enableKeepAlive"}, bool_str(updated.enable_keep_alive), nl);
    }
    if (baseline.enable_cors_proxy != updated.enable_cors_proxy) {
        set_yaml_value(lines, {"enableCorsProxy"}, bool_str(updated.enable_cors_proxy), nl);
    }
    if (baseline.request_proxy_enabled != updated.request_proxy_enabled) {
        set_yaml_value(lines, {"requestProxy", "enabled"}, bool_str(updated.request_proxy_enabled), nl);
    }
    if (baseline.request_proxy_url != updated.request_proxy_url) {
        set_yaml_value(lines, {"requestProxy", "url"}, format_yaml_string(updated.request_proxy_url), nl);
    }
    if (baseline.ssl_enabled != updated.ssl_enabled) {
        set_yaml_value(lines, {"ssl", "enabled"}, bool_str(updated.ssl_enabled), nl);
    }
    if (baseline.ssl_cert_path != updated.ssl_cert_path) {
        set_yaml_value(lines, {"ssl", "certPath"}, format_yaml_string(updated.ssl_cert_path), nl);
    }
    if (baseline.ssl_key_path != updated.ssl_key_path) {
        set_yaml_value(lines, {"ssl", "keyPath"}, format_yaml_string(updated.ssl_key_path), nl);
    }

    // 3. 安全与账号
    if (baseline.whitelist_mode != updated.whitelist_mode) {
        set_yaml_value(lines, {"whitelistMode"}, bool_str(updated.whitelist_mode), nl);
    }
    if (baseline.enable_forwarded_whitelist != updated.enable_forwarded_whitelist) {
        set_yaml_value(lines, {"enableForwardedWhitelist"}, bool_str(updated.enable_forwarded_whitelist), nl);
    }
    if (baseline.basic_auth_mode != updated.basic_auth_mode) {
        set_yaml_value(lines, {"basicAuthMode"}, bool_str(updated.basic_auth_mode), nl);
    }
    if (baseline.basic_auth_username != updated.basic_auth_username) {
        set_yaml_value(lines, {"basicAuthUser", "username"}, format_yaml_string(updated.basic_auth_username), nl);
    }
    if (baseline.basic_auth_password != updated.basic_auth_password) {
        set_yaml_value(lines, {"basicAuthUser", "password"}, format_yaml_string(updated.basic_auth_password), nl);
    }
    if (baseline.enable_user_accounts != updated.enable_user_accounts) {
        set_yaml_value(lines, {"enableUserAccounts"}, bool_str(updated.enable_user_accounts), nl);
    }
    if (baseline.enable_discreet_login != updated.enable_discreet_login) {
        set_yaml_value(lines, {"enableDiscreetLogin"}, bool_str(updated.enable_discreet_login), nl);
    }
    if (baseline.session_timeout != updated.session_timeout) {
        set_yaml_value(lines, {"sessionTimeout"},
                       std::to_string(std::clamp(updated.session_timeout, -1, 31536000)), nl);
    }
    if (baseline.allow_keys_exposure != updated.allow_keys_exposure) {
        set_yaml_value(lines, {"allowKeysExposure"}, bool_str(updated.allow_keys_exposure), nl);
    }

    // 4. 性能与缩略图
    if (baseline.lazy_load_characters != updated.lazy_load_characters) {
        set_yaml_value(lines, {"performance", "lazyLoadCharacters"},
                       bool_str(updated.lazy_load_characters), nl);
    }
    if (baseline.use_disk_cache != updated.use_disk_cache) {
        set_yaml_value(lines, {"performance", "useDiskCache"},
                       bool_str(updated.use_disk_cache), nl);
    }
    if (baseline.memory_cache_capacity != updated.memory_cache_capacity) {
        set_yaml_value(lines, {"performance", "memoryCacheCapacity"},
                       format_yaml_string(updated.memory_cache_capacity), nl);
    }
    if (baseline.request_compression_enabled != updated.request_compression_enabled) {
        set_yaml_value(lines, {"performance", "requestCompression", "enabled"},
                       bool_str(updated.request_compression_enabled), nl);
    }
    if (baseline.thumbnails_enabled != updated.thumbnails_enabled) {
        set_yaml_value(lines, {"thumbnails", "enabled"}, bool_str(updated.thumbnails_enabled), nl);
    }
    if (baseline.thumbnails_quality != updated.thumbnails_quality) {
        set_yaml_value(lines, {"thumbnails", "quality"},
                       std::to_string(std::clamp(updated.thumbnails_quality, 1, 100)), nl);
    }
    if (baseline.thumbnails_format != updated.thumbnails_format) {
        set_yaml_value(lines, {"thumbnails", "format"},
                       format_yaml_string(updated.thumbnails_format == "png" ? "png" : "jpg"), nl);
    }

    // 5. 自动备份
    if (baseline.allow_full_data_backup != updated.allow_full_data_backup) {
        set_yaml_value(lines, {"backups", "allowFullDataBackup"},
                       bool_str(updated.allow_full_data_backup), nl);
    }
    if (baseline.number_of_backups != updated.number_of_backups) {
        set_yaml_value(lines, {"backups", "common", "numberOfBackups"},
                       std::to_string(std::clamp(updated.number_of_backups, 0, 1000)), nl);
    }
    if (baseline.chat_backup_enabled != updated.chat_backup_enabled) {
        set_yaml_value(lines, {"backups", "chat", "enabled"},
                       bool_str(updated.chat_backup_enabled), nl);
    }
    if (baseline.chat_backup_check_integrity != updated.chat_backup_check_integrity) {
        set_yaml_value(lines, {"backups", "chat", "checkIntegrity"},
                       bool_str(updated.chat_backup_check_integrity), nl);
    }
    if (baseline.chat_backup_max_total != updated.chat_backup_max_total) {
        set_yaml_value(lines, {"backups", "chat", "maxTotalBackups"},
                       std::to_string(std::clamp(updated.chat_backup_max_total, -1, 10000)), nl);
    }

    // 6. AI 接口专项
    if (baseline.claude_system_prompt_cache != updated.claude_system_prompt_cache) {
        set_yaml_value(lines, {"claude", "enableSystemPromptCache"},
                       bool_str(updated.claude_system_prompt_cache), nl);
    }
    if (baseline.claude_caching_at_depth != updated.claude_caching_at_depth) {
        set_yaml_value(lines, {"claude", "cachingAtDepth"},
                       std::to_string(std::clamp(updated.claude_caching_at_depth, -1, 100)), nl);
    }
    if (baseline.claude_extended_ttl != updated.claude_extended_ttl) {
        set_yaml_value(lines, {"claude", "extendedTTL"}, bool_str(updated.claude_extended_ttl), nl);
    }
    if (baseline.claude_adaptive_thinking != updated.claude_adaptive_thinking) {
        set_yaml_value(lines, {"claude", "enableAdaptiveThinking"},
                       bool_str(updated.claude_adaptive_thinking), nl);
    }
    if (baseline.gemini_api_version != updated.gemini_api_version) {
        set_yaml_value(lines, {"gemini", "apiVersion"},
                       format_yaml_string(updated.gemini_api_version == "v1alpha" ? "v1alpha" : "v1beta"), nl);
    }
    if (baseline.gemini_thought_signatures != updated.gemini_thought_signatures) {
        set_yaml_value(lines, {"gemini", "thoughtSignatures"},
                       bool_str(updated.gemini_thought_signatures), nl);
    }
    if (baseline.gemini_system_prompt_cache != updated.gemini_system_prompt_cache) {
        set_yaml_value(lines, {"gemini", "enableSystemPromptCache"},
                       bool_str(updated.gemini_system_prompt_cache), nl);
    }
    if (baseline.openai_randomize_user_id != updated.openai_randomize_user_id) {
        set_yaml_value(lines, {"openai", "randomizeUserId"},
                       bool_str(updated.openai_randomize_user_id), nl);
    }
    if (baseline.mistral_enable_prefix != updated.mistral_enable_prefix) {
        set_yaml_value(lines, {"mistral", "enablePrefix"}, bool_str(updated.mistral_enable_prefix), nl);
    }
    if (baseline.ollama_keep_alive != updated.ollama_keep_alive) {
        set_yaml_value(lines, {"ollama", "keepAlive"},
                       std::to_string(std::clamp(updated.ollama_keep_alive, -1, 86400)), nl);
    }

    // 7. 日志与系统
    if (baseline.logging_access_log != updated.logging_access_log) {
        set_yaml_value(lines, {"logging", "enableAccessLog"}, bool_str(updated.logging_access_log), nl);
    }
    if (baseline.logging_min_level != updated.logging_min_level) {
        set_yaml_value(lines, {"logging", "minLogLevel"},
                       std::to_string(std::clamp(updated.logging_min_level, 0, 3)), nl);
    }
    if (baseline.skip_content_check != updated.skip_content_check) {
        set_yaml_value(lines, {"skipContentCheck"}, bool_str(updated.skip_content_check), nl);
    }
    if (baseline.enable_downloadable_tokenizers != updated.enable_downloadable_tokenizers) {
        set_yaml_value(lines, {"enableDownloadableTokenizers"},
                       bool_str(updated.enable_downloadable_tokenizers), nl);
    }

    return join_lines(lines);
}

bool save_tavern_config(const std::filesystem::path& config_path,
                        const TavernConfigValues& baseline,
                        const TavernConfigValues& updated,
                        std::string* error) {
    const TavernConfigLoadResult current = load_tavern_config(config_path);
    if (!current.ok) {
        if (error) *error = current.error;
        return false;
    }
    const std::string patched = patch_tavern_config_yaml(current.raw_text, baseline, updated);
    return write_file_atomic_with_backup(config_path, patched, error);
}

bool save_tavern_config_raw(const std::filesystem::path& config_path,
                            const std::string& raw_text,
                            std::string* error) {
    if (!validate_tavern_config_yaml(raw_text, error)) {
        return false;
    }
    return write_file_atomic_with_backup(config_path, raw_text, error);
}

}  // namespace stsync::desktop
