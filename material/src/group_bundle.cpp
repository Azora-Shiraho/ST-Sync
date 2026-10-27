#include "stsync/material/group_bundle.hpp"

#include <algorithm>
#include <set>
#include <string>

#include "stsync/protocol/json.hpp"

namespace stsync::material {
namespace {

std::string normalize(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    while (path.rfind("./", 0) == 0) path.erase(0, 2);
    if (path.rfind("default-user/", 0) == 0) path.erase(0, 13);
    if (path.empty() || path.front() == '/' || path.find(':') != std::string::npos) return {};
    std::size_t begin = 0;
    while (begin <= path.size()) {
        const std::size_t end = path.find('/', begin);
        const std::string part = path.substr(begin, end == std::string::npos ? path.size() - begin : end - begin);
        if (part.empty() || part == "." || part == "..") return {};
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    return path;
}

std::string string_field(const protocol::JsonValue& object, std::string_view key) {
    const protocol::JsonValue* value = object.find(key);
    return value != nullptr && value->is_string() ? std::string(value->as_string()) : std::string{};
}

std::string group_member_path(std::string member) {
    member = normalize(std::move(member));
    if (member.empty()) return {};
    if (member.rfind("characters/", 0) == 0) return member;
    if (member.find('/') != std::string::npos) return {};
    if (member.find('.') == std::string::npos) member += ".png";
    if (member.size() < 5 || member.substr(member.size() - 4) != ".png") return {};
    return "characters/" + member;
}

bool contains(const std::set<std::string>& paths, const std::string& path) {
    return paths.find(path) != paths.end();
}

bool has_duplicate_keys(const protocol::JsonValue& value) {
    if (value.is_object()) {
        std::set<std::string> names;
        for (const auto& member : value.as_object()) {
            if (!names.insert(member.first).second || has_duplicate_keys(member.second)) return true;
        }
    } else if (value.is_array()) {
        for (const protocol::JsonValue& element : value.as_array()) {
            if (has_duplicate_keys(element)) return true;
        }
    }
    return false;
}

void add_dependency(const std::string& path, const std::set<std::string>& target,
                    const std::set<std::string>& staged, GroupBundlePlan* plan) {
    if (contains(staged, path)) {
        plan->staged_paths.push_back(path);
    } else if (contains(target, path)) {
        plan->already_present_paths.push_back(path);
    } else {
        plan->unresolved_references.push_back(path);
    }
}

}  // namespace

GroupBundlePlan plan_group_bundle(std::string_view group_path, std::string_view group_json,
                                 const std::vector<std::string>& target_paths,
                                 const std::vector<std::string>& staged_paths) {
    GroupBundlePlan plan;
    const std::string normalized_group = normalize(std::string(group_path));
    if (normalized_group.rfind("groups/", 0) != 0 ||
        normalized_group.size() <= std::string("groups/.json").size() ||
        normalized_group.substr(normalized_group.size() - 5) != ".json") {
        plan.error = "群组定义路径无效";
        return plan;
    }
    protocol::JsonError parse_error;
    const auto group = protocol::parse_json(group_json, &parse_error,
        protocol::JsonLimits{64u * 1024u * 1024u, 128u, 16u * 1024u * 1024u});
    if (!group || !group->is_object() || has_duplicate_keys(*group)) {
        plan.error = "群组定义无法解析";
        return plan;
    }
    const std::string stem = normalized_group.substr(7, normalized_group.size() - 12);
    const std::string group_id = string_field(*group, "id");
    if (!group_id.empty() && group_id != stem) {
        plan.error = "群组标识与文件路径不一致";
        return plan;
    }

    std::set<std::string> target;
    std::set<std::string> staged;
    for (const std::string& path : target_paths) {
        const std::string normalized = normalize(path);
        if (!normalized.empty()) target.insert(normalized);
    }
    for (const std::string& path : staged_paths) {
        const std::string normalized = normalize(path);
        if (!normalized.empty()) staged.insert(normalized);
    }
    staged.insert(normalized_group);
    plan.staged_paths.push_back(normalized_group);

    const protocol::JsonValue* members = group->find("members");
    if (members == nullptr || !members->is_array()) {
        plan.error = "群组成员列表缺失，需人工核对";
        return plan;
    }
    for (const protocol::JsonValue& member : members->as_array()) {
        if (!member.is_string() || member.as_string().empty()) {
            plan.unresolved_references.push_back("members[]");
            continue;
        }
        const std::string path = group_member_path(std::string(member.as_string()));
        if (path.empty()) {
            plan.unresolved_references.push_back("members/" + std::string(member.as_string()));
            continue;
        }
        add_dependency(path, target, staged, &plan);
    }

    std::vector<std::string> chat_ids;
    if (const protocol::JsonValue* chats = group->find("chats"); chats != nullptr && chats->is_array()) {
        for (const protocol::JsonValue& chat : chats->as_array()) {
            if (chat.is_string() && !chat.as_string().empty()) chat_ids.emplace_back(chat.as_string());
            else plan.unresolved_references.push_back("chats[]");
        }
    }
    const std::string active_chat = string_field(*group, "chat_id");
    if (!active_chat.empty() &&
        std::find(chat_ids.begin(), chat_ids.end(), active_chat) == chat_ids.end()) {
        chat_ids.push_back(active_chat);
    }
    for (const std::string& chat_id : chat_ids) {
        const std::string path = normalize("group chats/" + chat_id + ".jsonl");
        if (path.empty()) plan.unresolved_references.push_back("chats/" + chat_id);
        else add_dependency(path, target, staged, &plan);
    }

    const auto unique = [](std::vector<std::string>* values) {
        std::sort(values->begin(), values->end());
        values->erase(std::unique(values->begin(), values->end()), values->end());
    };
    unique(&plan.staged_paths);
    unique(&plan.already_present_paths);
    unique(&plan.unresolved_references);
    plan.valid = true;
    plan.ready = plan.unresolved_references.empty();
    return plan;
}

}  // namespace stsync::material
