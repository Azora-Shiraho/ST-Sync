#include "runtime/paired_whole_transfer.hpp"

#include <QDir>
#include <QFileInfo>
#include <QThread>
#include <QUuid>

namespace stsync::desktop {
namespace p=protocol;
namespace m=material;
namespace {
QString chineseError(const std::string& reason) {
    if(reason=="quota_exceeded")return QStringLiteral("同步范围超出限制（ST-E4006）");
    if(reason=="storage_unavailable")return QStringLiteral("存储暂不可用（ST-E4007）");
    if(reason=="content_mismatch")return QStringLiteral("文件校验失败（ST-E4002）");
    return QStringLiteral("结果尚待核对（ST-E4004）");
}
} // namespace

PairedWholeTransfer::PairedWholeTransfer(QObject* parent):QObject(parent) {
    timeout_.setSingleShot(true);
    connect(&timeout_,&QTimer::timeout,this,[this]{finish({{}, {}, QStringLiteral("连接或操作超时（ST-E1002）")});});
}
PairedWholeTransfer::~PairedWholeTransfer() {
    if(cancellation_)cancellation_->store(true);
    upload_.reset();
    if(task_.mode==Mode::kPush&&!file_.isEmpty()) QFile::remove(file_);
}
bool PairedWholeTransfer::start(NativeSession& session,Task task,Finished done) {
    if(active()||!done||!task.file.content||!task.current||!task.current()||!session.can_paired_whole())return false;
    const auto id=QUuid(QString::fromStdString(task.file.operation_id));
    if(id.isNull()||id.toString(QUuid::WithoutBraces).toStdString()!=task.file.operation_id)return false;
    task_=std::move(task);finished_=std::move(done);session_=&session;peer_=session.peer_id();
    cancellation_=std::make_shared<std::atomic_bool>(false);
    offset_=sent_=0;digest_.reset();request_.clear();
    const bool stage=task_.mode==Mode::kPull||task_.mode==Mode::kPush;
    if(stage&&(!QDir::isAbsolutePath(task_.privateStage)||!QDir().mkpath(task_.privateStage)||
       QFileInfo(task_.privateStage).isSymLink())) {
        finish({{},{},QStringLiteral("存储暂不可用（ST-E4007）")});return true;
    }
    file_=QDir(task_.privateStage).filePath(QString::fromStdString(task_.file.operation_id)
        +(task_.mode==Mode::kPull?QStringLiteral(".incoming"):QStringLiteral(".outgoing")));
    if(task_.mode==Mode::kPull) {
        if(QFileInfo::exists(file_)||QFileInfo(file_).isSymLink()) {
            finish({{},{},QStringLiteral("同步暂存已存在")});return true;
        }
        download_=std::make_unique<QSaveFile>(file_);
        download_->setDirectWriteFallback(false);
        if(!download_->open(QIODevice::WriteOnly)||!send(p::PairedFileOp::kPull)) {
            finish({{},{},QStringLiteral("无法开始同步暂存")});
        }
    } else if(task_.mode==Mode::kPush) prepareUpload();
    else if(!send(task_.mode==Mode::kApply?p::PairedFileOp::kApply:
            task_.mode==Mode::kGroup?p::PairedFileOp::kGroup:
            task_.mode==Mode::kSkip?p::PairedFileOp::kSkip:p::PairedFileOp::kQuery))
        finish({{},{},QStringLiteral("同步连接已断开")});
    return true;
}
bool PairedWholeTransfer::send(p::PairedFileOp op,std::string data) {
    if(!session_||session_->peer_id()!=peer_||!task_.current())return false;
    p::PairedFileMessage request;
    request.op=op;request.id=QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    request.file=task_.file;request.sourceSnapshot=task_.sourceSnapshot;
    request.offset=offset_;request.data=std::move(data);
    request.dependencies=task_.dependencies;
    request_=request.id;timeout_.start(op==p::PairedFileOp::kApply||op==p::PairedFileOp::kPull?30*60*1000:120000);
    return session_->send_paired_file(std::move(request));
}
void PairedWholeTransfer::prepareUpload() {
    const auto task=task_;
    const auto file=file_;
    auto stop=cancellation_;auto result=std::make_shared<bool>(false);
    auto* worker=QThread::create([task,file,stop,result] {
        const auto authorize=[&]{return !stop->load()&&task.current();};
        const auto& desired=*task.file.content;
        const core::ContentId identity{desired.size,core::ContentDigest::from_hex(desired.digest.substr(7)),0};
        QSaveFile stage(file);
        stage.setDirectWriteFallback(false);
        if(!stage.open(QIODevice::WriteOnly))return;
        const auto verified=m::native_paired_stream(task.localDataRoot,task.file.path,identity,authorize,
            [&](std::string_view bytes) {
                return !stop->load()&&stage.write(bytes.data(),static_cast<qint64>(bytes.size()))==
                    static_cast<qint64>(bytes.size());
            });
        *result=verified&&authorize()&&stage.commit();
    });
    connect(worker,&QThread::finished,worker,&QObject::deleteLater);
    connect(worker,&QThread::finished,this,[this,stop,result] {
        if(!active()||stop!=cancellation_||stop->load())return;
        if(!*result||!task_.current()) {
            finish({{},{},QStringLiteral("同步来源已变化")});return;
        }
        upload_=std::make_unique<QFile>(file_);
        if(!upload_->open(QIODevice::ReadOnly)||static_cast<std::uint64_t>(upload_->size())!=task_.file.content->size) {
            finish({{},{},QStringLiteral("存储暂不可用（ST-E4007）")});return;
        }
        pump();
    });
    timeout_.start(30*60*1000);worker->start();
}
void PairedWholeTransfer::pump() {
    if(!upload_||!upload_->seek(static_cast<qint64>(offset_))) {
        finish({{},{},QStringLiteral("存储暂不可用（ST-E4007）")});return;
    }
    const auto left=task_.file.content->size-offset_;
    const auto size=std::min(left,p::kPairedFileChunk);
    const auto bytes=upload_->read(static_cast<qint64>(size));
    sent_=offset_+size;
    if(static_cast<std::uint64_t>(bytes.size())!=size||!send(p::PairedFileOp::kPush,bytes.toBase64().toStdString()))
        finish({{},{},QStringLiteral("同步传输未完成")});
}
void PairedWholeTransfer::deliverChunk(const p::PairedFileMessage& reply) {
    if(!download_||reply.offset!=offset_){finish({{},{},chineseError("content_mismatch")});return;}
    const auto decoded=QByteArray::fromBase64(QByteArray::fromStdString(reply.data),QByteArray::AbortOnBase64DecodingErrors);
    const auto size=static_cast<std::uint64_t>(decoded.size());
    if(size>task_.file.content->size-offset_||download_->write(decoded)!=decoded.size()) {
        finish({{},{},chineseError("storage_unavailable")});return;
    }
    digest_.update(decoded.constData(),static_cast<std::size_t>(size));offset_+=size;
    if(offset_==task_.file.content->size) {
        if("sha256:"+core::to_lower_hex(digest_.finish())!=task_.file.content->digest||!task_.current()||
            !download_->commit()) { finish({{},{},chineseError("content_mismatch")});return; }
        download_.reset();
        finish({file_,QStringLiteral("staged"),{}});
    } else if(!size||!send(p::PairedFileOp::kPull)) finish({{},{},QStringLiteral("同步连接已断开")});
}
void PairedWholeTransfer::uploadAck(const p::PairedFileMessage& reply) {
    if(reply.offset<sent_||reply.offset>task_.file.content->size||
       (reply.status=="staged")!=(reply.offset==task_.file.content->size)) {
        finish({{},{},chineseError("content_mismatch")});return;
    }
    offset_=reply.offset;
    if(reply.status=="staged") finish({{},QStringLiteral("staged"),{}});
    else if(reply.status=="staging") pump();
    else finish({{},{},chineseError(reply.reason)});
}
void PairedWholeTransfer::onControl(const p::PairedFileMessage& reply) {
    if(!active()||reply.id!=request_||reply.file!=task_.file||reply.sourceSnapshot!=task_.sourceSnapshot)return;
    if(!task_.current()) {finish({{},{},QStringLiteral("同步范围已变化")});return;}
    if((reply.status=="held"&&!(task_.mode==Mode::kSkip&&reply.reason.empty()))||(reply.status=="interrupted"&&!(task_.mode==Mode::kQuery&&reply.reason.empty()))) {finish({{},QString::fromStdString(reply.status),chineseError(reply.reason)});return;}
    if(task_.mode==Mode::kPull&&reply.op==p::PairedFileOp::kChunk) deliverChunk(reply);
    else if(task_.mode==Mode::kPush&&reply.op==p::PairedFileOp::kAck) uploadAck(reply);
    else if((task_.mode==Mode::kApply||task_.mode==Mode::kQuery||task_.mode==Mode::kGroup||task_.mode==Mode::kSkip)&&reply.op==p::PairedFileOp::kStatus)
        finish({{},QString::fromStdString(reply.status),{}});
    else finish({{},{},QStringLiteral("同步消息状态无效")});
}
void PairedWholeTransfer::finish(Result result) {
    timeout_.stop();
    if(cancellation_)cancellation_->store(true);
    session_.clear(); request_.clear();upload_.reset();download_.reset();
    if(task_.mode==Mode::kPush&&!file_.isEmpty()) QFile::remove(file_);
    file_.clear();
    auto callback=std::move(finished_);
    if(callback) callback(std::move(result));
}
void PairedWholeTransfer::cancel() { if(active())finish({{},{},QStringLiteral("操作已取消（ST-E2003）")}); }
} // namespace stsync::desktop
