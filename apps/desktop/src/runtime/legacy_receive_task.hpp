#pragma once

#include <QList>
#include <QString>
#include <QUrl>
#include "runtime/legacy_http_client.hpp"

namespace stsync::desktop {

struct LegacyReceiveTask {
    QString id;
    QUrl endpoint;
    QString mapping_id;
    ManifestEntry entry;
    bool received{false};
};

// Records contain source identity and content facts, never credentials.
QList<LegacyReceiveTask> legacy_receive_tasks(const QString& data_space);
bool load_legacy_receive_task(const QString& data_space, const QString& id,
                              LegacyReceiveTask* task, QString* error);
// Persist all selected items before any transfer; reuse matching receipts.
bool receive_legacy_batch(LegacyHttpClient& client, const QUrl& endpoint,
                          const LegacyInspection& inspection, const std::vector<ManifestEntry>& entries,
                          const QString& data_space, QString* error,
                          const std::function<bool()>& cancelled = {},
                          const std::function<void(std::size_t, std::size_t, std::uint64_t, std::uint64_t)>& progress = {});
bool receive_legacy_task(LegacyHttpClient& client, const QUrl& endpoint,
                         const LegacyInspection& inspection, const ManifestEntry& entry,
                         const QString& data_space, const QString& resume_id,
                         QString* task_id, QString* output, QString* error,
                         const std::function<bool()>& cancelled = {},
                         const std::function<void(std::uint64_t, std::uint64_t)>& progress = {});

}  // namespace stsync::desktop
