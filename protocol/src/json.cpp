#include "stsync/protocol/json.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <locale>
#include <sstream>

namespace stsync::protocol {
namespace {

const JsonArray kEmptyArray{};
const JsonObject kEmptyObject{};
const std::string kEmptyString{};

class Parser {
public:
    Parser(std::string_view text, const JsonLimits& limits, JsonError* error)
        : text_(text), limits_(limits), error_(error) {}

    std::optional<JsonValue> run() {
        if (text_.size() > limits_.max_bytes) {
            fail("document exceeds the allowed size", 0);
            return std::nullopt;
        }
        skip_whitespace();
        JsonValue value;
        if (!parse_value(value, 0)) {
            return std::nullopt;
        }
        skip_whitespace();
        if (position_ != text_.size()) {
            fail("trailing content after the JSON value", position_);
            return std::nullopt;
        }
        return value;
    }

private:
    void fail(std::string message, std::size_t offset) {
        if (error_ != nullptr && error_->message.empty()) {
            error_->message = std::move(message);
            error_->offset = offset;
        }
    }

    bool at_end() const { return position_ >= text_.size(); }
    char peek() const { return text_[position_]; }

    void skip_whitespace() {
        while (!at_end()) {
            const char character = peek();
            if (character == ' ' || character == '\t' || character == '\n' || character == '\r') {
                ++position_;
                continue;
            }
            break;
        }
    }

    bool expect(char character) {
        if (at_end() || peek() != character) {
            fail(std::string("expected '") + character + "'", position_);
            return false;
        }
        ++position_;
        return true;
    }

    bool literal(std::string_view text) {
        if (text_.compare(position_, text.size(), text) != 0) {
            fail("invalid literal", position_);
            return false;
        }
        position_ += text.size();
        return true;
    }

    bool parse_value(JsonValue& out, std::size_t depth) {
        if (depth > limits_.max_depth) {
            fail("maximum nesting depth exceeded", position_);
            return false;
        }
        if (at_end()) {
            fail("unexpected end of document", position_);
            return false;
        }

        switch (peek()) {
            case '{':
                return parse_object(out, depth);
            case '[':
                return parse_array(out, depth);
            case '"': {
                std::string text;
                if (!parse_string(text)) {
                    return false;
                }
                out = JsonValue::string(std::move(text));
                return true;
            }
            case 't':
                if (!literal("true")) {
                    return false;
                }
                out = JsonValue::boolean(true);
                return true;
            case 'f':
                if (!literal("false")) {
                    return false;
                }
                out = JsonValue::boolean(false);
                return true;
            case 'n':
                if (!literal("null")) {
                    return false;
                }
                out = JsonValue::null();
                return true;
            default:
                return parse_number(out);
        }
    }

    bool parse_object(JsonValue& out, std::size_t depth) {
        if (!expect('{')) {
            return false;
        }
        JsonObject object;
        skip_whitespace();
        if (!at_end() && peek() == '}') {
            ++position_;
            out = JsonValue::object(std::move(object));
            return true;
        }
        while (true) {
            skip_whitespace();
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_whitespace();
            if (!expect(':')) {
                return false;
            }
            skip_whitespace();
            JsonValue value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            object.emplace_back(std::move(key), std::move(value));
            skip_whitespace();
            if (at_end()) {
                fail("unterminated object", position_);
                return false;
            }
            if (peek() == ',') {
                ++position_;
                continue;
            }
            if (peek() == '}') {
                ++position_;
                break;
            }
            fail("expected ',' or '}' in object", position_);
            return false;
        }
        out = JsonValue::object(std::move(object));
        return true;
    }

    bool parse_array(JsonValue& out, std::size_t depth) {
        if (!expect('[')) {
            return false;
        }
        JsonArray array;
        skip_whitespace();
        if (!at_end() && peek() == ']') {
            ++position_;
            out = JsonValue::array(std::move(array));
            return true;
        }
        while (true) {
            skip_whitespace();
            JsonValue value;
            if (!parse_value(value, depth + 1)) {
                return false;
            }
            array.push_back(std::move(value));
            skip_whitespace();
            if (at_end()) {
                fail("unterminated array", position_);
                return false;
            }
            if (peek() == ',') {
                ++position_;
                continue;
            }
            if (peek() == ']') {
                ++position_;
                break;
            }
            fail("expected ',' or ']' in array", position_);
            return false;
        }
        out = JsonValue::array(std::move(array));
        return true;
    }

    bool parse_hex4(std::uint32_t& value) {
        if (position_ + 4 > text_.size()) {
            fail("truncated \\u escape", position_);
            return false;
        }
        std::uint32_t result = 0;
        for (int index = 0; index < 4; ++index) {
            const char character = text_[position_ + static_cast<std::size_t>(index)];
            result <<= 4;
            if (character >= '0' && character <= '9') {
                result |= static_cast<std::uint32_t>(character - '0');
            } else if (character >= 'a' && character <= 'f') {
                result |= static_cast<std::uint32_t>(character - 'a' + 10);
            } else if (character >= 'A' && character <= 'F') {
                result |= static_cast<std::uint32_t>(character - 'A' + 10);
            } else {
                fail("invalid hexadecimal digit in \\u escape", position_);
                return false;
            }
        }
        position_ += 4;
        value = result;
        return true;
    }

    static void append_utf8(std::string& out, std::uint32_t code_point) {
        if (code_point < 0x80) {
            out.push_back(static_cast<char>(code_point));
        } else if (code_point < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (code_point >> 6)));
            out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
        } else if (code_point < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (code_point >> 12)));
            out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (code_point >> 18)));
            out.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
        }
    }

    bool parse_string(std::string& out) {
        if (!expect('"')) {
            return false;
        }
        out.clear();
        while (true) {
            if (at_end()) {
                fail("unterminated string", position_);
                return false;
            }
            const unsigned char character = static_cast<unsigned char>(text_[position_]);
            if (character == '"') {
                ++position_;
                break;
            }
            if (character < 0x20) {
                fail("unescaped control character in string", position_);
                return false;
            }
            if (character != '\\') {
                out.push_back(static_cast<char>(character));
                ++position_;
            } else {
                ++position_;
                if (at_end()) {
                    fail("truncated escape sequence", position_);
                    return false;
                }
                const char escape = peek();
                ++position_;
                switch (escape) {
                    case '"':
                        out.push_back('"');
                        break;
                    case '\\':
                        out.push_back('\\');
                        break;
                    case '/':
                        out.push_back('/');
                        break;
                    case 'b':
                        out.push_back('\b');
                        break;
                    case 'f':
                        out.push_back('\f');
                        break;
                    case 'n':
                        out.push_back('\n');
                        break;
                    case 'r':
                        out.push_back('\r');
                        break;
                    case 't':
                        out.push_back('\t');
                        break;
                    case 'u': {
                        std::uint32_t code_point = 0;
                        if (!parse_hex4(code_point)) {
                            return false;
                        }
                        if (code_point >= 0xD800 && code_point <= 0xDBFF) {
                            if (position_ + 1 >= text_.size() || text_[position_] != '\\' ||
                                text_[position_ + 1] != 'u') {
                                fail("high surrogate without a low surrogate", position_);
                                return false;
                            }
                            position_ += 2;
                            std::uint32_t low = 0;
                            if (!parse_hex4(low)) {
                                return false;
                            }
                            if (low < 0xDC00 || low > 0xDFFF) {
                                fail("invalid low surrogate", position_);
                                return false;
                            }
                            code_point = 0x10000 + ((code_point - 0xD800) << 10) + (low - 0xDC00);
                        } else if (code_point >= 0xDC00 && code_point <= 0xDFFF) {
                            fail("unpaired low surrogate", position_);
                            return false;
                        }
                        append_utf8(out, code_point);
                        break;
                    }
                    default:
                        fail("unknown escape sequence", position_);
                        return false;
                }
            }
            if (out.size() > limits_.max_string_bytes) {
                fail("string exceeds the allowed size", position_);
                return false;
            }
        }
        return true;
    }

    bool parse_number(JsonValue& out) {
        const std::size_t start = position_;
        bool is_real = false;
        if (!at_end() && peek() == '-') {
            ++position_;
        }
        if (at_end() || peek() < '0' || peek() > '9') {
            fail("invalid number", start);
            return false;
        }
        if (peek() == '0') {
            ++position_;
        } else {
            while (!at_end() && peek() >= '0' && peek() <= '9') {
                ++position_;
            }
        }
        if (!at_end() && peek() == '.') {
            is_real = true;
            ++position_;
            if (at_end() || peek() < '0' || peek() > '9') {
                fail("invalid fraction in number", start);
                return false;
            }
            while (!at_end() && peek() >= '0' && peek() <= '9') {
                ++position_;
            }
        }
        if (!at_end() && (peek() == 'e' || peek() == 'E')) {
            is_real = true;
            ++position_;
            if (!at_end() && (peek() == '+' || peek() == '-')) {
                ++position_;
            }
            if (at_end() || peek() < '0' || peek() > '9') {
                fail("invalid exponent in number", start);
                return false;
            }
            while (!at_end() && peek() >= '0' && peek() <= '9') {
                ++position_;
            }
        }

        const std::string_view token = text_.substr(start, position_ - start);
        if (!is_real) {
            std::int64_t value = 0;
            const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
            if (result.ec == std::errc{} && result.ptr == token.data() + token.size()) {
                out = JsonValue::integer(value);
                return true;
            }
            // Integers beyond int64 keep their decimal text instead of
            // collapsing into a double.
            out = JsonValue::string(std::string(token));
            return true;
        }

        std::istringstream number{std::string(token)};
        number.imbue(std::locale::classic());
        double value = 0;
        if (!(number >> std::noskipws >> value) ||
            number.rdbuf()->sgetc() != std::char_traits<char>::eof() || !std::isfinite(value)) {
            fail("invalid number", start);
            return false;
        }
        out = JsonValue::real(value);
        return true;
    }

    std::string_view text_;
    const JsonLimits& limits_;
    JsonError* error_{nullptr};
    std::size_t position_{0};
};

void write_string(std::string& out, std::string_view text) {
    out.push_back('"');
    for (const char raw : text) {
        const unsigned char character = static_cast<unsigned char>(raw);
        switch (character) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (character < 0x20) {
                    constexpr char kHex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(kHex[(character >> 4) & 0x0F]);
                    out.push_back(kHex[character & 0x0F]);
                } else {
                    out.push_back(raw);
                }
                break;
        }
    }
    out.push_back('"');
}

void write_number(std::string& out, double value) {
    std::array<char, 40> buffer{};
    const int written = std::snprintf(buffer.data(), buffer.size(), "%.17g", value);
    std::string text(buffer.data(), static_cast<std::size_t>(written < 0 ? 0 : written));
    if (text.find('.') == std::string::npos && text.find('e') == std::string::npos &&
        text.find('E') == std::string::npos && text.find("inf") == std::string::npos &&
        text.find("nan") == std::string::npos) {
        text += ".0";
    }
    out += text;
}

void write_value(std::string& out, const JsonValue& value) {
    switch (value.type()) {
        case JsonValue::Type::kNull:
            out += "null";
            return;
        case JsonValue::Type::kBool:
            out += value.as_bool() ? "true" : "false";
            return;
        case JsonValue::Type::kInt:
            out += std::to_string(value.as_int());
            return;
        case JsonValue::Type::kDouble:
            write_number(out, value.as_double());
            return;
        case JsonValue::Type::kString:
            write_string(out, value.as_string());
            return;
        case JsonValue::Type::kArray: {
            out.push_back('[');
            const JsonArray& array = value.as_array();
            for (std::size_t index = 0; index < array.size(); ++index) {
                if (index != 0) {
                    out.push_back(',');
                }
                write_value(out, array[index]);
            }
            out.push_back(']');
            return;
        }
        case JsonValue::Type::kObject: {
            JsonObject members = value.as_object();
            std::sort(members.begin(), members.end(),
                      [](const JsonMember& left, const JsonMember& right) {
                          return left.first < right.first;
                      });
            out.push_back('{');
            for (std::size_t index = 0; index < members.size(); ++index) {
                if (index != 0) {
                    out.push_back(',');
                }
                write_string(out, members[index].first);
                out.push_back(':');
                write_value(out, members[index].second);
            }
            out.push_back('}');
            return;
        }
    }
}

}  // namespace

JsonValue::JsonValue() = default;

JsonValue JsonValue::null() {
    return JsonValue{};
}

JsonValue JsonValue::boolean(bool value) {
    JsonValue result;
    result.data_ = value;
    return result;
}

JsonValue JsonValue::integer(std::int64_t value) {
    JsonValue result;
    result.data_ = value;
    return result;
}

JsonValue JsonValue::real(double value) {
    JsonValue result;
    result.data_ = value;
    return result;
}

JsonValue JsonValue::string(std::string value) {
    JsonValue result;
    result.data_ = std::move(value);
    return result;
}

JsonValue JsonValue::array(JsonArray value) {
    JsonValue result;
    result.data_ = std::move(value);
    return result;
}

JsonValue JsonValue::object(JsonObject value) {
    JsonValue result;
    result.data_ = std::move(value);
    return result;
}

JsonValue::Type JsonValue::type() const {
    switch (data_.index()) {
        case 0:
            return Type::kNull;
        case 1:
            return Type::kBool;
        case 2:
            return Type::kInt;
        case 3:
            return Type::kDouble;
        case 4:
            return Type::kString;
        case 5:
            return Type::kArray;
        default:
            return Type::kObject;
    }
}

bool JsonValue::is_null() const {
    return type() == Type::kNull;
}
bool JsonValue::is_bool() const {
    return type() == Type::kBool;
}
bool JsonValue::is_int() const {
    return type() == Type::kInt;
}
bool JsonValue::is_double() const {
    return type() == Type::kDouble;
}
bool JsonValue::is_string() const {
    return type() == Type::kString;
}
bool JsonValue::is_array() const {
    return type() == Type::kArray;
}
bool JsonValue::is_object() const {
    return type() == Type::kObject;
}

bool JsonValue::as_bool(bool fallback) const {
    return is_bool() ? std::get<bool>(data_) : fallback;
}

std::int64_t JsonValue::as_int(std::int64_t fallback) const {
    if (is_int()) {
        return std::get<std::int64_t>(data_);
    }
    if (is_double()) {
        return static_cast<std::int64_t>(std::get<double>(data_));
    }
    if (is_string()) {
        const std::string_view text = std::get<std::string>(data_);
        std::int64_t value = 0;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        if (result.ec == std::errc{} && result.ptr == text.data() + text.size()) {
            return value;
        }
    }
    return fallback;
}

double JsonValue::as_double(double fallback) const {
    if (is_double()) {
        return std::get<double>(data_);
    }
    if (is_int()) {
        return static_cast<double>(std::get<std::int64_t>(data_));
    }
    if (is_string()) {
        const std::string copy(std::get<std::string>(data_));
        char* end = nullptr;
        const double value = std::strtod(copy.c_str(), &end);
        if (end == copy.c_str() + copy.size()) {
            return value;
        }
    }
    return fallback;
}

std::string_view JsonValue::as_string(std::string_view fallback) const {
    if (is_string()) {
        return std::get<std::string>(data_);
    }
    if (is_int()) {
        // Non-canonical producers may send 64-bit values as numbers.
        return fallback;
    }
    return fallback;
}

const JsonArray& JsonValue::as_array() const {
    if (is_array()) {
        return std::get<JsonArray>(data_);
    }
    return kEmptyArray;
}

const JsonObject& JsonValue::as_object() const {
    if (is_object()) {
        return std::get<JsonObject>(data_);
    }
    return kEmptyObject;
}

const JsonValue* JsonValue::find(std::string_view key) const {
    if (!is_object()) {
        return nullptr;
    }
    for (const JsonMember& member : std::get<JsonObject>(data_)) {
        if (member.first == key) {
            return &member.second;
        }
    }
    return nullptr;
}

const JsonValue& JsonValue::at(std::size_t index) const {
    const JsonArray& array = as_array();
    return index < array.size() ? array[index] : null_value();
}

std::size_t JsonValue::size() const {
    if (is_array()) {
        return as_array().size();
    }
    if (is_object()) {
        return std::get<JsonObject>(data_).size();
    }
    if (is_string()) {
        return std::get<std::string>(data_).size();
    }
    return 0;
}

bool JsonValue::operator==(const JsonValue& other) const {
    if (type() != other.type()) {
        return false;
    }
    switch (type()) {
        case Type::kNull:
            return true;
        case Type::kBool:
            return as_bool() == other.as_bool();
        case Type::kInt:
            return as_int() == other.as_int();
        case Type::kDouble:
            return as_double() == other.as_double();
        case Type::kString:
            return std::get<std::string>(data_) == std::get<std::string>(other.data_);
        case Type::kArray: {
            const JsonArray& left = as_array();
            const JsonArray& right = other.as_array();
            return left == right;
        }
        case Type::kObject: {
            JsonObject left = std::get<JsonObject>(data_);
            JsonObject right = std::get<JsonObject>(other.data_);
            const auto by_key = [](const JsonMember& lhs, const JsonMember& rhs) {
                return lhs.first < rhs.first;
            };
            std::sort(left.begin(), left.end(), by_key);
            std::sort(right.begin(), right.end(), by_key);
            return left == right;
        }
    }
    return false;
}

std::optional<JsonValue> parse_json(std::string_view text, JsonError* error,
                                    const JsonLimits& limits) {
    if (error != nullptr) {
        *error = JsonError{};
    }
    Parser parser(text, limits, error);
    return parser.run();
}

std::string write_canonical(const JsonValue& value) {
    std::string out;
    write_value(out, value);
    return out;
}

std::int64_t json_int64(const JsonValue* value, std::int64_t fallback) {
    if (value == nullptr) {
        return fallback;
    }
    return value->as_int(fallback);
}

void set_int64(JsonObject& object, std::string key, std::int64_t value) {
    object.emplace_back(std::move(key), JsonValue::string(std::to_string(value)));
}

const JsonValue& null_value() {
    static const JsonValue value;
    return value;
}

}  // namespace stsync::protocol