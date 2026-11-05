#include "main_window.hpp"
#include "setup_commit_regression.hpp"
#include "app/settings.hpp"
#include "engine/recovery_barrier.hpp"
#include "engine/transaction.hpp"
#include "runtime/native_receive.hpp"
#include "stsync/core/sha256.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QTcpServer>
#include "runtime/managed_process_probe.hpp"
#include <stdexcept>
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error("Recovery test failed: " #condition); } while (false)
#include <filesystem>
#include <fstream>
#include <iostream>
using namespace stsync::desktop;
namespace fs = std::filesystem;
static MainWindow* inspecting = nullptr;
static void pump_until(const std::function<bool()>& done) {
    QElapsedTimer clock; clock.start();
    while (!done() && clock.elapsed() < 30000) { QApplication::processEvents(); QThread::msleep(1); }
    if (!done() && inspecting) std::cerr << "Blocked: " << inspecting->statusBar()->currentMessage().toStdString() << std::endl;
    CHECK(done());
}
static Profile fixture(const fs::path& root, bool large, bool corrupt) {
    fs::create_directories(root);
    Profile profile; profile.profile_id="recovery-fixture"; profile.data_space_root=root.string();
    const auto journal=tx_journal_path(root,"synthetic");
    if (corrupt) { fs::create_directories(journal.parent_path()); std::ofstream(journal)<<"not-json\n"; }
    if (large) {
        std::string block(1024*1024,'x'); stsync::core::Sha256 hash;
        std::ofstream file(root/"large.bin",std::ios::binary);
        for(int i=0;i<128;++i) {file.write(block.data(),block.size());hash.update(block.data(),block.size());}
        file.close(); TxHeader header; header.task_id="synthetic";header.mapping_id="m";header.device_pair="p";
        header.source_root=root.string();header.target_root=root.string();header.created_utc="2026-11-05T00:00:00Z";
        TxEntry entry;entry.path="large.bin";entry.phase=TxPhase::kCommitted;entry.action="copy_local_to_remote";
        entry.size_bytes=128ULL*1024*1024;entry.digest=stsync::core::to_lower_hex(hash.finish());
        CHECK(append_tx_header(journal,header)); CHECK(append_tx_entry(journal,header,entry));
    }
    CHECK(ProfileStore(root/"profile.json").save(profile).ok);return profile;
}
static void retry_quarantined_root(const fs::path& root) {
    CHECK(application_recovery_barrier().blocked());
    Profile retry;retry.profile_id="retry";retry.data_space_root=root.string();
    const auto file=root/"retry-profile.json";
    std::ofstream(file)<<stsync::protocol::write_canonical(profile_to_json(retry));
    MainWindow window(nullptr,QString::fromStdString(file.string()));window.show();inspecting=&window;
    pump_until([&]{return window.pageStack()->isEnabled() && !window.recoveryPending();});
    CHECK(!application_recovery_barrier().blocked());window.close();
}
static int run_recovery_tests(int argc,char**argv) {
    QTemporaryDir temporary; CHECK(temporary.isValid());
    qputenv("STSYNC_RUN_STORE_DIR",(temporary.path()+"/run").toUtf8());
    qputenv("XDG_CONFIG_HOME",(temporary.path()+"/config").toUtf8());
    std::cout << std::unitbuf;
    QApplication app(argc,argv); app.setQuitOnLastWindowClosed(false);
    AppSettings::instance().setOnboardingCompleted(true);
    const auto base=fs::path(temporary.path().toStdString());
    for(bool cancel : {false,true}) {
        const auto root=base/(cancel?"cancel":"success");const auto profile=fixture(root,true,false);
        QElapsedTimer construction; construction.start(); MainWindow window(nullptr,QString::fromStdString((root/"profile.json").string()));
        CHECK(window.recoveryPending());
        std::cout<<"Window construction returned with recovery still active, elapsed="<<construction.elapsed()<<"ms\n";
        window.show(); inspecting = &window;
        CHECK(!window.pageStack()->isEnabled()); CHECK(application_recovery_barrier().blocked());
        CHECK(!ProfileStore(root/"another.json").save(profile).ok);
        CHECK(!ProfileStore(root/"profile.json").remove().ok);
        CHECK(fs::exists(root/"profile.json"));
        CHECK(!window.tavernRunner()->request_start(false));
        InstallRequest installation;installation.instance_id="blocked";
        installation.data_space_root=root;installation.instance_directory=root/"install";
        CHECK(!window.installController()->start(installation));
        QString preview_error;
        QObject::connect(window.syncController(),&SyncController::previewFailed,&window,[&](const QString& error){preview_error=error;});
        window.syncController()->start_preview({});CHECK(preview_error.contains(QStringLiteral("恢复")));
        NativeReceive forbidden;QString blocked_error;ManifestEntry blocked_entry;
        CHECK(!forbidden.begin(QString::fromStdString(root.string()),"peer","map","root",blocked_entry,&blocked_error));
        CHECK(blocked_error.contains(QStringLiteral("恢复")));
        const auto old_file=window.profileFile(); window.setProfileFile("/not-a-real-profile");CHECK(window.profileFile()==old_file);
        int ticks=0;QTimer heartbeat;QObject::connect(&heartbeat,&QTimer::timeout,[&]{++ticks;});heartbeat.start(5);
        if(cancel) { window.close(); CHECK(window.isVisible()); pump_until([&]{return !window.isVisible();}); }
        else {pump_until([&]{return window.pageStack()->isEnabled();}); CHECK(window.profile().data_space_root==profile.data_space_root);window.close();}
        CHECK(ticks>0); CHECK(application_recovery_barrier().blocked() == cancel);
        CHECK(fs::file_size(root/"large.bin")==128ULL*1024*1024);
        std::cout << "PASS window " << (cancel?"cancel-drain":"success") << " heartbeat="<<ticks<<'\n';
    }
    retry_quarantined_root(base/"cancel");
    CHECK(!application_recovery_barrier().blocked());
    {
        const auto first=base/"switch-first";fixture(first,false,false);
        const auto second=base/"switch-second";const auto next=fixture(second,true,false);
        MainWindow window(nullptr,QString::fromStdString((first/"profile.json").string()));window.show(); inspecting = &window;
        pump_until([&]{return window.pageStack()->isEnabled();});
        const auto first_path=window.profileFile();const auto second_path=QString::fromStdString((second/"profile.json").string());
        window.setProfileFile(second_path);CHECK(window.profileFile()==first_path);
        CHECK(window.profile().data_space_root==first.string());
        pump_until([&]{return window.pageStack()->isEnabled();});
        CHECK(window.profileFile()==second_path);CHECK(window.profile().data_space_root==next.data_space_root);
        window.close();std::cout<<"PASS profile destination and value commit only after recovery\n";
    }
    {
        const auto root=base/"changed-profile";fixture(root,true,false);
        MainWindow window(nullptr,QString::fromStdString((root/"profile.json").string()));window.show(); inspecting = &window;
        // Simulate a file changed outside the guarded in-process ProfileStore.
        std::ofstream(root/"profile.json",std::ios::trunc)<<"{}";
        pump_until([&]{return !window.recoveryPending();});QThread::msleep(40);QApplication::processEvents();
        CHECK(!window.pageStack()->isEnabled());CHECK(window.profile().data_space_root.empty());
        CHECK(application_recovery_barrier().blocked());window.close();pump_until([&]{return !window.isVisible();});
        std::cout<<"PASS changed profile rejects stale recovery publication\n";
    }
    retry_quarantined_root(base/"changed-profile");
    CHECK(!application_recovery_barrier().blocked());
    for (bool conflict : {false, true}) {
        const auto first=base/(conflict?"save-old-conflict":"save-old-success");fixture(first,false,false);
        const auto second=base/(conflict?"save-new-conflict":"save-new-success");auto candidate=fixture(second,true,false);
        TavernInstance instance;instance.instance_id="candidate";instance.relative_path="tavern";instance.entry_relative_path="server.js";instance.active=true;
        candidate.instances.push_back(instance);candidate.scope.tavern_relative_path="tavern";
        CHECK(validate_profile(candidate).ok());
        { MainWindow window(nullptr,QString::fromStdString((first/"profile.json").string()));window.show();inspecting=&window;
        pump_until([&]{return window.pageStack()->isEnabled();});
        CHECK(!window.saveProfile(candidate));CHECK(window.recoveryPending());
        if (conflict) std::ofstream(first/"profile.json",std::ios::trunc)<<"external-editor-content";
        pump_until([&]{return !window.recoveryPending();});QThread::msleep(40);QApplication::processEvents();
        if (conflict) {
            CHECK(application_recovery_barrier().blocked());CHECK(!window.pageStack()->isEnabled());
            CHECK(window.profile().data_space_root==first.string());
            std::ifstream file(first/"profile.json");std::string text((std::istreambuf_iterator<char>(file)),{});
            CHECK(text=="external-editor-content");
        } else {
            CHECK(!application_recovery_barrier().blocked());CHECK(window.pageStack()->isEnabled());
            CHECK(window.profile().data_space_root==second.string());
            CHECK(ProfileStore(first/"profile.json").load()->profile.data_space_root==second.string());
        }
        window.close();pump_until([&]{return !window.isVisible();});
        }
        if (conflict) retry_quarantined_root(second);
        std::cout<<"PASS save recovery "<<(conflict?"preserves external conflict":"commits under exclusive lease")<<"\n";
    }
    {
        const auto root=base/"active-receive";const auto profile=fixture(root,false,false);
        NativeReceive receive;ManifestEntry entry;entry.path="safe.txt";entry.size_bytes=1;
        entry.digest=stsync::core::sha256_hex("x",1);QString error;
        CHECK(receive.begin(QString::fromStdString(root.string()),"peer","mapping","root",entry,&error));
        MainWindow window(nullptr,QString::fromStdString((root/"profile.json").string()));window.show(); inspecting = &window;
        CHECK(!window.recoveryPending());CHECK(window.profile().data_space_root.empty());
        CHECK(receive.append(QByteArray("x"),&error));CHECK(receive.finish(&error));
        window.reloadProfile();pump_until([&]{return window.pageStack()->isEnabled() && window.profile().data_space_root==profile.data_space_root;});
        window.close();std::cout<<"PASS existing receive lease rejects profile publication until drained\n";
    }
    for (bool malformed : {false,true}) {
        const auto root=base/(malformed?"bad-run-record":"bad-run-directory");fixture(root,true,false);
        const auto bad=root/"run-source";
        if (malformed) {fs::create_directory(bad);std::ofstream(RunStore(bad).file_for("broken"))<<"invalid-json";}
        else std::ofstream(bad)<<"not-a-directory";
        const auto previous=qgetenv("STSYNC_RUN_STORE_DIR");qputenv("STSYNC_RUN_STORE_DIR",QByteArray::fromStdString(bad.string()));
        {
            MainWindow failed(nullptr,QString::fromStdString((root/"profile.json").string()));failed.show();inspecting=&failed;
            pump_until([&]{return !failed.recoveryPending();});QThread::msleep(40);QApplication::processEvents();
            CHECK(!failed.pageStack()->isEnabled());CHECK(application_recovery_barrier().blocked());
            const auto journal=read_tx_journal(tx_journal_path(root,"synthetic"));CHECK(journal && !journal->finished);
            failed.close();pump_until([&]{return !failed.isVisible();});
        }
        qputenv("STSYNC_RUN_STORE_DIR",previous);retry_quarantined_root(root);
        std::cout<<"PASS invalid run-state "<<(malformed?"record":"directory")<<" prevents recovery writes\n";
    }
    {
        const auto root=base/"cross-window";auto profile=fixture(root,false,false);
        MainWindow oldWindow(nullptr,QString::fromStdString((root/"profile.json").string()));oldWindow.show();inspecting=&oldWindow;
        pump_until([&]{return oldWindow.pageStack()->isEnabled();});
        fs::create_directories(tx_journal_path(root,"broken").parent_path());
        std::ofstream(tx_journal_path(root,"broken"))<<"invalid-json";
        {
            MainWindow failed(nullptr,QString::fromStdString((root/"profile.json").string()));failed.show();inspecting=&failed;
            pump_until([&]{return !failed.recoveryPending();});QThread::msleep(40);QApplication::processEvents();
            CHECK(!failed.pageStack()->isEnabled());failed.close();pump_until([&]{return !failed.isVisible();});
        }
        CHECK(application_recovery_barrier().blocked());
        TavernInstance instance;instance.instance_id="old-window";instance.relative_path="tavern";instance.entry_relative_path="server.js";instance.active=true;
        profile.instances.push_back(instance);profile.scope.tavern_relative_path="tavern";
        CHECK(validate_profile(profile).ok());CHECK(!oldWindow.saveProfile(profile));
        NativeReceive receive;QString error;ManifestEntry entry;
        CHECK(!receive.begin(QString::fromStdString(root.string()),"p","m","r",entry,&error));
        CHECK(error.contains(QStringLiteral("恢复")));
        fs::remove(tx_journal_path(root,"broken"));retry_quarantined_root(root);
        CHECK(oldWindow.saveProfile(profile));oldWindow.close();
        std::cout<<"PASS existing window cannot bypass destroyed failed-window quarantine\n";
    }
    {
        const auto root=base/"corrupt";fixture(root,false,true);
        MainWindow window(nullptr,QString::fromStdString((root/"profile.json").string()));window.show(); inspecting = &window;
        pump_until([&]{return !window.recoveryPending();});QApplication::processEvents();QThread::msleep(40);QApplication::processEvents();
        CHECK(!window.pageStack()->isEnabled());CHECK(application_recovery_barrier().blocked());CHECK(!window.recoveryNotes().empty());
        window.close();pump_until([&]{return !window.isVisible();});CHECK(application_recovery_barrier().blocked());
        CHECK(fs::exists(tx_journal_path(root,"synthetic")));std::cout<<"PASS corrupted journal stays blocked and preserved\n";
    }
    CHECK(application_recovery_barrier().blocked());
    Profile denied;denied.data_space_root=(base/"corrupt").string();
    CHECK(!ProfileStore(base/"corrupt"/"blocked-write.json").save(denied).ok);
    CHECK(!application_recovery_barrier().recovery("different-root"));
    fs::remove(tx_journal_path(base/"corrupt","synthetic")); // Explicit synthetic repair, outside the app.
    retry_quarantined_root(base/"corrupt");
    std::cout<<"PASS destroyed failed window retains quarantine until same-root recovery succeeds\n";
    {
        const auto root=base/"same-window-retry";fixture(root,false,true);
        MainWindow window(nullptr,QString::fromStdString((root/"profile.json").string()));window.show();inspecting=&window;
        if (window.recoveryPending()) CHECK(!window.retryRecovery());
        pump_until([&]{return !window.recoveryPending();});QThread::msleep(40);QApplication::processEvents();
        auto* retry=window.findChild<QPushButton*>(QStringLiteral("recoveryRetry"));
        auto* details=window.findChild<QPushButton*>(QStringLiteral("recoveryDetails"));
        CHECK(retry && retry->isEnabled() && details && details->isEnabled());
        bool readOnly=false;
        QTimer::singleShot(0,&window,[&] {
            auto* diagnostic=qobject_cast<QDialog*>(QApplication::activeModalWidget());CHECK(diagnostic);
            auto* text=diagnostic->findChild<QPlainTextEdit*>();CHECK(text);
            readOnly=text->isReadOnly() && text->toPlainText().contains(QString::fromStdString(root.string()));
            diagnostic->reject();
        });
        details->click();CHECK(readOnly);
        fs::remove(tx_journal_path(root,"synthetic")); // Synthetic external repair; retry never deletes evidence.
        retry->click();CHECK(window.recoveryPending());CHECK(!retry->isEnabled());
        pump_until([&]{return window.pageStack()->isEnabled();});
        CHECK(!application_recovery_barrier().blocked());CHECK(!retry->isVisible());
        CHECK(window.requestRecovery(QString::fromStdString(root.string())));
        pump_until([&]{return window.pageStack()->isEnabled();});
        CHECK(!window.requestRecovery(QString::fromStdString((root/"other").string())));
        window.close();std::cout<<"PASS read-only diagnostics and same-window safe retry preserve evidence and recover\n";
    }
    {
        const auto root=base/"stopped-record-retry";fixture(root,true,false);
        const auto runDirectory=root/"run";const auto previous=qgetenv("STSYNC_RUN_STORE_DIR");
        qputenv("STSYNC_RUN_STORE_DIR",QByteArray::fromStdString(runDirectory.string()));
        QTcpServer socket;CHECK(socket.listen(QHostAddress::LocalHost,0));const auto port=socket.serverPort();socket.close();
        RunRecord record;record.instance_id="stopped-fixture";record.generation=4;record.intent_version=7;
        record.started_utc="2026-11-05T01:00:00Z";record.stopped_utc="2026-11-05T01:01:00Z";
        record.process=current_process_identity();record.port=port;
        RunIntentState intent;intent.intent=RunIntent::kStopped;intent.intent_version=8;intent.last_generation=4;intent.updated_utc="2026-11-05T01:01:00Z";
        RunStore store(runDirectory);CHECK(store.save_record(record));CHECK(store.save_intent(record.instance_id,intent));
        {
            MainWindow window(nullptr,QString::fromStdString((root/"profile.json").string()));window.show();inspecting=&window;
            pump_until([&]{return !window.recoveryPending();});QThread::msleep(40);QApplication::processEvents();
            CHECK(!window.pageStack()->isEnabled());CHECK(window.recoveryNotes().join(" ").contains(QStringLiteral("仍存在")));
            CHECK(!read_tx_journal(tx_journal_path(root,"synthetic"))->finished);
            const auto supported=record.process.platform;record.process.platform="unsupported-test-platform";CHECK(store.save_record(record));
            pump_until([&]{return !window.tavernRunner()->busy();});
            const bool unknownRetry=window.retryRecovery();
            if(!unknownRetry) std::cerr<<"Unknown retry refused: "<<window.recoveryNotes().join(" ").toStdString()<<"\n";
            CHECK(unknownRetry);pump_until([&]{return !window.recoveryPending();});QThread::msleep(40);QApplication::processEvents();
            CHECK(!window.pageStack()->isEnabled());CHECK(window.recoveryNotes().join(" ").contains(QStringLiteral("无法确认")));
            record.process.platform=supported;++record.process.creation_time_ticks;
            CHECK(probe_managed_process(record.process)==ManagedProcessState::ProvenGone);
            CHECK(store.save_record(record));pump_until([&]{return !window.tavernRunner()->busy();});
            const bool goneRetry=window.retryRecovery();
            if(!goneRetry) std::cerr<<"Gone retry refused: "<<window.recoveryNotes().join(" ").toStdString()<<"\n";
            CHECK(goneRetry);
            pump_until([&]{return !window.recoveryPending();});QThread::msleep(40);QApplication::processEvents();
            CHECK(!window.pageStack()->isEnabled());CHECK(application_recovery_barrier().blocked());
            CHECK(window.recoveryNotes().join(" ").contains(QStringLiteral("后代进程")));
            CHECK(!read_tx_journal(tx_journal_path(root,"synthetic"))->finished);
            CHECK(store.clear_record(record.instance_id));CHECK(window.retryRecovery());
            pump_until([&]{return !window.recoveryPending();});QThread::msleep(40);QApplication::processEvents();
            CHECK(!window.pageStack()->isEnabled());CHECK(window.recoveryNotes().join(" ").contains(QStringLiteral("启动代次")));
            CHECK(!read_tx_journal(tx_journal_path(root,"synthetic"))->finished);
            // Test-only cleanup: remove our synthetic journal after checking it
            // was preserved, so subsequent cases are not globally quarantined.
            fs::remove(tx_journal_path(root,"synthetic"));CHECK(window.retryRecovery());
            pump_until([&]{return window.pageStack()->isEnabled();});window.close();
        }
        qputenv("STSYNC_RUN_STORE_DIR",previous);
        std::cout<<"PASS live, unknown, parent-gone and cleared receipts remain blocked without tree-drain evidence\n";
    }
    stsync::desktop::test::run_setup_commit_regressions(temporary.path()+"/setup-commit");
    for (bool conflict : {false,true}) {
        using namespace stsync::desktop::test::setup_commit_detail;
        RestoreSettings restore;
        const auto first=base/(conflict?"setup-window-old-conflict":"setup-window-old-success");fixture(first,false,false);
        const auto second=base/(conflict?"setup-window-new-conflict":"setup-window-new-success");fixture(second,true,false);
        const QString source=QString::fromStdString((second/"tavern").string());
        write_file(source+"/server.js","// entry");write_file(source+"/package.json","{\"name\":\"sillytavern\",\"version\":\"1.19.0\"}");
        write_file(source+"/public/index.html","html");write_file(source+"/data/default-user/settings.json","{}");
        {
            const QString file=QString::fromStdString((first/"profile.json").string());
            MainWindow window(nullptr,file);window.show();inspecting=&window;
            pump_until([&]{return window.pageStack()->isEnabled();});
            const auto oldBytes=read_file(file);const SettingsSnapshot oldSettings;
            int completed=0;
            QTimer::singleShot(0,&window,[&] {
                auto* dialog=window.findChild<SetupDialog*>();CHECK(dialog);
                QObject::connect(dialog,&SetupDialog::completed,&window,[&](const QString&){++completed;});
                detect(*dialog,source,file);
                quint64 generation=0;
                QObject::connect(dialog,&SetupDialog::profileCommitRequested,&window,[&](const Profile&,quint64 value){generation=value;});
                button(*dialog,QStringLiteral("完成并保存档案"))->click();
                CHECK(generation && window.recoveryPending());CHECK(completed==0);
                CHECK(read_file(file)==oldBytes && oldSettings.unchanged());
                if (conflict) write_file(file,"external-during-setup");
                pump_until([&]{return !dialog->profileCommitPending(generation);});
                if (conflict) {
                    CHECK(completed==0 && oldSettings.unchanged());CHECK(read_file(file)=="external-during-setup");
                    CHECK(window.profile().data_space_root==first.string());CHECK(application_recovery_barrier().blocked());
                    dialog->reject();
                } else {
                    CHECK(completed==1);CHECK(window.profile().data_space_root==second.string());
                    CHECK(ProfileStore(first/"profile.json").load()->profile.data_space_root==second.string());
                }
            });
            window.openSetupDialog();window.close();pump_until([&]{return !window.isVisible();});
        }
        if(conflict) retry_quarantined_root(second);
        std::cout<<"PASS MainWindow setup "<<(conflict?"conflict never completes or overwrites":"completes only after recovered profile publication")<<"\n";
    }

    return 0;
}

int main(int argc, char** argv) {
    try { return run_recovery_tests(argc, argv); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
