#pragma once

#include <optional>
#include "runtime/live_source_directory.hpp"
#include "runtime/native_share.hpp"

namespace stsync::desktop {

inline constexpr std::string_view kWholeTavernDataScope = "tavern.instance-data.v1";

// This backend has an entirely separate per-peer grant store and identity
// space. It never derives a whole-instance grant from share-folder/default-user.
class PairedWholeScopeStore {
public:
    struct Scope {
        QString peer, instance, absoluteDataRoot;
        QString mappingId, rootId;
        std::shared_ptr<const LiveSourceDirectory> pinnedRoot;
    };
    explicit PairedWholeScopeStore(QString privateStateDirectory);
    // Application-level operator action only; never invoke from a control frame.
    bool grant(const QString& peer, const QString& instance, const QString& explicitDataRoot,
               QString* error);
    bool revoke(const QString& peer, const QString& instance, QString* error);
    std::optional<Scope> resolve(const QString& peer, const QString& instance,
        const QString& explicitDataRoot, QString* error) const;
    bool stillCurrent(const Scope& expected) const;
private:
    QString m_root;
    std::shared_ptr<NativeShareStore> m_grants;
};

// Centralized cross-platform path helpers for whole-instance data roots.
QString canonicalWholeDataRoot(const std::filesystem::path& instanceDirectory,
                               const std::filesystem::path& dataDirectory);
bool sameWholeScopePath(const QString& a, const QString& b);

// Canonical transfer namespace. Only an independently attested complete scope
// may use this namespace; prefixing a legacy filtered list proves nothing.
std::optional<std::string> fromWholeDataWirePath(std::string_view wire);
std::optional<std::string> toWholeDataWirePath(std::string_view relative);

}  // namespace stsync::desktop
