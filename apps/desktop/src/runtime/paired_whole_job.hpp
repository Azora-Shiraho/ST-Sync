#pragma once

#include <QDir>
#include <QPointer>
#include <QThread>
#include <memory>

#include "runtime/paired_whole_scan.hpp"
#include "runtime/paired_whole_transfer.hpp"
#include "runtime/paired_sync_journal.hpp"
#include "sync/paired_sync_view_state.hpp"

namespace stsync::desktop {

class BaselineStore;
class PairedWholeJob final : public QObject {
public:
    struct Scope {
        std::string mapping, root, absoluteDataRoot;
        QString privateDirectory;
        bool includeCache{false};
        material::PairedNativeCurrent current;
    };
    using View=std::function<void(const PairedSyncViewState&)>;
    explicit PairedWholeJob(QObject* parent=nullptr);
    ~PairedWholeJob() override;
    bool attach(NativeSession&,Scope,View);
    bool start();
    void choose(const QString&,const QHash<QString,bool>&);
    void cancel(QString reason = {});
    bool retry();
    void detach();
    void connectionLost();
    bool localWriterBusy() const { return writer_!=nullptr; }
    PairedSyncPhase phase() const { return phase_; }
    QString currentJobId() const { return QString::fromStdString(job_); }
private:
    using Observation=PairedWholeScan::Observation;
    struct File {
        protocol::PairedSyncBinding binding;
        bool toPhone{};
        std::string source;
        QString staged;
        bool applied{}, held{}, groupAllowed{};
        std::vector<protocol::PairedWholeRow> dependencies;
    };
    void view(PairedSyncPhase,QString={});
    void readInitial(std::optional<Observation>,QString);
    void prepare();
    void stageNext();
    void prepareGroups();
    void publishGroupNext();
    void applyNext();
    void localApply();
    void retryable(QString);
    void readback();
    void finalize(const Observation&);
    void saveFinal(const protocol::PairedWholeMessage&);
    bool persistPlan() const;
    bool restorePlan();
    QString taskDirectory() const;
    bool activeStage() const;
    QPointer<NativeSession> session_;
    QPointer<QThread> writer_;
    Scope scope_;
    View view_;
    QString peer_, failure_;
    PairedSyncPhase phase_=PairedSyncPhase::kUnavailable;
    std::string job_;
    std::uint64_t generation_{};
    std::unique_ptr<PairedSyncJournal> journal_;
    std::unique_ptr<BaselineStore> history_;
    core::Baseline baseline_;
    std::optional<core::Baseline> intendedHistory_;
    QString baseFingerprint_;
    PairedWholeScan scanner_;
    PairedWholeTransfer transfer_;
    PairedSyncPlan plan_;
    std::optional<Observation> start_, final_;
    std::vector<File> files_;
    std::size_t staged_{}, applied_{}, groupIndex_{};
    bool partial_=false, applying_=false, queried_=false, sealing_=false, groupsPublished_=false;
    std::shared_ptr<std::atomic_bool> stop_;
};
} // namespace stsync::desktop
