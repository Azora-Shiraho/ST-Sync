#pragma once

#include <QDialog>
#include <QString>
#include <QVector>

#include <cstddef>
#include <memory>
#include <thread>
#include <vector>

#include "app/icons.hpp"
#include "engine/directory_scan.hpp"
#include "engine/profile.hpp"
#include "widgets/primitives.hpp"

class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QStackedWidget;
class QTimer;

namespace stsync::desktop {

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
// A validated profile is submitted to the owning window for recovery and atomic
// persistence. Setup completes only after that owner confirms the same request.
// Every failure is shown next to the field it belongs to.
class SetupDialog : public QDialog {
    Q_OBJECT

public:
    enum Branch { kExisting = 0, kGithub, kPeer };

    explicit SetupDialog(QWidget* parent = nullptr);
    ~SetupDialog() override;

    // Profile file used to read existing metadata. The owning window alone
    // persists a candidate after its recovery coordinator permits the commit.
    void setProfileFile(const QString& path);

    // Exposed for the interactive check run.
    void selectBranch(int branch);
    int branch() const { return m_branch; }
    void setFolderPath(const QString& path);
    QString folderPath() const;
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
    bool profileCommitPending(quint64 generation) const {
        return m_profileCommitPending && generation == m_profileCommitGeneration;
    }
    // The coordinator must check the request before committing and echo its
    // generation. Cancelled, superseded and repeated confirmations are ignored.
    void confirmProfileCommit(quint64 generation, bool success,
                              const QString& error = QString());
    void done(int result) override;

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
    void profileCommitRequested(const stsync::desktop::Profile& profile, quint64 generation);
    void profileCommitCancelled(quint64 generation);
    // Notification only: the coordinator has already persisted this profile.
    void profileStored(const stsync::desktop::Profile& profile);

private:
    enum class Session { kIdle, kScanning, kReview };

    void buildSourceStep();
    void buildConfigStep();
    void buildProgressStep();
    void buildResultStep();
    void updateNavigation();
    void nextStep();
    void previousStep();
    void validateAndDetect();
    void finishSetup();
    bool importFromPhone();

    void startDetection(const QString& root);
    void pollDetection();
    void applyDetectionResult();
    void buildProfile();
    void refreshCandidateView();
    void setProgressText(const QString& text);
    void resetSummary();

    QStackedWidget* m_stack = nullptr;
    QLabel* m_stepLabel = nullptr;
    Button* m_backButton = nullptr;
    Button* m_nextButton = nullptr;

    int m_branch = kExisting;
    QVector<Button*> m_branchCards;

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

    QComboBox* m_candidateBox = nullptr;
    FormField* m_candidateField = nullptr;
    SelectableText* m_resultText = nullptr;
    Label* m_resultError = nullptr;
    Profile m_profile;
    QString m_profileError;
    bool m_profileSaved = false;
    bool m_profileCommitPending = false;
    quint64 m_profileCommitGeneration = 0;
    Profile m_pendingProfile;
    bool m_pendingReceivedFromPeer = false;
};

}  // namespace stsync::desktop
