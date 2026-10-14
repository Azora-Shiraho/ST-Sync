#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "stsync/protocol/limits.hpp"

namespace stsync::protocol {

class JsonValue;

using JsonArray = std::vector<JsonValue>;
using JsonMember = std::pair<std::string, JsonValue>;
using JsonObject = std::vector<JsonMember>;

class JsonValue {
public:
    enum class Type : std::uint8_t {
        kNull = 0,
        kBool,
        kInt,
        kDouble,
        kString,
        kArray,
        kObject,
    };

    JsonValue();

    static JsonValue null();
    static JsonValue boolean(bool value);
    static JsonValue integer(std::int64_t value);
    static JsonValue real(double value);
    static JsonValue string(std::string value);
    static JsonValue array(JsonArray value);
    static JsonValue object(JsonObject value);

    Type type() const;
    bool is_null() const;
    bool is_bool() const;
    bool is_int() const;
    bool is_double() const;
    bool is_string() const;
    bool is_array() const;
    bool is_object() const;

    bool as_bool(bool fallback = false) const;
    std::int64_t as_int(std::int64_t fallback = 0) const;
    double as_double(double fallback = 0.0) const;
    std::string_view as_string(std::string_view fallback = {}) const;
    const JsonArray& as_array() const;
    const JsonObject& as_object() const;

    const JsonValue* find(std::string_view key) const;
    const JsonValue& at(std::size_t index) const;
    std::size_t size() const;

    bool operator==(const JsonValue& other) const;

private:
    std::variant<std::monostate, bool, std::int64_t, double, std::string, JsonArray, JsonObject>
        data_;
};

struct JsonLimits {
    std::size_t max_bytes{kMaxControlPayload};
    std::size_t max_depth{kMaxJsonDepth};
    std::size_t max_string_bytes{kMaxJsonStringBytes};
};

struct JsonError {
    std::string message;
    std::size_t offset{0};
};

std::optional<JsonValue> parse_json(std::string_view text, JsonError* error = nullptr,
                                    const JsonLimits& limits = {});

// Deterministic form used for fixtures and for cross-language comparison:
// object keys sorted byte-wise, compact separators, original UTF-8 preserved.
std::string write_canonical(const JsonValue& value);

// 64-bit fields are written as decimal strings and accepted as a decimal string
// or a JSON integer, so neither end can lose a valid value.
std::int64_t json_int64(const JsonValue* value, std::int64_t fallback = 0);
void set_int64(JsonObject& object, std::string key, std::int64_t value);

const JsonValue& null_value();

}  // namespace stsync::protocol