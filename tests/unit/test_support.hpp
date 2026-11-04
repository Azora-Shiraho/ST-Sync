#pragma once

// Minimal self-contained test harness. The core and protocol tests must not
// depend on Qt, so the Android JNI build can run the same cases.

#include <cstdint>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace stsync::test {

struct Case {
    std::string name;
    std::function<void()> body;
};

inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

inline std::vector<std::string>& failures() {
    static std::vector<std::string> messages;
    return messages;
}

inline std::string& current_case() {
    static std::string name;
    return name;
}

struct Registrar {
    Registrar(std::string name, std::function<void()> body) {
        registry().push_back(Case{std::move(name), std::move(body)});
    }
};

inline void report_failure(const char* file, int line, const std::string& message) {
    std::ostringstream stream;
    stream << current_case() << " [" << file << ":" << line << "] " << message;
    failures().push_back(stream.str());
}

// Enumerations have no stream insertion operator, so a failed comparison would
// otherwise not compile. They are reported through their underlying value; a case
// that needs a name must convert before comparing.
template <typename T>
std::string describe(const T& value) {
    if constexpr (std::is_enum_v<T>) {
        using Underlying = std::underlying_type_t<T>;
        return std::to_string(static_cast<long long>(static_cast<Underlying>(value)));
    } else if constexpr (std::is_same_v<T, char>) {
        return std::string(1, value);
    } else if constexpr (std::is_same_v<T, char32_t>) {
        return std::to_string(static_cast<std::uint32_t>(value));
    } else if constexpr (std::is_same_v<T, bool>) {
        return value ? "true" : "false";
    } else if constexpr (std::is_same_v<T, std::string>) {
        return value;
    } else {
        std::ostringstream stream;
        stream << value;
        return stream.str();
    }
}

inline std::string describe(const char* value) {
    return value == nullptr ? std::string("(null)") : std::string(value);
}

inline int run_all(int argc, char** argv) {
    const std::string filter = argc > 1 ? argv[1] : std::string{};
    std::size_t executed = 0;
    for (const Case& item : registry()) {
        if (!filter.empty() && item.name.find(filter) == std::string::npos) {
            continue;
        }
        current_case() = item.name;
        const std::size_t before = failures().size();
        try {
            item.body();
        } catch (const std::exception& error) {
            report_failure(__FILE__, __LINE__,
                           std::string("unhandled exception: ") + error.what());
        } catch (...) {
            report_failure(__FILE__, __LINE__, "unhandled non-standard exception");
        }
        ++executed;
        const bool passed = failures().size() == before;
        std::cout << (passed ? "[pass] " : "[fail] ") << item.name << '\n';
    }

    std::cout << executed << " case(s) executed\n";
    if (!failures().empty()) {
        std::cout << failures().size() << " check(s) failed\n";
        for (const std::string& message : failures()) {
            std::cout << "  " << message << '\n';
        }
        return 1;
    }
    return 0;
}

}  // namespace stsync::test

#define STSYNC_TEST(name)                                                        \
    static void name();                                                          \
    static ::stsync::test::Registrar stsync_registrar_##name(#name, name);       \
    static void name()

#define STSYNC_CHECK(expression)                                                 \
    do {                                                                         \
        if (!(expression)) {                                                     \
            ::stsync::test::report_failure(__FILE__, __LINE__,                   \
                                           std::string("check failed: ") + #expression); \
        }                                                                        \
    } while (false)

#define STSYNC_CHECK_EQ(left, right)                                             \
    do {                                                                         \
        const auto& stsync_left = (left);                                        \
        const auto& stsync_right = (right);                                      \
        if (!(stsync_left == stsync_right)) {                                    \
            ::stsync::test::report_failure(                                      \
                __FILE__, __LINE__,                                              \
                std::string("check failed: ") + #left + " == " + #right +        \
                    " (left=" + ::stsync::test::describe(stsync_left) +          \
                    ", right=" + ::stsync::test::describe(stsync_right) + ")");  \
        }                                                                        \
    } while (false)

#define STSYNC_FAIL(message)                                                     \
    ::stsync::test::report_failure(__FILE__, __LINE__, std::string(message))
