#pragma once

#include <QDialog>
#include <QString>

#include "app/icons.hpp"
#include "widgets/primitives.hpp"

class QComboBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QStackedWidget;
class QTimer;

namespace stsync::desktop {

// First-run setup: existing folder, GitHub download or receive from the other
// end. Each branch validates its own fields next to the field, keeps a visible
// progress and cancel entry while detecting, and only stores the profile after
// the directory check succeeds.
class SetupDialog : public QDialog {
    Q_OBJECT

public:
    enum Branch { kExisting = 0, kGithub, kPeer };

    explicit SetupDialog(QWidget* parent = nullptr);

    // Exposed for the interactive check run.
    void selectBranch(int branch);
    int branch() const { return m_branch; }
    void setFolderPath(const QString& path);
    QString folderPath() const;
    void beginDetection();
    // Runs the field validation exactly like the next button does.
    bool attemptDetection();
    bool detectionRunning() const;
    bool hasFieldError() const;
    void cancelDetection();
    bool profileSaved() const { return m_profileSaved; }

signals:
    void completed(const QString& path);

private:
    void buildSourceStep();
    void buildConfigStep();
    void buildProgressStep();
    void buildResultStep();
    void updateNavigation();
    void nextStep();
    void previousStep();
    void validateAndDetect();
    void advanceDetection();
    void finishSetup();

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

    // GitHub branch.
    QLineEdit* m_githubPath = nullptr;
    FormField* m_githubField = nullptr;
    QComboBox* m_sourceBox = nullptr;
    Switch* m_launcherSwitch = nullptr;

    // Peer branch.
    QLineEdit* m_peerAddress = nullptr;
    FormField* m_peerField = nullptr;
    QLineEdit* m_peerPath = nullptr;
    FormField* m_peerPathField = nullptr;
    Switch* m_prepareRuntime = nullptr;

    // Detection.
    QProgressBar* m_progressBar = nullptr;
    QLabel* m_progressLabel = nullptr;
    Button* m_cancelButton = nullptr;
    QTimer* m_timer = nullptr;
    int m_progressValue = 0;
    QStringList m_detectionLog;

    SelectableText* m_resultText = nullptr;
    bool m_profileSaved = false;
};

}  // namespace stsync::desktop