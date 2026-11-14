#pragma once
#ifndef STSYNC_BOOTSTRAP_TEST_BUILD
#error "Bootstrap validation-copy access requires the isolated test-support build."
#endif
#include "runtime/native_bootstrap.hpp"

namespace stsync::desktop {
// Fixture-only access. Production cannot call the unfrozen copy builder.
struct NativeBootstrapSourceTestAccess {
    static void resource_feed(NativeBootstrapSource& source, std::function<bool(const std::function<bool(std::string_view)>&)> feed) { source.m_resource_feed=std::move(feed); }
    static bool failed_resource_feed(NativeBootstrapSource& source, const NativeShareMapping& mapping,
                                     const QJsonObject& prepare, const QString& detail, QString* error) {
        auto failure=std::make_shared<QString>(detail);
        return source.build_private_index(mapping,prepare,[](const auto&){return false;},error,
            false,{}, {},false,{}, {},failure);
    }
    static bool build_validation_copy(NativeBootstrapSource& source, const NativeShareMapping& mapping,
                                      const QJsonObject& prepare, QString* error) {
        return source.build_validation_copy(mapping, prepare, error);
    }
#if defined(STSYNC_WINDOWS_FLAT_COPY_CANDIDATE)
    static bool build_windows_flat_validation_copy(NativeBootstrapSource& source, const NativeShareMapping& mapping,
                                                   const QJsonObject& prepare, QString* error) {
        return source.build_validation_copy_impl(mapping, prepare, error, true);
    }
#endif
    static void before_source_verification(NativeBootstrapSource& source,
                                          std::function<void(const QString&)> callback) {
        source.m_before_source_verification = std::move(callback);
    }
    static void storage_checkpoint(NativeBootstrapSource& source,
                                  std::function<bool(const QString&, const QString&, quint64)> callback) {
        source.m_storage_checkpoint = std::move(callback);
    }
    static void completion_boundaries(NativeBootstrapSource& source,
                                     std::function<void(const QString&)> before_claim,
                                     std::function<void(const QString&)> after_claim = {}) {
        source.m_before_completion_claim = std::move(before_claim);
        source.m_after_completion_claim = std::move(after_claim);
    }
};
}
