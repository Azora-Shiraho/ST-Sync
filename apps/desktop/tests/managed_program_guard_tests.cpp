#include <test_support.hpp>
#include "runtime/managed_program_guard.hpp"
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <QThread>
#include <thread>
using namespace stsync::desktop;
namespace {
bool write(const QString& path){QFile f(path);return f.open(QIODevice::WriteOnly)&&f.write("synthetic")==9;}
bool invalidates(const std::shared_ptr<ManagedProgramGuard>& guard){for(int i=0;i<100;i++){if(!guard->current())return true;QThread::msleep(5);}return false;}
}
#ifdef _WIN32
STSYNC_TEST(managed_program_guard_retains_file_against_writes_deletes_and_parent_rename) {
    QTemporaryDir temp;STSYNC_CHECK(temp.isValid());QDir root(temp.path());STSYNC_CHECK(root.mkpath("lib"));STSYNC_CHECK(write(root.filePath("lib/main.js")));
    QString error;auto guard=ManagedProgramGuard::create(temp.path(),&error);STSYNC_CHECK(bool(guard));if(!guard)return;
    STSYNC_CHECK(guard->protect_file("lib/main.js",&error));STSYNC_CHECK(guard->current());
    STSYNC_CHECK(!write(root.filePath("lib/main.js")));STSYNC_CHECK(!QFile::remove(root.filePath("lib/main.js")));
    STSYNC_CHECK(!root.rename("lib","moved"));STSYNC_CHECK(guard->current());guard.reset();
    STSYNC_CHECK(write(root.filePath("lib/main.js")));
}
STSYNC_TEST(managed_program_guard_excludes_data_contents_and_rejects_new_program_entries) {
    QTemporaryDir temp;QDir root(temp.path());STSYNC_CHECK(root.mkpath("data"));STSYNC_CHECK(root.mkpath(".git"));
    QString error;auto guard=ManagedProgramGuard::create(temp.path(),&error);STSYNC_CHECK(bool(guard));if(!guard)return;
    STSYNC_CHECK(write(root.filePath("data/chat.json")));STSYNC_CHECK(write(root.filePath(".git/index")));QThread::msleep(20);STSYNC_CHECK(guard->current());
    STSYNC_CHECK(write(root.filePath("new-code.js")));STSYNC_CHECK(invalidates(guard));STSYNC_CHECK(!guard->current());
}
STSYNC_TEST(managed_program_guard_rejects_preexisting_writers_and_escaping_paths) {
    QTemporaryDir temp;QDir root(temp.path());STSYNC_CHECK(write(root.filePath("main.js")));QFile writer(root.filePath("main.js"));STSYNC_CHECK(writer.open(QIODevice::WriteOnly));
    QString error;auto guard=ManagedProgramGuard::create(temp.path(),&error);STSYNC_CHECK(bool(guard));if(!guard)return;
    STSYNC_CHECK(!guard->protect_file("../other",&error));STSYNC_CHECK(!guard->protect_file("data/chat",&error));
    STSYNC_CHECK(!guard->protect_file("main.js",&error));STSYNC_CHECK(!guard->current());
}
STSYNC_TEST(managed_program_guard_sees_nested_renames_and_safely_cancels_a_pending_watch) {
    QTemporaryDir temp;QDir root(temp.path());STSYNC_CHECK(root.mkpath("lib"));STSYNC_CHECK(write(root.filePath("lib/a")));
    QString error;auto guard=ManagedProgramGuard::create(temp.path(),&error);STSYNC_CHECK(bool(guard));if(!guard)return;
    STSYNC_CHECK(root.rename("lib/a","lib/b"));STSYNC_CHECK(invalidates(guard));guard.reset();
    for(int i=0;i<20;i++){auto pending=ManagedProgramGuard::create(temp.path(),&error);STSYNC_CHECK(bool(pending));STSYNC_CHECK(pending->current());}
}
STSYNC_TEST(managed_program_guard_survives_creating_thread_exit) {
    QTemporaryDir temp;QDir root(temp.path());STSYNC_CHECK(write(root.filePath("main.js")));
    std::shared_ptr<ManagedProgramGuard> guard;QString error;
    std::thread worker([&]{guard=ManagedProgramGuard::create(temp.path(),&error);if(guard)STSYNC_CHECK(guard->protect_file("main.js",&error));});worker.join();
    STSYNC_CHECK(bool(guard));if(!guard)return;STSYNC_CHECK(guard->current());
    STSYNC_CHECK(write(root.filePath("new.js")));STSYNC_CHECK(invalidates(guard));
}
#else
STSYNC_TEST(managed_program_guard_is_explicitly_unavailable_outside_Windows) {QString error;STSYNC_CHECK(!ManagedProgramGuard::create("/tmp",&error));STSYNC_CHECK(!error.isEmpty());}
#endif
