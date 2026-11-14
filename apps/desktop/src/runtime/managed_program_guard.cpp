#include "runtime/managed_program_guard.hpp"
#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <vector>
#include <array>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
namespace stsync::desktop {
namespace {
bool fail(QString* error, const char* text) { if(error)*error=QString::fromLatin1(text);return false; }
#ifdef _WIN32
struct Handle {
    HANDLE h{INVALID_HANDLE_VALUE};
    explicit Handle(HANDLE value=INVALID_HANDLE_VALUE):h(value){}
    ~Handle(){if(h!=INVALID_HANDLE_VALUE&&h)CloseHandle(h);}
    Handle(Handle&& other) noexcept:h(other.h){other.h=INVALID_HANDLE_VALUE;}
    Handle(const Handle&)=delete;
};
QString finalPath(HANDLE h) {
    std::vector<wchar_t> buffer(32768);
    const auto n=GetFinalPathNameByHandleW(h,buffer.data(),static_cast<DWORD>(buffer.size()),FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    if(!n||n>=buffer.size())return {};
    QString value=QString::fromWCharArray(buffer.data(),static_cast<qsizetype>(n));
    if(value.startsWith(QStringLiteral("\\\\?\\UNC\\")))value=QStringLiteral("\\\\")+value.mid(8);
    else if(value.startsWith(QStringLiteral("\\\\?\\")))value=value.mid(4);
    return QDir::fromNativeSeparators(value);
}
bool plain(HANDLE h,bool directory) {
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileInformationByHandle(h,&info) && !(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) &&
        bool(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)==directory;
}
#endif
}
struct ManagedProgramGuard::Impl {
    mutable std::mutex mutex;
    QString root;
    bool valid{false};
#ifdef _WIN32
    Handle watch,event,stopEvent,requestEvent;
    std::thread owner;
    std::condition_variable observed;
    unsigned long long requested{0},completed{0};
    bool ready{false};
    OVERLAPPED operation{};
    alignas(DWORD) std::array<unsigned char,64*1024> buffer{};
    bool pending{false};
    std::vector<Handle> files, directories;
    QSet<QString> knownFiles,knownDirectories;
    ~Impl(){
        if(owner.joinable()){SetEvent(stopEvent.h);owner.join();}
    }
    void run(){
        {
            std::lock_guard lock(mutex);valid=arm();ready=true;observed.notify_all();
        }
        const HANDLE waits[]={stopEvent.h,event.h,requestEvent.h};
        for(;;){
            const auto result=WaitForMultipleObjects(3,waits,FALSE,INFINITE);
            if(result==WAIT_OBJECT_0)break;
            std::lock_guard lock(mutex);
            if(result!=WAIT_OBJECT_0+1&&result!=WAIT_OBJECT_0+2)valid=false;
            ResetEvent(requestEvent.h);
            if(valid)check();
            completed=requested;observed.notify_all();
            if(!valid)break;
        }
        // Cancel and reap on the long-lived issuing thread before its exit.
        if(pending){CancelIoEx(watch.h,&operation);DWORD ignored{};GetOverlappedResult(watch.h,&operation,&ignored,TRUE);pending=false;}
    }
    bool observe(std::unique_lock<std::mutex>& lock){
        if(!valid)return false;
        const auto sequence=++requested;
        if(!SetEvent(requestEvent.h)){valid=false;return false;}
        observed.wait(lock,[&]{return !valid||completed>=sequence;});
        return valid;
    }
    bool arm(){
        ResetEvent(event.h);operation={};operation.hEvent=event.h;
        // Content is immutable under retained deny-write file handles. Directory
        // last-write timestamps change during ordinary opens; namespace, attributes
        // (including reparse points), and security changes remain observed.
        pending=ReadDirectoryChangesW(watch.h,buffer.data(),static_cast<DWORD>(buffer.size()),TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_DIR_NAME|
            FILE_NOTIFY_CHANGE_ATTRIBUTES|FILE_NOTIFY_CHANGE_SECURITY,
            nullptr,&operation,nullptr)!=FALSE;
        return pending;
    }
    bool check(){
        if(!valid)return false;
        if(finalPath(watch.h).compare(root,Qt::CaseInsensitive)!=0){valid=false;return false;}
        // Bounded work per observation. An overflowing/busy namespace cannot qualify.
        for(unsigned batch=0;batch<32;batch++){
            const auto wait=WaitForSingleObject(event.h,0);
            if(wait==WAIT_TIMEOUT)return true;
            if(wait!=WAIT_OBJECT_0){valid=false;return false;}
            DWORD bytes{};
            if(!GetOverlappedResult(watch.h,&operation,&bytes,FALSE)){valid=false;return false;}
            pending=false;
            if(!bytes||bytes>buffer.size()){valid=false;return false;}
            DWORD offset=0;
            for(;;){
                constexpr DWORD header=offsetof(FILE_NOTIFY_INFORMATION,FileName);
                if(offset>bytes||bytes-offset<header){valid=false;return false;}
                const auto* item=reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer.data()+offset);
                if(item->FileNameLength%sizeof(wchar_t)||item->FileNameLength>bytes-offset-header){valid=false;return false;}
                const QString name=QDir::fromNativeSeparators(QString::fromWCharArray(item->FileName,item->FileNameLength/sizeof(wchar_t)));
                const auto first=name.section('/',0,0);
                const bool excluded=(first.compare(QStringLiteral("data"),Qt::CaseInsensitive)==0||first.compare(QStringLiteral(".git"),Qt::CaseInsensitive)==0);
                // Excluded directory contents are mutable; replacing the root entry is not.
                if(!excluded || (!name.contains('/') && item->Action!=FILE_ACTION_MODIFIED)){valid=false;return false;}
                if(!item->NextEntryOffset)break;
                if(item->NextEntryOffset%sizeof(DWORD)||item->NextEntryOffset<header+item->FileNameLength||item->NextEntryOffset>bytes-offset){valid=false;return false;}
                offset+=item->NextEntryOffset;
            }
            if(!arm()){valid=false;return false;}
        }
        valid=false;return false;
    }
#endif
};
ManagedProgramGuard::ManagedProgramGuard():m(std::make_unique<Impl>()){}
ManagedProgramGuard::~ManagedProgramGuard()=default;
std::shared_ptr<ManagedProgramGuard> ManagedProgramGuard::create(const QString& root,QString* error){
#ifdef _WIN32
    auto result=std::shared_ptr<ManagedProgramGuard>(new ManagedProgramGuard);
    auto& s=*result->m;
    s.root=QDir::fromNativeSeparators(QDir::cleanPath(QFileInfo(root).absoluteFilePath()));
    const auto native=QDir::toNativeSeparators(s.root).toStdWString();
    s.watch.h=CreateFileW(native.c_str(),FILE_LIST_DIRECTORY,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_OVERLAPPED,nullptr);
    if(s.watch.h==INVALID_HANDLE_VALUE||!plain(s.watch.h,true)||finalPath(s.watch.h).compare(s.root,Qt::CaseInsensitive)!=0){fail(error,"program-guard-root-unavailable");return {};}
    s.event.h=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    s.stopEvent.h=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    s.requestEvent.h=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    if(!s.event.h||!s.stopEvent.h||!s.requestEvent.h){fail(error,"program-guard-watch-unavailable");return {};}
    try{s.owner=std::thread([&s]{s.run();});}catch(...){fail(error,"program-guard-watch-thread-unavailable");return {};}
    {std::unique_lock lock(s.mutex);s.observed.wait(lock,[&]{return s.ready;});
        if(!s.valid){fail(error,"program-guard-watch-unavailable");return {};}}
    return result;
#else
    Q_UNUSED(root);fail(error,"program-guard-platform-unavailable");return {};
#endif
}
bool ManagedProgramGuard::protect_file(const QString& relative,QString* error){
    std::lock_guard lock(m->mutex);
#ifdef _WIN32
    const QString path=QDir::fromNativeSeparators(relative);
    const auto parts=path.split('/');
    if(path!=relative||path.isEmpty()||QDir::isAbsolutePath(path)||path.contains(':')||path.contains(QChar(0))||
        parts.contains(QStringLiteral(".."))||parts.contains(QStringLiteral("."))||parts.contains(QString())||
        parts.first().compare(QStringLiteral("data"),Qt::CaseInsensitive)==0||parts.first().compare(QStringLiteral(".git"),Qt::CaseInsensitive)==0)
        return fail(error,"program-guard-path-invalid");
    if(!m->valid)return fail(error,"program-guard-invalidated");
    const auto key=path.toCaseFolded();if(m->knownFiles.contains(key))return true;
    QString prefix;
    for(qsizetype i=0;i<parts.size();i++){
        prefix+= (prefix.isEmpty()?QString():QStringLiteral("/"))+parts[i];
        const bool directory=i+1<parts.size();
        if(directory&&m->knownDirectories.contains(prefix.toCaseFolded()))continue;
        const QString absolute=m->root+QStringLiteral("/")+prefix;
        const auto native=QDir::toNativeSeparators(absolute).toStdWString();
        Handle handle(CreateFileW(native.c_str(),directory?FILE_LIST_DIRECTORY:GENERIC_READ,
            directory?(FILE_SHARE_READ|FILE_SHARE_WRITE):FILE_SHARE_READ,nullptr,OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT|(directory?FILE_FLAG_BACKUP_SEMANTICS:0),nullptr));
        if(handle.h==INVALID_HANDLE_VALUE){m->valid=false;if(error)*error=QStringLiteral("program-guard-file-open-%1").arg(GetLastError());return false;}
        if(!plain(handle.h,directory)){m->valid=false;return fail(error,"program-guard-file-kind");}
        if(finalPath(handle.h).compare(absolute,Qt::CaseInsensitive)!=0){m->valid=false;return fail(error,"program-guard-file-identity");}
        if(directory){m->knownDirectories.insert(prefix.toCaseFolded());m->directories.push_back(std::move(handle));}
        else m->files.push_back(std::move(handle));
    }
    if(!m->valid)return fail(error,"program-guard-invalidated");
    m->knownFiles.insert(key);return true;
#else
    Q_UNUSED(relative);return fail(error,"program-guard-platform-unavailable");
#endif
}
bool ManagedProgramGuard::current()const{
    std::unique_lock lock(m->mutex);
#ifdef _WIN32
    return m->observe(lock);
#else
    return false;
#endif
}
}
