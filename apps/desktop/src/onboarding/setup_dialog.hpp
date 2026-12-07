#pragma once

#include <QDialog>
#include <QString>
#include <QPointer>
#include "runtime/native_task_store.hpp"
#include <QVector>

#include <cstddef>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include "app/icons.hpp"
#include "engine/archive_package.hpp"
#include "engine/directory_scan.hpp"
#include "engine/profile.hpp"
#include "widgets/primitives.hpp"

class QAbstractButton;
class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QStackedWidget;
class QTimer;

namespace stsync::desktop {
class NativeConnectionCoordinator;

// State shared with the detection worker. It is defined in the translation unit
// and only held through a shared pointer, because the worker keeps writing while
// the dialog may already be destroyed: the worker never touches the dialog, only
// this record, and the dialog only reads it after the worker published a result.
struct SetupDetectionRun;

// First-run setup: takeover of an existing folder, download of the official
// tavern, or receiving from the other end. The existing-folder branch performs a
// real directory scan and asks the core what the directory is; the download
// branch records where the installation goes and lets the install page run the
// real plan; receiving imports authenticated, verified files into an empty
// selected directory.
//
// The profile is written atomically through ProfileStore and only after
// validate_profile accepts it. Every failure is shown next to the field it
// belongs to instead of in a dialog at submit time.
class SetupDialog : public QDialog {
    Q_OBJECT

public:
    enum Branch { kExisting = 0, kGithub, kPeer, kArchive };

    explicit SetupDialog(QWidget* parent = nullptr);
    ~SetupDialog() override;

    // Profile file the takeover branch writes. Without it the platform user data
    // directory is used, which is where the application keeps its own profile.
    void setProfileFile(const QString& path);
    // The application commits and activates a candidate before setup publishes it.
    // Standalone dialogs retain the atomic ProfileStore fallback.
    void setProfileCommitter(std::function<bool(const Profile&, QString*)> committer);
    void setConnectionCoordinator(NativeConnectionCoordinator* coordinator);
    void done(int result) override;

    // Exposed for the interactive check run and inline source cards.
    void selectBranch(int branch);
    void openSourceSelection();
    void openBranchConfig(int branch);
    // Presents the wizard as a centered rounded sheet inside `hostWindow` (no separate OS window).
    int execInWindow(QWidget* hostWindow);
    int branch() const { return m_branch; }
    void setFolderPath(const QString& path);
    QString folderPath() const;
    QString archiveFilePath() const;
    void beginDetection();
    // Runs the field validation exactly like the next button does.
    bool attemptDetection();
    // True while a detection session is active: the tree is still being scanned,
    // or the scan finished and its result has not been reviewed yet. A cancelled
    // session stops immediately: the scan stops at the next directory boundary
    // and its result is discarded.
    bool detectionRunning() const;
    // True only while the worker really walks the directory tree. The check run
    // uses it to tell a finished scan from a cancelled one.
    bool detectionScanning() const;
    bool detectionCancelled() const { return m_cancelled; }
    bool hasFieldError() const;
    void cancelDetection();
    bool profileSaved() const { return m_profileSaved; }

    // Read-only detection result of the last finished scan.
    int scannedDirectoryCount() const { return static_cast<int>(m_scanned_directories); }
    int candidateCount() const { return static_cast<int>(m_candidates.size()); }
    // Relative path of the candidate selected as the active instance, empty when
    // the selected root itself is the tavern or no candidate was found.
    QString activeCandidateRelativePath() const;
    // Exactly the text the result step shows.
    QString detectionSummary() const { return m_summary; }
    // The profile the takeover branch would write; empty before detection.
    Profile currentProfile() const { return m_profile; }
    // Non empty when the last save attempt was refused.
    QString profileError() const { return m_profileError; }

signals:
    void completed(const QString& path);
    // Emitted after a profile was written, so the window can reload it.
    void profileStored(const stsync::desktop::Profile& profile);

private:
    enum class Session { kIdle, kScanning, kReview };
    enum StepIndex {
        kStepWelcome = 0,
        kStepPreferences = 1,
        kStepSource = 2,
        kStepConfig = 3,
        kStepProgress = 4,
        kStepResult = 5,
    };

    void buildWelcomeStep();
    void buildPreferencesStep();
    void buildSourceStep();
    void buildConfigStep();
    void buildProgressStep();
    void buildResultStep();
    void updateNavigation();
    void showSourceGuideIfNeeded(int branch);
    void onStepEntered(int stepIndex, quint64 seq);
    bool isReplaceMode() const { return m_replaceMode; }
    void switchToStep(int targetIndex);
    void nextStep();
    void previousStep();
    void validateAndDetect();
    void finishSetup();
    bool importFromPhone();
    bool importVerifiedPhone(const QString& requested, const QString& receiveRoot, QVector<NativeTaskRecord> records);
    QPointer<NativeConnectionCoordinator> m_connections;
    quint64 m_receiveGeneration{0};

    void startDetection(const QString& root);
    void pollDetection();
    void applyDetectionResult();
    void buildProfile();
    void refreshCandidateView();
    void setProgressText(const QString& text);
    void resetSummary();

    QStackedWidget* m_stack = nullptr;
    Label* m_titleLabel = nullptr;
    QWidget* m_stepIndicator = nullptr;
    Button* m_skipButton = nullptr;
    Button* m_backButton = nullptr;
    Button* m_nextButton = nullptr;
    SegmentedControl* m_prefThemeControl = nullptr;
    SegmentedControl* m_prefMirrorControl = nullptr;
    bool m_updatingPrefs = false;

    int m_branch = kExisting;
    QVector<QAbstractButton*> m_branchCards;

    // Existing folder branch.
    QLineEdit* m_existingPath = nullptr;
    FormField* m_existingField = nullptr;
    Switch* m_wholeSpace = nullptr;

    // Download branch. Successful setup hands off to the real install plan.
    QLineEdit* m_githubPath = nullptr;
    FormField* m_githubField = nullptr;
    QComboBox* m_sourceBox = nullptr;
    QLineEdit* m_githubMirror = nullptr;
    FormField* m_githubMirrorField = nullptr;

    // Receive branch: authenticated staging followed by a separate import.
    QLineEdit* m_peerPath = nullptr;
    FormField* m_peerPathField = nullptr;
    StatusPill* m_peerPill = nullptr;
    bool m_receivedFromPeer{false};

    // Archive branch: .stsync.zip backup package import.
    QLineEdit* m_archiveFile = nullptr;
    FormField* m_archiveFileField = nullptr;
    Label* m_archiveMeta = nullptr;
    QLineEdit* m_archivePath = nullptr;
    FormField* m_archivePathField = nullptr;
    ArchiveManifestInfo m_archiveInfo;

    // Detection.
    Session m_session = Session::kIdle;
    bool m_cancelled = false;
    QProgressBar* m_progressBar = nullptr;
    QLabel* m_progressLabel = nullptr;
    Button* m_cancelButton = nullptr;
    QTimer* m_pollTimer = nullptr;
    std::shared_ptr<SetupDetectionRun> m_run;
    std::thread m_worker;

    // Result of the last scan, filled by applyDetectionResult().
    std::vector<core::TavernCandidate> m_candidates;
    core::DetectionResult m_detection;
    std::size_t m_scanned_directories = 0;
    std::size_t m_file_count = 0;
    std::size_t m_byte_count = 0;
    std::size_t m_unreadable_count = 0;
    std::size_t m_skipped_directories = 0;
    bool m_root_readable = true;
    int m_selected_candidate = 0;
    QString m_summary;
    QString m_detectionError;
    QString m_profileFile;
    std::function<bool(const Profile&, QString*)> m_profileCommitter;

    QComboBox* m_candidateBox = nullptr;
    FormField* m_candidateField = nullptr;
    Label* m_resultHeadline = nullptr;
    Label* m_resultPathValue = nullptr;
    Label* m_resultMetaValue = nullptr;
    Button* m_resultDetailsToggle = nullptr;
    SelectableText* m_resultText = nullptr;
    Label* m_resultError = nullptr;
    Profile m_profile;
    QString m_profileError;
    bool m_profileSaved = false;
    bool m_replaceMode = false;
    bool m_embeddedInSheet = false;
    quint64 m_stepTransitionSeq = 0;
};

}  // namespace stsync::desktop
