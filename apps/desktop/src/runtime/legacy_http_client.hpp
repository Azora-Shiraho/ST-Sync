#pragma once

#include <QByteArray>
#include <QString>
#include <QUrl>
#include <functional>

#include "engine/manifest.hpp"

namespace stsync::desktop {

// The legacy v1 service has file APIs but no native pairing, saved-state
// acknowledgements, maintenance generations or structured deployment contract.
// Calls are synchronous and bounded; controllers must invoke them on a worker.
struct LegacyCapabilities {
    bool manifest_read{false};
    bool file_read{false};
    bool file_write{false};
    bool saved_state_ack{false};
    bool maintenance_pause{false};
    bool program_alignment{false};
};

struct LegacyInspection {
    bool ok{false};
    QString error;
    QString platform;
    QString reported_root;  // remote metadata, never a local filesystem path
    LegacyCapabilities capabilities;
    Manifest manifest;
};

struct LegacyLimits {
    int timeout_ms{15000};
    qsizetype response_bytes{32 * 1024 * 1024};
    std::size_t manifest_entries{200000};
    std::uint64_t file_bytes{8ULL * 1024 * 1024 * 1024};
};

Manifest parse_legacy_manifest(const QByteArray& body, const std::string& mapping_id,
                               const LegacyLimits& limits = {});

class LegacyHttpClient {
public:
    explicit LegacyHttpClient(QUrl base, LegacyLimits limits = {});
    LegacyInspection inspect(const QString& username, const QByteArray& password,
                              const std::string& mapping_id,
                              const std::function<bool()>& cancelled = {});
    // Verified downloads only. Existing staging content survives a failed hash,
    // truncation, cancellation or HTTP error. No deployment API is exposed.
    bool fetch_verified(const ManifestEntry& entry, const QString& staging_file,
                        QString* error, const std::function<bool()>& cancelled = {},
                        const std::function<void(std::uint64_t, std::uint64_t)>& progress = {});
    void forget_credentials();
    bool authenticated_for(const QUrl& endpoint) const;

private:
    struct Reply { bool ok{false}; QByteArray body; QString error; };
    Reply request(const QString& relative, const QByteArray& body = {},
                  const QByteArray& authorization = {},
                  const std::function<bool()>& cancelled = {});
    QUrl m_base;
    LegacyLimits m_limits;
    QByteArray m_token;
    bool m_verified{false};
};

}  // namespace stsync::desktop
