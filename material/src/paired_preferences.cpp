#include "stsync/material/paired_preferences.hpp"

#include <algorithm>
#include <iomanip>
#include <cmath>
#include <limits>
#include <map>
#include <locale>
#include <sstream>
#include <vector>

#include "stsync/protocol/json.hpp"
#include "stsync/core/utf8.hpp"

namespace stsync::material {
namespace {
namespace j = stsync::protocol;

enum class Type { kBoolean, kIntegral, kReal };
struct Field {
    std::string_view object, name;
    Type type;
};
constexpr Field settings[] = {
    {"", "amount_gen", Type::kIntegral}, {"", "max_context", Type::kIntegral},
    {"", "swipes", Type::kBoolean},
    {"oai_settings", "frequency_penalty", Type::kReal},
    {"oai_settings", "presence_penalty", Type::kReal},
    {"oai_settings", "temperature", Type::kReal},
    {"oai_settings", "top_p", Type::kReal},
};
constexpr Field openAiPreset[] = {
    {"", "frequency_penalty", Type::kReal}, {"", "presence_penalty", Type::kReal},
    {"", "temperature", Type::kReal}, {"", "top_p", Type::kReal},
};
constexpr std::size_t kMaxLocal = 16 * 1024 * 1024;
constexpr std::size_t kMaxPortable = 4096;

bool unique(const j::JsonValue& value) {
    if (value.is_object()) {
        std::map<std::string_view, bool> keys;
        for (const auto& [key, member] : value.as_object())
            if (!keys.try_emplace(key, true).second || !unique(member)) return false;
    } else if (value.is_array()) {
        for (const auto& member : value.as_array()) if (!unique(member)) return false;
    }
    return true;
}

// Navigate byte spans in a document that has already passed strict JSON
// parsing. Keep original spelling and bytes of every unselected value.
struct Span {
    std::size_t begin, end;
};
class Spans {
public:
    explicit Spans(std::string_view data) : data_(data) {}

    std::optional<std::map<std::string, Span, std::less<>>> members(std::size_t pos) const {
        using Result = std::map<std::string, Span, std::less<>>;
        Result result;
        spaces(pos);
        if (pos == data_.size() || data_[pos++] != '{') return std::nullopt;
        spaces(pos);
        while (pos < data_.size() && data_[pos] != '}') {
            const auto begin = pos;
            if (data_[pos] != '"' || !quoted(pos)) return std::nullopt;
            auto key = j::parse_json(data_.substr(begin, pos - begin), nullptr, {kMaxLocal, 8, kMaxLocal});
            if (!key || !key->is_string()) return std::nullopt;
            spaces(pos);
            if (pos == data_.size() || data_[pos++] != ':') return std::nullopt;
            spaces(pos);
            const auto start = pos;
            if (!skip(pos)) return std::nullopt;
            if (!result.emplace(key->as_string(), Span{start, pos}).second) return std::nullopt;
            spaces(pos);
            if (pos < data_.size() && data_[pos] == ',') { ++pos; spaces(pos); }
            else break;
        }
        if (pos == data_.size() || data_[pos] != '}') return std::nullopt;
        return result;
    }
private:
    void spaces(std::size_t& pos) const {
        while (pos < data_.size() && std::string_view(" \n\t\r").find(data_[pos]) != std::string_view::npos)
            ++pos;
    }
    bool quoted(std::size_t& pos) const {
        ++pos;
        while (pos < data_.size()) {
            const char ch = data_[pos++];
            if (ch == '"') return true;
            if (ch == '\\' && pos < data_.size()) ++pos;
        }
        return false;
    }
    bool skip(std::size_t& pos) const {
        if (pos == data_.size()) return false;
        if (data_[pos] == '"') return quoted(pos);
        if (data_[pos] == '{' || data_[pos] == '[') {
            unsigned depth = 1;
            ++pos;
            while (depth && pos < data_.size()) {
                switch (data_[pos]) {
                case '"': if (!quoted(pos)) return false; continue;
                case '{': case '[': ++depth; break;
                case '}': case ']': --depth; break;
                }
                ++pos;
            }
            return depth == 0;
        }
        const auto begin = pos;
        while (pos < data_.size() &&
            std::string_view(" ,]}\n\t\r").find(data_[pos]) == std::string_view::npos) ++pos;
        return pos > begin;
    }
    std::string_view data_;
};

std::optional<std::string> scalar(const j::JsonValue& value, Type type) {
    if (type == Type::kBoolean) {
        if (!value.is_bool()) return std::nullopt;
        return value.as_bool() ? "true" : "false";
    }
    if (!value.is_int() && !value.is_double()) return std::nullopt;
    const double number = value.as_double();
    if (!std::isfinite(number)) return std::nullopt;
    if (type == Type::kIntegral) {
        if (number < 1 || number > 2147483647 || std::trunc(number) != number)
            return std::nullopt;
        return std::to_string(static_cast<std::int64_t>(number));
    }
    if (number == 0) return "0";
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10) << number;
    return out ? std::optional{out.str()} : std::nullopt;
}

std::string key(const Field& field) {
    if (field.object.empty()) return std::string(field.name);
    return std::string(field.object) + "." + std::string(field.name);
}

struct Leaf { Span span; std::string canonical; };
using Leaves = std::map<std::string, Leaf, std::less<>>;
std::optional<Leaves> scan(PairedPreferenceKind kind, std::string_view json) {
    if (json.size() > kMaxLocal || !core::utf8::is_well_formed(json)) return std::nullopt;
    auto value = j::parse_json(json, nullptr, {kMaxLocal, 64, kMaxLocal});
    if (!value || !value->is_object() || !unique(*value)) return std::nullopt;
    const Spans spans(json);
    const auto root = spans.members(0);
    if (!root) return std::nullopt;
    auto add = [&](const auto& list) -> std::optional<Leaves> {
        Leaves leaves;
        for (const auto& field : list) {
            const auto* parent = &*value;
            auto rows = &*root;
            decltype(spans.members(0)) child;
            if (!field.object.empty()) {
                parent = parent->find(field.object);
                if (!parent) continue;
                if (!parent->is_object()) return std::nullopt;
                const auto where = root->find(field.object);
                if (where == root->end()) return std::nullopt;
                child = spans.members(where->second.begin);
                if (!child) return std::nullopt;
                rows = &*child;
            }
            const auto* item = parent->find(field.name);
            if (!item) continue;
            auto encoded = scalar(*item, field.type);
            const auto where = rows->find(field.name);
            if (!encoded || where == rows->end()) return std::nullopt;
            leaves.emplace(key(field), Leaf{where->second, std::move(*encoded)});
        }
        return leaves;
    };
    return kind == PairedPreferenceKind::kSettings ? add(settings) : add(openAiPreset);
}

std::string_view profile(PairedPreferenceKind kind) {
    return kind == PairedPreferenceKind::kSettings ? "stsync.settings.v1" : "stsync.openai-preset.v1";
}

std::string encode(PairedPreferenceKind kind, const Leaves& leaves) {
    // Only fixed ASCII schema keys and typed canonical scalars reach here.
    std::string json = "{\"profile\":\"" + std::string(profile(kind)) + "\",\"values\":{";
    bool first = true;
    for (const auto& [name, leaf] : leaves) {
        if (!first) json += ',';
        first = false;
        json += "\"" + name + "\":" + leaf.canonical;
    }
    return json + "}}";
}

}  // namespace

std::optional<std::string> project_paired_preferences(PairedPreferenceKind kind, std::string_view local) {
    const auto leaves = scan(kind, local);
    if (!leaves || leaves->empty()) return std::nullopt;
    return encode(kind, *leaves);
}

std::optional<std::string> apply_paired_preferences(
    PairedPreferenceKind kind, std::string_view target, std::string_view portable) {
    const auto leaves = scan(kind, target);
    if (!leaves || leaves->empty() || portable.size() > kMaxPortable) return std::nullopt;
    const auto decoded = j::parse_json(portable);
    if (!decoded || !decoded->is_object() || !unique(*decoded)) return std::nullopt;
    const auto* values = decoded->find("values");
    if (!values || !values->is_object() || values->size() != leaves->size()) return std::nullopt;
    Leaves incoming;
    auto accept = [&](const auto& fields) {
        for (const auto& field : fields) {
            const auto name = key(field);
            const auto found = leaves->find(name);
            if (found == leaves->end()) continue;
            const auto* value = values->find(name);
            if (!value) return false;
            auto encoded = scalar(*value, field.type);
            if (!encoded) return false;
            incoming.emplace(name, Leaf{found->second.span, std::move(*encoded)});
        }
        return true;
    };
    if (!(kind == PairedPreferenceKind::kSettings ? accept(settings) : accept(openAiPreset)) ||
        encode(kind, incoming) != portable) return std::nullopt;
    std::vector<Leaf> edits;
    for (const auto& [name, leaf] : incoming)
        if (leaf.canonical != leaves->at(name).canonical) edits.push_back(leaf);
    std::sort(edits.begin(), edits.end(), [](const Leaf& x, const Leaf& y) { return x.span.begin > y.span.begin; });
    std::string merged(target);
    for (const auto& edit : edits)
        merged.replace(edit.span.begin, edit.span.end - edit.span.begin, edit.canonical);
    if (project_paired_preferences(kind, merged) != std::optional<std::string_view>{portable})
        return std::nullopt;
    return merged;
}
}  // namespace stsync::material
