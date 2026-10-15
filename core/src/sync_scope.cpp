#include "stsync/core/sync_scope.hpp"

#include <algorithm>

namespace stsync::core {
namespace {

std::string canonical_relative(std::string_view raw) {
    std::string text;
    text.reserve(raw.size());
    bool previous_separator = true;
    for (const char character : raw) {
        if (character == '\\' || character == '/') {
            if (!previous_separator) {
                text.push_back('/');
            }
            previous_separator = true;
            continue;
        }
        text.push_back(character);
        previous_separator = false;
    }
    while (!text.empty() && text.back() == '/') {
        text.pop_back();
    }
    return text;
}

bool is_under(std::string_view path, std::string_view root) {
    const std::string candidate = canonical_relative(path);
    const std::string base = canonical_relative(root);
    if (base.empty()) {
        return true;
    }
    if (candidate == base) {
        return true;
    }
    return candidate.size() > base.size() && candidate.compare(0, base.size(), base) == 0 &&
           candidate[base.size()] == '/';
}

// The tavern source is the program itself; anything below its data root is user
// content, and everything else below the tavern directory is program material.
bool is_tavern_data(std::string_view path, std::string_view tavern) {
    const std::string data_root =
        canonical_relative(tavern).empty() ? std::string("data") : canonical_relative(tavern) + "/data";
    return is_under(path, data_root);
}

}  // namespace

const char* to_string(ScopeKind kind) {
    switch (kind) {
        case ScopeKind::kTavernOnly:
            return "tavern_only";
        case ScopeKind::kTavernWithExtras:
            return "tavern_with_extras";
        case ScopeKind::kWholeMaterialSpace:
            return "whole_material_space";
    }
    return "unknown";
}

const char* to_string(ContentClass content) {
    switch (content) {
        case ContentClass::kOutsideScope:
            return "outside_scope";
        case ContentClass::kManagedProgram:
            return "managed_program";
        case ContentClass::kUserContent:
            return "user_content";
        case ContentClass::kExcluded:
            return "excluded";
    }
    return "unknown";
}

const char* to_string(ScopeReason reason) {
    switch (reason) {
        case ScopeReason::kNone:
            return "none";
        case ScopeReason::kOutsideSelectedScope:
            return "outside_selected_scope";
        case ScopeReason::kTavernSource:
            return "tavern_source";
        case ScopeReason::kTavernData:
            return "tavern_data";
        case ScopeReason::kExtraMaterial:
            return "extra_material";
        case ScopeReason::kExclusionRule:
            return "exclusion_rule";
        case ScopeReason::kExtraExclusion:
            return "extra_exclusion";
    }
    return "unknown";
}

ScopePlan plan_scope(const SyncScope& scope, const std::vector<std::string>& paths,
                     const std::vector<ExclusionRule>& rules) {
    ScopePlan plan;
    plan.entries.reserve(paths.size());

    const std::string tavern = canonical_relative(scope.tavern_relative_path);

    for (const std::string& path : paths) {
        ScopeEntry entry;
        entry.relative_path = canonical_relative(path);

        // Selection first: a path that the scope does not select is outside,
        // whatever the exclusion rules say.
        bool selected = false;
        if (scope.kind == ScopeKind::kWholeMaterialSpace) {
            selected = true;
            entry.reason = ScopeReason::kExtraMaterial;
        }
        if (!selected && is_under(entry.relative_path, tavern)) {
            selected = true;
            if (is_tavern_data(entry.relative_path, tavern)) {
                entry.content = ContentClass::kUserContent;
                entry.reason = ScopeReason::kTavernData;
            } else {
                entry.content = ContentClass::kManagedProgram;
                entry.reason = ScopeReason::kTavernSource;
            }
        }
        if (!selected && scope.kind == ScopeKind::kTavernWithExtras) {
            for (const std::string& extra : scope.extras) {
                if (is_under(entry.relative_path, extra)) {
                    selected = true;
                    entry.content = ContentClass::kUserContent;
                    entry.reason = ScopeReason::kExtraMaterial;
                    break;
                }
            }
        }
        if (!selected) {
            entry.content = ContentClass::kOutsideScope;
            entry.reason = ScopeReason::kOutsideSelectedScope;
            ++plan.outside;
            plan.entries.push_back(std::move(entry));
            continue;
        }

        // Extra exclusions are checked before the shared default rules so the
        // preview can explain a nested mapping that is managed on its own.
        const bool extra_excluded =
            std::any_of(scope.exclusions.begin(), scope.exclusions.end(),
                        [&entry](const std::string& exclusion) {
                            return is_under(entry.relative_path, exclusion);
                        });
        if (extra_excluded) {
            entry.content = ContentClass::kExcluded;
            entry.reason = ScopeReason::kExtraExclusion;
            ++plan.excluded;
            plan.entries.push_back(std::move(entry));
            continue;
        }

        bool excluded = false;
        for (const ExclusionRule& rule : rules) {
            if (is_excluded(entry.relative_path, {rule})) {
                entry.content = ContentClass::kExcluded;
                entry.reason = ScopeReason::kExclusionRule;
                entry.exclusion = rule.reason;
                excluded = true;
                break;
            }
        }
        if (excluded) {
            ++plan.excluded;
            plan.entries.push_back(std::move(entry));
            continue;
        }

        if (entry.content == ContentClass::kManagedProgram) {
            ++plan.managed_program;
        } else {
            if (entry.content != ContentClass::kUserContent) {
                entry.content = ContentClass::kUserContent;
            }
            ++plan.user_content;
        }
        plan.entries.push_back(std::move(entry));
    }

    return plan;
}

}  // namespace stsync::core