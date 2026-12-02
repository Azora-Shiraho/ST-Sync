#include "pages/install_page.hpp"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QStringList>
#include <QVBoxLayout>

#include <optional>
#include <filesystem>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "widgets/toast_host.hpp"
#include "engine/install_plan.hpp"
#include "engine/git_mirror_policy.hpp"
#include "engine/toolchain.hpp"
#include "runtime/install_controller.hpp"
#include "runtime/tavern_runner.hpp"
#include "runtime/task_controller.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/utf8.hpp"

namespace stsync::desktop {
namespace {

QString text_from_utf8(const std::string& text) {
    if (text.empty()) {
        return QString();
    }
    const QByteArray bytes(text.data(), static_cast<int>(text.size()));
    if (core::utf8::is_well_formed(text)) {
        return QString::fromUtf8(bytes);
    }
    return QString::fromLocal8Bit(bytes);
}

std::string utf8_from_text(const QString& text) {
    const QByteArray bytes = text.toUtf8();
    return std::string(bytes.constData(), static_cast<std::size_t>(bytes.size()));
}

QString stable_id(const QString& prefix, const QString& seed) {
    const std::string digest = core::sha256_hex(utf8_from_text(seed));
    return prefix + QString::fromLatin1(digest.substr(0, 16).c_str());
}

// Interface titles of the install stages. They match the titles the plan itself
// puts into each step, so the list and the running task read the same.
QString stage_title(InstallStage stage) {
    switch (stage) {
        case InstallStage::kDetectDirectory:
            return QStringLiteral("检测目录与权限");
        case InstallStage::kCheckTools:
            return QStringLiteral("准备运行组件");
        case InstallStage::kFetchLauncher:
            return QStringLiteral("获取官方 Launcher");
        case InstallStage::kFetchSource:
            return QStringLiteral("获取程序源码");
        case InstallStage::kCheckoutVersion:
            return QStringLiteral("对齐版本");
        case InstallStage::kPrepareDependencies:
            return QStringLiteral("安装依赖");
        case InstallStage::kValidate:
            return QStringLiteral("校验与记录");
        case InstallStage::kRecordProfile:
            return QStringLiteral("写入目录档案");
    }
    return QStringLiteral("未知阶段");
}

StatusPill::Tone tone_for_state(TaskStageState state) {
    switch (state) {
        case TaskStageState::kSucceeded:
            return StatusPill::Tone::kSuccess;
        case TaskStageState::kFailed:
            return StatusPill::Tone::kDanger;
        case TaskStageState::kRunning:
            return StatusPill::Tone::kInfo;
        case TaskStageState::kCancelled:
            return StatusPill::Tone::kWarning;
        case TaskStageState::kSkipped:
        case TaskStageState::kPending:
            return StatusPill::Tone::kNeutral;
    }
    return StatusPill::Tone::kNeutral;
}

Icon icon_for_state(TaskStageState state) {
    switch (state) {
        case TaskStageState::kSucceeded:
            return Icon::kCheck;
        case TaskStageState::kFailed:
            return Icon::kAlert;
        case TaskStageState::kRunning:
            return Icon::kSync;
        case TaskStageState::kCancelled:
            return Icon::kClose;
        case TaskStageState::kSkipped:
            return Icon::kArrowRight;
        case TaskStageState::kPending:
            return Icon::kClock;
    }
    return Icon::kClock;
}

struct ResolvedTakeoverPaths {
    QString instanceDir;
    QString dataSpaceRoot;
    bool valid = false;
};

bool looks_like_tavern_dir(const QString& dirPath) {
    if (dirPath.isEmpty()) return false;
    const QDir dir(dirPath);
    return dir.exists() &&
           QFileInfo(dir.filePath(QStringLiteral("server.js"))).isFile() &&
           QFileInfo(dir.filePath(QStringLiteral("package.json"))).isFile();
}

ResolvedTakeoverPaths resolve_takeover_paths(const QString& rawInput, const Profile& profile) {
    ResolvedTakeoverPaths out;
    const QString cleaned = QDir::cleanPath(rawInput.trimmed());
    if (cleaned.isEmpty() || !QFileInfo(cleaned).isDir()) return out;

    const QString profileRoot = QDir::cleanPath(text_from_utf8(profile.data_space_root));
    auto withinRoot = [&](const QString& child, const QString& root) -> bool {
        if (root.isEmpty()) return false;
        return relative_inside(utf8_from_text(root), utf8_from_text(child)).has_value();
    };

    // 1. User selected the SillyTavern folder directly.
    if (looks_like_tavern_dir(cleaned)) {
        out.instanceDir = QDir::toNativeSeparators(cleaned);
        out.dataSpaceRoot = QDir::toNativeSeparators(
            withinRoot(cleaned, profileRoot) ? profileRoot : QFileInfo(cleaned).absolutePath());
        out.valid = true;
        return out;
    }

    // 2. User selected a workspace / launcher parent directory.
    if (const auto* active = profile.active_instance(); active != nullptr && !profile.data_space_root.empty()) {
        const QString activeDir = QDir::cleanPath(
            text_from_utf8(resolve_relative(profile.data_space_root, active->relative_path)));
        if (withinRoot(activeDir, cleaned) && looks_like_tavern_dir(activeDir)) {
            out.instanceDir = QDir::toNativeSeparators(activeDir);
            out.dataSpaceRoot = QDir::toNativeSeparators(cleaned);
            out.valid = true;
            return out;
        }
    }
    for (const QString& sub : {QStringLiteral("SillyTavern"), QStringLiteral("Launcher/SillyTavern")}) {
        const QString candidate = QDir(cleaned).filePath(sub);
        if (looks_like_tavern_dir(candidate)) {
            out.instanceDir = QDir::toNativeSeparators(QDir::cleanPath(candidate));
            out.dataSpaceRoot = QDir::toNativeSeparators(cleaned);
            out.valid = true;
            return out;
        }
    }
    const QFileInfoList subdirs =
        QDir(cleaned).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    QString singleMatch;
    int matchCount = 0;
    for (const QFileInfo& sub : subdirs) {
        if (looks_like_tavern_dir(sub.absoluteFilePath())) {
            singleMatch = sub.absoluteFilePath();
            ++matchCount;
        }
    }
    if (matchCount == 1) {
        out.instanceDir = QDir::toNativeSeparators(QDir::cleanPath(singleMatch));
        out.dataSpaceRoot = QDir::toNativeSeparators(cleaned);
        out.valid = true;
    }
    return out;
}

}  // namespace

InstallPage::InstallPage(QWidget* parent) : Page(parent) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    auto* body = new PageBody(this);
    body->setContentMaxWidth(760);
    outer->addWidget(body);
    QWidget* container = body->widget();
    QVBoxLayout* content = body->content();

    m_installButton = new Button(QStringLiteral("安装或更新"), this);
    m_installButton->setVariant(Button::Variant::kPrimary);
    m_installButton->setIcon(Icon::kInstall);
    connect(m_installButton, &QAbstractButton::clicked, this, &InstallPage::startInstall);

    m_chooseButton = new Button(QStringLiteral("选择目录"), this);
    m_chooseButton->setVariant(Button::Variant::kSecondary);
    m_chooseButton->setIcon(Icon::kFolder);
    connect(m_chooseButton, &QAbstractButton::clicked, this, &InstallPage::chooseFolder);

    m_cancelButton = new Button(QStringLiteral("取消任务"), this);
    m_cancelButton->setVariant(Button::Variant::kSecondary);
    m_cancelButton->setIcon(Icon::kClose);
    connect(m_cancelButton, &QAbstractButton::clicked, this, &InstallPage::cancelInstall);

    auto* setupPrompt = new Card(container);
    m_setupPrompt = setupPrompt;
    auto* setupHint = new Label(QStringLiteral("尚未配置酒馆"),
                                TextRole::kSecondary, setupPrompt);
    setupHint->setWordWrap(true);
    setupPrompt->body()->addWidget(setupHint);
    auto* setupAction = new Button(QStringLiteral("前往设置"), setupPrompt);
    setupAction->setVariant(Button::Variant::kSecondary);
    connect(setupAction, &QAbstractButton::clicked, this, &Page::setupRequested);
    setupPrompt->body()->addWidget(setupAction, 0, Qt::AlignLeft);
    content->insertWidget(qMax(0, content->count() - 1), setupPrompt);

    buildRuntimeCard(container, content);
    buildDetectionCard(container, content);
    buildSourceCard(container, content);
    buildStepsCard(container, content);

    connect(&AppSettings::instance(), &AppSettings::profileChanged, this, &InstallPage::refresh);
    refreshRuntimeTools();
    refresh();
}

void InstallPage::buildRuntimeCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* card = new Card(container);
    auto* refreshBtn = new Button(QStringLiteral("检测"), card);
    refreshBtn->setVariant(Button::Variant::kGhost);
    refreshBtn->setIcon(Icon::kRefresh);
    refreshBtn->setCompact(true);
    connect(refreshBtn, &QAbstractButton::clicked, this, [this] {
        refreshRuntimeTools();
        ToastHost::show(this, QStringLiteral("运行环境已刷新"), QString(), ToastTone::kInfo);
    });
    card->body()->addWidget(new SectionHeader(QStringLiteral("运行环境"), QString(), refreshBtn, card));

    auto* grid = new QWidget(card);
    auto* gridLayout = new QHBoxLayout(grid);
    gridLayout->setContentsMargins(0, 0, 0, 0);
    gridLayout->setSpacing(theme.scaled(t.spaceLg));

    auto makeToolTile = [&](const QString& name, Label** detailOut, StatusPill** pillOut) {
        auto* tile = new QWidget(grid);
        auto* tileLayout = new QVBoxLayout(tile);
        tileLayout->setContentsMargins(0, 0, 0, 0);
        tileLayout->setSpacing(theme.scaled(6.0));
        auto* topRow = new QHBoxLayout();
        topRow->setContentsMargins(0, 0, 0, 0);
        topRow->setSpacing(theme.scaled(t.spaceSm));
        auto* titleLbl = new Label(name, TextRole::kBody, tile);
        QFont f = theme.fontBody();
        f.setWeight(QFont::DemiBold);
        titleLbl->setFont(f);
        topRow->addWidget(titleLbl);
        topRow->addStretch(1);
        *pillOut = new StatusPill(tile);
        topRow->addWidget(*pillOut, 0, Qt::AlignVCenter);
        tileLayout->addLayout(topRow);
        *detailOut = new Label(QString(), TextRole::kCaption, tile);
        (*detailOut)->setSelectable(true);
        tileLayout->addWidget(*detailOut);
        gridLayout->addWidget(tile, 1);
    };
    makeToolTile(QStringLiteral("Node.js"), &m_nodePath, &m_nodePill);
    makeToolTile(QStringLiteral("Git"), &m_gitPath, &m_gitPill);
    card->body()->addWidget(grid);

    content->insertWidget(qMax(0, content->count() - 1), card);
}

void InstallPage::refreshRuntimeTools() {
    auto updateTool = [](ToolKind kind, Label* detail, StatusPill* pill) {
        ToolQuery query;
        query.kind = kind;
        const ToolInfo info = locate_tool(query);
        if (info.ok()) {
            const QString ver = text_from_utf8(info.version);
            const QString exe = text_from_utf8(path_to_utf8(info.executable));
            detail->setText(ver.isEmpty() ? exe : ver);
            detail->setToolTip(exe);
            pill->setStatus(Icon::kCheck, QStringLiteral("已就绪"), StatusPill::Tone::kSuccess);
        } else {
            detail->setText(QStringLiteral("未检测到"));
            detail->setToolTip(QString());
            pill->setStatus(Icon::kAlert, QStringLiteral("未安装"), StatusPill::Tone::kWarning);
        }
    };
    if (m_nodePath != nullptr && m_nodePill != nullptr) {
        updateTool(ToolKind::kNode, m_nodePath, m_nodePill);
    }
    if (m_gitPath != nullptr && m_gitPill != nullptr) {
        updateTool(ToolKind::kGit, m_gitPath, m_gitPill);
    }
}

void InstallPage::buildDetectionCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* card = new Card(container);
    m_detectionPill = new StatusPill(card);
    card->body()->addWidget(new SectionHeader(
        QStringLiteral("目录与安装方式"),
        QString(),
        m_detectionPill, card));

    m_pathEdit = new QLineEdit(card);
    m_pathEdit->setPlaceholderText(QStringLiteral("酒馆目录路径"));
    m_pathEdit->setAccessibleName(QStringLiteral("酒馆目录"));
    connect(m_pathEdit, &QLineEdit::textEdited, this, [this] { refresh(); });
    auto* pathRow = new QWidget(card);
    auto* pathLayout = new QHBoxLayout(pathRow);
    pathLayout->setContentsMargins(0, 0, 0, 0);
    pathLayout->setSpacing(theme.scaled(t.spaceSm));
    pathLayout->addWidget(m_pathEdit, 1);
    m_chooseButton->setParent(pathRow);
    pathLayout->addWidget(m_chooseButton);
    m_pathField = new FormField(QStringLiteral("目录"), pathRow, card);
    m_pathField->setErrorTarget(m_pathEdit);
    card->body()->addWidget(m_pathField);

    m_modeBox = new QComboBox(card);
    m_modeBox->addItem(QStringLiteral("接管已有目录"));
    m_modeBox->addItem(QStringLiteral("安装或更新官方 ST"));
    m_modeBox->addItem(QStringLiteral("安装官方 Launcher"));
    connect(m_modeBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        updateSourceVisibility();
        refresh();
    });
    m_modeField = new FormField(QStringLiteral("安装方式"), m_modeBox, card);
    card->body()->addWidget(m_modeField);
    content->insertWidget(qMax(0, content->count() - 1), card);
}

void InstallPage::buildSourceCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* card = new Card(container);
    m_sourceCard = card;
    card->setObjectName(QStringLiteral("installSourceCard"));
    card->body()->addWidget(new SectionHeader(
        QStringLiteral("来源与版本"),
        QString(), nullptr, card));

    m_sourceBox = new QComboBox(card);
    m_sourceBox->addItem(QStringLiteral("官方源"));
    m_sourceBox->addItem(QStringLiteral("镜像源（Gitee）"));
    m_sourceBox->addItem(QStringLiteral("自定义 Git 地址"));
    m_sourceBox->setCurrentIndex(AppSettings::instance().downloadSource() == QLatin1String("mirror")
                                     ? 1
                                     : AppSettings::instance().downloadSource() ==
                                               QLatin1String("custom")
                                           ? 2
                                           : 0);
    connect(m_sourceBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { updateSourceVisibility(); });
    card->body()->addWidget(new FormField(QStringLiteral("下载源"), m_sourceBox, card));

    m_mirrorRow = new QWidget(card);
    auto* mirrorLayout = new QHBoxLayout(m_mirrorRow);
    mirrorLayout->setContentsMargins(0, 0, 0, 0);
    mirrorLayout->setSpacing(theme.scaled(t.spaceSm));
    m_mirrorEdit = new QLineEdit(m_mirrorRow);
    m_mirrorEdit->setPlaceholderText(QStringLiteral("Git 仓库地址"));
    m_mirrorEdit->setAccessibleName(QStringLiteral("自定义 Git 仓库地址"));
    m_mirrorEdit->setText(AppSettings::instance().gitMirror());
    connect(m_mirrorEdit, &QLineEdit::textEdited, this, [](const QString& value) {
        AppSettings::instance().setGitMirror(value);
    });
    mirrorLayout->addWidget(m_mirrorEdit, 1);
    m_mirrorField = new FormField(QStringLiteral("地址"), m_mirrorRow, card);
    card->body()->addWidget(m_mirrorField);

    m_branchEdit = new QLineEdit(card);
    m_branchEdit->setText(QStringLiteral("release"));
    m_branchEdit->setAccessibleName(QStringLiteral("分支"));
    connect(m_branchEdit, &QLineEdit::textEdited, this, [this] { refresh(); });
    m_branchField = new FormField(QStringLiteral("分支"), m_branchEdit, card);
    card->body()->addWidget(m_branchField);

    m_commitEdit = new QLineEdit(card);
    m_commitEdit->setPlaceholderText(QStringLiteral("可选"));
    m_commitEdit->setAccessibleName(QStringLiteral("目标提交"));
    m_commitField = new FormField(QStringLiteral("目标提交"), m_commitEdit, card);
    card->body()->addWidget(m_commitField);

    content->insertWidget(qMax(0, content->count() - 1), card);
}

void InstallPage::buildStepsCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* card = new Card(container);
    m_stepsCard = card;
    card->body()->addWidget(new SectionHeader(
        QStringLiteral("安装步骤"), QString(),
        m_cancelButton, card));

    const std::vector<InstallStage> order = install_stage_order();
    for (std::size_t index = 0; index < order.size(); ++index) {
        auto* row = new QWidget(card);
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(theme.scaled(t.spaceSm));
        auto* column = new QVBoxLayout();
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(theme.scaled(2.0));
        column->addWidget(new Label(stage_title(order[index]), TextRole::kBody, row));
        auto* detail = new Label(QString(), TextRole::kCaption, row);
        detail->setWordWrap(true);
        detail->setSelectable(true);
        column->addWidget(detail);
        layout->addLayout(column, 1);
        auto* pill = new StatusPill(row);
        pill->setStatus(Icon::kClock, task_stage_state_label(TaskStageState::kPending),
                        StatusPill::Tone::kNeutral);
        layout->addWidget(pill, 0, Qt::AlignVCenter);
        card->body()->addWidget(row);
        InstallStepRow entry;
        entry.stage = order[index];
        entry.pill = pill;
        entry.detail = detail;
        m_steps.append(entry);
    }

    m_progressBar = new QProgressBar(card);
    m_progressBar->setTextVisible(false);
    m_progressBar->setFixedHeight(theme.scaled(6.0));
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    card->body()->addWidget(m_progressBar);

    m_planPill = new StatusPill(card);
    m_planPill->setStatus(Icon::kInfo, QStringLiteral("尚未检查"), StatusPill::Tone::kNeutral);
    m_planPill->hide();
    card->body()->addWidget(m_planPill, 0, Qt::AlignLeft);

    m_planNote = new Label(QString(), TextRole::kCaption, card);
    m_planNote->setWordWrap(true);
    m_planNote->setSelectable(true);
    m_planNote->hide();
    card->body()->addWidget(m_planNote);

    m_blockers = new Label(QString(), TextRole::kDanger, card);
    m_blockers->setWordWrap(true);
    m_blockers->setSelectable(true);
    m_blockers->hide();
    card->body()->addWidget(m_blockers);

    m_resultText = new Label(QString(), TextRole::kSecondary, card);
    m_resultText->setWordWrap(true);
    m_resultText->setSelectable(true);
    m_resultText->hide();
    card->body()->addWidget(m_resultText);

    content->insertWidget(qMax(0, content->count() - 1), card);
}

QString InstallPage::pageSubtitle() const {
    return QString();
}

void InstallPage::activate() {
    refresh();
}

InstallSource InstallPage::selectedSource() const {
    switch (m_modeBox->currentIndex()) {
        case 1:
            return InstallSource::kOfficialGit;
        case 2:
            return InstallSource::kLauncherInstall;
        default:
            return InstallSource::kExistingDirectory;
    }
}

void InstallPage::updateSourceVisibility() {
    const bool needs_address = m_sourceBox->currentIndex() == 2;
    m_mirrorRow->setVisible(needs_address);
    m_mirrorField->setVisible(needs_address);
    m_sourceBox->setToolTip(m_sourceBox->currentIndex() == 1
        ? QStringLiteral("第三方 Gitee：https://gitee.com/mirrors/sillytavern.git；按日同步，可能滞后。仅支持官方 SillyTavern，未做克隆验证；Launcher 需明确选择官方源。")
        : QString());
    const bool occupies_directory =
        selectedSource() != InstallSource::kExistingDirectory;
    m_sourceCard->setVisible(hasInstallationContext() && occupies_directory);
    m_modeField->setHint(QString());
    m_commitEdit->setEnabled(occupies_directory);
    m_commitField->setHint(QString());
}

void InstallPage::chooseFolder() {
    const QString chosen = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择酒馆目录"), m_pathEdit->text(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (chosen.isEmpty()) {
        return;
    }
    m_pathEdit->setText(chosen);
    m_pathField->clearError();
    refresh();
}

void InstallPage::setProfile(const Profile& profile) {
    m_profile = profile;
    const TavernInstance* instance = m_profile.active_instance();
    if (!m_running && instance != nullptr && !m_profile.data_space_root.empty()) {
        const QString current = QDir::cleanPath(m_pathEdit->text().trimmed());
        const QString spaceRoot = QDir::cleanPath(text_from_utf8(m_profile.data_space_root));
        const QString instanceDir = QDir::toNativeSeparators(
            text_from_utf8(resolve_relative(m_profile.data_space_root, instance->relative_path)));
        if (current.isEmpty() || QString::compare(current, spaceRoot, Qt::CaseInsensitive) == 0) {
            m_pathEdit->setText(instanceDir);
        }
    }
    refresh();
}

void InstallPage::beginFirstInstall(const QString& data_space_root) {
    m_firstInstallPending = true;
    m_pathEdit->setText(QDir::toNativeSeparators(QDir::cleanPath(data_space_root)));
    m_modeBox->setCurrentIndex(1);
    m_sourceBox->setCurrentIndex(AppSettings::instance().downloadSource() == QLatin1String("mirror") ? 1
        : AppSettings::instance().downloadSource() == QLatin1String("custom") ? 2 : 0);
    m_mirrorEdit->setText(AppSettings::instance().gitMirror());
    refresh();
}

void InstallPage::beginPeerInstall(const QString& instance_directory) {
    m_firstInstallPending = true;
    m_pathEdit->setText(QDir::toNativeSeparators(QDir::cleanPath(instance_directory)));
    m_modeBox->setCurrentIndex(0);
    refresh();
}

void InstallPage::beginUpdateExisting() {
    if (const TavernInstance* active = m_profile.active_instance();
        active != nullptr && !m_profile.data_space_root.empty()) {
        const QString instanceDir = QDir::toNativeSeparators(
            text_from_utf8(resolve_relative(m_profile.data_space_root, active->relative_path)));
        if (!instanceDir.isEmpty()) {
            m_pathEdit->setText(instanceDir);
        }
    }
    m_modeBox->setCurrentIndex(1);
    const QString src = AppSettings::instance().downloadSource();
    m_sourceBox->setCurrentIndex(src == QLatin1String("mirror") ? 1
                                 : src == QLatin1String("custom") ? 2 : 0);
    m_mirrorEdit->setText(AppSettings::instance().gitMirror());
    m_pathField->clearError();
    refresh();
}

void InstallPage::confirmFirstInstallProfileStored(bool stored, const QString& error) {
    if (!stored) {
        m_resultText->setText(QStringLiteral("安装已完成，但目录档案没有保存：%1\n"
                                             "请处理档案错误后重试保存；首次设置仍保持未完成。")
                                  .arg(error.isEmpty() ? QStringLiteral("未知保存错误") : error));
        return;
    }
    if (m_installAwaitingProfileSave && m_install != nullptr) {
        QString journal_error;
        if (!m_install->acknowledge_profile_saved(&journal_error)) {
            m_resultText->setText(journal_error);
        }
    }
    if (m_installAwaitingProfileSave) m_recoveryRequest.reset();
    m_installAwaitingProfileSave = false;
    if (!m_firstInstallPending) return;
    m_firstInstallPending = false;
    AppSettings::instance().setOnboardingCompleted(true);
}

void InstallPage::setControllers(TaskController* tasks, InstallController* install) {
    m_tasks = tasks;
    if (m_install == install) {
        return;
    }
    if (m_install != nullptr) {
        disconnect(m_install, nullptr, this, nullptr);
    }
    m_install = install;
    if (m_install != nullptr) {
        QString recovery_error;
        m_recoveryRequest = m_install->pending_request(&recovery_error);
        if (m_recoveryRequest) {
            m_firstInstallPending = !AppSettings::instance().onboardingCompleted();
            const auto& r = *m_recoveryRequest;
            m_modeBox->setCurrentIndex(r.source == InstallSource::kExistingDirectory ? 0 :
                                      r.source == InstallSource::kLauncherInstall ? 2 : 1);
            const auto root = r.source == InstallSource::kExistingDirectory ? r.instance_directory : r.data_space_root;
            m_pathEdit->setText(QDir::toNativeSeparators(text_from_utf8(path_to_utf8(root))));
            m_branchEdit->setText(text_from_utf8(r.branch));
            m_commitEdit->setText(text_from_utf8(r.target_commit));
            const bool preset = r.mirror_url == kBuiltinGitMirror;
            const bool legacyMirror = !r.git_mirror_prefix.empty() ||
                                      (!r.mirror_url.empty() && !preset);
            m_sourceBox->setCurrentIndex(preset ? 1 : legacyMirror ||
                r.repository_url != "https://github.com/SillyTavern/SillyTavern" ? 2 : 0);
            m_mirrorEdit->setText(preset ? AppSettings::instance().gitMirror()
                : text_from_utf8(!r.git_mirror_prefix.empty() ? r.git_mirror_prefix
                    : legacyMirror ? r.mirror_url : r.repository_url));
            m_resultText->setText(QStringLiteral("发现上次未完成的安装或更新，已恢复位置与版本。核对后点击继续；不会自动执行。下载暂存与已有内容均保留，连接凭据使用当前设置。"));
        } else if (!recovery_error.isEmpty()) {
            m_resultText->setText(recovery_error);
        }
        connect(m_install, &InstallController::stage_detail, this,
                [this](const QString& stage_id, const QString& detail) {
                    showStageDetail(stage_id, detail);
                });
        connect(m_install, &InstallController::finished, this, [this](const InstallOutcome& outcome) {
            handleFinished(outcome.ok, outcome.cancelled, outcome.error, outcome.failed_stage,
                           outcome.instance, outcome.commit, outcome.version,
                           outcome.dependencies_ready);
        });
    }
    if (m_tasks != nullptr) {
        connect(m_tasks, &TaskController::progress_changed, this,
                [this](const QString&, int percent, const QString&) {
                    if (m_running) {
                        m_progressBar->setValue(qBound(0, percent, 100));
                    }
                });
        connect(m_tasks, &TaskController::finished, this,
                [this](const QString&, const TaskController::Outcome&) { refresh(); });
    }
    refresh();
}

void InstallPage::setRunner(TavernRunner* runner) {
    if (m_runner) disconnect(m_runner, nullptr, this, nullptr);
    m_runner = runner;
    if (!runner) return;
    connect(runner, &TavernRunner::operation_finished, this,
        [this](const QString& operation, const QString& error) {
            if (operation == QStringLiteral("stop") && m_waitingForStop && !m_runner->busy()) {
                const auto request = *m_waitingForStop;
                const QString root = m_waitingRoot;
                m_waitingForStop.reset();
                m_running = false;
                if (!error.isEmpty()) {
                    if (m_maintenanceHeld) m_runner->set_maintenance(false);
                    m_maintenanceHeld = false;
                    m_serviceWasRunning = false;
                    m_resultText->setText(QStringLiteral("酒馆未能安全停止，更新尚未开始：%1").arg(error));
                    refresh();
                    return;
                }
                if (!m_closing) startPreparedInstall(request, root);
            } else if (operation == QStringLiteral("start") && m_restoringService) {
                m_restoringService = false;
                m_running = false;
                m_resultText->setText(m_resultText->text() + (error.isEmpty()
                    ? QStringLiteral("\n恢复启动任务已完成，请在运行页查看服务状态。")
                    : QStringLiteral("\n恢复启动未完成：%1").arg(error)));
                refresh();
            }
        });
}

void InstallPage::cancelForWindowClose() {
    m_closing = true;
    m_waitingForStop.reset();
    m_restoringService = false;
    m_serviceWasRunning = false;
    m_running = m_install && m_install->running();
    if (m_running) {
        // Cancellation is asynchronous: retain the maintenance gate until the
        // controller reports completion, so no service can race pending writes.
        m_install->cancel();
    } else {
        if (m_maintenanceHeld && m_runner) m_runner->set_maintenance(false);
        m_maintenanceHeld = false;
    }
}

QString InstallPage::restoreServiceAfterMaintenance(bool updateSucceeded) {
    if (m_maintenanceHeld && m_runner) m_runner->set_maintenance(false);
    m_maintenanceHeld = false;
    if (!m_serviceWasRunning) return QString();
    m_serviceWasRunning = false;
    if (!updateSucceeded || m_runner == nullptr) {
        return QStringLiteral("更新结束后酒馆保持停止；请核对程序和依赖后再启动。\n");
    }
    if (m_runner->intent().intent_version != m_maintenanceIntentVersion ||
        m_runner->intent().wants_running()) {
        return QStringLiteral("运行状态已由使用者调整，已保留当前选择。\n");
    }
    if (!m_runner->request_start(false))
        return QStringLiteral("更新已完成，运行管理正忙，请在运行页手动启动。\n");
    m_restoringService = true;
    m_running = true;
    return QStringLiteral("更新已完成，正在后台恢复酒馆启动。\n");
}

void InstallPage::setBlockers(const InstallPlan& plan) {
    QStringList required;
    QStringList optional;
    for (const InstallBlocker& blocker : plan.blockers) {
        const QString line =
            QStringLiteral("· %1：%2").arg(text_from_utf8(blocker.tool), text_from_utf8(blocker.detail));
        if (blocker.requirement == ToolRequirement::kRequired) {
            required.append(line);
        } else {
            optional.append(line);
        }
    }
    m_blockedCount = static_cast<int>(required.size());
    m_blockersText.clear();
    if (!required.isEmpty()) {
        m_blockersText +=
            QStringLiteral("阻塞项（修正后才能开始）：\n%1").arg(required.join(QLatin1Char('\n')));
    }
    if (!optional.isEmpty()) {
        if (!m_blockersText.isEmpty()) {
            m_blockersText += QLatin1Char('\n');
        }
        m_blockersText +=
            QStringLiteral("限制项（不影响接管与记录，但影响运行）：\n%1").arg(optional.join(QLatin1Char('\n')));
    }
    if (m_blockers != nullptr) {
        m_blockers->setText(m_blockersText);
    }

    QStringList summary;
    summary.append(QStringLiteral("阶段 %1 个 · 工具 Git %2 · Node %3 · npm %4")
                       .arg(plan.steps.size())
                       .arg(plan.tools.git.ok() ? text_from_utf8(path_to_utf8(plan.tools.git.executable))
                                                : QStringLiteral("未找到"))
                       .arg(plan.tools.node.ok() ? text_from_utf8(path_to_utf8(plan.tools.node.executable))
                                                 : QStringLiteral("未找到"))
                       .arg(plan.tools.npm.ok() ? text_from_utf8(path_to_utf8(plan.tools.npm.executable))
                                                : QStringLiteral("未找到")));
    if (const InstallStep* fetch = plan.find(InstallStage::kFetchSource)) {
        summary.append(QStringLiteral("源码阶段：%1").arg(text_from_utf8(fetch->title)));
    }
    if (const InstallStep* dependencies = plan.find(InstallStage::kPrepareDependencies)) {
        summary.append(QStringLiteral("依赖阶段：%1（%2）")
                           .arg(text_from_utf8(dependencies->title),
                                dependencies->kind == InstallStepKind::kCommand
                                    ? QStringLiteral("调用 npm")
                                    : QStringLiteral("环境内完成")));
    }
    m_planSummary = summary.join(QStringLiteral(" · "));
    if (m_planNote != nullptr) {
        m_planNote->setText(m_planSummary);
    }
    if (m_planPill != nullptr) {
        if (m_blockedCount > 0) {
            m_planPill->setStatus(Icon::kAlert, QStringLiteral("存在阻塞项"), StatusPill::Tone::kDanger);
        } else if (!optional.isEmpty()) {
            m_planPill->setStatus(Icon::kInfo, QStringLiteral("可执行（有组件限制）"),
                                  StatusPill::Tone::kWarning);
        } else {
            m_planPill->setStatus(Icon::kCheck, QStringLiteral("计划就绪"),
                                  StatusPill::Tone::kSuccess);
        }
    }
}

void InstallPage::resetStepStates() {
    for (int index = 0; index < m_steps.size(); ++index) {
        setStepState(index, TaskStageState::kPending, QString());
    }
    m_activeStep = -1;
    m_failedStage = -1;
    m_resumableStage = -1;
    m_progressBar->setValue(0);
    m_resultText->setText(QString());
}

void InstallPage::setStepState(int index, TaskStageState state, const QString& detail) {
    if (index < 0 || index >= m_steps.size()) {
        return;
    }
    InstallStepRow& row = m_steps[index];
    if (row.pill != nullptr) {
        row.pill->setStatus(icon_for_state(state), task_stage_state_label(state),
                            tone_for_state(state));
    }
    if (row.detail != nullptr && !detail.isEmpty()) {
        row.detail->setText(detail);
    }
}

int InstallPage::index_for_stage_id(const QString& stage_id) const {
    const std::vector<InstallStage> order = install_stage_order();
    bool numeric = false;
    const int as_number = stage_id.toInt(&numeric);
    if (numeric && as_number >= 0 && as_number < static_cast<int>(order.size())) {
        return as_number;
    }
    const std::string wanted = utf8_from_text(stage_id);
    for (std::size_t index = 0; index < order.size(); ++index) {
        if (wanted == to_string(order[index])) {
            return static_cast<int>(index);
        }
    }
    // The plan step titles are the last fallback, so a controller that reports a
    // title instead of an identifier still lights the right row.
    for (std::size_t index = 0; index < order.size(); ++index) {
        if (stage_id == stage_title(order[index])) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

void InstallPage::showStageDetail(const QString& stage_id, const QString& detail) {
    const int index = index_for_stage_id(stage_id);
    if (index < 0) {
        return;
    }
    for (int earlier = 0; earlier < index; ++earlier) {
        if (m_steps[earlier].pill != nullptr &&
            m_steps[earlier].pill->text() == task_stage_state_label(TaskStageState::kPending)) {
            setStepState(earlier, TaskStageState::kSucceeded, QString());
        }
    }
    m_activeStep = index;
    setStepState(index, TaskStageState::kRunning, detail);
}

void InstallPage::startInstall() {
    if (m_running || m_closing) return;
    if (m_recoveryRequest &&
        (!m_recoveryRequest->git_mirror_prefix.empty() ||
         (!m_recoveryRequest->mirror_url.empty() &&
          m_recoveryRequest->mirror_url != kBuiltinGitMirror))) {
        m_resultText->setText(QStringLiteral(
            "旧任务使用自填镜像地址，任务记录与原地址已保留。不能将其静默改成内置镜像或自定义仓库继续；"
            "需先明确处理该旧任务的来源迁移。本次未执行安装、下载或改写记录。"));
        refresh();
        return;
    }
    if (!hasInstallationContext()) {
        emit setupRequested();
        return;
    }
    m_pathField->clearError();
    m_resultText->setText(QString());
    m_failedStage = -1;
    m_resumableStage = -1;

    const QString typed = m_pathEdit->text().trimmed();
    if (typed.isEmpty()) {
        m_pathField->setError(QStringLiteral("请先选择酒馆目录或资料空间。"));
        m_pathEdit->setFocus();
        return;
    }
    const QFileInfo info(typed);
    if (selectedSource() == InstallSource::kExistingDirectory && !info.isDir()) {
        m_pathField->setError(
            QStringLiteral("接管已有目录需要选择已存在的目录：%1").arg(typed));
        m_pathEdit->setFocus();
        return;
    }
    if (selectedSource() != InstallSource::kExistingDirectory) {
        const QString writable_root = info.exists() ? typed : info.absolutePath();
        if (!QFileInfo(writable_root).isWritable()) {
            m_pathField->setError(
                QStringLiteral("安装位置不可写：%1（请换一个目录或调整权限）").arg(writable_root));
            m_pathEdit->setFocus();
            return;
        }
    }

    const TavernInstance* active = m_profile.active_instance();
    const QString native_root = QDir::toNativeSeparators(QDir::cleanPath(typed));
    InstallRequest request;
    request.source = selectedSource();
    request.branch = m_branchEdit->text().trimmed().isEmpty()
                         ? std::string("release")
                         : utf8_from_text(m_branchEdit->text().trimmed());
    request.target_commit = utf8_from_text(m_commitEdit->text().trimmed());
    request.proxy = utf8_from_text(AppSettings::instance().proxy());
    if (m_sourceBox->currentIndex() == 1) {
        request.mirror_url = std::string(kBuiltinGitMirror);
    } else if (m_sourceBox->currentIndex() == 2) {
        request.repository_url = utf8_from_text(m_mirrorEdit->text().trimmed());
        if (request.repository_url.empty()) {
            m_mirrorField->setError(QStringLiteral("请输入自定义 Git 仓库地址。"));
            m_mirrorEdit->setFocus();
            return;
        }
    }
    if (request.source == InstallSource::kExistingDirectory && request.repository_url.empty()) {
        // A takeover never downloads; the field is only kept for completeness.
        request.repository_url = "https://github.com/SillyTavern/SillyTavern";
    }

    if (request.source == InstallSource::kExistingDirectory) {
        const ResolvedTakeoverPaths resolved = resolve_takeover_paths(native_root, m_profile);
        if (!resolved.valid) {
            const QString msg = QStringLiteral("所选目录中未找到酒馆程序（缺少 server.js / package.json），请选择 SillyTavern 目录。");
            m_pathField->setError(msg);
            m_pathEdit->setFocus();
            ToastHost::show(this, QStringLiteral("目录不是有效的酒馆程序"), msg, ToastTone::kWarning);
            return;
        }
        m_pathEdit->setText(resolved.instanceDir);
        request.instance_directory = path_from_utf8(utf8_from_text(resolved.instanceDir));
        request.data_space_root = path_from_utf8(utf8_from_text(resolved.dataSpaceRoot));
        request.entry_relative_path = active != nullptr && !active->entry_relative_path.empty()
                                          ? active->entry_relative_path
                                          : std::string("server.js");
    } else {
        request.entry_relative_path = active != nullptr && !active->entry_relative_path.empty()
                                          ? active->entry_relative_path
                                          : std::string("server.js");
        request.install_launcher = request.source == InstallSource::kLauncherInstall;
        if (request.install_launcher) {
            request.data_space_root = path_from_utf8(utf8_from_text(native_root));
            request.launcher_directory =
                path_from_utf8(utf8_from_text(native_root + QStringLiteral("/Launcher")));
            request.instance_directory = request.launcher_directory / "SillyTavern";
        } else {
            // If the selected path is already a SillyTavern checkout (or contains one),
            // update it in place instead of cloning into a nested SillyTavern/SillyTavern folder.
            const ResolvedTakeoverPaths existing = resolve_takeover_paths(native_root, m_profile);
            if (existing.valid) {
                request.instance_directory = path_from_utf8(utf8_from_text(existing.instanceDir));
                request.data_space_root = path_from_utf8(utf8_from_text(existing.dataSpaceRoot));
            } else {
                request.data_space_root = path_from_utf8(utf8_from_text(native_root));
                QString instance_directory = QDir(native_root).filePath(QStringLiteral("SillyTavern"));
                if (active != nullptr) {
                    const QString resolved = QDir::toNativeSeparators(
                        text_from_utf8(resolve_relative(m_profile.data_space_root, active->relative_path)));
                    const auto active_within_root =
                        relative_inside(utf8_from_text(native_root), utf8_from_text(resolved));
                    if (!resolved.isEmpty() && QFileInfo(resolved).isDir() &&
                        active_within_root.has_value()) {
                        instance_directory = resolved;
                    }
                }
                request.instance_directory =
                    path_from_utf8(utf8_from_text(QDir::toNativeSeparators(instance_directory)));
            }
        }
    }

    if (request.source != InstallSource::kExistingDirectory) {
        std::error_code directory_error;
        const bool existing_repository =
            std::filesystem::is_directory(request.instance_directory / ".git", directory_error) &&
            !directory_error;
        if (!existing_repository &&
            std::filesystem::is_directory(request.instance_directory, directory_error) &&
            !directory_error) {
            QStringList entries;
            std::error_code iterator_error;
            for (std::filesystem::directory_iterator it(request.instance_directory, iterator_error), end;
                 !iterator_error && it != end && entries.size() < 8; it.increment(iterator_error)) {
                entries.append(text_from_utf8(path_to_utf8(it->path().filename())));
            }
            if (iterator_error || !entries.isEmpty()) {
                m_pathField->setError(
                    QStringLiteral("安装目标已有内容，现场已保留。请选择空目录；预览：%1")
                        .arg(entries.isEmpty() ? QStringLiteral("目录内容无法完整读取")
                                               : entries.join(QStringLiteral("、"))));
                m_pathEdit->setFocus();
                m_resultText->setText(QStringLiteral("尚未开始安装，目标内容未修改。"));
                return;
            }
        }
    }

    const QString relative_root = QDir::toNativeSeparators(
        text_from_utf8(path_to_utf8(request.data_space_root)));
    bool updates_active_instance = false;
    if (active != nullptr && !active->relative_path.empty()) {
        const QString active_path = QDir::cleanPath(QFileInfo(QDir::toNativeSeparators(
            text_from_utf8(resolve_relative(m_profile.data_space_root, active->relative_path))))
                                                                  .absoluteFilePath());
        const QString request_path = QDir::cleanPath(QFileInfo(QDir::toNativeSeparators(
            text_from_utf8(path_to_utf8(request.instance_directory))))
                                                                    .absoluteFilePath());
#if defined(Q_OS_WIN)
        updates_active_instance = QString::compare(active_path, request_path, Qt::CaseInsensitive) == 0;
#else
        updates_active_instance = active_path == request_path;
#endif
    }
    if (updates_active_instance) {
        request.instance_id = active->instance_id;
    } else {
        request.instance_id = utf8_from_text(stable_id(
            QStringLiteral("instance-"),
            relative_root + QLatin1Char('|') + text_from_utf8(path_to_utf8(request.instance_directory))));
    }

    // Preserve an unfinished task's identity and nonstandard layout only while
    // the user is still targeting the same recovered directory and method.
    if (m_recoveryRequest && request.source == m_recoveryRequest->source &&
        request.data_space_root.lexically_normal() == m_recoveryRequest->data_space_root.lexically_normal() &&
        (request.source != InstallSource::kExistingDirectory ||
         request.instance_directory.lexically_normal() == m_recoveryRequest->instance_directory.lexically_normal())) {
        request.instance_id = m_recoveryRequest->instance_id;
        request.instance_directory = m_recoveryRequest->instance_directory;
        request.entry_relative_path = m_recoveryRequest->entry_relative_path;
        request.launcher_directory = m_recoveryRequest->launcher_directory;
        request.install_launcher = m_recoveryRequest->install_launcher;
        request.launcher_repository_url = m_recoveryRequest->launcher_repository_url;
        request.npm_registry = m_recoveryRequest->npm_registry;
        // Legacy mirror journals are blocked above pending explicit migration;
        // never restore an invisible prefix rewrite into a new task.
    }

    if (m_install == nullptr) {
        m_planPill->setStatus(Icon::kAlert, QStringLiteral("运行层未接入"), StatusPill::Tone::kWarning);
        m_resultText->setText(
            QStringLiteral("运行层尚未接入，无法执行真实安装；目录与工具检查完成后仍需任务控制器"
                           "驱动。"));
        return;
    }

    const InstallTools tools = locate_install_tools(request);
#ifdef Q_OS_WIN
    const bool missing_git = !tools.git.ok() &&
        (request.source != InstallSource::kExistingDirectory || request.install_launcher);
    if (missing_git || !tools.node.ok() || !tools.npm.ok()) {
        const auto answer = QMessageBox::question(this, QStringLiteral("准备缺少的运行组件"),
            QStringLiteral("是否下载缺少的 Git 2.56.0.4、Node.js 24.22.1 与 npm？\n"
                           "仅从 Git for Windows 和 Node.js 官方源获取并核对固定 SHA-256，"
                           "保存在本机用户组件目录，不覆盖现有环境或酒馆资料。\n"
                           "下载失败可重试，也可先自行安装官方组件。"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        request.prepare_missing_tools = answer == QMessageBox::Yes;
    }
#endif
    const bool existing_repository = QFileInfo(
        QDir::toNativeSeparators(text_from_utf8(path_to_utf8(request.instance_directory))) +
        QStringLiteral("/.git")).exists();
    const bool dependencies_present = has_dependency_tree(request.instance_directory);
    m_plan = plan_install(request, tools, existing_repository, dependencies_present);
    setBlockers(m_plan);
    if (!m_plan.ok()) {
        m_resultText->setText(
            QStringLiteral("计划未通过检查，未启动任何任务；修正阻塞项后重新开始。"));
        refresh();
        return;
    }

    if (updates_active_instance && m_runner != nullptr && m_runner->spec().has_value() &&
        m_runner->spec()->instance_id == request.instance_id) {
        if (m_runner->busy()) {
            m_resultText->setText(QStringLiteral("运行管理任务尚未结束，请稍后重新开始更新。"));
            return;
        }
        // Freeze the automatic stop's expected version before any queued manual
        // stop can advance it. Never adopt a newer version in the completion slot.
        m_maintenanceIntentVersion = apply_intent(m_runner->intent(), RunIntent::kStopped, false).intent_version;
        if (!m_runner->set_maintenance(true)) {
            m_resultText->setText(QStringLiteral("实例已被其他维护任务占用，更新尚未开始。"));
            return;
        }
        m_maintenanceHeld = true;
        m_serviceWasRunning = m_runner->status().process_live || m_runner->intent().wants_running();
        m_waitingForStop = request;
        m_waitingRoot = native_root;
        m_running = true;
        if (!m_runner->request_stop(false)) {
            m_runner->set_maintenance(false);
            m_maintenanceHeld = false;
            m_waitingForStop.reset();
            m_serviceWasRunning = false;
            m_running = false;
            m_resultText->setText(QStringLiteral("无法开始停止酒馆，更新尚未开始。"));
        } else {
            m_resultText->setText(QStringLiteral("正在后台安全停止酒馆，停止成功后才开始更新。"));
        }
        refresh();
        return;
    }
    startPreparedInstall(request, native_root);
}

void InstallPage::startPreparedInstall(const InstallRequest& request, const QString& native_root) {
    if (m_closing) return;
    resetStepStates();
    m_running = true;
    if (!m_install->start(request)) {
        m_running = false;
        const QString resumed = restoreServiceAfterMaintenance(true);
        m_resultText->setText(QStringLiteral("已有任务在运行，本次安装未启动。\n") + resumed);
        refresh();
        return;
    }
    m_recoveryRequest = request;
    m_installAwaitingProfileSave = false;
    AppSettings::instance().setProfilePath(native_root);
    AppSettings::instance().setDownloadSource(
        m_sourceBox->currentIndex() == 1   ? QStringLiteral("mirror")
        : m_sourceBox->currentIndex() == 2 ? QStringLiteral("custom")
                                           : QStringLiteral("official"));
    // A short plan can finish inside start(); the result text then already
    // carries the outcome and must not be replaced by the start notice.
    if (m_running) {
        m_resultText->setText(QStringLiteral("任务已启动，阶段状态来自真实执行结果。"));
    }
    refresh();
}

void InstallPage::cancelInstall() {
    if (m_waitingForStop) {
        if (m_maintenanceHeld && m_runner) m_runner->set_maintenance(false);
        m_maintenanceHeld = false;
        m_waitingForStop.reset();
        m_serviceWasRunning = false;
        m_running = false;
        m_resultText->setText(QStringLiteral("更新已取消；停止酒馆任务安全完成后保持停止，可在运行页重新启动。"));
        refresh();
        return;
    }
    if (m_restoringService && m_runner) {
        m_restoringService = false;
        m_running = false;
        m_runner->request_stop(true);
        m_resultText->setText(QStringLiteral("已取消恢复启动，正在后台停止酒馆。"));
        refresh();
        return;
    }
    if (!m_running || m_install == nullptr) {
        return;
    }
    m_install->cancel();
    m_resultText->setText(
        QStringLiteral("已请求取消：任务会结束本次启动的进程，并保留可恢复阶段。"));
    refresh();
}

void InstallPage::handleFinished(bool ok, bool cancelled, const QString& error, InstallStage failed_stage,
                                 const TavernInstance& instance, const std::string& commit,
                                 const std::string& version, bool dependencies_ready) {
    if (m_maintenanceHeld && m_runner) m_runner->set_maintenance(false);
    m_maintenanceHeld = false;
    m_running = false;
    if (ok) {
        for (int index = 0; index < m_steps.size(); ++index) {
            setStepState(index, TaskStageState::kSucceeded, QString());
        }
        m_progressBar->setValue(100);

        // The controller never writes the profile: it reports the instance it
        // validated, and the window stores it atomically.
        TavernInstance stored = instance;
        if (stored.instance_id.empty()) {
            stored.instance_id = utf8_from_text(stable_id(
                QStringLiteral("instance-"), text_from_utf8(path_to_utf8(m_plan.request.data_space_root)) +
                                                 QLatin1Char('|') +
                                                 text_from_utf8(path_to_utf8(
                                                     m_plan.request.instance_directory))));
        }
        if (!commit.empty()) {
            stored.commit = commit;
        }
        if (!version.empty()) {
            stored.version_hint = version;
        }
        if (stored.entry_relative_path.empty()) {
            stored.entry_relative_path = m_plan.request.entry_relative_path.empty()
                                             ? std::string("server.js")
                                             : m_plan.request.entry_relative_path;
        }
        if (stored.branch.empty()) {
            stored.branch = m_plan.request.branch.empty() ? std::string("release")
                                                          : m_plan.request.branch;
        }
        if (stored.relative_path.empty()) {
            if (const std::optional<std::string> relative = relative_inside(
                    path_to_utf8(m_plan.request.data_space_root),
                    path_to_utf8(m_plan.request.instance_directory))) {
                stored.relative_path = *relative;
            }
        }
        stored.active = true;
        // Without a relative instance path and a material space root the frozen
        // validation would refuse the profile, so nothing is requested.
        const bool can_record = !stored.relative_path.empty() && !stored.instance_id.empty() &&
                                !m_plan.request.data_space_root.empty();

        if (can_record) {
            Profile profile = m_profile;
            profile.data_space_root = path_to_utf8(m_plan.request.data_space_root);
            if (profile.display_name.empty()) {
                const QString root_text =
                    QDir::toNativeSeparators(text_from_utf8(profile.data_space_root));
                const QString leaf = QFileInfo(root_text).fileName();
                profile.display_name = utf8_from_text(leaf.isEmpty() ? root_text : leaf);
            }
            for (TavernInstance& existing : profile.instances) {
                if (existing.instance_id == stored.instance_id ||
                    (!stored.relative_path.empty() &&
                     existing.relative_path == stored.relative_path)) {
                    existing = stored;
                } else {
                    existing.active = false;
                }
            }
            bool present = false;
            for (const TavernInstance& existing : profile.instances) {
                if (existing.instance_id == stored.instance_id) {
                    present = true;
                }
            }
            if (!present) {
                profile.instances.push_back(stored);
            }
            if (!m_plan.request.launcher_directory.empty()) {
                const auto launcher_relative = relative_inside(
                    profile.data_space_root, path_to_utf8(m_plan.request.launcher_directory));
                if (launcher_relative) profile.launcher_root = *launcher_relative;
            }
            profile.scope.kind = core::ScopeKind::kTavernOnly;
            profile.scope.tavern_relative_path = stored.relative_path;
            profile.updated_utc =
                QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString();
            m_profile = profile;
        }

        QStringList result;
        result.append(QStringLiteral("安装完成：%1")
                          .arg(QDir::toNativeSeparators(
                              text_from_utf8(path_to_utf8(m_plan.request.instance_directory)))));
        result.append(QStringLiteral("版本 %1 · 提交 %2 · 依赖%3")
                          .arg(stored.version_hint.empty() ? QStringLiteral("未读取")
                                                           : text_from_utf8(stored.version_hint),
                               stored.commit.empty() ? QStringLiteral("未读取")
                                                     : text_from_utf8(stored.commit),
                               dependencies_ready ? QStringLiteral("已就绪")
                                                  : QStringLiteral("未准备")));
        if (!can_record) {
            result.append(QStringLiteral(
                "未能确定实例相对路径或资料空间根目录，未请求写入档案；请在设置页确认根目录。"));
        }
        const QString resumed = restoreServiceAfterMaintenance(true);
        if (!resumed.isEmpty()) result.append(resumed.trimmed());
        m_resultText->setText(result.join(QStringLiteral(" · ")));
        ToastHost::show(this, QStringLiteral("安装或更新完成"), result.join(QStringLiteral(" · ")), ToastTone::kSuccess);
        if (can_record) {
            m_installAwaitingProfileSave = true;
            emit profileSaveRequested(m_profile);
        }
        refresh();
        return;
    }

    if (cancelled) {
        if (m_activeStep >= 0) {
            setStepState(m_activeStep, TaskStageState::kCancelled, QString());
        }
        m_resultText->setText(
            QStringLiteral("任务已取消：本任务启动的进程已结束，未完成的阶段可以安全重跑。\n") +
            restoreServiceAfterMaintenance(false));
        ToastHost::show(this, QStringLiteral("安装已取消"), QString(), ToastTone::kWarning);
        refresh();
        return;
    }

    int failed_index = -1;
    const std::vector<InstallStage> order = install_stage_order();
    for (std::size_t index = 0; index < order.size(); ++index) {
        if (order[index] == failed_stage) {
            failed_index = static_cast<int>(index);
        }
    }
    m_failedStage = failed_index;
    if (failed_index >= 0) {
        setStepState(failed_index, TaskStageState::kFailed, error);
        for (int later = failed_index + 1; later < m_steps.size(); ++later) {
            setStepState(later, TaskStageState::kSkipped, QString());
        }
    }
    if (const InstallStep* step = m_plan.find(failed_stage)) {
        if (step->resumable) {
            m_resumableStage = failed_index;
        }
    }

    QStringList lines;
    lines.append(QStringLiteral("失败阶段：%1").arg(stage_title(failed_stage)));
    if (m_resumableStage >= 0) {
        lines.append(QStringLiteral("可恢复阶段：%1（修正后可以重新执行该阶段）")
                         .arg(stage_title(failed_stage)));
    } else {
        lines.append(QStringLiteral("该阶段不可直接重跑：请先修正配置或环境，再重新开始。"));
    }
    if (!error.isEmpty()) {
        lines.append(error);
    }
    lines.append(restoreServiceAfterMaintenance(false));
    m_resultText->setText(lines.join(QLatin1Char('\n')));
    ToastHost::show(this, QStringLiteral("安装未完成"),
                    error.isEmpty() ? stage_title(failed_stage) : error, ToastTone::kDanger);
    refresh();
}

bool InstallPage::hasInstallationContext() const {
    // Completion is deliberately not required: wizard handoffs and recovered
    // first installs must finish before they can persist that completion flag.
    return (!m_profile.data_space_root.empty() && m_profile.active_instance() != nullptr) ||
           m_firstInstallPending || m_recoveryRequest.has_value();
}

void InstallPage::refresh() {
    const QString path = m_pathEdit->text().trimmed();
    const ResolvedTakeoverPaths resolvedExisting =
        path.isEmpty() ? ResolvedTakeoverPaths{} : resolve_takeover_paths(path, m_profile);
    const bool canUpdateGit =
        selectedSource() == InstallSource::kOfficialGit && resolvedExisting.valid &&
        QFileInfo(QDir(resolvedExisting.instanceDir).filePath(QStringLiteral(".git"))).isDir();

    if (path.isEmpty()) {
        m_detectionPill->setStatus(Icon::kInfo, QStringLiteral("未选择"), StatusPill::Tone::kNeutral);
    } else if (!QFileInfo::exists(path)) {
        m_detectionPill->setStatus(Icon::kAlert, QStringLiteral("目录不存在"),
                                   StatusPill::Tone::kDanger);
    } else if (selectedSource() == InstallSource::kExistingDirectory) {
        if (!QFileInfo(path).isDir()) {
            m_detectionPill->setStatus(Icon::kAlert, QStringLiteral("不是目录"),
                                       StatusPill::Tone::kDanger);
        } else if (resolvedExisting.valid) {
            m_detectionPill->setStatus(Icon::kCheck, QStringLiteral("酒馆可用"),
                                       StatusPill::Tone::kSuccess);
        } else {
            m_detectionPill->setStatus(Icon::kAlert, QStringLiteral("未找到酒馆"),
                                       StatusPill::Tone::kWarning);
        }
    } else if (canUpdateGit) {
        m_detectionPill->setStatus(Icon::kCheck, QStringLiteral("可原地更新"),
                                   StatusPill::Tone::kSuccess);
    } else {
        m_detectionPill->setStatus(Icon::kCheck, QStringLiteral("目录存在"),
                                   StatusPill::Tone::kSuccess);
    }
    m_cancelButton->setVisible(m_running);
    m_installButton->setText(m_running            ? QStringLiteral("处理中…")
                             : m_recoveryRequest  ? QStringLiteral("继续任务")
                             : canUpdateGit       ? QStringLiteral("更新酒馆")
                             : selectedSource() == InstallSource::kExistingDirectory
                                                  ? QStringLiteral("接管目录")
                                                  : QStringLiteral("开始安装"));
    const bool hasContext = hasInstallationContext();
    m_setupPrompt->setVisible(!hasContext && !m_running);
    m_modeField->setVisible(hasContext);
    if (!hasContext) m_installButton->hide();
    m_stepsCard->setVisible(m_running || m_firstInstallPending || m_recoveryRequest.has_value());
    m_installButton->setEnabled(!m_running && hasContext);
    m_installButton->setToolTip(hasContext ? QString()
        : QStringLiteral("请先在我的酒馆完成设置；已移交或中断的安装可直接继续"));
    m_modeBox->setEnabled(!m_running);
    m_sourceBox->setEnabled(!m_running);
    m_pathEdit->setEnabled(!m_running);
    updateSourceVisibility();
    if (!m_presentedContext || *m_presentedContext != hasContext) {
        m_presentedContext = hasContext;
        emit setupContextChanged();
    }
}

}  // namespace stsync::desktop
