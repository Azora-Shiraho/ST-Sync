#pragma once

#include <QDialog>

#include <atomic>
#include <memory>
#include <map>
#include <optional>
#include <thread>
#include <vector>

#include "engine/deploy_gate.hpp"
#include "engine/profile.hpp"
#include "runtime/native_task_store.hpp"
#include "stsync/material/settings_merge.hpp"

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QProgressBar;

namespace stsync::desktop {
class Button;
class TavernRunner;
struct TavernStatus;

// Reviews one verified receive task against the active Tavern data root and
// invokes the existing deployment gate and transaction controller.
class NativeDeploymentDialog : public QDialog {
public:
    NativeDeploymentDialog(QString identity_path, QString peer, QString device_name,
                           QString staging_root, NativeTaskStore* tasks, Profile profile,
                           TavernRunner* runner, QWidget* parent = nullptr);
    ~NativeDeploymentDialog() override;

private:
    struct RuntimeSnapshot;

    void reloadTasks();
    void chooseTargetRoot();
    void chooseForkTarget();
    void pauseForDeployment();
    void refreshPreview();
    void refreshRuntimeSnapshot();
    void updateRuntimeSnapshot(const TavernStatus& status);
    void confirmSavedMaterials();
    bool selectedTask(NativeTaskRecord* record) const;
    bool buildGateInput(const NativeTaskRecord& record, DeployGateInput* input,
                        QString* failure) const;
    bool prepareGroupInputs(const NativeTaskRecord& record, const DeployGateInput& input,
                            QString* failure);
    bool prepareSettingsMerge(const NativeTaskRecord& record, DeployGateInput* input,
                              QString* failure);
    QString targetRootFor(const NativeTaskRecord& record, bool* associated) const;
    QString mappingSettingPrefix(const NativeTaskRecord& record) const;
    std::string baselineScopeFor(const NativeTaskRecord& record) const;
    void deploySelected();
    void recoverSelected();
    void finishDeployment(const QString& task_id, const QString& detail, bool success,
                          bool cancelled, const QString& technical_detail = QString(),
                          const QString& recovery_attempt_id = QString());
    void setTechnicalDetails(const QString& detail);
    void setBusy(bool busy);
    bool rotatePortAndRestart(QString* detail);

    QString m_identity_path;
    QString m_peer;
    QString m_device_name;
    QString m_staging_root;
    QString m_material_root;
    QString m_instance_id;
    QString m_data_root;
    QString m_instance_label;
    NativeTaskStore* m_tasks{nullptr};
    Profile m_profile;
    TavernRunner* m_runner{nullptr};

    QComboBox* m_task_selector{nullptr};
    QLabel* m_task_summary{nullptr};
    QLabel* m_target_summary{nullptr};
    QLabel* m_existing_summary{nullptr};
    QLabel* m_runtime_summary{nullptr};
    QLabel* m_gate_summary{nullptr};
    QCheckBox* m_diagnostics_toggle{nullptr};
    QPlainTextEdit* m_diagnostics_text{nullptr};
    QCheckBox* m_saved_confirmation{nullptr};
    QCheckBox* m_closed_pages_confirmation{nullptr};
    QCheckBox* m_backup_confirmation{nullptr};
    QComboBox* m_settings_field_selector{nullptr};
    Button* m_settings_keep_target{nullptr};
    Button* m_settings_use_incoming{nullptr};
    QProgressBar* m_progress{nullptr};
    Button* m_choose_target{nullptr};
    Button* m_fork_target{nullptr};
    Button* m_pause_service{nullptr};
    Button* m_check_gate{nullptr};
    Button* m_deploy{nullptr};
    Button* m_recover{nullptr};
    Button* m_cancel{nullptr};

    std::shared_ptr<RuntimeSnapshot> m_runtime_snapshot;
    std::atomic<bool> m_cancel_requested{false};
    std::thread m_worker;
    std::thread m_save_check_worker;
    std::atomic<bool> m_save_check_cancelled{false};
    bool m_save_checking{false};
    QString m_save_receipt_id;
    QString m_save_confirmed_utc;
    QString m_selected_target_root;
    QString m_target_file;
    QString m_fork_relative_path;
    QString m_selected_task_id;
    QString m_technical_details;
    std::optional<DeployGateInput> m_current_gate_input;
    DeployGateResult m_current_gate;
    bool m_target_exists{false};
    bool m_target_invalid{false};
    bool m_target_conflict{false};
    bool m_group_bundle_mode{false};
    std::vector<DeployGateInput> m_group_gate_inputs;
    std::map<std::string, material::SettingsSide> m_settings_resolutions;
    std::vector<material::SettingsConflict> m_settings_conflicts;
    QString m_settings_resolution_task;
    QString m_settings_resolution_target_digest;
    bool m_settings_merge_ready{false};
    bool m_task_already_deployed{false};
    bool m_task_recovery_blocked{false};
    QString m_recovery_task_id;
    bool m_busy{false};
    bool m_pause_transition_expected{false};
    bool m_restart_after_deploy{false};
};
}  // namespace stsync::desktop
