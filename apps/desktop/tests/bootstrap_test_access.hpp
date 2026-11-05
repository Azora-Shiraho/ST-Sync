#pragma once
#ifndef STSYNC_BOOTSTRAP_TEST_BUILD
#error "Bootstrap validation-copy access requires the isolated test-support build."
#endif
#include "runtime/native_bootstrap.hpp"

namespace stsync::desktop {
// Fixture-only access. Production cannot call the unfrozen copy builder.
struct NativeBootstrapSourceTestAccess {
    static bool build_validation_copy(NativeBootstrapSource& source, const NativeShareMapping& mapping,
                                      const QJsonObject& prepare, QString* error) {
        return source.build_validation_copy(mapping, prepare, error);
    }
    static void before_source_verification(NativeBootstrapSource& source,
                                          std::function<void(const QString&)> callback) {
        source.m_before_source_verification = std::move(callback);
    }
};
}
