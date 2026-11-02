#include "pages/native_deployment_dialog.hpp"
#include "runtime/verification_policy.hpp"

#include <QCheckBox>
#include <QByteArrayView>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QDirIterator>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonParseError>
#include <QMetaObject>
#include <QProgressBar>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QScrollArea>
#include <QJsonDocument>
#include <QJsonObject>
#include <QFile>
#include <QHostAddress>
#include <QSaveFile>
#include <QStringList>
#include <QSettings>
#include <QTcpServer>
#include <QTimer>
#include <QVBoxLayout>
#include <QUuid>

#include <mutex>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <optional>

#include "app/theme.hpp"
#include "engine/baseline_store.hpp"
#include "engine/tavern_content.hpp"
#include "engine/toolchain.hpp"
#include "runtime/deployment_controller.hpp"
#include "runtime/native_identity.hpp"
#include "runtime/tavern_runner.hpp"
#include "runtime/tavern_card.hpp"
#include "stsync/material/group_bundle.hpp"
#include "widgets/primitives.hpp"

namespace stsync::desktop {
namespace {

QString from_utf8(const std::string& value) {
    return value.empty() ? QString{} : QString::fromUtf8(value.data(), static_cast<int>(value.size()));
}

QString phase_label(DeployInstancePhase phase) {
    switch (phase) {
        case DeployInstancePhase::kUnconfigured: return QStringLiteral("未配置");
        case DeployInstancePhase::kPreparing: return QStringLiteral("准备中");
        case DeployInstancePhase::kStopped: return QStringLiteral("已停止");
        case DeployInstancePhase::kStarting: return QStringLiteral("启动中");
        case DeployInstancePhase::kRunning: return QStringLiteral("运行中");
        case DeployInstancePhase::kMaintenancePaused: return QStringLiteral("维护暂停");
        case DeployInstancePhase::kStopping: return QStringLiteral("停止中");
        case DeployInstancePhase::kFaulted: return QStringLiteral("故障");
        case DeployInstancePhase::kHostUnavailable: return QStringLiteral("运行环境不可用");
    }
    return QStringLiteral("未知");
}

QString deployment_status_label(DeploymentStatus status) {
    switch (status) {
        case DeploymentStatus::kDeployed: return QStringLiteral("已写入并复验");
        case DeploymentStatus::kAlreadyDeployed: return QStringLiteral("此前已完成");
        case DeploymentStatus::kBlocked: return QStringLiteral("安全检查阻止写入");
        case DeploymentStatus::kFailed: return QStringLiteral("写入失败");
        case DeploymentStatus::kAborted: return QStringLiteral("已中断，等待恢复核对");
        case DeploymentStatus::kNeedsRecovery: return QStringLiteral("需要恢复核对");
        case DeploymentStatus::kConflict: return QStringLiteral("任务内容冲突");
        case DeploymentStatus::kRecovered: return QStringLiteral("恢复核对完成");
    }
    return QStringLiteral("状态未知");
}

DeployInstancePhase to_deploy_phase(InstanceState state) {
    switch (state) {
        case InstanceState::kUnconfigured: return DeployInstancePhase::kUnconfigured;
        case InstanceState::kPreparing: return DeployInstancePhase::kPreparing;
        case InstanceState::kStopped: return DeployInstancePhase::kStopped;
        case InstanceState::kStarting: return DeployInstancePhase::kStarting;
        case InstanceState::kRunning: return DeployInstancePhase::kRunning;
        case InstanceState::kMaintenancePaused: return DeployInstancePhase::kMaintenancePaused;
        case InstanceState::kStopping: return DeployInstancePhase::kStopping;
        case InstanceState::kFaulted: return DeployInstancePhase::kFaulted;
        case InstanceState::kHostUnavailable: return DeployInstancePhase::kHostUnavailable;
    }
    return DeployInstancePhase::kUnconfigured;
}

InstanceSnapshot read_instance_snapshot(TavernRunner* runner,
                                        const TavernStatus* reported_status = nullptr) {
    InstanceSnapshot result;
    if (runner == nullptr) return result;
    const TavernStatus status = reported_status != nullptr ? *reported_status : runner->status();
    result.phase = to_deploy_phase(status.state);
    result.process_live = status.process_live;
    result.service_reachable = status.service_reachable;
    result.generation = status.generation;
    result.intent_version = status.intent_version;
    result.intent = runner->intent().intent;
    result.detail = status.detail;
    return result;
}

bool has_symlink_below(const QString& root, const QString& directory) {
    const QString base = QDir::cleanPath(QFileInfo(root).absoluteFilePath());
    const QString path = QDir::cleanPath(QFileInfo(directory).absoluteFilePath());
    const QString relative = QDir(base).relativeFilePath(path);
    if (relative == QLatin1String("..") || relative.startsWith(QStringLiteral("../")) ||
        QDir::isAbsolutePath(relative) || QFileInfo(base).isSymLink()) {
        return true;
    }
    QString current = base;
    for (const QString& component : relative.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        current = QDir(current).filePath(component);
        if (QFileInfo(current).isSymLink()) return true;
    }
    return false;
}

bool user_data_directory(const QString& data_root, const QString& target,
                         QString* user_id) {
    const QString canonical_root = QFileInfo(data_root).canonicalFilePath();
    const QString canonical_target = QFileInfo(target).canonicalFilePath();
    if (canonical_root.isEmpty() || canonical_target.isEmpty() ||
        has_symlink_below(canonical_root, canonical_target)) {
        return false;
    }
    const QString relative = QDir(canonical_root).relativeFilePath(canonical_target);
    const QStringList parts = relative.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (parts.size() != 1) return false;
    const QFileInfo user_info(canonical_target);
    const bool has_user_data =
        QFileInfo(QDir(canonical_target).filePath(QStringLiteral("settings.json"))).isFile() ||
        QFileInfo(QDir(canonical_target).filePath(QStringLiteral("characters"))).isDir() ||
        QFileInfo(QDir(canonical_target).filePath(QStringLiteral("chats"))).isDir();
    if (!user_info.isDir() || !has_user_data ||
        has_symlink_below(canonical_root, canonical_target)) {
        return false;
    }
    if (user_id != nullptr) *user_id = parts.at(0);
    return true;
}

bool is_chat_path(const QString& relative_path) {
    const QStringList parts = relative_path.split(QLatin1Char('/'), Qt::KeepEmptyParts);
    return parts.size() >= 3 && parts.first() == QLatin1String("chats") &&
           relative_path.endsWith(QStringLiteral(".jsonl"), Qt::CaseInsensitive);
}

bool is_group_chat_path(const QString& relative_path) {
    const QStringList parts = relative_path.split(QLatin1Char('/'), Qt::KeepEmptyParts);
    return parts.size() == 2 && parts.first() == QLatin1String("group chats") &&
           parts.last().endsWith(QStringLiteral(".jsonl"), Qt::CaseInsensitive);
}

bool valid_group_json(const QString& path, QString* reason) {
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly)) {
        if (reason != nullptr) *reason = QStringLiteral("无法读取群组定义。");
        return false;
    }
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(input.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        if (reason != nullptr) *reason = QStringLiteral("群组定义不是有效的 JSON 对象。");
        return false;
    }
    return true;
}

bool valid_settings_json(const QString& path, QString* reason) {
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly) || input.size() > 64LL * 1024 * 1024) {
        if (reason != nullptr) *reason = QStringLiteral("设置文件无法读取或超过 64 MB。");
        return false;
    }
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(input.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        if (reason != nullptr) *reason = QStringLiteral("设置文件不是有效的 JSON 对象。");
        return false;
    }
    return true;
}

bool valid_chat_jsonl(const QString& path, QString* reason) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (reason != nullptr) *reason = QStringLiteral("无法读取聊天文件。");
        return false;
    }
    constexpr qint64 kMaximumLineBytes = 16LL * 1024 * 1024;
    quint64 records = 0;
    while (!file.atEnd()) {
        QByteArray line = file.readLine(kMaximumLineBytes + 2);
        if (line.size() > kMaximumLineBytes + 1 && !line.endsWith('\n')) {
            if (reason != nullptr) *reason = QStringLiteral("聊天记录中有单行超过 16 MB。");
            return false;
        }
        if (line.endsWith('\n')) line.chop(1);
        if (line.endsWith('\r')) line.chop(1);
        if (line.trimmed().isEmpty()) continue;
        QJsonParseError parse_error{};
        const QJsonDocument document = QJsonDocument::fromJson(line, &parse_error);
        if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
            if (reason != nullptr) {
                *reason = QStringLiteral("聊天文件包含无效 JSON 记录（第 %1 行）。")
                              .arg(records + 1);
            }
            return false;
        }
        if (++records > 1000000) {
            if (reason != nullptr) *reason = QStringLiteral("聊天记录超过支持的条目数。");
            return false;
        }
    }
    if (file.error() != QFileDevice::NoError) {
        if (reason != nullptr) *reason = QStringLiteral("读取聊天文件时发生错误。");
        return false;
    }
    if (records == 0) {
        if (reason != nullptr) *reason = QStringLiteral("聊天文件没有有效记录。");
        return false;
    }
    return true;
}

bool valid_worldbook_json(const QString& path, QString* reason) {
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly)) {
        if (reason != nullptr) *reason = QStringLiteral("无法读取世界书文件。");
        return false;
    }
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(input.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        if (reason != nullptr) *reason = QStringLiteral("世界书不是有效的 JSON 对象。");
        return false;
    }
    return true;
}

bool valid_structured_material_json(const QString& path, QString* reason) {
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly) || input.size() > 64LL * 1024 * 1024) {
        if (reason != nullptr) *reason = QStringLiteral("预设文件无法读取或超过 64 MB。");
        return false;
    }
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(input.readAll(), &error);
    if (error.error != QJsonParseError::NoError ||
        (!document.isObject() && !document.isArray())) {
        if (reason != nullptr) *reason = QStringLiteral("预设文件不是有效的 JSON 对象或数组。");
        return false;
    }
    return true;
}

bool update_config_port(const QString& data_root, quint16 port, QString* reason) {
    const QString config_path = QDir(data_root).filePath(QStringLiteral("config.yaml"));
    QFile input(config_path);
    if (QFileInfo(config_path).isSymLink() || !input.open(QIODevice::ReadOnly)) {
        if (reason != nullptr) *reason = QStringLiteral("无法安全读取酒馆运行配置。");
        return false;
    }
    QByteArray content = input.readAll();
    if (input.error() != QFileDevice::NoError) {
        if (reason != nullptr) *reason = QStringLiteral("酒馆运行配置读取不完整。");
        return false;
    }
    input.close();
    QList<QByteArray> lines = content.split('\n');
    bool replaced = false;
    for (QByteArray& line : lines) {
        if (!line.startsWith("port:")) continue;
        qsizetype value_start = 5;
        while (value_start < line.size() && (line.at(value_start) == ' ' || line.at(value_start) == '\t')) {
            ++value_start;
        }
        qsizetype value_end = value_start;
        while (value_end < line.size() && line.at(value_end) >= '0' && line.at(value_end) <= '9') {
            ++value_end;
        }
        if (value_end == value_start) continue;
        line.replace(value_start, value_end - value_start, QByteArray::number(port));
        replaced = true;
        break;
    }
    if (!replaced) lines.prepend(QByteArray("port: ") + QByteArray::number(port));
    const bool ended_with_newline = content.endsWith('\n');
    content = lines.join('\n');
    if (ended_with_newline && !content.endsWith('\n')) content.append('\n');
    QSaveFile output(config_path);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly) || output.write(content) != content.size() ||
        !output.commit()) {
        if (reason != nullptr) *reason = QStringLiteral("无法安全保存新的酒馆端口。");
        return false;
    }
    return true;
}

bool can_bind_loopback_port(quint16 port) {
    if (!verification::network_allowed()) return false;
    QTcpServer reservation;
    if (!reservation.listen(QHostAddress::LocalHost, port)) return false;
    reservation.close();
    return true;
}

QString pretty_size(quint64 bytes) {
    const double value = static_cast<double>(bytes);
    if (value >= 1024.0 * 1024.0) {
        return QStringLiteral("%1 MB").arg(value / (1024.0 * 1024.0), 0, 'f', 1);
    }
    if (value >= 1024.0) {
        return QStringLiteral("%1 KB").arg(value / 1024.0, 0, 'f', 1);
    }
    return QStringLiteral("%1 字节").arg(bytes);
}

QString settings_baseline_path(const QString& material_root, const std::string& scope) {
    QByteArray identity = QByteArray::fromStdString(scope);
    identity.append('\0');
    identity.append("settings.json");
    const QString key = QString::fromLatin1(
        QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex());
    return QDir(material_root).filePath(
        QStringLiteral(".stsync/material-baselines/settings/%1.json").arg(key));
}

struct FileFingerprint {
    quint64 size_bytes{0};
    QString sha256;
};

std::optional<FileFingerprint> fingerprint_file(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return std::nullopt;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file)) return std::nullopt;
    return FileFingerprint{static_cast<quint64>(file.size()),
                           QString::fromLatin1(hash.result().toHex())};
}

std::optional<QString> user_material_fingerprint(const QString& root) {
    const QString canonical_root = QFileInfo(root).canonicalFilePath();
    if (canonical_root.isEmpty() || QFileInfo(canonical_root).isSymLink()) return std::nullopt;
    QStringList paths;
    QDirIterator iterator(canonical_root,
                          QDir::Files | QDir::Dirs | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                          QDirIterator::Subdirectories);
    while (iterator.hasNext()) {
        const QString path = iterator.next();
        const QFileInfo info(path);
        if (info.isSymLink() || !info.isFile()) continue;
        const QString canonical = info.canonicalFilePath();
        const QString relative = QDir(canonical_root).relativeFilePath(canonical);
        if (canonical.isEmpty() || relative == QLatin1String("..") ||
            relative.startsWith(QStringLiteral("../")) || QDir::isAbsolutePath(relative)) {
            return std::nullopt;
        }
        paths.push_back(path);
        if (paths.size() > 50000) return std::nullopt;
    }
    std::sort(paths.begin(), paths.end());
    QCryptographicHash tree(QCryptographicHash::Sha256);
    quint64 total_bytes = 0;
    for (const QString& path : paths) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return std::nullopt;
        const QString relative = QDir(canonical_root).relativeFilePath(path);
        tree.addData(relative.toUtf8());
        tree.addData(QByteArrayView("\0", 1));
        QCryptographicHash content(QCryptographicHash::Sha256);
        while (!file.atEnd()) {
            const QByteArray chunk = file.read(1 << 20);
            if (chunk.isEmpty() && file.error() != QFile::NoError) return std::nullopt;
            content.addData(chunk);
            total_bytes += static_cast<quint64>(chunk.size());
            if (total_bytes > 64ULL * 1024 * 1024 * 1024) return std::nullopt;
        }
        tree.addData(content.result());
        file.close();
    }
    return QString::fromLatin1(tree.result().toHex());
}

std::optional<DeploymentReceipt> latest_deployment_for(const std::filesystem::path& root,
                                                       const std::string& source_task_id,
                                                       const std::string& scope_id = {}) {
    std::optional<DeploymentReceipt> latest;
    for (const std::filesystem::path& path : deployment_receipts(root)) {
        const auto receipt = load_deployment_receipt(root, path.stem().string());
        if (!receipt) continue;
        const std::string source = receipt->source_task_id.empty() ? receipt->task_id
                                                                   : receipt->source_task_id;
        if (source != source_task_id) continue;
        if (!scope_id.empty() && receipt->scope_id != scope_id) continue;
        if (!latest || receipt->started_utc > latest->started_utc) latest = receipt;
    }
    return latest;
}

std::string next_deployment_attempt_id(const std::filesystem::path& root,
                                       const std::string& source_task_id) {
    bool has_attempt = false;
    unsigned latest_sequence = 0;
    const std::string prefix = source_task_id + ".deploy-";
    for (const std::filesystem::path& path : deployment_receipts(root)) {
        const auto receipt = load_deployment_receipt(root, path.stem().string());
        if (!receipt) continue;
        const std::string source = receipt->source_task_id.empty() ? receipt->task_id
                                                                   : receipt->source_task_id;
        if (source != source_task_id) continue;
        has_attempt = true;
        if (!receipt->task_id.starts_with(prefix)) continue;
        try {
            latest_sequence = std::max(latest_sequence,
                static_cast<unsigned>(std::stoul(receipt->task_id.substr(prefix.size()))));
        } catch (...) {
        }
    }
    if (!has_attempt) return source_task_id;
    return prefix + QStringLiteral("%1").arg(latest_sequence + 1, 6, 10, QLatin1Char('0')).toStdString();
}

}  // namespace

struct NativeDeploymentDialog::RuntimeSnapshot {
    std::mutex mutex;
    InstanceSnapshot value;
};

NativeDeploymentDialog::NativeDeploymentDialog(QString identity_path, QString peer,
                                               QString device_name, QString staging_root,
                                               NativeTaskStore* tasks, Profile profile,
                                               TavernRunner* runner, QWidget* parent)
    : QDialog(parent),
      m_identity_path(std::move(identity_path)),
      m_peer(std::move(peer)),
      m_device_name(std::move(device_name)),
      m_staging_root(std::move(staging_root)),
      m_tasks(tasks),
      m_profile(std::move(profile)),
      m_runner(runner),
      m_runtime_snapshot(std::make_shared<RuntimeSnapshot>()) {
    setObjectName(QStringLiteral("nativeDeploymentDialog"));
    setWindowTitle(QStringLiteral("同步接收资料"));
    setModal(true);

    const Theme& theme = Theme::instance();
    const ThemeTokens& tokens = theme.tokens();
    resize(theme.scaled(760.0), theme.scaled(680.0));
    m_material_root = from_utf8(m_profile.data_space_root);
    if (const TavernInstance* instance = m_profile.active_instance()) {
        m_instance_id = from_utf8(instance->instance_id);
        m_instance_label = from_utf8(instance->display_name);
        if (!m_profile.data_space_root.empty() && !instance->data_relative_path.empty()) {
            m_data_root = from_utf8(resolve_relative(m_profile.data_space_root,
                                                     instance->data_relative_path));
        }
    }
    const QString canonical_space = QFileInfo(m_material_root).canonicalFilePath();
    const QString canonical_data = QFileInfo(m_data_root).canonicalFilePath();
    if (!canonical_space.isEmpty()) m_material_root = canonical_space;
    if (!canonical_data.isEmpty()) m_data_root = canonical_data;

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(theme.scaled(tokens.spaceLg), theme.scaled(tokens.spaceLg),
                              theme.scaled(tokens.spaceLg), theme.scaled(tokens.spaceMd));
    outer->setSpacing(theme.scaled(tokens.spaceMd));
    outer->addWidget(new Label(QStringLiteral("同步接收资料"), TextRole::kTitle, this));

    auto* scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("nativeDeploymentScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget(scroll);
    content->setObjectName(QStringLiteral("nativeDeploymentContent"));
    auto* body = new QVBoxLayout(content);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(theme.scaled(tokens.spaceMd));

    auto* description = new Label(
        QStringLiteral("来自“%1”的文件会先留在暂存区。核对目标后，电脑会备份同名文件、写入并重新校验。")
            .arg(m_device_name.isEmpty() ? QStringLiteral("已允许设备") : m_device_name),
        TextRole::kBody, this);
    description->setWordWrap(true);
    body->addWidget(description);

    auto* task_form = new QFormLayout();
    task_form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_task_selector = new QComboBox(this);
    m_task_selector->setObjectName(QStringLiteral("nativeDeploymentTask"));
    m_task_selector->setAccessibleName(QStringLiteral("选择已校验的接收文件"));
    task_form->addRow(QStringLiteral("接收文件"), m_task_selector);
    body->addLayout(task_form);

    m_task_summary = new Label(QString(), TextRole::kSecondary, this);
    m_task_summary->setObjectName(QStringLiteral("nativeDeploymentTaskSummary"));
    m_task_summary->setWordWrap(true);
    body->addWidget(m_task_summary);

    auto* target_row = new QHBoxLayout();
    auto* target_column = new QVBoxLayout();
    target_column->setContentsMargins(0, 0, 0, 0);
    target_column->addWidget(new Label(QStringLiteral("酒馆用户资料"), TextRole::kCaption, this));
    m_target_summary = new Label(QStringLiteral("尚未建立资料映射。"), TextRole::kBody, this);
    m_target_summary->setObjectName(QStringLiteral("nativeDeploymentTarget"));
    m_target_summary->setWordWrap(true);
    target_column->addWidget(m_target_summary);
    target_row->addLayout(target_column, 1);
    m_choose_target = new Button(QStringLiteral("选择用户资料"), this);
    m_choose_target->setObjectName(QStringLiteral("nativeDeploymentChooseTarget"));
    m_choose_target->setVariant(Button::Variant::kSecondary);
    target_row->addWidget(m_choose_target, 0, Qt::AlignVCenter);
    body->addLayout(target_row);
    m_fork_target = new Button(QStringLiteral("保留完整副本"), this);
    m_fork_target->setObjectName(QStringLiteral("nativeDeploymentFork"));
    m_fork_target->setVariant(Button::Variant::kSecondary);
    m_fork_target->hide();
    body->addWidget(m_fork_target, 0, Qt::AlignLeft);

    m_existing_summary = new Label(QString(), TextRole::kBody, this);
    m_existing_summary->setObjectName(QStringLiteral("nativeDeploymentExisting"));
    m_existing_summary->setWordWrap(true);
    body->addWidget(m_existing_summary);
    auto* settings_choices = new QHBoxLayout();
    m_settings_field_selector = new QComboBox(this);
    m_settings_field_selector->setObjectName(QStringLiteral("nativeSettingsConflictField"));
    m_settings_field_selector->setAccessibleName(QStringLiteral("选择需要裁决的设置字段"));
    settings_choices->addWidget(m_settings_field_selector, 1);
    m_settings_keep_target = new Button(QStringLiteral("保留此设备"), this);
    m_settings_keep_target->setObjectName(QStringLiteral("nativeSettingsKeepTarget"));
    m_settings_keep_target->setVariant(Button::Variant::kSecondary);
    settings_choices->addWidget(m_settings_keep_target);
    m_settings_use_incoming = new Button(QStringLiteral("采用接收内容"), this);
    m_settings_use_incoming->setObjectName(QStringLiteral("nativeSettingsUseIncoming"));
    m_settings_use_incoming->setVariant(Button::Variant::kSecondary);
    settings_choices->addWidget(m_settings_use_incoming);
    m_settings_field_selector->hide();
    m_settings_keep_target->hide();
    m_settings_use_incoming->hide();
    body->addLayout(settings_choices);
    m_backup_confirmation = new QCheckBox(
        QStringLiteral("我已核对同名内容，并确认先备份后替换"), this);
    m_backup_confirmation->setObjectName(QStringLiteral("nativeDeploymentBackupConfirmation"));
    body->addWidget(m_backup_confirmation);

    auto* consistency = new Card(this);
    consistency->body()->addWidget(new SectionHeader(
        QStringLiteral("酒馆保存与运行状态"),
        QStringLiteral("写入前需保存资料、关闭页面并暂停酒馆"), nullptr, consistency));
    consistency->body()->addWidget(new Divider(consistency));
    m_runtime_summary = new Label(QStringLiteral("正在读取酒馆状态…"), TextRole::kBody,
                                  consistency);
    m_runtime_summary->setObjectName(QStringLiteral("nativeDeploymentRuntime"));
    m_runtime_summary->setWordWrap(true);
    consistency->body()->addWidget(m_runtime_summary);
    m_saved_confirmation = new QCheckBox(
        QStringLiteral("我已在酒馆中保存当前用户资料"), consistency);
    m_saved_confirmation->setObjectName(QStringLiteral("nativeDeploymentSaved"));
    consistency->body()->addWidget(m_saved_confirmation);
    m_closed_pages_confirmation = new QCheckBox(
        QStringLiteral("我已关闭此用户的全部酒馆网页"), consistency);
    m_closed_pages_confirmation->setObjectName(QStringLiteral("nativeDeploymentPagesClosed"));
    consistency->body()->addWidget(m_closed_pages_confirmation);
    m_pause_service = new Button(QStringLiteral("保存后暂停酒馆"), consistency);
    m_pause_service->setObjectName(QStringLiteral("nativeDeploymentPause"));
    m_pause_service->setVariant(Button::Variant::kSecondary);
    consistency->body()->addWidget(m_pause_service);
    auto* save_scope = new Label(
        QStringLiteral("保存确认适用于本次资料写入；接收来源与准备程序依赖不受此条件影响。"),
        TextRole::kSecondary, consistency);
    save_scope->setWordWrap(true);
    consistency->body()->addWidget(save_scope);
    body->addWidget(consistency);

    m_gate_summary = new Label(QString(), TextRole::kBody, this);
    m_gate_summary->setObjectName(QStringLiteral("nativeDeploymentGate"));
    m_gate_summary->setWordWrap(true);
    m_gate_summary->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                            Qt::TextSelectableByKeyboard);
    body->addWidget(m_gate_summary);

    m_diagnostics_toggle = new QCheckBox(QStringLiteral("查看开发诊断"), this);
    m_diagnostics_toggle->setObjectName(QStringLiteral("nativeDeploymentDiagnosticsToggle"));
    m_diagnostics_toggle->hide();
    body->addWidget(m_diagnostics_toggle);
    m_diagnostics_text = new QPlainTextEdit(this);
    m_diagnostics_text->setObjectName(QStringLiteral("nativeDeploymentDiagnostics"));
    m_diagnostics_text->setReadOnly(true);
    m_diagnostics_text->setMaximumHeight(120);
    m_diagnostics_text->hide();
    body->addWidget(m_diagnostics_text);
    connect(m_diagnostics_toggle, &QCheckBox::toggled, this, [this](bool visible) {
        m_diagnostics_text->setVisible(visible && !m_technical_details.isEmpty());
    });

    m_progress = new QProgressBar(this);
    m_progress->setObjectName(QStringLiteral("nativeDeploymentProgress"));
    m_progress->setTextVisible(false);
    m_progress->setRange(0, 0);
    m_progress->hide();
    body->addWidget(m_progress);
    scroll->setWidget(content);
    outer->addWidget(scroll, 1);

    auto* footer = new QHBoxLayout();
    m_check_gate = new Button(QStringLiteral("重新检查"), this);
    m_check_gate->setObjectName(QStringLiteral("nativeDeploymentCheck"));
    m_check_gate->setVariant(Button::Variant::kSecondary);
    footer->addWidget(m_check_gate);
    m_recover = new Button(QStringLiteral("恢复上次写入"), this);
    m_recover->setObjectName(QStringLiteral("nativeDeploymentRecover"));
    m_recover->setVariant(Button::Variant::kSecondary);
    m_recover->hide();
    footer->addWidget(m_recover);
    footer->addStretch(1);
    m_cancel = new Button(QStringLiteral("关闭"), this);
    m_cancel->setObjectName(QStringLiteral("nativeDeploymentCancel"));
    m_cancel->setVariant(Button::Variant::kGhost);
    footer->addWidget(m_cancel);
    m_deploy = new Button(QStringLiteral("同步到酒馆"), this);
    m_deploy->setObjectName(QStringLiteral("nativeDeploymentStart"));
    m_deploy->setVariant(Button::Variant::kPrimary);
    footer->addWidget(m_deploy);
    outer->addLayout(footer);

    connect(m_task_selector, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        m_saved_confirmation->setChecked(false);
        m_closed_pages_confirmation->setChecked(false);
        m_backup_confirmation->setChecked(false);
        m_fork_relative_path.clear();
        m_save_receipt_id.clear();
        m_save_confirmed_utc.clear();
        refreshPreview();
    });
    connect(m_choose_target, &QAbstractButton::clicked, this,
            &NativeDeploymentDialog::chooseTargetRoot);
    connect(m_fork_target, &QAbstractButton::clicked, this,
            &NativeDeploymentDialog::chooseForkTarget);
    connect(m_pause_service, &QAbstractButton::clicked, this,
            &NativeDeploymentDialog::pauseForDeployment);
    connect(m_check_gate, &QAbstractButton::clicked, this,
            &NativeDeploymentDialog::refreshPreview);
    const auto update_save_receipt = [this] {
        m_save_receipt_id.clear();
        m_save_confirmed_utc.clear();
        if (!m_saved_confirmation->isChecked() || !m_closed_pages_confirmation->isChecked()) {
            m_save_check_cancelled.store(true);
            refreshPreview();
            return;
        }
        refreshRuntimeSnapshot();
        InstanceSnapshot state;
        {
            std::lock_guard<std::mutex> lock(m_runtime_snapshot->mutex);
            state = m_runtime_snapshot->value;
        }
        if (state.phase == DeployInstancePhase::kRunning ||
            state.phase == DeployInstancePhase::kStarting) {
            m_gate_summary->setText(
                QStringLiteral("保存和关闭页面后，选择“保存后暂停酒馆”继续核对。"));
            refreshPreview();
            return;
        }
        confirmSavedMaterials();
    };
    connect(m_saved_confirmation, &QCheckBox::toggled, this,
            [update_save_receipt](bool) { update_save_receipt(); });
    connect(m_closed_pages_confirmation, &QCheckBox::toggled, this,
            [update_save_receipt](bool) { update_save_receipt(); });
    connect(m_backup_confirmation, &QCheckBox::toggled, this,
            [this](bool) { refreshPreview(); });
    const auto resolve_settings = [this](material::SettingsSide side) {
        const std::string path = m_settings_field_selector->currentData().toString().toUtf8().toStdString();
        if (path.empty()) return;
        const auto current = fingerprint_file(m_target_file);
        if (!current) return;
        m_settings_resolutions[path] = side;
        m_settings_resolution_target_digest = current->sha256;
        refreshPreview();
    };
    connect(m_settings_keep_target, &QAbstractButton::clicked, this,
            [resolve_settings] { resolve_settings(material::SettingsSide::kTarget); });
    connect(m_settings_use_incoming, &QAbstractButton::clicked, this,
            [resolve_settings] { resolve_settings(material::SettingsSide::kIncoming); });
    connect(m_deploy, &QAbstractButton::clicked, this,
            &NativeDeploymentDialog::deploySelected);
    connect(m_recover, &QAbstractButton::clicked, this,
            &NativeDeploymentDialog::recoverSelected);
    connect(m_cancel, &QAbstractButton::clicked, this, [this] {
        if (m_busy) {
            m_cancel_requested.store(true);
            m_cancel->setEnabled(false);
            m_gate_summary->setText(
                QStringLiteral("正在取消。当前写入会按事务记录恢复或保留待恢复状态。"));
        } else {
            accept();
        }
    });

    if (m_runner != nullptr) {
        connect(m_runner, &TavernRunner::state_changed, this,
                [this](const TavernStatus& status) { updateRuntimeSnapshot(status); });
    }
    auto* monitor = new QTimer(this);
    monitor->setInterval(800);
    connect(monitor, &QTimer::timeout, this,
            [this] {
                updateRuntimeSnapshot(m_runner != nullptr ? m_runner->status() : TavernStatus{});
            });
    monitor->start();

    reloadTasks();
    refreshRuntimeSnapshot();
    refreshPreview();
}

NativeDeploymentDialog::~NativeDeploymentDialog() {
    m_cancel_requested.store(true);
    if (m_worker.joinable()) m_worker.join();
    m_save_check_cancelled.store(true);
    if (m_save_check_worker.joinable()) m_save_check_worker.join();
}

QString NativeDeploymentDialog::mappingSettingPrefix(const NativeTaskRecord& record) const {
    QByteArray identity = record.peer.toUtf8();
    identity.append('\0');
    identity.append(record.mapping_id.toUtf8());
    identity.append('\0');
    identity.append(record.root_id.toUtf8());
    const QByteArray digest = QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex();
    return QStringLiteral("received-mappings/%1").arg(QString::fromLatin1(digest));
}

QString NativeDeploymentDialog::targetRootFor(const NativeTaskRecord& record,
                                              bool* associated) const {
    if (associated != nullptr) *associated = false;
    if (m_data_root.isEmpty() || m_material_root.isEmpty() || m_instance_id.isEmpty()) return {};
    QSettings settings(m_identity_path + QStringLiteral(".connections.ini"), QSettings::IniFormat);
    const QString prefix = mappingSettingPrefix(record);
    const QString saved_profile = settings.value(prefix + QStringLiteral("/profile_id")).toString();
    const QString saved_root = settings.value(prefix + QStringLiteral("/data_space_root")).toString();
    const QString saved_instance = settings.value(prefix + QStringLiteral("/instance_id")).toString();
    const QString target_relative =
        settings.value(prefix + QStringLiteral("/target_relative_root")).toString();
    if (saved_profile != from_utf8(m_profile.profile_id) || saved_instance != m_instance_id ||
        QFileInfo(saved_root).canonicalFilePath() != m_material_root || target_relative.isEmpty()) {
        return {};
    }
    const QString target = from_utf8(resolve_relative(m_profile.data_space_root,
                                                       target_relative.toStdString()));
    const QFileInfo target_info(target);
    const QString canonical_target = target_info.canonicalFilePath();
    const auto inside_data = relative_inside(m_data_root.toStdString(),
                                              canonical_target.toStdString());
    if (canonical_target.isEmpty() || !target_info.isDir() ||
        has_symlink_below(m_data_root, target) || !inside_data.has_value()) {
        return {};
    }
    QString mapped_root = canonical_target;
    QString mapped_user;
    if (!user_data_directory(m_data_root, mapped_root, &mapped_user)) {
        if (QFileInfo(mapped_root).fileName() != QLatin1String("characters")) return {};
        mapped_root = QFileInfo(mapped_root).dir().absolutePath();
        if (!user_data_directory(m_data_root, mapped_root, &mapped_user)) return {};
    }
    if (associated != nullptr) *associated = true;
    return QFileInfo(mapped_root).canonicalFilePath();
}

std::string NativeDeploymentDialog::baselineScopeFor(const NativeTaskRecord& record) const {
    const QString target = targetRootFor(record, nullptr);
    QString user_id;
    if (target.isEmpty() || !user_data_directory(m_data_root, target, &user_id)) return {};
    const QString identity = QStringList{
        from_utf8(m_profile.profile_id), m_instance_id,
        QFileInfo(m_data_root).canonicalFilePath(), user_id,
        QFileInfo(target).canonicalFilePath(), record.peer, record.mapping_id, record.root_id,
    }.join(QChar(0));
    return QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex().toStdString();
}

void NativeDeploymentDialog::reloadTasks() {
    constexpr int kRecentUnmappedReceiveChoices = 256;
    const QString previous = m_task_selector->currentData().toString();
    m_task_selector->clear();
    if (m_tasks == nullptr || !m_tasks->usable()) {
        m_task_selector->addItem(QStringLiteral("接收任务不可用"), QString());
        refreshPreview();
        return;
    }
    const QVector<NativeTaskRecord> records =
        m_tasks->query(m_peer, {}, QStringLiteral("receive"), m_tasks->size());
    int unmapped_choices = 0;
    for (const NativeTaskRecord& record : records) {
        if (record.state != QStringLiteral("verified")) continue;
        bool associated = false;
        targetRootFor(record, &associated);
        if (!associated && unmapped_choices >= kRecentUnmappedReceiveChoices) continue;
        if (!associated) ++unmapped_choices;
        QString label = QStringLiteral("%1 · %2")
                            .arg(record.path, pretty_size(record.size_bytes));
        const std::string scope = associated ? baselineScopeFor(record) : std::string{};
        const auto receipt = latest_deployment_for(
            path_from_utf8(m_profile.data_space_root), record.task_id.toStdString(), scope);
        if (receipt && receipt->ok()) label += QStringLiteral(" · 已写入并复验");
        else if (receipt) label += QStringLiteral(" · 上次未完成");
        m_task_selector->addItem(label, record.task_id);
    }
    if (m_task_selector->count() == 0) {
        m_task_selector->addItem(QStringLiteral("暂无已校验的接收文件"), QString());
    } else if (!previous.isEmpty()) {
        const int row = m_task_selector->findData(previous);
        if (row >= 0) m_task_selector->setCurrentIndex(row);
    }
    refreshPreview();
}

bool NativeDeploymentDialog::selectedTask(NativeTaskRecord* record) const {
    if (record == nullptr || m_tasks == nullptr || !m_tasks->usable()) return false;
    const QString id = m_task_selector->currentData().toString();
    return !id.isEmpty() && m_tasks->find(id, record) && record->peer == m_peer &&
           record->direction == QStringLiteral("receive") &&
           record->state == QStringLiteral("verified");
}

void NativeDeploymentDialog::chooseTargetRoot() {
    NativeTaskRecord record;
    if (!selectedTask(&record)) return;
    if (m_data_root.isEmpty() || m_material_root.isEmpty()) {
        m_gate_summary->setText(
            QStringLiteral("活动酒馆没有可核验的资料根。请先在酒馆设置中确认资料位置。"));
        return;
    }
    const QString selected = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择酒馆用户资料"), m_selected_target_root.isEmpty()
                                                    ? m_data_root : m_selected_target_root,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (selected.isEmpty()) return;
    const QString canonical = QFileInfo(selected).canonicalFilePath();
    const auto inside_data = relative_inside(m_data_root.toStdString(), canonical.toStdString());
    const auto inside_space =
        relative_inside(m_material_root.toStdString(), canonical.toStdString());
    QString user_id;
    if (canonical.isEmpty() || !QFileInfo(canonical).isDir() || !inside_data.has_value() ||
        !inside_space.has_value() || has_symlink_below(m_data_root, selected)) {
        m_gate_summary->setText(
            QStringLiteral("所选文件夹不在活动酒馆的资料根内，或路径经过符号链接。请从酒馆资料文件夹中重新选择。"));
        return;
    }
    if (!user_data_directory(m_data_root, canonical, &user_id)) {
        m_gate_summary->setText(
            QStringLiteral("请选择酒馆用户的资料文件夹。接收内容仍保留在暂存区。"));
        return;
    }
    QSettings settings(m_identity_path + QStringLiteral(".connections.ini"), QSettings::IniFormat);
    const QString prefix = mappingSettingPrefix(record);
    settings.setValue(prefix + QStringLiteral("/profile_id"), from_utf8(m_profile.profile_id));
    settings.setValue(prefix + QStringLiteral("/data_space_root"), m_material_root);
    settings.setValue(prefix + QStringLiteral("/instance_id"), m_instance_id);
    settings.setValue(prefix + QStringLiteral("/target_relative_root"),
                      QString::fromStdString(*inside_space));
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        m_gate_summary->setText(QStringLiteral("无法保存资料映射，请检查应用配置目录的权限。"));
        return;
    }
    m_saved_confirmation->setChecked(false);
    m_closed_pages_confirmation->setChecked(false);
    m_backup_confirmation->setChecked(false);
    m_save_receipt_id.clear();
    m_save_confirmed_utc.clear();
    m_fork_relative_path.clear();
    refreshPreview();
}

void NativeDeploymentDialog::chooseForkTarget() {
    NativeTaskRecord record;
    if (!selectedTask(&record) || m_selected_target_root.isEmpty()) return;
    const QStringList parts = record.path.split(QLatin1Char('/'), Qt::KeepEmptyParts);
    const bool character = parts.size() == 2 && parts.first() == QLatin1String("characters") &&
                           parts.last().endsWith(QStringLiteral(".png"), Qt::CaseInsensitive);
    if (!character && !is_chat_path(record.path)) return;
    const qsizetype slash = record.path.lastIndexOf(QLatin1Char('/'));
    const QString directory = slash < 0 ? QString{} : record.path.left(slash + 1);
    const QString filename = slash < 0 ? record.path : record.path.mid(slash + 1);
    const qsizetype dot = filename.lastIndexOf(QLatin1Char('.'));
    const QString base = dot > 0 ? filename.left(dot) : filename;
    const QString suffix = dot > 0 ? filename.mid(dot) : QString{};
    BaselineStore baseline_store(path_from_utf8(m_material_root.toStdString()),
                                 baselineScopeFor(record));
    std::string baseline_error;
    const core::Baseline baseline = baseline_store.load(
        record.mapping_id.toStdString(), record.peer.toStdString(), &baseline_error);
    if (!baseline_error.empty()) {
        m_gate_summary->setText(QStringLiteral("同步记录无法读取，暂时不能建立副本位置。"));
        return;
    }
    for (int index = 2; index <= 4097; ++index) {
        const QString candidate = directory + base + QStringLiteral(" (%1)").arg(index) + suffix;
        const auto normalized = core::normalize_relative_path(
            candidate.toStdString(), core::PathRules::windows());
        if (!normalized.ok() || baseline.find(normalized.path.value) != nullptr) continue;
        const QString candidate_path = QDir(m_selected_target_root).filePath(candidate);
        if (QFileInfo::exists(candidate_path)) continue;
        m_fork_relative_path = candidate;
        refreshPreview();
        return;
    }
    m_gate_summary->setText(QStringLiteral("没有可用的副本名称，请先整理酒馆用户资料。"));
}

bool NativeDeploymentDialog::buildGateInput(const NativeTaskRecord& record,
                                            DeployGateInput* input,
                                            QString* failure) const {
    const auto fail = [failure](const QString& message) {
        if (failure != nullptr) *failure = message;
        return false;
    };
    if (input == nullptr) return fail(QStringLiteral("无法建立同步预览。"));
    if (m_material_root.isEmpty() || m_data_root.isEmpty() || m_instance_id.isEmpty()) {
        return fail(QStringLiteral("活动酒馆没有可核验的资料根，请先完成酒馆设置。"));
    }

    bool associated = false;
    const QString target_root = targetRootFor(record, &associated);
    if (!associated || target_root.isEmpty()) {
        return fail(QStringLiteral("此设备的共享文件夹尚未关联到酒馆资料。请选择酒馆资料文件夹后继续。"));
    }

    QString staged_path = record.staged_content_path;
    if (staged_path.isEmpty() && !m_staging_root.isEmpty()) {
        staged_path = QDir(m_staging_root).filePath(
            QStringLiteral(".stsync/native-receive/%1/content.bin").arg(record.task_id));
    }
    const QFileInfo staged_info(staged_path);
    const QString canonical_staged = staged_info.canonicalFilePath();
    const QString task_directory = staged_info.absolutePath();
    const QString receive_directory = QFileInfo(task_directory).dir().absolutePath();
    const QString metadata_directory = QFileInfo(receive_directory).dir().absolutePath();
    const QString staging_root = QFileInfo(metadata_directory).dir().absolutePath();
    const QString canonical_task_directory = QFileInfo(task_directory).canonicalFilePath();
    const QString canonical_staging_root = QFileInfo(staging_root).canonicalFilePath();
    const bool staging_layout_valid =
        QFileInfo(receive_directory).fileName() == QLatin1String("native-receive") &&
        QFileInfo(metadata_directory).fileName() == QLatin1String(".stsync") &&
        QFileInfo(task_directory).fileName() == record.task_id &&
        !canonical_staging_root.isEmpty() && !canonical_task_directory.isEmpty() &&
        relative_inside(canonical_staging_root.toStdString(),
                        canonical_task_directory.toStdString()).has_value() &&
        !has_symlink_below(staging_root, task_directory);
    if (canonical_staged.isEmpty() || !staged_info.isFile() || staged_info.isSymLink() ||
        QFileInfo(canonical_staged).fileName() != QLatin1String("content.bin") ||
        !staging_layout_valid) {
        return fail(QStringLiteral("已校验暂存文件已经不可用，请重新接收后再同步。"));
    }
    QString relative_path = m_fork_relative_path.isEmpty() ? record.path
                                                            : m_fork_relative_path;
    const QStringList path_parts = record.path.split(QLatin1Char('/'), Qt::KeepEmptyParts);
    const bool flat_character = path_parts.size() == 1 &&
                                path_parts.first().endsWith(QStringLiteral(".png"),
                                                            Qt::CaseInsensitive);
    const bool character_path = flat_character || (path_parts.size() == 2 &&
                                path_parts.first() == QLatin1String("characters") &&
                                path_parts.last().endsWith(QStringLiteral(".png"), Qt::CaseInsensitive));
    if (flat_character && m_fork_relative_path.isEmpty()) {
        relative_path.prepend(QStringLiteral("characters/"));
    }
    if (character_path) {
        if (!is_supported_tavern_character_card_png(canonical_staged)) {
            return fail(QStringLiteral("角色 PNG 不包含可用的角色资料。文件已安全留在暂存区。"));
        }
    } else if (is_chat_path(record.path)) {
        const QStringList chat_parts = record.path.split(QLatin1Char('/'), Qt::KeepEmptyParts);
        const QString character_card = QDir(m_selected_target_root).filePath(
            QStringLiteral("characters/%1.png").arg(chat_parts.at(1)));
        if (!QFileInfo(character_card).isFile() || QFileInfo(character_card).isSymLink()) {
            return fail(QStringLiteral("聊天对应的角色资料尚未部署到此酒馆用户。请先同步角色资料；聊天仍保留在暂存区。"));
        }
        QString chat_error;
        if (!valid_chat_jsonl(canonical_staged, &chat_error)) {
            return fail(chat_error + QStringLiteral("文件已安全留在暂存区。"));
        }
    } else if (is_group_chat_path(record.path)) {
        QString chat_error;
        if (!valid_chat_jsonl(canonical_staged, &chat_error)) {
            return fail(chat_error + QStringLiteral("文件已安全留在暂存区。"));
        }
    } else if (path_parts.size() == 2 && path_parts.first() == QLatin1String("groups") &&
               path_parts.last().endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
        QString group_error;
        if (!valid_group_json(canonical_staged, &group_error)) {
            return fail(group_error + QStringLiteral("文件已安全留在暂存区。"));
        }
    } else if (record.path == QLatin1String("settings.json")) {
        QString settings_error;
        if (!valid_settings_json(canonical_staged, &settings_error)) {
            return fail(settings_error + QStringLiteral("文件已安全留在暂存区。"));
        }
    } else if (path_parts.size() == 2 && path_parts.first() == QLatin1String("worlds") &&
               path_parts.last().endsWith(QStringLiteral(".json"), Qt::CaseInsensitive)) {
        QString worldbook_error;
        if (!valid_worldbook_json(canonical_staged, &worldbook_error)) {
            return fail(worldbook_error + QStringLiteral("文件已安全留在暂存区。"));
        }
    } else if (is_supported_tavern_deployment_path(record.path.toStdString())) {
        if (classify_tavern_content(record.path.toStdString()) == TavernContentKind::kPreset) {
            QString preset_error;
            if (!valid_structured_material_json(canonical_staged, &preset_error)) {
                return fail(preset_error + QStringLiteral("文件已安全留在暂存区。"));
            }
        }
    } else {
        return fail(QStringLiteral("此资料类型暂未适配部署，文件仍保留在暂存区。"));
    }
    QFile receipt_file(QDir(staged_info.absolutePath()).filePath(QStringLiteral("task.json")));
    if (!receipt_file.open(QIODevice::ReadOnly)) {
        return fail(QStringLiteral("暂存记录无法读取，请重新接收后再同步。"));
    }
    QJsonParseError parse_error{};
    const QJsonDocument receipt_document = QJsonDocument::fromJson(receipt_file.readAll(), &parse_error);
    receipt_file.close();
    if (parse_error.error != QJsonParseError::NoError || !receipt_document.isObject()) {
        return fail(QStringLiteral("暂存记录已损坏，请重新接收后再同步。"));
    }
    const QJsonObject staged_receipt = receipt_document.object();
    bool size_ok = false;
    const quint64 receipt_size =
        staged_receipt.value(QStringLiteral("size")).toString().toULongLong(&size_ok);
    const QString digest_text = record.digest.toLower();
    if (!size_ok || !digest_text.startsWith(QStringLiteral("sha256:")) ||
        digest_text.size() != 71 || !staged_receipt.value(QStringLiteral("received")).toBool(false) ||
        staged_receipt.value(QStringLiteral("id")).toString() != record.task_id ||
        staged_receipt.value(QStringLiteral("peer")).toString() != record.peer ||
        staged_receipt.value(QStringLiteral("mapping")).toString() != record.mapping_id ||
        staged_receipt.value(QStringLiteral("root")).toString() != record.root_id ||
        staged_receipt.value(QStringLiteral("path")).toString() != record.path ||
        receipt_size != record.size_bytes ||
        staged_receipt.value(QStringLiteral("digest")).toString() != digest_text.mid(7)) {
        return fail(QStringLiteral("接收记录与暂存文件身份不一致，请重新读取清单并接收。"));
    }

    NativeIdentity identity;
    QString identity_error;
    const bool identity_loaded = load_native_identity(m_identity_path, &identity, &identity_error);

    const QString digest_hex = digest_text.mid(7);
    QSettings settings(m_identity_path + QStringLiteral(".connections.ini"), QSettings::IniFormat);
    const QString prefix = mappingSettingPrefix(record);
    const auto mapped_relative = relative_inside(m_material_root.toStdString(),
                                                 target_root.toStdString());
    const QString target_relative = mapped_relative
                                        ? from_utf8(*mapped_relative)
                                        : QString{};

    DeployGateInput value;
    value.task.task_id = record.task_id.toStdString();
    value.task.source_task_id = record.task_id.toStdString();
    value.task.scope_id = baselineScopeFor(record);
    value.task.device_pair = record.peer.toStdString();
    value.task.mapping_id = record.mapping_id.toStdString();
    value.task.mapping_relative_root = target_relative.toStdString();
    value.task.relative_path = relative_path.toStdString();
    value.task.size_bytes = record.size_bytes;
    value.task.digest = digest_hex.toStdString();
    value.task.staged_content_path = canonical_staged.toStdString();
    const QDateTime verified = QDateTime::fromMSecsSinceEpoch(
        static_cast<qint64>(record.updated_utc / 1000000ULL), QTimeZone::utc());
    value.task.verified_utc =
        verified.toString(QStringLiteral("yyyy-MM-dd'T'HH:mm:ss'Z'")).toStdString();

    value.association.valid = associated && identity_loaded &&
                              identity.peers.contains(record.peer) &&
                              !target_relative.isEmpty();
    value.association.device_authorized =
        identity_loaded && identity.peers.contains(record.peer);
    value.association.mapping_enabled = associated && !target_relative.isEmpty();
    value.association.mapping_id = record.mapping_id.toStdString();
    if (!identity_loaded) {
        value.association.detail = "本机设备授权无法读取：" + identity_error.toStdString();
    } else if (!value.association.device_authorized) {
        value.association.detail = "来源设备的连接授权已撤销";
    }

    value.target_space = observe_target_space(m_material_root.toStdString());
    value.instance = m_runner != nullptr ? read_instance_snapshot(m_runner)
                                         : InstanceSnapshot{};
    if (m_saved_confirmation->isChecked() && m_closed_pages_confirmation->isChecked() &&
        !m_save_receipt_id.isEmpty() && !m_save_confirmed_utc.isEmpty()) {
        value.save.present = true;
        value.save.saved = true;
        value.save.receipt_id = m_save_receipt_id.toStdString();
        value.save.task_id = record.task_id.toStdString();
        value.save.confirmed_utc = m_save_confirmed_utc.toStdString();
    }
    *input = std::move(value);
    return true;
}

bool NativeDeploymentDialog::prepareSettingsMerge(const NativeTaskRecord& record,
                                                  DeployGateInput* input,
                                                  QString* failure) {
    m_settings_merge_ready = false;
    m_settings_conflicts.clear();
    m_settings_field_selector->clear();
    m_settings_field_selector->hide();
    m_settings_keep_target->hide();
    m_settings_use_incoming->hide();
    if (input == nullptr || record.path != QLatin1String("settings.json")) {
        if (failure != nullptr) *failure = QStringLiteral("设置任务路径无效。");
        return false;
    }
    const QString source_path = from_utf8(input->task.staged_content_path);
    QFile incoming_file(source_path);
    QFile target_file(m_target_file);
    if (!incoming_file.open(QIODevice::ReadOnly) || !target_file.open(QIODevice::ReadOnly)) {
        if (failure != nullptr) *failure = QStringLiteral("无法读取设置内容或当前设备资料。");
        return false;
    }
    constexpr qint64 maximum_settings_bytes = 64LL * 1024 * 1024;
    if (incoming_file.size() > maximum_settings_bytes || target_file.size() > maximum_settings_bytes) {
        if (failure != nullptr) *failure = QStringLiteral("设置文件超过 64 MB，暂不写入。");
        return false;
    }
    const QByteArray incoming = incoming_file.readAll();
    const QByteArray target = target_file.readAll();
    const QString baseline_file = settings_baseline_path(m_material_root, input->task.scope_id);
    QByteArray baseline("{}");
    if (QFileInfo::exists(baseline_file)) {
        if (QFileInfo(baseline_file).isSymLink()) {
            if (failure != nullptr) *failure = QStringLiteral("设置共同快照路径经过链接，已阻止写入。");
            return false;
        }
        QFile saved_baseline(baseline_file);
        if (!saved_baseline.open(QIODevice::ReadOnly) || saved_baseline.size() > maximum_settings_bytes) {
            if (failure != nullptr) *failure = QStringLiteral("设置共同快照无法安全读取。");
            return false;
        }
        baseline = saved_baseline.readAll();
    }

    std::vector<material::SettingsResolution> resolutions;
    resolutions.reserve(m_settings_resolutions.size());
    for (const auto& [path, side] : m_settings_resolutions) resolutions.push_back({path, side});
    const material::SettingsMergeResult merged = material::merge_tavern_settings(
        std::string_view(baseline.constData(), static_cast<std::size_t>(baseline.size())),
        std::string_view(target.constData(), static_cast<std::size_t>(target.size())),
        std::string_view(incoming.constData(), static_cast<std::size_t>(incoming.size())),
        resolutions);
    if (!merged.valid) {
        if (failure != nullptr) *failure = from_utf8(merged.error);
        return false;
    }
    for (const material::SettingsConflict& conflict : merged.conflicts) {
        if (conflict.resolution) continue;
        m_settings_conflicts.push_back(conflict);
        const QString path = from_utf8(conflict.path);
        m_settings_field_selector->addItem(path, path);
    }
    if (!m_settings_conflicts.empty()) {
        m_settings_field_selector->show();
        m_settings_keep_target->show();
        m_settings_use_incoming->show();
        m_existing_summary->setText(QStringLiteral("设置有 %1 个字段需要选择保留内容。设备偏好和凭据保留在此设备。")
            .arg(m_settings_conflicts.size()));
        if (failure != nullptr) *failure = QStringLiteral("请选择每个冲突字段的保留内容。");
        return false;
    }
    if (!merged.ready) {
        if (failure != nullptr) *failure = QStringLiteral("设置字段仍需裁决。");
        return false;
    }

    const QString task_directory = QFileInfo(source_path).absolutePath();
    if (QFileInfo(task_directory).isSymLink() || has_symlink_below(m_staging_root, task_directory)) {
        if (failure != nullptr) *failure = QStringLiteral("设置暂存位置经过链接，已阻止写入。");
        return false;
    }
    QByteArray prepared_identity = QByteArray::fromStdString(input->task.source_task_id);
    prepared_identity.append('\0');
    prepared_identity.append(input->task.digest);
    for (const auto& [path, side] : m_settings_resolutions) {
        prepared_identity.append('\0');
        prepared_identity.append(path.data(), static_cast<qsizetype>(path.size()));
        prepared_identity.append(side == material::SettingsSide::kIncoming ? "incoming" : "target");
    }
    const QString prepared_path = QDir(task_directory).filePath(QStringLiteral("settings-merged-%1.json")
        .arg(QString::fromLatin1(QCryptographicHash::hash(
            prepared_identity, QCryptographicHash::Sha256).toHex())));
    QSaveFile prepared(prepared_path);
    prepared.setDirectWriteFallback(false);
    if (!prepared.open(QIODevice::WriteOnly) ||
        prepared.write(merged.merged_json.data(), static_cast<qint64>(merged.merged_json.size())) !=
            static_cast<qint64>(merged.merged_json.size()) || !prepared.commit()) {
        if (failure != nullptr) *failure = QStringLiteral("无法安全准备合并后的设置。");
        return false;
    }
    const QByteArray merged_digest = QCryptographicHash::hash(
        QByteArray(merged.merged_json.data(), static_cast<qsizetype>(merged.merged_json.size())),
        QCryptographicHash::Sha256).toHex().toLower();
    input->task.staged_content_path = prepared_path.toUtf8().toStdString();
    input->task.size_bytes = static_cast<std::uint64_t>(merged.merged_json.size());
    input->task.digest = merged_digest.toStdString();
    m_settings_merge_ready = true;
    return true;
}

bool NativeDeploymentDialog::prepareGroupInputs(const NativeTaskRecord& record,
                                               const DeployGateInput& input,
                                               QString* failure) {
    m_group_gate_inputs.clear();
    if (m_tasks == nullptr || !m_tasks->usable()) {
        if (failure != nullptr) *failure = QStringLiteral("群组任务记录无法读取，关联内容仍保留在暂存区。");
        return false;
    }
    QFile group_file(from_utf8(input.task.staged_content_path));
    if (!group_file.open(QIODevice::ReadOnly)) {
        if (failure != nullptr) *failure = QStringLiteral("群组定义暂存内容无法读取。");
        return false;
    }

    std::vector<std::string> target_paths;
    QDirIterator target_iterator(m_selected_target_root, QDir::Files | QDir::NoDotAndDotDot,
                                 QDirIterator::Subdirectories);
    while (target_iterator.hasNext()) {
        const QString absolute = target_iterator.next();
        const QFileInfo info = target_iterator.fileInfo();
        if (info.isSymLink() || has_symlink_below(m_selected_target_root, absolute)) continue;
        QString relative = QDir(m_selected_target_root).relativeFilePath(absolute);
        relative.replace(QLatin1Char('\\'), QLatin1Char('/'));
        target_paths.push_back(relative.toUtf8().toStdString());
        if (target_paths.size() > 100000) {
            if (failure != nullptr) *failure = QStringLiteral("目标资料目录过大，群组关联暂不可完整核对。");
            return false;
        }
    }

    const QVector<NativeTaskRecord> received =
        m_tasks->query(record.peer, {}, QStringLiteral("receive"), 4096);
    const auto staged_path = [](const NativeTaskRecord& staged) {
        QString path = staged.path;
        if (!path.contains(QLatin1Char('/')) &&
            path.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive)) {
            path.prepend(QStringLiteral("characters/"));
        }
        return path;
    };
    std::vector<std::string> staged_paths;
    QVector<NativeTaskRecord> matching;
    for (const NativeTaskRecord& staged : received) {
        if (staged.state != QLatin1String("verified") || staged.mapping_id != record.mapping_id ||
            staged.root_id != record.root_id) continue;
        matching.push_back(staged);
        staged_paths.push_back(staged_path(staged).toUtf8().toStdString());
    }

    const auto plan = material::plan_group_bundle(record.path.toUtf8().toStdString(),
        group_file.readAll().toStdString(), target_paths, staged_paths);
    if (!plan.valid || !plan.ready) {
        QStringList pending;
        for (const std::string& path : plan.unresolved_references) pending.push_back(from_utf8(path));
        const QString detail = !plan.error.empty() ? from_utf8(plan.error)
            : QStringLiteral("群组关联资料未齐全：%1").arg(pending.join(QStringLiteral("、")));
        if (failure != nullptr) *failure = detail + QStringLiteral("内容仍保留在暂存区。");
        return false;
    }

    for (const std::string& planned_path : plan.staged_paths) {
        const QString path = from_utf8(planned_path);
        QVector<NativeTaskRecord> candidates;
        for (const NativeTaskRecord& staged : matching) {
            if (staged_path(staged) == path) candidates.push_back(staged);
        }
        if (candidates.size() != 1) {
            if (failure != nullptr) {
                *failure = QStringLiteral("群组资料“%1”在暂存区存在多个来源或缺少唯一来源，已保留待处理。")
                               .arg(path);
            }
            return false;
        }
        DeployGateInput item_input;
        QString item_failure;
        if (!buildGateInput(candidates.front(), &item_input, &item_failure)) {
            if (failure != nullptr) *failure = item_failure;
            return false;
        }
        const QString destination = QDir(m_selected_target_root).filePath(path);
        const QFileInfo target_info(destination);
        if (target_info.isSymLink() || (target_info.exists() && !target_info.isFile()) ||
            has_symlink_below(m_data_root, destination)) {
            if (failure != nullptr) {
                *failure = QStringLiteral("群组关联目标“%1”经过链接或不是普通文件，已阻止整组写入。")
                               .arg(path);
            }
            return false;
        }
        m_target_exists = m_target_exists || target_info.exists();
        m_group_gate_inputs.push_back(std::move(item_input));
    }
    if (m_group_gate_inputs.empty()) {
        if (failure != nullptr) *failure = QStringLiteral("群组没有可部署的关联资料。");
        return false;
    }
    m_task_summary->setText(QStringLiteral("来源设备：%1\n群组：%2 · 关联资料 %3 项")
        .arg(m_device_name, record.path).arg(m_group_gate_inputs.size()));
    int existing_count = 0;
    for (const DeployGateInput& item : m_group_gate_inputs) {
        const QString destination = QDir(m_selected_target_root).filePath(
            from_utf8(item.task.relative_path));
        if (QFileInfo(destination).exists()) ++existing_count;
    }
    m_existing_summary->setText(QStringLiteral("关联资料已按名称和路径核对 · 目标已有 %1 项 · 每项单独备份并复验")
        .arg(existing_count));
    return true;
}

void NativeDeploymentDialog::refreshRuntimeSnapshot() {
    if (m_runner != nullptr) m_runner->refresh();
    updateRuntimeSnapshot(m_runner != nullptr ? m_runner->status() : TavernStatus{});
}

void NativeDeploymentDialog::updateRuntimeSnapshot(const TavernStatus& status) {
    const InstanceSnapshot value = read_instance_snapshot(m_runner, &status);
    InstanceSnapshot previous;
    {
        std::lock_guard<std::mutex> lock(m_runtime_snapshot->mutex);
        previous = m_runtime_snapshot->value;
        m_runtime_snapshot->value = value;
    }
    const bool intent_changed = previous.generation != value.generation ||
                                previous.intent_version != value.intent_version;
    if (intent_changed && !m_pause_transition_expected) {
        m_save_check_cancelled.store(true);
        m_save_receipt_id.clear();
        m_save_confirmed_utc.clear();
        if (m_saved_confirmation->isChecked()) m_saved_confirmation->setChecked(false);
        if (m_closed_pages_confirmation->isChecked()) m_closed_pages_confirmation->setChecked(false);
    }
    if (m_runtime_summary != nullptr) {
        m_runtime_summary->setText(
            QStringLiteral("%1 · %2")
                .arg(m_instance_label.isEmpty() ? QStringLiteral("未指定活动酒馆")
                                                : m_instance_label,
                     phase_label(value.phase)));
    }
    const bool stopped = value.phase == DeployInstancePhase::kStopped &&
                         !value.process_live && !value.service_reachable;
    m_saved_confirmation->setEnabled(!m_busy && !m_save_checking);
    m_closed_pages_confirmation->setEnabled(!m_busy && !m_save_checking);
    m_pause_service->setVisible(value.phase == DeployInstancePhase::kRunning ||
                                value.phase == DeployInstancePhase::kStarting);
    m_pause_service->setEnabled(!m_busy && !m_save_checking &&
                                 m_saved_confirmation->isChecked() &&
                                 m_closed_pages_confirmation->isChecked() &&
                                 value.phase == DeployInstancePhase::kRunning);
    if (!stopped) {
        m_save_check_cancelled.store(true);
        m_save_receipt_id.clear();
        m_save_confirmed_utc.clear();
    }
}

void NativeDeploymentDialog::confirmSavedMaterials() {
    if (m_save_checking) return;
    refreshRuntimeSnapshot();
    InstanceSnapshot before;
    {
        std::lock_guard<std::mutex> lock(m_runtime_snapshot->mutex);
        before = m_runtime_snapshot->value;
    }
    if (before.phase != DeployInstancePhase::kStopped || before.process_live ||
        before.service_reachable || m_selected_target_root.isEmpty()) {
        m_save_check_cancelled.store(true);
        m_save_receipt_id.clear();
        m_save_confirmed_utc.clear();
        m_gate_summary->setText(
            QStringLiteral("保存核对尚未开始。请保存资料、关闭全部酒馆网页，再暂停酒馆。"));
        return;
    }
    QString user_id;
    if (!user_data_directory(m_data_root, m_selected_target_root, &user_id)) {
        m_gate_summary->setText(QStringLiteral("无法识别酒馆用户目录，暂时不能签发保存确认。"));
        return;
    }
    const QString user_root = m_selected_target_root;
    if (m_save_check_worker.joinable()) m_save_check_worker.join();
    m_save_check_cancelled.store(false);
    m_save_checking = true;
    m_saved_confirmation->setEnabled(false);
    m_closed_pages_confirmation->setEnabled(false);
    m_gate_summary->setText(
        QStringLiteral("正在复查酒馆用户资料。此核对确认暂停后的文件状态；页面关闭由你确认。"));
    const auto snapshot_state = m_runtime_snapshot;
    const auto cancelled = &m_save_check_cancelled;
    auto* const dialog = this;
    m_save_check_worker = std::thread([dialog, snapshot_state, cancelled, user_root,
                                       generation = before.generation,
                                       intent_version = before.intent_version] {
        const auto first = user_material_fingerprint(user_root);
        std::this_thread::sleep_for(std::chrono::milliseconds(900));
        const auto second = user_material_fingerprint(user_root);
        InstanceSnapshot final_snapshot;
        {
            std::lock_guard<std::mutex> lock(snapshot_state->mutex);
            final_snapshot = snapshot_state->value;
        }
        const bool stable = !cancelled->load() && first && second && first == second &&
                            final_snapshot.phase == DeployInstancePhase::kStopped &&
                            !final_snapshot.process_live && !final_snapshot.service_reachable &&
                            final_snapshot.generation == generation &&
                            final_snapshot.intent_version == intent_version;
        QMetaObject::invokeMethod(dialog, [dialog, stable] {
            if (dialog->m_save_check_worker.joinable()) dialog->m_save_check_worker.join();
            dialog->m_save_checking = false;
            dialog->m_closed_pages_confirmation->setEnabled(!dialog->m_busy);
            const TavernStatus runner_status = dialog->m_runner != nullptr
                                                    ? dialog->m_runner->status()
                                                    : TavernStatus{};
            const InstanceSnapshot status = read_instance_snapshot(dialog->m_runner, &runner_status);
            const bool stopped = status.phase == DeployInstancePhase::kStopped &&
                                 !status.process_live && !status.service_reachable;
            dialog->m_saved_confirmation->setEnabled(stopped && !dialog->m_busy);
            if (stable && stopped && dialog->m_saved_confirmation->isChecked() &&
                dialog->m_closed_pages_confirmation->isChecked()) {
                dialog->m_save_receipt_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                dialog->m_save_confirmed_utc = QDateTime::currentDateTimeUtc().toString(
                    QStringLiteral("yyyy-MM-dd'T'HH:mm:ss'Z'"));
                dialog->m_gate_summary->setText(
                    QStringLiteral("用户资料连续两次校验一致。页面关闭状态由你确认。"));
            } else {
                dialog->m_save_receipt_id.clear();
                dialog->m_save_confirmed_utc.clear();
                dialog->m_saved_confirmation->setChecked(false);
                dialog->m_gate_summary->setText(
                    QStringLiteral("保存状态未能确认。资料仍在暂存区；重新保存、关闭网页并停止酒馆后再试。"));
            }
            dialog->refreshPreview();
        }, Qt::QueuedConnection);
    });
}

void NativeDeploymentDialog::pauseForDeployment() {
    if (m_busy || m_runner == nullptr || !m_saved_confirmation->isChecked() ||
        !m_closed_pages_confirmation->isChecked()) {
        return;
    }
    const TavernStatus before = m_runner->refresh();
    if (before.state != InstanceState::kRunning || !before.process_live ||
        !before.service_reachable) {
        m_gate_summary->setText(QStringLiteral("酒馆状态尚未就绪，请检查状态后重试。"));
        refreshRuntimeSnapshot();
        return;
    }
    m_restart_after_deploy = true;
    m_pause_transition_expected = true;
    m_pause_service->setEnabled(false);
    m_gate_summary->setText(QStringLiteral("正在暂停酒馆。"));
    const QString error = m_runner->stop(false);
    refreshRuntimeSnapshot();
    if (!error.isEmpty()) {
        m_pause_transition_expected = false;
        m_restart_after_deploy = false;
        m_gate_summary->setText(QStringLiteral("酒馆未能暂停：%1").arg(error));
        return;
    }
    confirmSavedMaterials();
    m_pause_transition_expected = false;
}

bool NativeDeploymentDialog::rotatePortAndRestart(QString* detail) {
    if (m_runner == nullptr || !m_runner->spec().has_value()) {
        if (detail != nullptr) *detail = QStringLiteral("同步已完成，酒馆实例未配置，无法自动重新打开。");
        return false;
    }
    const quint16 old_port = m_runner->spec()->port;
    quint16 new_port = 0;
    for (quint32 candidate = 24000; candidate <= 24016; ++candidate) {
        if (candidate == old_port) continue;
        if (can_bind_loopback_port(static_cast<quint16>(candidate))) {
            new_port = static_cast<quint16>(candidate);
            break;
        }
    }
    if (new_port == 0) {
        if (detail != nullptr) *detail = QStringLiteral("同步已完成，暂时找不到可用的新端口，酒馆保持停止。");
        return false;
    }
    QString failure;
    if (!update_config_port(m_data_root, new_port, &failure)) {
        if (detail != nullptr) *detail = QStringLiteral("同步已完成，更新酒馆端口失败：%1 酒馆保持停止。")
                                            .arg(failure);
        return false;
    }
    const QString port_error = m_runner->set_service_port(new_port);
    if (!port_error.isEmpty()) {
        update_config_port(m_data_root, old_port, nullptr);
        if (detail != nullptr) *detail = QStringLiteral("同步已完成，更换酒馆端口失败：%1")
                                            .arg(port_error);
        return false;
    }
    const QString start_error = m_runner->start(false);
    if (!start_error.isEmpty()) {
        if (detail != nullptr) *detail = QStringLiteral("同步已完成，酒馆重新启动失败：%1")
                                            .arg(start_error);
        return false;
    }
    auto* timer = new QTimer(this);
    timer->setInterval(300);
    connect(timer, &QTimer::timeout, this, [this, timer, new_port] {
        const int attempts = timer->property("attempts").toInt() + 1;
        timer->setProperty("attempts", attempts);
        const TavernStatus state = m_runner != nullptr ? m_runner->refresh() : TavernStatus{};
        if (state.service_reachable) {
            timer->stop();
            timer->deleteLater();
            if (m_gate_summary != nullptr) {
                m_gate_summary->setText(QStringLiteral(
                    "酒馆已重新启动，可返回酒馆页打开。旧页面连接已失效。"));
            }
        } else if (attempts >= 40) {
            timer->stop();
            timer->deleteLater();
            if (m_gate_summary != nullptr) {
                m_gate_summary->setText(m_gate_summary->text() +
                    QStringLiteral(" 酒馆服务尚未就绪，可在酒馆页面查看状态后重试打开。"));
            }
        }
    });
    timer->start();
    if (detail != nullptr) {
        *detail = QStringLiteral("同步已完成，酒馆正在重新启动；可返回酒馆页打开。旧页面连接已失效。");
    }
    return true;
}

void NativeDeploymentDialog::refreshPreview() {
    if (m_busy || m_task_selector == nullptr) return;
    m_current_gate_input.reset();
    m_task_already_deployed = false;
    m_task_recovery_blocked = false;
    m_recovery_task_id.clear();
    m_target_exists = false;
    m_target_invalid = false;
    m_target_conflict = false;
    m_group_bundle_mode = false;
    m_group_gate_inputs.clear();
    m_settings_merge_ready = false;
    m_settings_conflicts.clear();
    m_settings_field_selector->hide();
    m_settings_keep_target->hide();
    m_settings_use_incoming->hide();
    m_target_file.clear();
    m_fork_target->hide();
    m_existing_summary->clear();
    m_recover->hide();

    NativeTaskRecord record;
    if (!selectedTask(&record)) {
        m_task_summary->setText(
            QStringLiteral("没有可同步的已校验文件。连接手机并接收文件后，暂存内容会出现在这里。"));
        m_target_summary->setText(m_data_root.isEmpty()
                                      ? QStringLiteral("活动酒馆未配置资料根。")
                                      : QStringLiteral("请选择目标酒馆用户的资料文件夹。"));
        m_existing_summary->clear();
        m_backup_confirmation->hide();
        m_deploy->setEnabled(false);
        m_recover->hide();
        m_gate_summary->setText(QStringLiteral("暂存文件仍保留在电脑上，尚未写入酒馆。"));
        return;
    }
    m_selected_task_id = record.task_id;
    if (m_settings_resolution_task != record.task_id) {
        m_settings_resolutions.clear();
        m_settings_resolution_target_digest.clear();
        m_settings_resolution_task = record.task_id;
    }
    m_group_bundle_mode = record.path.startsWith(QStringLiteral("groups/"), Qt::CaseInsensitive) &&
                          record.path.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive);
    m_task_summary->setText(QStringLiteral("来源设备：%1\n文件：%2 · %3")
                                .arg(m_device_name, record.path, pretty_size(record.size_bytes)));
    const std::filesystem::path material_root = path_from_utf8(m_profile.data_space_root);
    const auto latest_any = latest_deployment_for(
        material_root, record.task_id.toStdString(), baselineScopeFor(record));
    setTechnicalDetails(latest_any ? from_utf8(latest_any->failure) : QString{});
    if (latest_any && !latest_any->ok()) {
        const bool may_need_recovery = latest_any->status == DeploymentStatus::kNeedsRecovery ||
                                       latest_any->status == DeploymentStatus::kAborted;
        m_task_recovery_blocked = may_need_recovery && std::filesystem::exists(
            deployment_journal_path(material_root, latest_any->task_id));
        if (m_task_recovery_blocked) m_recovery_task_id = from_utf8(latest_any->task_id);
        int deployed = 0;
        for (const DeploymentItemResult& item : latest_any->items) {
            if (item.post_verified && item.status == DeploymentStatus::kDeployed) ++deployed;
        }
        m_existing_summary->setText(
            QStringLiteral("上次写入：%1 项部署完成 · %2 项未完成 · %3。暂存和已有备份均保留。")
                .arg(deployed)
                .arg(std::max(0, static_cast<int>(latest_any->items.size()) - deployed))
                .arg(m_task_recovery_blocked ? QStringLiteral("需要恢复核对")
                                             : QStringLiteral("可创建新尝试")));
        m_recover->setVisible(m_task_recovery_blocked);
        m_recover->setEnabled(m_task_recovery_blocked && !m_busy);
    }

    bool associated = false;
    m_selected_target_root = targetRootFor(record, &associated);
    if (!associated) {
        m_target_summary->setText(m_data_root.isEmpty()
                                      ? QStringLiteral("活动酒馆没有可核验的资料根。")
                                      : QStringLiteral("尚未关联。请选择某个酒馆用户的资料文件夹。"));
        m_existing_summary->clear();
        m_backup_confirmation->hide();
        m_deploy->setEnabled(false);
        m_gate_summary->setText(m_task_recovery_blocked
            ? QStringLiteral("上次写入需要先恢复。选择“恢复上次写入”后再建立目标映射。")
            : QStringLiteral("建立资料映射后才会显示写入预览。"));
        return;
    }

    const core::PathValidation path_validation =
        core::normalize_relative_path(record.path.toStdString(), core::PathRules::windows());
    if (!path_validation.ok()) {
        m_target_invalid = true;
        m_target_summary->setText(QStringLiteral("共享文件名不符合酒馆目录规则。"));
        m_existing_summary->setText(QStringLiteral("已阻止访问此路径。请重新读取共享清单。"));
        m_backup_confirmation->hide();
        m_deploy->setEnabled(false);
        m_gate_summary->setText(QStringLiteral("共享路径无法安全关联到目标文件夹。"));
        return;
    }
    const QString relative_path = m_fork_relative_path.isEmpty()
                                      ? from_utf8(path_validation.path.value)
                                      : m_fork_relative_path;
    const core::PathValidation target_validation =
        core::normalize_relative_path(relative_path.toStdString(), core::PathRules::windows());
    if (!target_validation.ok()) {
        m_target_invalid = true;
        m_gate_summary->setText(QStringLiteral("目标名称不符合酒馆目录规则。"));
        m_deploy->setEnabled(false);
        return;
    }
    m_target_file = QDir(m_selected_target_root).filePath(relative_path);
    const QFileInfo target_info(m_target_file);
    m_target_exists = target_info.exists();
    const auto relative_target =
        relative_inside(m_data_root.toStdString(), m_target_file.toStdString());
    m_target_invalid = target_info.isSymLink() || (m_target_exists && !target_info.isFile()) ||
                      has_symlink_below(m_data_root, m_selected_target_root) ||
                      !relative_target.has_value();
    const bool settings_task = record.path == QLatin1String("settings.json");
    if (!m_target_invalid) {
        BaselineStore baseline_store(path_from_utf8(m_material_root.toStdString()),
                                     baselineScopeFor(record));
        std::string baseline_error;
        const core::Baseline baseline = baseline_store.load(
            record.mapping_id.toStdString(), record.peer.toStdString(), &baseline_error);
        if (!baseline_error.empty()) {
            m_target_invalid = true;
            m_existing_summary->setText(
                QStringLiteral("同步记录无法读取，暂时不能安全判断冲突。请先检查或恢复同步记录。"));
        } else {
            const core::BaselineEntry* previous = baseline.find(relative_path.toStdString());
            if (m_target_exists) {
                const auto current = fingerprint_file(m_target_file);
                if (!current.has_value()) {
                    m_target_invalid = true;
                    m_existing_summary->setText(
                        QStringLiteral("无法读取目标文件进行校验，已阻止写入。"));
                } else {
                    const QString incoming_digest = record.digest.mid(7).toLower();
                    const bool matches_incoming = current->size_bytes == record.size_bytes &&
                                                  current->sha256 == incoming_digest;
                    const bool matches_previous = previous != nullptr &&
                                                  previous->state == core::EntryState::kPresent &&
                                                  previous->content.size_bytes == current->size_bytes &&
                                                  previous->content.digest.hex ==
                                                      current->sha256.toStdString();
                    m_target_conflict = !m_group_bundle_mode && !settings_task &&
                                        !matches_incoming && !matches_previous;
                }
            } else if (!m_group_bundle_mode && !settings_task && previous != nullptr &&
                       previous->state == core::EntryState::kPresent) {
                m_target_conflict = true;
            }
        }
    }
    if (settings_task && !m_settings_resolutions.empty()) {
        const auto current = fingerprint_file(m_target_file);
        const QString current_digest = current ? current->sha256 : QString{};
        if (current_digest.isEmpty() || current_digest != m_settings_resolution_target_digest) {
            m_settings_resolutions.clear();
            m_settings_resolution_target_digest.clear();
        }
    }
    QString target_user;
    user_data_directory(m_data_root, m_selected_target_root, &target_user);
    m_target_summary->setText(QStringLiteral("%1 · 酒馆用户 %2 · 目标 %3")
                                  .arg(m_instance_label, target_user, relative_path));
    if (m_target_invalid) {
        if (m_existing_summary->text().isEmpty()) {
            m_existing_summary->setText(
                QStringLiteral("目标路径经过链接或不是普通文件，已阻止写入。请重新选择资料文件夹。"));
        }
    } else if (m_target_conflict) {
        m_existing_summary->setText(
            QStringLiteral("同一资料在两端都有修改，当前内容已保留。可将收到的完整内容另存为副本。"));
        const QStringList incoming_parts = record.path.split(QLatin1Char('/'), Qt::KeepEmptyParts);
        const bool can_keep_fork =
            (incoming_parts.size() == 2 && incoming_parts.first() == QLatin1String("characters") &&
             incoming_parts.last().endsWith(QStringLiteral(".png"), Qt::CaseInsensitive)) ||
            is_chat_path(record.path);
        m_fork_target->setVisible(can_keep_fork);
    } else if (m_target_exists) {
        m_existing_summary->setText(
            QStringLiteral("目标文件与接收内容或上次同步记录一致。写入前会建立备份，完成后会重新校验。"));
    } else {
        m_existing_summary->setText(QStringLiteral("目标位置目前没有同名文件。"));
    }
    m_backup_confirmation->setVisible((m_target_exists || m_group_bundle_mode) &&
                                      !m_target_invalid && !m_target_conflict);
    m_backup_confirmation->setText(m_group_bundle_mode
        ? QStringLiteral("我已核对整组资料，并确认先备份再替换同名文件")
        : settings_task ? QStringLiteral("我已核对本机设置，并确认先备份再应用合并结果")
                        : QStringLiteral("我已核对同名内容，并确认先备份后替换"));
    if (!m_target_exists) m_backup_confirmation->setChecked(false);

    if (m_runner != nullptr) refreshRuntimeSnapshot();
    DeployGateInput input;
    QString failure;
    if (!buildGateInput(record, &input, &failure)) {
        m_gate_summary->setText(m_task_recovery_blocked
            ? failure + QStringLiteral("\n上次写入尚待恢复，暂存和备份仍保留。")
            : failure);
        m_deploy->setEnabled(false);
        return;
    }
    if (settings_task && !prepareSettingsMerge(record, &input, &failure)) {
        m_gate_summary->setText(failure);
        m_deploy->setEnabled(false);
        return;
    }
    if (m_group_bundle_mode && !prepareGroupInputs(record, input, &failure)) {
        m_gate_summary->setText(failure);
        m_deploy->setEnabled(false);
        return;
    }
    m_backup_confirmation->setVisible((m_target_exists || m_group_bundle_mode) &&
                                      !m_target_invalid && !m_target_conflict);
    const DeployGateResult gate = evaluate_deploy_gate(input);
    m_current_gate = gate;
    m_current_gate_input = std::move(input);

    const auto existing = latest_deployment_for(
        material_root, record.task_id.toStdString(),
        baselineScopeFor(record));
    m_task_already_deployed = existing && existing->ok();
    bool group_gates_ready = true;
    if (m_group_bundle_mode) {
        m_task_already_deployed = !m_group_gate_inputs.empty();
        for (const DeployGateInput& item : m_group_gate_inputs) {
            group_gates_ready = group_gates_ready && evaluate_deploy_gate(item).deployable();
            const auto item_receipt = latest_deployment_for(
                material_root, item.task.source_task_id, baselineScopeFor(record));
            const QString item_target = QDir(m_selected_target_root).filePath(
                from_utf8(item.task.relative_path));
            const auto current_fingerprint = fingerprint_file(item_target);
            const bool target_matches_received = current_fingerprint.has_value() &&
                current_fingerprint->size_bytes == item.task.size_bytes &&
                current_fingerprint->sha256 == QString::fromStdString(item.task.digest).toLower();
            if (!item_receipt || !item_receipt->ok() || !target_matches_received) {
                m_task_already_deployed = false;
            }
            if (item_receipt &&
                (item_receipt->status == DeploymentStatus::kNeedsRecovery ||
                 item_receipt->status == DeploymentStatus::kAborted) &&
                std::filesystem::exists(deployment_journal_path(material_root,
                                                                 item_receipt->task_id))) {
                m_task_recovery_blocked = true;
                m_recovery_task_id = from_utf8(item_receipt->task_id);
                m_existing_summary->setText(QStringLiteral("群组中的“%1”需要先恢复核对。")
                    .arg(from_utf8(item.task.relative_path)));
            }
        }
    }
    if (existing && !existing->ok()) {
        int completed = 0;
        for (const DeploymentItemResult& item : existing->items) {
            if (item.post_verified && item.status == DeploymentStatus::kDeployed) ++completed;
        }
        const int unfinished = static_cast<int>(existing->items.size()) - completed;
        const QString recovery_state = existing->status == DeploymentStatus::kRecovered
                                           ? QStringLiteral("恢复已完成，可重试")
                                           : QStringLiteral("可创建新尝试");
        m_existing_summary->setText(
            QStringLiteral("上次写入：%1 项部署完成 · %2 项未完成 · %3。暂存和已有备份均保留。")
                .arg(completed).arg(std::max(0, unfinished)).arg(recovery_state));
    }
    m_recover->setVisible(m_task_recovery_blocked);
    m_recover->setEnabled(m_task_recovery_blocked && !m_busy);
    if (m_task_already_deployed) {
        m_gate_summary->setText(QStringLiteral("此任务已有成功回执，不会重复写入。"));
    } else if (m_task_recovery_blocked) {
        const QString detail = latest_any ? from_utf8(latest_any->failure) : QString{};
        m_gate_summary->setText(
            QStringLiteral("此任务上次未完成：%1。暂存、事务记录和已有备份仍保留，尚未显示为同步完成。\n"
                           "请选择“恢复上次写入”，核对已完成和未完成项后再创建独立重试。")
                .arg(deployment_status_label(latest_any->status)));
    } else if (existing && !existing->ok()) {
        m_gate_summary->setText(
            QStringLiteral("上次执行记录已保留。确认目标内容和酒馆状态后，可创建新的部署尝试。"));
    } else if (m_target_invalid) {
        m_gate_summary->setText(QStringLiteral("目标路径不安全，已阻止写入。"));
    } else if (m_target_conflict) {
        m_gate_summary->setText(
            QStringLiteral("同一资料存在不同修改。选择“保留完整副本”后，可完整保留收到的角色或聊天内容。"));
    } else if (!gate.deployable() || !group_gates_ready) {
        m_gate_summary->setText(QStringLiteral("%1\n下一步：%2")
                                    .arg(from_utf8(gate.summary), from_utf8(gate.next_step)));
    } else if (m_target_exists && !m_backup_confirmation->isChecked()) {
        m_gate_summary->setText(
            QStringLiteral("设备、资料映射、暂存和酒馆状态已核对。请确认先备份再替换。"));
    } else {
        m_gate_summary->setText(
            QStringLiteral("预览已就绪：%1\n确认后将备份（如有）、写入并复验。")
                .arg(relative_path));
    }

    const bool ready = gate.deployable() && group_gates_ready && !m_target_invalid &&
                       !m_target_conflict &&
                       (!m_target_exists || m_backup_confirmation->isChecked()) &&
                       !m_task_already_deployed && !m_task_recovery_blocked;
    m_deploy->setEnabled(ready);
}

void NativeDeploymentDialog::deploySelected() {
    if (m_busy) return;
    NativeTaskRecord record;
    if (!selectedTask(&record)) return;
    refreshPreview();
    if (!m_current_gate_input.has_value() || !m_deploy->isEnabled()) return;

    const DeployGateInput input = *m_current_gate_input;
    const bool grouped = m_group_bundle_mode;
    const bool settings_merged = m_settings_merge_ready;
    const QString settings_target_file = m_target_file;
    const QString settings_baseline = settings_baseline_path(m_material_root,
        m_current_gate_input->task.scope_id);
    const std::vector<DeployGateInput> deployment_inputs = grouped
        ? m_group_gate_inputs : std::vector<DeployGateInput>{input};
    const QString task_id = record.task_id;
    const QString data_root = m_material_root;
    const std::string mapping_id = record.mapping_id.toStdString();
    const std::string device_pair = record.peer.toStdString();
    const auto snapshot_state = m_runtime_snapshot;
    auto* const dialog = this;
    m_cancel_requested.store(false);
    setBusy(true);

    m_worker = std::thread([dialog, input, deployment_inputs, grouped, settings_merged,
                            settings_target_file, settings_baseline, task_id, data_root,
                            mapping_id, device_pair, snapshot_state] {
        BaselineStore baseline_store(path_from_utf8(data_root.toStdString()),
                                     input.task.scope_id);
        std::string baseline_error;
        core::Baseline baseline =
            baseline_store.load(mapping_id, device_pair, &baseline_error);
        if (!baseline_error.empty()) {
            const QString message =
                QStringLiteral("同步记录无法读取，尚未开始写入。原文件和暂存仍保留；请检查应用数据权限后重新检查任务。");
            const QString technical_detail = from_utf8(baseline_error);
            QMetaObject::invokeMethod(
                dialog, [dialog, task_id, message, technical_detail] {
                    dialog->finishDeployment(task_id, message, false, false, technical_detail);
                },
                Qt::QueuedConnection);
            return;
        }

        DeploymentOptions options;
        options.data_space_root = path_from_utf8(data_root.toStdString());
        options.baseline = &baseline;
        options.allow_group_bundle_replacements = grouped;
        options.allow_settings_merge_replacement = settings_merged;
        const DeploymentSnapshotProvider snapshot = [snapshot_state] {
            std::lock_guard<std::mutex> lock(snapshot_state->mutex);
            return snapshot_state->value;
        };
        const DeploymentProgressFn progress = [dialog](const std::string& path,
                                                        const std::string& detail) {
            const QString line = QStringLiteral("%1 · %2")
                                     .arg(QString::fromStdString(path),
                                          QString::fromStdString(detail));
            QMetaObject::invokeMethod(
                dialog, [dialog, line] {
                    if (dialog->m_gate_summary != nullptr) {
                        dialog->m_gate_summary->setText(line);
                    }
                },
                Qt::QueuedConnection);
        };
        const DeploymentCancelFn cancelled = [dialog] {
            return dialog->m_cancel_requested.load();
        };

        DeploymentReceipt receipt;
        bool first_item = true;
        QString recovery_attempt;
        for (DeployGateInput item_input : deployment_inputs) {
            if (dialog->m_cancel_requested.load()) {
                receipt.status = DeploymentStatus::kAborted;
                receipt.aborted = true;
                receipt.failure = "用户取消了群组资料写入";
                break;
            }
            const std::string source_task = item_input.task.source_task_id.empty()
                ? item_input.task.task_id : item_input.task.source_task_id;
            const std::string attempt_id = next_deployment_attempt_id(
                path_from_utf8(data_root.toStdString()), source_task);
            item_input.task.task_id = attempt_id;
            item_input.task.source_task_id = source_task;
            item_input.save.task_id = attempt_id;
            DeploymentReceipt current = execute_deployment(
                item_input, options, snapshot, progress, cancelled);
            if (first_item) {
                receipt = current;
                first_item = false;
            } else {
                receipt.items.insert(receipt.items.end(), current.items.begin(), current.items.end());
                receipt.consensus_changes.insert(receipt.consensus_changes.end(),
                    current.consensus_changes.begin(), current.consensus_changes.end());
                receipt.consensus_advanced = receipt.consensus_advanced || current.consensus_advanced;
                receipt.finished_utc = current.finished_utc;
            }
            if (current.status == DeploymentStatus::kNeedsRecovery ||
                current.status == DeploymentStatus::kAborted) {
                recovery_attempt = from_utf8(current.task_id);
            }
            if (current.ok() && current.status == DeploymentStatus::kAlreadyDeployed) {
                core::TaskResultSet result;
                result.task_id = current.task_id;
                result.mapping_id = current.mapping_id;
                result.device_pair = current.device_pair;
                result.generation = current.generation;
                for (const DeploymentItemResult& deployed : current.items) {
                    if (!deployed.post_verified ||
                        deployed.status != DeploymentStatus::kDeployed) {
                        continue;
                    }
                    core::ItemResult item;
                    item.path = current.relative_path;
                    item.outcome = core::VerificationOutcome::kDeployed;
                    item.detail = "已部署并通过摘要复验";
                    core::ContentId content;
                    content.size_bytes = deployed.size_bytes;
                    content.digest = core::ContentDigest::from_hex(deployed.digest);
                    item.result_state = core::EntrySnapshot::present(content);
                    result.items.push_back(std::move(item));
                    break;
                }
                if (!result.items.empty()) {
                    const auto changes = core::apply_task_result(baseline, result);
                    receipt.consensus_changes.insert(receipt.consensus_changes.end(),
                        changes.begin(), changes.end());
                    receipt.consensus_advanced = receipt.consensus_advanced || std::any_of(
                        changes.begin(), changes.end(),
                        [](const core::ConsensusChange& change) {
                            return change.outcome == core::ConsensusOutcome::kAdded ||
                                   change.outcome == core::ConsensusOutcome::kUpdated ||
                                   change.outcome == core::ConsensusOutcome::kCleared;
                        });
                }
                std::string persist_error;
                if (!result.items.empty() && !baseline_store.save(baseline, &persist_error)) {
                    receipt.failure = "已有同步回执，但同步共识无法重新读取保存：" + persist_error;
                    receipt.status = DeploymentStatus::kFailed;
                }
            }
            if (!current.ok() || !receipt.failure.empty()) {
                receipt.status = current.status;
                receipt.failure = current.failure.empty() ? receipt.failure : current.failure;
                receipt.aborted = current.aborted;
                receipt.task_id = current.task_id;
                break;
            }
        }

        if (grouped && receipt.failure.empty() && receipt.status != DeploymentStatus::kAborted &&
            !first_item) {
            receipt.status = DeploymentStatus::kDeployed;
            receipt.committed = true;
            receipt.source_task_id = task_id.toStdString();
        }
        if (settings_merged && receipt.ok()) {
            QFile merged_target(settings_target_file);
            const QFileInfo baseline_info(settings_baseline);
            const QByteArray contents = merged_target.open(QIODevice::ReadOnly)
                ? merged_target.readAll() : QByteArray{};
            QSaveFile baseline_output(settings_baseline);
            baseline_output.setDirectWriteFallback(false);
            if (contents.isEmpty() || has_symlink_below(data_root, settings_baseline) ||
                !QDir().mkpath(baseline_info.absolutePath()) ||
                !baseline_output.open(QIODevice::WriteOnly) ||
                baseline_output.write(contents) != contents.size() || !baseline_output.commit()) {
                receipt.failure = "设置已写入并复验，但共同设置快照未能安全保存；后续合并会重新要求核对。";
            }
        }

        const bool success = receipt.ok() && receipt.failure.empty();
        const bool cancelled_result =
            receipt.status == DeploymentStatus::kAborted ||
            dialog->m_cancel_requested.load();
        QString detail;
        if (success && grouped) {
            detail = QStringLiteral("群组及关联资料 %1 项已写入并复验。酒馆保持停止，可返回酒馆页重新启动。")
                .arg(receipt.items.size());
        } else if (success && receipt.status == DeploymentStatus::kAlreadyDeployed) {
            detail = QStringLiteral("此文件已完成同步，未重复写入。");
        } else if (success) {
            detail = QStringLiteral(
                "文件已写入酒馆资料并通过复验。同步共识已保存。酒馆保持停止，可返回酒馆页重新启动。");
        } else if (receipt.status == DeploymentStatus::kNeedsRecovery ||
                   receipt.status == DeploymentStatus::kAborted) {
            detail = QStringLiteral(
                "写入已中断，需要先恢复核对。暂存、事务记录和已有备份仍保留；请查看任务中的已完成与未完成项，再点击“恢复上次写入”。");
        } else if (receipt.ok() && !receipt.failure.empty()) {
            detail = QStringLiteral(
                "文件写入已复验，但同步记录未能保存。请勿重复写入；保留的部署回执和暂存仍可核对，先检查应用配置目录权限再重试记录保存。");
        } else if (receipt.status == DeploymentStatus::kConflict) {
            detail = QStringLiteral(
                "任务内容与已有部署记录不一致，已阻止覆盖。暂存和现有资料仍保留；请重新读取共享清单并核对来源内容。");
        } else if (receipt.status == DeploymentStatus::kBlocked) {
            detail = QStringLiteral(
                "安全检查未通过，写入尚未完成。暂存仍保留；重新检查目标映射、酒馆状态和资料预览后再试。");
        } else {
            detail = QStringLiteral(
                "同步未完成。暂存、事务记录和已有备份仍保留；请查看已完成与未完成项，核对目标文件后恢复或重试。");
        }
        const QString technical_detail = from_utf8(receipt.failure);
        QMetaObject::invokeMethod(
            dialog,
            [dialog, task_id, detail, technical_detail, success, cancelled_result, recovery_attempt] {
                dialog->finishDeployment(task_id, detail, success, cancelled_result,
                                         technical_detail, recovery_attempt);
            },
            Qt::QueuedConnection);
    });
}

void NativeDeploymentDialog::recoverSelected() {
    if (m_busy || m_recovery_task_id.isEmpty()) return;
    const QString source_id = m_task_selector->currentData().toString();
    const QString attempt_id = m_recovery_task_id;
    const QString data_root = m_material_root;
    auto* const dialog = this;
    setBusy(true);
    m_worker = std::thread([dialog, source_id, attempt_id, data_root] {
        const DeploymentReceipt receipt = recover_deployment(
            path_from_utf8(data_root.toStdString()), attempt_id.toStdString());
        const bool recovered = receipt.status == DeploymentStatus::kRecovered;
        const QString detail = recovered
            ? QStringLiteral("恢复核对完成。目标已回到可确认状态，原暂存和备份仍保留；可重新预览后重试。")
            : QStringLiteral("恢复核对未完成。原文件、暂存和事务记录仍保留；请检查目标目录权限或占用情况，再点击“恢复上次写入”重试。");
        const QString technical_detail = from_utf8(receipt.failure);
        QMetaObject::invokeMethod(dialog,
            [dialog, source_id, detail, technical_detail, recovered] {
                if (dialog->m_worker.joinable()) dialog->m_worker.join();
                dialog->setBusy(false);
                dialog->reloadTasks();
                const int index = dialog->m_task_selector->findData(source_id);
                if (index >= 0) dialog->m_task_selector->setCurrentIndex(index);
                dialog->refreshPreview();
                dialog->setTechnicalDetails(technical_detail);
                dialog->m_gate_summary->setText(detail);
            }, Qt::QueuedConnection);
    });
}

void NativeDeploymentDialog::finishDeployment(const QString& task_id, const QString& detail,
                                              bool success, bool cancelled,
                                              const QString& technical_detail,
                                              const QString& recovery_attempt_id) {
    if (m_worker.joinable()) m_worker.join();
    if (!success && !recovery_attempt_id.isEmpty()) {
        m_recovery_task_id = recovery_attempt_id;
        m_task_recovery_blocked = true;
    }
    setBusy(false);
    reloadTasks();
    setTechnicalDetails(technical_detail);
    if (success) {
        QString completion = detail;
        if (m_restart_after_deploy && technical_detail.isEmpty()) {
            rotatePortAndRestart(&completion);
        }
        m_restart_after_deploy = false;
        m_gate_summary->setText(completion);
        m_deploy->setEnabled(false);
    } else if (cancelled) {
        m_gate_summary->setText(
            QStringLiteral("同步已中断。暂存、事务记录和已有备份仍保留；请重新检查任务状态，必要时恢复后再重试。"));
    } else {
        m_gate_summary->setText(
            detail.isEmpty()
                ? QStringLiteral("同步未完成。暂存和事务记录仍保留；请检查任务状态后恢复或重试。")
                : detail);
    }
    m_selected_task_id = task_id;
}

void NativeDeploymentDialog::setTechnicalDetails(const QString& detail) {
    m_technical_details = detail;
    const bool available = !detail.trimmed().isEmpty();
    m_diagnostics_text->setPlainText(detail);
    m_diagnostics_toggle->hide();
    m_diagnostics_toggle->setEnabled(available);
    m_diagnostics_text->hide();
}

void NativeDeploymentDialog::setBusy(bool busy) {
    m_busy = busy;
    m_task_selector->setEnabled(!busy);
    m_choose_target->setEnabled(!busy);
    m_fork_target->setEnabled(!busy);
    m_pause_service->setEnabled(!busy && m_pause_service->isVisible());
    m_check_gate->setEnabled(!busy);
    m_recover->setEnabled(!busy && !m_recovery_task_id.isEmpty());
    m_saved_confirmation->setEnabled(!busy);
    m_closed_pages_confirmation->setEnabled(!busy);
    m_backup_confirmation->setEnabled(!busy && m_target_exists);
    m_settings_field_selector->setEnabled(!busy);
    m_settings_keep_target->setEnabled(!busy);
    m_settings_use_incoming->setEnabled(!busy);
    m_deploy->setEnabled(false);
    m_cancel->setText(busy ? QStringLiteral("取消同步") : QStringLiteral("关闭"));
    m_cancel->setEnabled(true);
    m_progress->setVisible(busy);
    if (!busy) refreshPreview();
}

}  // namespace stsync::desktop
