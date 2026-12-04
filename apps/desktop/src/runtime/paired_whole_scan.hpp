#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <QPointer>
#include <QTimer>

#include "engine/paired_sync_plan.hpp"
#include "runtime/native_session.hpp"
#include "stsync/material/paired_native_inventory.hpp"

namespace stsync::desktop {

class PairedWholeScan final : public QObject {
public:
    struct Request {
        std::string job;
        std::uint64_t generation;
        std::string pcMapping, pcRoot, absoluteDataRoot;
        bool includeCache{false};
        material::PairedNativeCurrent current; // thread-safe, stopped/root/authorization
    };
    struct Observation {
        protocol::PairedWholeBinding binding;
        std::string scope;
        std::vector<std::string> matched;
        PairedManifest pc, phone;
        std::string pcIdentity, phoneIdentity;
    };
    using ScanResult = std::function<void(std::optional<Observation>, QString)>;
    using Result = std::function<void(std::optional<protocol::PairedWholeMessage>, QString)>;

    explicit PairedWholeScan(QObject* parent=nullptr);
    ~PairedWholeScan() override;
    // Called by the owner after authenticating the connection and verifying the
    // local stopped/root lease; receives real disk data, not the legacy list.
    bool begin(NativeSession&, Request, ScanResult);
    bool rescan(ScanResult);
    bool seal(const Observation&, bool partial, Result);
    bool query(NativeSession&, const Request&, const protocol::PairedWholeBinding&, Result);
    void onControl(const protocol::PairedWholeMessage&);
    void cancel();
    bool active() const;
private:
    enum class Phase { kIdle, kRosterDisk, kRosterWire, kScanning, kSealing, kQuerying, kReady };
    bool send(protocol::PairedWholeMessage);
    protocol::PairedWholeMessage message(protocol::PairedWholeOp) const;
    void scan();
    void finishScanIfReady();
    void fail(QString);
    QPointer<NativeSession> session_;
    Request request_;
    protocol::PairedWholeBinding binding_;
    QString peer_;
    std::string expected_, expectedOutcome_;
    std::vector<std::string> matched_;
    material::PairedAccountRoster roster_;
    std::optional<material::PairedInventoryResult> local_;
    std::optional<Observation> observation_;
    std::vector<protocol::PairedWholeRow> remote_;
    std::string remoteIdentity_;
    std::uint32_t total_{}, held_{};
    bool remoteComplete_=false;
    Phase phase_=Phase::kIdle;
    ScanResult scanDone_;
    Result resultDone_;
    QTimer timeout_;
    std::shared_ptr<std::atomic_bool> cancelled_;
};
} // namespace stsync::desktop
