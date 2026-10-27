#include "stsync/material/settings_merge.hpp"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "stsync/protocol/json.hpp"

namespace stsync::material {
namespace {

using protocol::JsonArray;
using protocol::JsonMember;
using protocol::JsonObject;
using protocol::JsonValue;
using OptionalValue = std::optional<JsonValue>;

bool has_duplicate_keys(const JsonValue& value) {
    if (value.is_object()) {
        std::set<std::string> names;
        for (const JsonMember& member : value.as_object()) {
            if (!names.insert(member.first).second || has_duplicate_keys(member.second)) return true;
        }
    } else if (value.is_array()) {
        for (const JsonValue& element : value.as_array()) {
            if (has_duplicate_keys(element)) return true;
        }
    }
    return false;
}

bool parse_object(std::string_view text, JsonValue* output, std::string* error,
                  bool allow_empty) {
    if (text.empty() && allow_empty) {
        *output = JsonValue::object({});
        return true;
    }
    protocol::JsonError parse_error;
    const auto parsed = protocol::parse_json(text, &parse_error,
        protocol::JsonLimits{64u * 1024u * 1024u, 128u, 16u * 1024u * 1024u});
    if (!parsed || !parsed->is_object() || has_duplicate_keys(*parsed)) {
        *error = parsed ? "设置内容必须是无重复字段的 JSON 对象" :
                          "设置 JSON 无法解析：" + parse_error.message;
        return false;
    }
    *output = *parsed;
    return true;
}

std::string escape_pointer(std::string_view segment) {
    std::string escaped;
    for (const char ch : segment) {
        if (ch == '~') escaped += "~0";
        else if (ch == '/') escaped += "~1";
        else escaped.push_back(ch);
    }
    return escaped;
}

std::string lower_ascii(std::string_view text) {
    std::string value(text);
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : static_cast<char>(ch);
    });
    return value;
}

std::string compact_key(std::string_view key) {
    std::string value = lower_ascii(key);
    value.erase(std::remove_if(value.begin(), value.end(), [](char ch) {
        return ch == '_' || ch == '-' || ch == '.' || ch == ' ';
    }), value.end());
    return value;
}

bool credential_key(std::string_view key) {
    const std::string value = compact_key(key);
    constexpr std::string_view markers[] = {
        "apikey", "accesskey", "secret", "password", "credential", "authorization",
        "authtoken", "accesstoken", "refreshtoken", "sessionkey", "sessionid", "cookie",
        "privatekey", "clientsecret",
    };
    return std::any_of(std::begin(markers), std::end(markers), [&value](std::string_view marker) {
        return value.find(marker) != std::string::npos;
    });
}

bool device_preference_key(std::string_view key) {
    const std::string value = compact_key(key);
    constexpr std::string_view exact[] = {
        "theme", "zoom", "fontsize", "fontsizeoverride", "fontscale", "layout",
        "sidebar", "panels", "activepage", "activecharacter", "activegroup",
        "selectedcharacter", "selectedgroup", "selectedbackground", "lastcharacter",
        "lastgroup", "devicename", "deviceid", "host", "hostname", "port", "bind",
        "listen", "serverurl", "baseurl", "localaddress", "proxy", "networkinterface",
    };
    if (std::find(std::begin(exact), std::end(exact), value) != std::end(exact)) return true;
    return value.rfind("device", 0) == 0 || value.rfind("active", 0) == 0 ||
           value.rfind("selected", 0) == 0;
}

bool equal(const OptionalValue& left, const OptionalValue& right) {
    if (!left || !right) return !left && !right;
    return protocol::write_canonical(*left) == protocol::write_canonical(*right);
}

const JsonValue* find(const JsonObject& object, const std::string& key) {
    for (const JsonMember& member : object) {
        if (member.first == key) return &member.second;
    }
    return nullptr;
}

OptionalValue copy_value(const JsonValue* value) {
    return value == nullptr ? std::nullopt : OptionalValue(*value);
}

OptionalValue parse_optional_json(const std::optional<std::string>& text) {
    if (!text) return std::nullopt;
    const auto parsed = protocol::parse_json(*text);
    if (!parsed) return std::nullopt;
    return *parsed;
}

class Merger {
public:
    explicit Merger(const std::vector<SettingsResolution>& resolutions) {
        for (const SettingsResolution& resolution : resolutions) {
            choices_[resolution.path] = resolution.side;
        }
    }

    JsonValue merge(const JsonValue& baseline, const JsonValue& target,
                    const JsonValue& incoming) {
        return merge_value(baseline, target, incoming, "", "", false);
    }

    std::vector<SettingsConflict> conflicts;
    std::vector<std::string> preserved;

private:
    JsonValue merge_value(const JsonValue& baseline, const JsonValue& target,
                          const JsonValue& incoming, const std::string& path,
                          const std::string& key, bool extension_namespace) {
        const OptionalValue base = baseline.is_null() ? OptionalValue{} : OptionalValue(baseline);
        const OptionalValue local = target.is_null() ? OptionalValue{} : OptionalValue(target);
        const OptionalValue remote = incoming.is_null() ? OptionalValue{} : OptionalValue(incoming);
        return merge_optional(base, local, remote, path, key, extension_namespace).value_or(
            JsonValue::null());
    }

    OptionalValue merge_optional(const OptionalValue& base, const OptionalValue& target,
                                 const OptionalValue& incoming, const std::string& path,
                                 const std::string& key, bool extension_namespace) {
        if (!key.empty() && (credential_key(key) || device_preference_key(key))) {
            if (target) preserved.push_back(path);
            return target;
        }
        if (equal(target, incoming)) return target;
        const bool root_objects = path.empty() && target && incoming &&
                                  target->is_object() && incoming->is_object();
        if (equal(base, target) && !root_objects) {
            return protect_extension(target, incoming, path,
                                     extension_namespace || key == "extensions");
        }
        if (equal(base, incoming)) return target;

        if (target && incoming && target->is_object() && incoming->is_object() &&
            (!extension_namespace && (!base || base->is_object()))) {
            const JsonObject empty;
            const JsonObject& base_object = base ? base->as_object() : empty;
            const JsonObject& target_object = target->as_object();
            const JsonObject& incoming_object = incoming->as_object();
            std::set<std::string> keys;
            for (const JsonMember& item : base_object) keys.insert(item.first);
            for (const JsonMember& item : target_object) keys.insert(item.first);
            for (const JsonMember& item : incoming_object) keys.insert(item.first);
            JsonObject merged;
            merged.reserve(keys.size());
            for (const std::string& child_key : keys) {
                const std::string child_path = path + "/" + escape_pointer(child_key);
                OptionalValue child = merge_optional(copy_value(find(base_object, child_key)),
                    copy_value(find(target_object, child_key)),
                    copy_value(find(incoming_object, child_key)), child_path, child_key,
                    path == "/extensions");
                if (child) merged.emplace_back(child_key, std::move(*child));
            }
            return JsonValue::object(std::move(merged));
        }

        SettingsConflict conflict;
        conflict.path = path.empty() ? "/" : path;
        if (base) conflict.baseline_json = protocol::write_canonical(*base);
        if (target) conflict.target_json = protocol::write_canonical(*target);
        if (incoming) conflict.incoming_json = protocol::write_canonical(*incoming);
        const auto choice = choices_.find(conflict.path);
        if (choice == choices_.end()) {
            conflicts.push_back(conflict);
            return target;
        }
        conflict.resolution = choice->second;
        conflicts.push_back(conflict);
        if (choice->second == SettingsSide::kIncoming) {
            return protect_extension(target, incoming, path, extension_namespace);
        }
        return target;
    }

    OptionalValue protect_extension(const OptionalValue& target, const OptionalValue& incoming,
                                    const std::string& path, bool extension_namespace) {
        if (!extension_namespace || !incoming || !incoming->is_object()) return incoming;
        const JsonObject empty;
        const JsonObject& local_object = target && target->is_object() ? target->as_object() : empty;
        const JsonObject& incoming_object = incoming->as_object();
        std::set<std::string> keys;
        for (const JsonMember& member : local_object) keys.insert(member.first);
        for (const JsonMember& member : incoming_object) keys.insert(member.first);
        JsonObject result;
        result.reserve(keys.size());
        for (const std::string& key : keys) {
            const JsonValue* local = find(local_object, key);
            const JsonValue* remote = find(incoming_object, key);
            const std::string child_path = path + "/" + escape_pointer(key);
            if (credential_key(key) || device_preference_key(key)) {
                if (local) {
                    result.emplace_back(key, *local);
                    preserved.push_back(child_path);
                }
                continue;
            }
            if (local && remote && local->is_object() && remote->is_object()) {
                const auto protected_child = protect_extension(copy_value(local), copy_value(remote),
                                                               child_path, true);
                if (protected_child) result.emplace_back(key, *protected_child);
            } else if (remote) {
                result.emplace_back(key, *remote);
            }
        }
        return JsonValue::object(std::move(result));
    }

    std::map<std::string, SettingsSide> choices_;
};

}  // namespace

const char* to_string(SettingsSide side) {
    switch (side) {
        case SettingsSide::kTarget: return "target";
        case SettingsSide::kIncoming: return "incoming";
    }
    return "target";
}

SettingsMergeResult merge_tavern_settings(
    std::string_view baseline_json, std::string_view target_json,
    std::string_view incoming_json, const std::vector<SettingsResolution>& resolutions) {
    SettingsMergeResult result;
    JsonValue baseline;
    JsonValue target;
    JsonValue incoming;
    if (!parse_object(baseline_json, &baseline, &result.error, true) ||
        !parse_object(target_json, &target, &result.error, false) ||
        !parse_object(incoming_json, &incoming, &result.error, false)) {
        return result;
    }

    Merger merger(resolutions);
    const JsonValue merged = merger.merge(baseline, target, incoming);
    result.valid = true;
    result.conflicts = std::move(merger.conflicts);
    result.preserved_target_fields = std::move(merger.preserved);
    std::sort(result.preserved_target_fields.begin(), result.preserved_target_fields.end());
    result.preserved_target_fields.erase(
        std::unique(result.preserved_target_fields.begin(), result.preserved_target_fields.end()),
        result.preserved_target_fields.end());
    result.ready = std::all_of(result.conflicts.begin(), result.conflicts.end(),
        [](const SettingsConflict& conflict) { return conflict.resolution.has_value(); });
    result.merged_json = protocol::write_canonical(merged);
    return result;
}

}  // namespace stsync::material
