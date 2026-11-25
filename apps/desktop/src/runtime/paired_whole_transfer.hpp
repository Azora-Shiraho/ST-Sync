#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <QFile>
#include <QPointer>
#include <QSaveFile>
#include <QTimer>

#include "runtime/native_session.hpp"
#include "stsync/material/paired_native_inventory.hpp"

namespace stsync::desktop {

class PairedWholeTransfer final : public QObject {
public:
    enum class Mode { kPull, kPush, kApply, kQuery, kGroup, kSkip };
    struct Task {
        Mode mode;
        protocol::PairedSyncBinding file;
        std::string sourceSnapshot, localDataRoot;
        QString privateStage;
        material::PairedNativeCurrent current;
        std::vector<protocol::PairedWholeRow> dependencies;
    };
    struct Result { QString stagedPath; QString status; QString error; };
    using Finished=std::function<void(Result)>;

    explicit PairedWholeTransfer(QObject* parent=nullptr);
    ~PairedWholeTransfer() override;
    bool start(NativeSession&,Task,Finished);
    void onControl(const protocol::PairedFileMessage&);
    void cancel();
    bool active() const { return static_cast<bool>(finished_); }
private:
    bool send(protocol::PairedFileOp,std::string data={});
    void pump();
    void finish(Result);
    void prepareUpload();
    void deliverChunk(const protocol::PairedFileMessage&);
    void uploadAck(const protocol::PairedFileMessage&);
    QPointer<NativeSession> session_;
    QString peer_;
    Task task_;
    Finished finished_;
    std::string request_;
    std::uint64_t offset_=0, sent_=0;
    QString file_;
    std::unique_ptr<QSaveFile> download_;
    std::unique_ptr<QFile> upload_;
    core::Sha256 digest_;
    QTimer timeout_;
    std::shared_ptr<std::atomic_bool> cancellation_;
};
} // namespace stsync::desktop
