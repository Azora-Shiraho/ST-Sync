#pragma once

// Naming for the persisted enumerations and for the labels the interface shows.
//
// Every enum that reaches the profile file has a stable ASCII identifier, so a
// saved profile keeps its meaning across versions and the file can be read in a
// text editor. The Simplified Chinese labels live here as well, next to the
// identifiers, instead of inside the pages.

#include <optional>
#include <string>
#include <string_view>

#include "engine/profile.hpp"
#include "stsync/core/sync_scope.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::desktop {

const char* scope_kind_id(core::ScopeKind kind);
std::optional<core::ScopeKind> parse_scope_kind(std::string_view text);

const char* sync_method_id(SyncMethod method);
std::optional<SyncMethod> parse_sync_method(std::string_view text);

const char* profile_issue_id(ProfileIssueKind kind);

std::string label_for_marker(core::LayoutMarker marker);
std::string label_for_layout_kind(core::LayoutKind kind);
std::string label_for_detection_note(core::DetectionNote note);
std::string label_for_scope_kind(core::ScopeKind kind);
std::string label_for_content_class(core::ContentClass kind);
std::string label_for_scope_reason(core::ScopeReason reason);
std::string label_for_exclusion_reason(core::ExclusionReason reason);
std::string label_for_mapping_issue(core::MappingIssueKind kind);
std::string label_for_profile_issue(ProfileIssueKind kind);

// One line summary of a scope plan, used by the settings page and the reports.
std::string describe_scope_plan(const core::ScopePlan& plan);

}  // namespace stsync::desktop
