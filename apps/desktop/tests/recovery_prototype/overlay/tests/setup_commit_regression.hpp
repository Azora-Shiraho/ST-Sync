#pragma once

// Included by the real QApplication recovery-window regression executable.
// Fixtures, profile files and import destinations live under a fresh test root.
#include "app/settings.hpp"
#include "engine/profile_store.hpp"
#include "engine/recovery_barrier.hpp"
#include "engine/toolchain.hpp"
#include "onboarding/setup_dialog.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QThread>
#include <QTimer>

#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace stsync::desktop::test {
namespace setup_commit_detail {

inline void require(bool condition, const char* expression) {
    if (!condition) throw std::runtime_error(std::string("Setup commit regression failed: ") + expression);
}
#define STSYNC_SETUP_CHECK(condition) ::stsync::desktop::test::setup_commit_detail::require(bool(condition), #condition)

inline void wait_for(const std::function<bool()>& finished) {
    QElapsedTimer timeout;
    timeout.start();
    while (!finished() && timeout.elapsed() < 10000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    STSYNC_SETUP_CHECK(finished());
}

inline QByteArray read_file(const QString& path) {
    QFile file(path);
    STSYNC_SETUP_CHECK(file.open(QIODevice::ReadOnly));
    return file.readAll();
}

inline void write_file(const QString& path, const QByteArray& content) {
    STSYNC_SETUP_CHECK(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    STSYNC_SETUP_CHECK(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    STSYNC_SETUP_CHECK(file.write(content) == content.size());
}

inline QAbstractButton* button(SetupDialog& dialog, const QString& text) {
    for (QAbstractButton* candidate : dialog.findChildren<QAbstractButton*>()) {
        if (candidate->text() == text) return candidate;
    }
    throw std::runtime_error("Setup commit regression button missing: " + text.toStdString());
}

struct SettingsSnapshot {
    QString path = AppSettings::instance().profilePath();
    QString name = AppSettings::instance().profileName();
    QString origin = AppSettings::instance().profileOrigin();
    bool completed = AppSettings::instance().onboardingCompleted();

    bool unchanged() const {
        const auto& settings = AppSettings::instance();
        return settings.profilePath() == path && settings.profileName() == name &&
               settings.profileOrigin() == origin && settings.onboardingCompleted() == completed;
    }
    void restore() const {
        auto& settings = AppSettings::instance();
        settings.setProfilePath(path);
        settings.setProfileName(name);
        settings.setProfileOrigin(origin);
        settings.setOnboardingCompleted(completed);
    }
};

struct RestoreSettings {
    SettingsSnapshot original;
    ~RestoreSettings() { original.restore(); }
};

struct ScopedEnvironment {
    QByteArray key;
    bool existed;
    QByteArray previous;
    ScopedEnvironment(const char* name, const QString& value)
        : key(name), existed(qEnvironmentVariableIsSet(name)), previous(qgetenv(name)) {
        qputenv(key.constData(), value.toUtf8());
    }
    ~ScopedEnvironment() {
        if (existed) qputenv(key.constData(), previous);
        else qunsetenv(key.constData());
    }
};

inline void detect(SetupDialog& dialog, const QString& source, const QString& profileFile) {
    dialog.setProfileFile(profileFile);
    dialog.selectBranch(SetupDialog::kExisting);
    dialog.setFolderPath(source);
    dialog.show();
    STSYNC_SETUP_CHECK(dialog.attemptDetection());
    wait_for([&] { return !dialog.detectionScanning(); });
    STSYNC_SETUP_CHECK(dialog.candidateCount() == 1);
    STSYNC_SETUP_CHECK(validate_profile(dialog.currentProfile()).ok());
    STSYNC_SETUP_CHECK(button(dialog, QStringLiteral("完成并保存档案"))->isEnabled());
}

}  // namespace setup_commit_detail

// Call after constructing QApplication and isolating AppSettings, while no
// recovery is active. dedicatedRoot must not exist yet. No network/process runs.
inline void run_setup_commit_regressions(const QString& dedicatedRoot) {
    using namespace setup_commit_detail;
    STSYNC_SETUP_CHECK(QApplication::instance() != nullptr);
    STSYNC_SETUP_CHECK(!application_recovery_barrier().blocked());
    STSYNC_SETUP_CHECK(QFileInfo(dedicatedRoot).isAbsolute());
    STSYNC_SETUP_CHECK(!QFileInfo::exists(dedicatedRoot));
    STSYNC_SETUP_CHECK(QDir().mkpath(dedicatedRoot));
    RestoreSettings restoreSettings;
    auto& settings = AppSettings::instance();
    settings.setProfilePath(QDir(dedicatedRoot).filePath(QStringLiteral("original-space")));
    settings.setProfileName(QStringLiteral("原档案设置"));
    settings.setProfileOrigin(QStringLiteral("existing"));
    settings.setOnboardingCompleted(false);
    const SettingsSnapshot initialSettings;

    const QString source = QDir(dedicatedRoot).filePath(QStringLiteral("candidate-space/tavern"));
    write_file(QDir(source).filePath(QStringLiteral("server.js")), QByteArrayLiteral("// fixture entry\n"));
    write_file(QDir(source).filePath(QStringLiteral("package.json")),
               QByteArrayLiteral("{\"name\":\"sillytavern\",\"version\":\"1.19.0\"}\n"));
    write_file(QDir(source).filePath(QStringLiteral("public/index.html")), QByteArrayLiteral("<html></html>\n"));
    write_file(QDir(source).filePath(QStringLiteral("data/default-user/settings.json")), QByteArrayLiteral("{}\n"));
    const QString profileFile = QDir(dedicatedRoot).filePath(QStringLiteral("metadata/profile.json"));
    const ProfileStore store(path_from_utf8(profileFile.toStdString()));
    Profile original;
    original.profile_id = "original-profile";
    original.data_space_root = settings.profilePath().toStdString();
    original.display_name = "previous-revision";
    STSYNC_SETUP_CHECK(store.save(original).ok);
    original.display_name = "current-revision";
    STSYNC_SETUP_CHECK(store.save(original).ok);
    const QString backupFile = QString::fromStdString(path_to_utf8(store.backup_file()));
    const QByteArray originalBytes = read_file(profileFile);
    const QByteArray backupBytes = read_file(backupFile);
    const auto unchanged = [&] {
        STSYNC_SETUP_CHECK(read_file(profileFile) == originalBytes);
        STSYNC_SETUP_CHECK(read_file(backupFile) == backupBytes);
        STSYNC_SETUP_CHECK(initialSettings.unchanged());
    };

    {
        SetupDialog dialog;
        int completed = 0;
        QObject::connect(&dialog, &SetupDialog::completed, &dialog, [&](const QString&) { ++completed; });
        detect(dialog, source, profileFile);
        button(dialog, QStringLiteral("完成并保存档案"))->click();
        STSYNC_SETUP_CHECK(dialog.isVisible());
        STSYNC_SETUP_CHECK(!dialog.profileSaved());
        STSYNC_SETUP_CHECK(dialog.profileError().contains(QStringLiteral("恢复协调器")));
        STSYNC_SETUP_CHECK(completed == 0);
        unchanged();
        dialog.reject();
        std::cout << "PASS setup without coordinator refuses persistence and completion\n";
    }

    {
        SetupDialog dialog;
        struct Request { Profile candidate; quint64 generation; };
        std::vector<Request> requests;
        int completed = 0;
        int stored = 0;
        int accepted = 0;
        std::vector<quint64> cancelled;
        QObject::connect(&dialog, &SetupDialog::profileCommitRequested, &dialog,
                         [&](const Profile& candidate, quint64 generation) { requests.push_back({candidate, generation}); });
        QObject::connect(&dialog, &SetupDialog::profileCommitCancelled, &dialog,
                         [&](quint64 generation) { cancelled.push_back(generation); });
        QObject::connect(&dialog, &SetupDialog::completed, &dialog, [&](const QString&) { ++completed; });
        QObject::connect(&dialog, &SetupDialog::profileStored, &dialog, [&](const Profile&) { ++stored; });
        QObject::connect(&dialog, &QDialog::accepted, &dialog, [&] { ++accepted; });
        const auto notCompleted = [&] {
            STSYNC_SETUP_CHECK(!dialog.profileSaved());
            STSYNC_SETUP_CHECK(completed == 0 && stored == 0 && accepted == 0);
            unchanged();
        };
        detect(dialog, source, profileFile);
        QAbstractButton* submit = button(dialog, QStringLiteral("完成并保存档案"));
        submit->click();
        STSYNC_SETUP_CHECK(requests.size() == 1);
        const quint64 first = requests.back().generation;
        STSYNC_SETUP_CHECK(dialog.profileCommitPending(first));
        STSYNC_SETUP_CHECK(!submit->isEnabled());
        submit->click();
        dialog.selectBranch(SetupDialog::kGithub);
        dialog.setFolderPath(QStringLiteral("must-not-replace-the-candidate"));
        STSYNC_SETUP_CHECK(dialog.branch() == SetupDialog::kExisting);
        STSYNC_SETUP_CHECK(dialog.folderPath() == source);
        STSYNC_SETUP_CHECK(requests.size() == 1);
        dialog.confirmProfileCommit(first + 100, true);
        STSYNC_SETUP_CHECK(dialog.profileCommitPending(first));
        notCompleted();
        std::cout << "PASS setup pending request preserves profile, backup, settings and completion\n";

        const QString failure = QStringLiteral("恢复核对失败：专用测试冲突");
        dialog.confirmProfileCommit(first, false, failure);
        STSYNC_SETUP_CHECK(!dialog.profileCommitPending(first));
        STSYNC_SETUP_CHECK(dialog.profileError() == failure);
        STSYNC_SETUP_CHECK(submit->isEnabled());
        notCompleted();
        submit->click();
        STSYNC_SETUP_CHECK(requests.size() == 2);
        const quint64 second = requests.back().generation;
        STSYNC_SETUP_CHECK(second > first);
        dialog.confirmProfileCommit(first, true);
        STSYNC_SETUP_CHECK(dialog.profileCommitPending(second));
        notCompleted();
        std::cout << "PASS setup failed commit remains retryable and old confirmation is ignored\n";

        button(dialog, QStringLiteral("取消"))->click();
        STSYNC_SETUP_CHECK(!dialog.isVisible());
        STSYNC_SETUP_CHECK(dialog.result() == QDialog::Rejected);
        STSYNC_SETUP_CHECK(cancelled.size() == 1 && cancelled.back() == second);
        STSYNC_SETUP_CHECK(!dialog.profileCommitPending(second));
        dialog.confirmProfileCommit(second, true);
        notCompleted();

        dialog.show();
        submit->click();
        STSYNC_SETUP_CHECK(requests.size() == 3);
        const quint64 third = requests.back().generation;
        STSYNC_SETUP_CHECK(third > second);
        dialog.confirmProfileCommit(second, true);
        STSYNC_SETUP_CHECK(dialog.profileCommitPending(third));
        dialog.accept();
        STSYNC_SETUP_CHECK(dialog.result() == QDialog::Rejected);
        STSYNC_SETUP_CHECK(cancelled.size() == 2 && cancelled.back() == third);
        dialog.confirmProfileCommit(third, true);
        notCompleted();
        std::cout << "PASS setup cancel and external accept invalidate pending generations\n";

        dialog.show();
        submit->click();
        STSYNC_SETUP_CHECK(requests.size() == 4);
        const auto finalRequest = requests.back();
        STSYNC_SETUP_CHECK(dialog.profileCommitPending(finalRequest.generation));
        notCompleted();
        // Model the owning coordinator's successful atomic write before its reply.
        STSYNC_SETUP_CHECK(store.save(finalRequest.candidate).ok);
        STSYNC_SETUP_CHECK(initialSettings.unchanged());
        STSYNC_SETUP_CHECK(completed == 0 && stored == 0 && accepted == 0);
        dialog.confirmProfileCommit(finalRequest.generation, true);
        STSYNC_SETUP_CHECK(dialog.profileSaved());
        STSYNC_SETUP_CHECK(dialog.result() == QDialog::Accepted);
        STSYNC_SETUP_CHECK(!dialog.isVisible());
        STSYNC_SETUP_CHECK(completed == 1 && stored == 1 && accepted == 1);
        STSYNC_SETUP_CHECK(settings.profilePath() == QDir::toNativeSeparators(
            QString::fromStdString(finalRequest.candidate.data_space_root)));
        STSYNC_SETUP_CHECK(settings.profileName() == QString::fromStdString(finalRequest.candidate.display_name));
        STSYNC_SETUP_CHECK(settings.profileOrigin() == QStringLiteral("existing"));
        STSYNC_SETUP_CHECK(settings.onboardingCompleted());
        const QByteArray committedBytes = read_file(profileFile);
        dialog.confirmProfileCommit(finalRequest.generation, true);
        dialog.confirmProfileCommit(first, false, QStringLiteral("late failure"));
        STSYNC_SETUP_CHECK(completed == 1 && stored == 1 && accepted == 1);
        STSYNC_SETUP_CHECK(read_file(profileFile) == committedBytes);
        STSYNC_SETUP_CHECK(read_file(backupFile) == originalBytes);
        const auto loaded = store.load();
        STSYNC_SETUP_CHECK(loaded && loaded->profile.data_space_root == finalRequest.candidate.data_space_root);
        std::cout << "PASS setup completes exactly once after matching successful confirmation\n";
    }

    {
        initialSettings.restore();
        const QString appData = QDir(dedicatedRoot).filePath(QStringLiteral("blocked-app-data"));
        const QString identity = QDir(dedicatedRoot).filePath(QStringLiteral("blocked-identity/identity.dpapi"));
        const QString destination = QDir(dedicatedRoot).filePath(QStringLiteral("phone-import-target"));
        ScopedEnvironment dataEnvironment("STSYNC_DATA_DIR", appData);
        ScopedEnvironment identityEnvironment("STSYNC_NATIVE_IDENTITY_FILE", identity);
        const std::string recoveryRoot = dedicatedRoot.toStdString();
        auto lease = application_recovery_barrier().recovery(recoveryRoot);
        STSYNC_SETUP_CHECK(lease);
        for (bool unresolved : {false, true}) {
            if (unresolved) lease.reset();
            STSYNC_SETUP_CHECK(application_recovery_barrier().blocked());
            SetupDialog dialog;
            dialog.selectBranch(SetupDialog::kPeer);
            dialog.setFolderPath(destination);
            dialog.show();
            bool openedConnection = false;
            // If the guard regresses, close the unexpected modal immediately so
            // the test reports the filesystem violation instead of waiting on UI.
            QTimer::singleShot(0, &dialog, [&] {
                if (auto* modal = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                    if (modal != &dialog) { openedConnection = true; modal->reject(); }
                }
            });
            STSYNC_SETUP_CHECK(!dialog.attemptDetection());
            STSYNC_SETUP_CHECK(dialog.hasFieldError());
            bool showsBarrierReason = false;
            for (FormField* field : dialog.findChildren<FormField*>()) {
                showsBarrierReason = showsBarrierReason || field->errorText().contains(QStringLiteral("恢复闸门"));
            }
            STSYNC_SETUP_CHECK(showsBarrierReason);
            STSYNC_SETUP_CHECK(!openedConnection);
            STSYNC_SETUP_CHECK(!QFileInfo::exists(appData));
            STSYNC_SETUP_CHECK(!QFileInfo::exists(QFileInfo(identity).absolutePath()));
            STSYNC_SETUP_CHECK(!QFileInfo::exists(destination));
            STSYNC_SETUP_CHECK(QDir(dedicatedRoot).entryList(
                {QStringLiteral(".stsync-phone-*")}, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty());
            STSYNC_SETUP_CHECK(initialSettings.unchanged());
            dialog.reject();
        }
        lease = application_recovery_barrier().recovery(recoveryRoot);
        STSYNC_SETUP_CHECK(lease);
        STSYNC_SETUP_CHECK(application_recovery_barrier().resolve(lease, recoveryRoot));
        lease.reset();
        STSYNC_SETUP_CHECK(!application_recovery_barrier().blocked());
        std::cout << "PASS setup phone import rejects active and unresolved recovery before mkdir\n";
    }
}

#undef STSYNC_SETUP_CHECK
}  // namespace stsync::desktop::test
