#pragma once

#include <QString>
#include <cstdint>
#include <optional>

#include "stsync/protocol/paired_sync.hpp"

namespace stsync::desktop {

// Desktop coordinator custody for the in-flight apply only. An interrupted
// operation must not be replaced by a new UUID/generation before its durable
// outcome has been queried (or deliberately retained for manual recovery).
class PairedSyncJournal {
public:
    struct Pending {
        QString peer;
        QString scope;
        std::uint64_t expected_revision{0};
        bool target_is_local{false};
        protocol::PairedSyncMessage request;
    };
    explicit PairedSyncJournal(QString directory);
    std::optional<std::uint64_t> reserve_generation(QString* error) const;
    // One pending apply across the desktop coordinator. An exact repeated
    // save succeeds; an unrelated write cannot overwrite pending recovery.
    bool store_pending(const Pending& pending, QString* error) const;
    std::optional<Pending> pending(QString* error) const;
    // The caller may clear only after authoritative outcome and history save.
    bool clear_pending(const Pending& expected, QString* error) const;
private:
    QString m_directory;
};

}  // namespace stsync::desktop
