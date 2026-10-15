#include "stsync/core/sync_mapping.hpp"

#include <algorithm>
#include <map>

namespace stsync::core {
namespace {

// Mapping roots come from the interface, so both separators describe the same
// location; the empty root means the material space itself. A leading separator
// is kept so an absolute path is still reported as blocking.
std::string canonical_root(std::string_view raw) {
    std::string text;
    text.reserve(raw.size());
    bool previous_separator = false;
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

bool components_under(const std::vector<std::string>& path, const std::vector<std::string>& root) {
    if (path.size() < root.size()) {
        return false;
    }
    return std::equal(root.begin(), root.end(), path.begin());
}

bool is_strictly_under(const std::vector<std::string>& path, const std::vector<std::string>& root) {
    return path.size() > root.size() && components_under(path, root);
}

std::string join_components(const std::vector<std::string>& components) {
    std::string text;
    for (std::size_t index = 0; index < components.size(); ++index) {
        if (index != 0) {
            text.push_back('/');
        }
        text += components[index];
    }
    return text;
}

// A normalized range, or an empty range for the material space root.
struct Range {
    NormalizedPath path;
    bool valid{false};
};

Range normalize_root(std::string_view raw, const PathRules& rules) {
    const std::string canonical = canonical_root(raw);
    Range range;
    if (canonical.empty()) {
        range.valid = true;
        return range;
    }
    const PathValidation validation = normalize_relative_path(canonical, rules);
    if (validation.ok()) {
        range.path = validation.path;
        range.valid = true;
    }
    return range;
}

// An exclusion is written either inside the parent range or inside the material
// space; both describe the nested range that another mapping manages.
bool exclusion_covers(const std::vector<std::string>& parent_root,
                      const std::vector<std::string>& excluded,
                      const std::vector<std::string>& nested, const PathRules& rules) {
    for (const std::string& entry : excluded) {
        const Range candidate = normalize_root(entry, rules);
        if (!candidate.valid) {
            continue;
        }
        if (parent_root.size() <= nested.size()) {
            const std::vector<std::string> tail(nested.begin() +
                                                    static_cast<std::ptrdiff_t>(parent_root.size()),
                                                nested.end());
            if (components_under(tail, candidate.path.components)) {
                return true;
            }
        }
        if (components_under(nested, candidate.path.components)) {
            return true;
        }
    }
    return false;
}

}  // namespace

const char* to_string(MappingIssueKind kind) {
    switch (kind) {
        case MappingIssueKind::kEmptyMappingId:
            return "empty_mapping_id";
        case MappingIssueKind::kDuplicateMappingId:
            return "duplicate_mapping_id";
        case MappingIssueKind::kInvalidSource:
            return "invalid_source";
        case MappingIssueKind::kInvalidTarget:
            return "invalid_target";
        case MappingIssueKind::kDuplicateSourceRange:
            return "duplicate_source_range";
        case MappingIssueKind::kSourceNestedNotExcluded:
            return "source_nested_not_excluded";
        case MappingIssueKind::kTargetCollision:
            return "target_collision";
        case MappingIssueKind::kTargetNestedNotExcluded:
            return "target_nested_not_excluded";
        case MappingIssueKind::kTargetCaseCollision:
            return "target_case_collision";
    }
    return "unknown";
}

bool ranges_overlap(std::string_view left, std::string_view right) {
    const Range left_range = normalize_root(left, PathRules{});
    const Range right_range = normalize_root(right, PathRules{});
    if (!left_range.valid || !right_range.valid) {
        return false;
    }
    return components_under(left_range.path.components, right_range.path.components) ||
           components_under(right_range.path.components, left_range.path.components);
}

MappingValidation validate_mappings(const std::vector<MappingRange>& mappings,
                                    const PathRules& target_rules) {
    MappingValidation validation;

    // Only absolute paths, traversal and control characters are blocking on the
    // source side: its own file system rules are reported by the other end.
    const PathRules source_rules;

    struct Prepared {
        const MappingRange* definition{nullptr};
        Range source_range;
        Range target_range;
    };

    std::vector<Prepared> prepared;
    prepared.reserve(mappings.size());

    for (const MappingRange& mapping : mappings) {
        Prepared item;
        item.definition = &mapping;

        if (mapping.mapping_id.empty()) {
            validation.blocking.push_back(
                MappingIssue{MappingIssueKind::kEmptyMappingId, {}, {}, {}, {}});
        }

        item.source_range = normalize_root(mapping.source_relative, source_rules);
        if (!item.source_range.valid) {
            MappingIssue issue;
            issue.kind = MappingIssueKind::kInvalidSource;
            issue.mapping_id = mapping.mapping_id;
            issue.path = mapping.source_relative;
            issue.detail =
                to_string(normalize_relative_path(canonical_root(mapping.source_relative), source_rules)
                              .blocking.front()
                              .issue);
            validation.blocking.push_back(std::move(issue));
        }

        item.target_range = normalize_root(mapping.target_relative, target_rules);
        if (!item.target_range.valid) {
            MappingIssue issue;
            issue.kind = MappingIssueKind::kInvalidTarget;
            issue.mapping_id = mapping.mapping_id;
            issue.path = mapping.target_relative;
            issue.detail =
                to_string(normalize_relative_path(canonical_root(mapping.target_relative), target_rules)
                              .blocking.front()
                              .issue);
            validation.blocking.push_back(std::move(issue));
        }

        prepared.push_back(std::move(item));
    }

    // Duplicate identities are blocking even for a disabled mapping, so an
    // identity is never reused for a different relation.
    std::map<std::string, std::string> identifiers;
    for (const MappingRange& mapping : mappings) {
        if (mapping.mapping_id.empty()) {
            continue;
        }
        if (!identifiers.emplace(mapping.mapping_id, mapping.mapping_id).second) {
            MappingIssue issue;
            issue.kind = MappingIssueKind::kDuplicateMappingId;
            issue.mapping_id = mapping.mapping_id;
            issue.related_mapping_id = mapping.mapping_id;
            validation.blocking.push_back(std::move(issue));
        }
    }

    for (std::size_t left = 0; left < prepared.size(); ++left) {
        const Prepared& first = prepared[left];
        if (!first.definition->enabled || !first.source_range.valid || !first.target_range.valid) {
            continue;
        }
        for (std::size_t right = left + 1; right < prepared.size(); ++right) {
            const Prepared& second = prepared[right];
            if (!second.definition->enabled || !second.source_range.valid ||
                !second.target_range.valid) {
                continue;
            }

            const std::vector<std::string>& first_source = first.source_range.path.components;
            const std::vector<std::string>& second_source = second.source_range.path.components;

            if (first_source == second_source) {
                MappingIssue issue;
                issue.kind = MappingIssueKind::kDuplicateSourceRange;
                issue.mapping_id = second.definition->mapping_id;
                issue.related_mapping_id = first.definition->mapping_id;
                issue.path = join_components(second_source);
                validation.blocking.push_back(std::move(issue));
            } else {
                const Prepared* parent = nullptr;
                const Prepared* child = nullptr;
                if (is_strictly_under(second_source, first_source)) {
                    parent = &first;
                    child = &second;
                } else if (is_strictly_under(first_source, second_source)) {
                    parent = &second;
                    child = &first;
                }
                if (parent != nullptr &&
                    !exclusion_covers(parent->source_range.path.components,
                                      parent->definition->excluded_source,
                                      child->source_range.path.components, source_rules)) {
                    MappingIssue issue;
                    issue.kind = MappingIssueKind::kSourceNestedNotExcluded;
                    issue.mapping_id = parent->definition->mapping_id;
                    issue.related_mapping_id = child->definition->mapping_id;
                    issue.path = join_components(child->source_range.path.components);
                    validation.blocking.push_back(std::move(issue));
                }
            }

            const std::vector<std::string>& first_target = first.target_range.path.components;
            const std::vector<std::string>& second_target = second.target_range.path.components;

            if (first_target == second_target) {
                MappingIssue issue;
                issue.kind = MappingIssueKind::kTargetCollision;
                issue.mapping_id = second.definition->mapping_id;
                issue.related_mapping_id = first.definition->mapping_id;
                issue.path = join_components(second_target);
                validation.blocking.push_back(std::move(issue));
                continue;
            }
            const Prepared* target_parent = nullptr;
            const Prepared* target_child = nullptr;
            if (is_strictly_under(second_target, first_target)) {
                target_parent = &first;
                target_child = &second;
            } else if (is_strictly_under(first_target, second_target)) {
                target_parent = &second;
                target_child = &first;
            }
            if (target_parent != nullptr &&
                !exclusion_covers(target_parent->target_range.path.components,
                                  target_parent->definition->excluded_target,
                                  target_child->target_range.path.components, target_rules)) {
                MappingIssue issue;
                issue.kind = MappingIssueKind::kTargetNestedNotExcluded;
                issue.mapping_id = target_parent->definition->mapping_id;
                issue.related_mapping_id = target_child->definition->mapping_id;
                issue.path = join_components(target_child->target_range.path.components);
                validation.blocking.push_back(std::move(issue));
            }
        }
    }

    // A target that folds case cannot receive two roots differing only by case;
    // the pair stays an advisory for the compatibility preview.
    std::vector<std::string> target_roots;
    for (const Prepared& item : prepared) {
        if (item.definition->enabled && item.target_range.valid) {
            target_roots.push_back(join_components(item.target_range.path.components));
        }
    }
    for (const CaseCollision& collision : detect_case_collisions(target_roots, target_rules)) {
        MappingIssue issue;
        issue.kind = MappingIssueKind::kTargetCaseCollision;
        issue.path = collision.second;
        issue.detail = collision.first;
        validation.advisories.push_back(std::move(issue));
    }

    return validation;
}

}  // namespace stsync::core