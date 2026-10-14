#include "onboarding/setup_dialog.hpp"

#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QStackedWidget>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>

#include "app/settings.hpp"
#include "app/theme.hpp"

namespace stsync::desktop {
namespace {

QWidget* buildInfoCard(Icon icon, const QString& title, const QString& description, Button* action,
                       QWidget* parent) {
    auto* card = new Card(parent);
    card->body()->addWidget(new Label(title, TextRole::kSection, card));
    auto* text = new Label(description, TextRole::kSecondary, card);
    text->setWordWrap(true);
    card->body()->addWidget(text);
    card->body()->addStretch(1);
    action->setParent(card);
    card->body()->addWidget(action, 0, Qt::AlignLeft);
    Q_UNUSED(icon);
    return card;
}

}  // namespace

SetupDialog::SetupDialog(QWidget* parent) : QDialog(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    setWindowTitle(QStringLiteral("首次设置"));
    resize(theme.scaled(760.0), theme.scaled(560.0));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(theme.scaled(t.spaceXl), theme.scaled(t.spaceXl),
                               theme.scaled(t.spaceXl), theme.scaled(t.spaceXl));
    layout->setSpacing(theme.scaled(t.spaceLg));

    m_stepLabel = new Label(QStringLiteral("第 1 步 / 共 4 步 · 选择来源"), TextRole::kCaption, this);
    layout->addWidget(new Label(QStringLiteral("首次设置"), TextRole::kTitle, this));
    layout->addWidget(m_stepLabel);

    m_stack = new QStackedWidget(this);
    buildSourceStep();
    buildConfigStep();
    buildProgressStep();
    buildResultStep();
    layout->addWidget(m_stack, 1);

    auto* navigation = new QHBoxLayout();
    navigation->setContentsMargins(0, 0, 0, 0);
    navigation->setSpacing(theme.scaled(t.spaceSm));
    navigation->addStretch(1);
    m_backButton = new Button(QStringLiteral("上一步"), this);
    m_backButton->setVariant(Button::Variant::kSecondary);
    connect(m_backButton, &QAbstractButton::clicked, this, &SetupDialog::previousStep);
    navigation->addWidget(m_backButton);
    m_nextButton = new Button(QStringLiteral("下一步"), this);
    m_nextButton->setVariant(Button::Variant::kPrimary);
    connect(m_nextButton, &QAbstractButton::clicked, this, [this] {
        switch (m_stack->currentIndex()) {
            case 0:
                selectBranch(m_branch);
                nextStep();
                break;
            case 1:
                validateAndDetect();
                break;
            case 2:
                if (!detectionRunning()) {
                    nextStep();
                }
                break;
            default:
                finishSetup();
                break;
        }
    });
    navigation->addWidget(m_nextButton);
    layout->addLayout(navigation);

    m_timer = new QTimer(this);
    m_timer->setInterval(90);
    connect(m_timer, &QTimer::timeout, this, &SetupDialog::advanceDetection);

    updateNavigation();
    connect(&Theme::instance(), &Theme::changed, this, [this] { updateNavigation(); });
}

void SetupDialog::buildSourceStep() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));
    layout->addWidget(new Label(QStringLiteral("选择本机资料空间的来源"), TextRole::kSection, page));

    auto* columns = new QHBoxLayout();
    columns->setSpacing(theme.scaled(t.spaceMd));
    const QVector<QPair<Branch, QPair<QString, QString>>> branches{
        {kExisting,
         {QStringLiteral("已有文件夹"),
          QStringLiteral("接管已存在的酒馆目录，展示实际检测结果；识别到多个酒馆时提供候选列表。")}},
        {kGithub,
         {QStringLiteral("GitHub 下载"),
          QStringLiteral("直接获取官方 ST，也可选择 Launcher 安装与下载源设置。")}},
        {kPeer,
         {QStringLiteral("从另一端同步"),
          QStringLiteral("展示连接、来源范围与合并预览，接收后再准备本机运行环境。")}},
    };
    for (const auto& entry : branches) {
        auto* choose = new Button(QStringLiteral("选择"), page);
        choose->setVariant(entry.first == kExisting ? Button::Variant::kPrimary
                                                    : Button::Variant::kSecondary);
        connect(choose, &QAbstractButton::clicked, this, [this, branch = entry.first] {
            selectBranch(branch);
            m_stack->setCurrentIndex(1);
        });
        m_branchCards.append(choose);
        columns->addWidget(
            buildInfoCard(Icon::kFolder, entry.second.first, entry.second.second, choose, page), 1);
    }
    layout->addLayout(columns);
    layout->addStretch(1);
    m_stack->addWidget(page);
}

void SetupDialog::buildConfigStep() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));
    layout->addWidget(new Label(QStringLiteral("配置"), TextRole::kSection, page));

    auto* branchStack = new QStackedWidget(page);
    branchStack->setObjectName(QStringLiteral("branchStack"));

    // Existing folder.
    auto* existing = new QWidget(branchStack);
    auto* existingLayout = new QVBoxLayout(existing);
    existingLayout->setContentsMargins(0, 0, 0, 0);
    existingLayout->setSpacing(theme.scaled(t.spaceMd));
    m_existingPath = new QLineEdit(existing);
    m_existingPath->setPlaceholderText(QStringLiteral("例如 D:/Documents/酒馆资料"));
    auto* existingRow = new QWidget(existing);
    auto* existingRowLayout = new QHBoxLayout(existingRow);
    existingRowLayout->setContentsMargins(0, 0, 0, 0);
    existingRowLayout->setSpacing(theme.scaled(t.spaceSm));
    existingRowLayout->addWidget(m_existingPath, 1);
    auto* browse = new Button(QStringLiteral("浏览"), existingRow);
    browse->setVariant(Button::Variant::kSecondary);
    browse->setIcon(Icon::kFolder);
    connect(browse, &QAbstractButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getExistingDirectory(this, QStringLiteral("选择目录"),
                                                                 m_existingPath->text());
        if (!chosen.isEmpty()) {
            m_existingPath->setText(chosen);
            m_existingField->clearError();
        }
    });
    existingRowLayout->addWidget(browse);
    m_existingField = new FormField(QStringLiteral("酒馆目录"), existingRow, existing);
    m_existingField->setErrorTarget(m_existingPath);
    m_existingField->setHint(QStringLiteral("目录未选择时代填占位值，验证成功后写入档案。"));
    existingLayout->addWidget(m_existingField);
    auto* wholeRow = new QWidget(existing);
    auto* wholeLayout = new QHBoxLayout(wholeRow);
    wholeLayout->setContentsMargins(0, 0, 0, 0);
    wholeLayout->addWidget(new Label(QStringLiteral("同步整个资料空间"), TextRole::kBody, wholeRow), 1);
    m_wholeSpace = new Switch(wholeRow);
    wholeLayout->addWidget(m_wholeSpace, 0, Qt::AlignVCenter);
    existingLayout->addWidget(wholeRow);
    existingLayout->addStretch(1);
    branchStack->addWidget(existing);

    // GitHub download.
    auto* github = new QWidget(branchStack);
    auto* githubLayout = new QVBoxLayout(github);
    githubLayout->setContentsMargins(0, 0, 0, 0);
    githubLayout->setSpacing(theme.scaled(t.spaceMd));
    m_githubPath = new QLineEdit(github);
    m_githubPath->setPlaceholderText(QStringLiteral("安装位置"));
    githubLayout->addWidget(new FormField(QStringLiteral("安装位置"), m_githubPath, github));
    m_sourceBox = new QComboBox(github);
    m_sourceBox->addItem(QStringLiteral("官方源"));
    m_sourceBox->addItem(QStringLiteral("镜像源"));
    githubLayout->addWidget(new FormField(QStringLiteral("下载源"), m_sourceBox, github));
    auto* launcherRow = new QWidget(github);
    auto* launcherLayout = new QHBoxLayout(launcherRow);
    launcherLayout->setContentsMargins(0, 0, 0, 0);
    launcherLayout->addWidget(new Label(QStringLiteral("安装官方 Launcher"), TextRole::kBody, launcherRow), 1);
    m_launcherSwitch = new Switch(launcherRow);
    launcherLayout->addWidget(m_launcherSwitch, 0, Qt::AlignVCenter);
    githubLayout->addWidget(launcherRow);
    githubLayout->addStretch(1);
    branchStack->addWidget(github);

    // Receive from the other end.
    auto* peer = new QWidget(branchStack);
    auto* peerLayout = new QVBoxLayout(peer);
    peerLayout->setContentsMargins(0, 0, 0, 0);
    peerLayout->setSpacing(theme.scaled(t.spaceMd));
    m_peerAddress = new QLineEdit(peer);
    m_peerAddress->setPlaceholderText(QStringLiteral("例如 192.168.1.20:8443"));
    m_peerField = new FormField(QStringLiteral("另一端地址"), m_peerAddress, peer);
    m_peerField->setHint(QStringLiteral("局域网地址；USB 通道在 P6 接入。"));
    peerLayout->addWidget(m_peerField);
    m_peerPath = new QLineEdit(peer);
    m_peerPath->setPlaceholderText(QStringLiteral("本机映射目录"));
    m_peerPathField = new FormField(QStringLiteral("本机映射"), m_peerPath, peer);
    peerLayout->addWidget(m_peerPathField);
    auto* runtimeRow = new QWidget(peer);
    auto* runtimeLayout = new QHBoxLayout(runtimeRow);
    runtimeLayout->setContentsMargins(0, 0, 0, 0);
    runtimeLayout->addWidget(
        new Label(QStringLiteral("接收后独立准备本机运行环境"), TextRole::kBody, runtimeRow), 1);
    m_prepareRuntime = new Switch(runtimeRow);
    runtimeLayout->addWidget(m_prepareRuntime, 0, Qt::AlignVCenter);
    peerLayout->addWidget(runtimeRow);
    peerLayout->addStretch(1);
    branchStack->addWidget(peer);

    branchStack->setCurrentIndex(m_branch);
    layout->addWidget(branchStack, 1);
    m_stack->addWidget(page);
}

void SetupDialog::buildProgressStep() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));
    layout->addWidget(new Label(QStringLiteral("检测与准备"), TextRole::kSection, page));
    m_progressLabel = new Label(QStringLiteral("等待开始"), TextRole::kBody, page);
    layout->addWidget(m_progressLabel);
    m_progressBar = new QProgressBar(page);
    m_progressBar->setTextVisible(false);
    m_progressBar->setFixedHeight(theme.scaled(6.0));
    layout->addWidget(m_progressBar);
    m_cancelButton = new Button(QStringLiteral("取消检测"), page);
    m_cancelButton->setVariant(Button::Variant::kSecondary);
    m_cancelButton->setIcon(Icon::kClose);
    connect(m_cancelButton, &QAbstractButton::clicked, this, &SetupDialog::cancelDetection);
    layout->addWidget(m_cancelButton, 0, Qt::AlignLeft);
    layout->addStretch(1);
    m_stack->addWidget(page);
}

void SetupDialog::buildResultStep() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));
    layout->addWidget(new Label(QStringLiteral("结果"), TextRole::kSection, page));
    m_resultText = new SelectableText(page);
    m_resultText->setMinimumHeight(theme.scaled(180.0));
    layout->addWidget(m_resultText, 1);
    layout->addWidget(new Label(QStringLiteral("路径与错误信息可以选择并复制。"), TextRole::kCaption,
                                page));
    m_stack->addWidget(page);
}

void SetupDialog::updateNavigation() {
    const int step = m_stack->currentIndex();
    const bool detecting = detectionRunning();
    m_backButton->setEnabled(step != 0 && step != 2);
    switch (step) {
        case 0:
            m_stepLabel->setText(QStringLiteral("第 1 步 / 共 4 步 · 选择来源"));
            m_nextButton->setText(QStringLiteral("下一步"));
            m_nextButton->setEnabled(true);
            break;
        case 1:
            m_stepLabel->setText(QStringLiteral("第 2 步 / 共 4 步 · 配置"));
            m_nextButton->setText(QStringLiteral("开始检测"));
            m_nextButton->setEnabled(true);
            break;
        case 2:
            m_stepLabel->setText(QStringLiteral("第 3 步 / 共 4 步 · 检测"));
            m_nextButton->setText(detecting ? QStringLiteral("检测中…") : QStringLiteral("继续"));
            m_nextButton->setEnabled(!detecting);
            break;
        default:
            m_stepLabel->setText(QStringLiteral("第 4 步 / 共 4 步 · 完成"));
            m_nextButton->setText(QStringLiteral("完成并保存档案"));
            m_nextButton->setEnabled(true);
            break;
    }
}

void SetupDialog::selectBranch(int branch) {
    m_branch = qBound(0, branch, 2);
    if (auto* branchStack = findChild<QStackedWidget*>(QStringLiteral("branchStack"))) {
        branchStack->setCurrentIndex(m_branch);
    }
    for (int i = 0; i < m_branchCards.size(); ++i) {
        m_branchCards[i]->setVariant(i == m_branch ? Button::Variant::kPrimary
                                                   : Button::Variant::kSecondary);
    }
    if (m_branch == kExisting) {
        m_nextButton->setText(QStringLiteral("开始检测"));
    }
    updateNavigation();
}

void SetupDialog::setFolderPath(const QString& path) {
    if (m_existingPath != nullptr) {
        m_existingPath->setText(path);
    }
}

QString SetupDialog::folderPath() const {
    if (m_existingPath != nullptr && !m_existingPath->text().trimmed().isEmpty()) {
        return m_existingPath->text().trimmed();
    }
    return m_githubPath != nullptr ? m_githubPath->text().trimmed() : QString();
}

void SetupDialog::nextStep() {
    m_stack->setCurrentIndex(m_stack->currentIndex() + 1);
    updateNavigation();
}

void SetupDialog::previousStep() {
    m_stack->setCurrentIndex(qMax(0, m_stack->currentIndex() - 1));
    updateNavigation();
}

bool SetupDialog::hasFieldError() const {
    const bool existingError = m_existingField != nullptr && m_existingField->hasError();
    const bool peerError = m_peerField != nullptr && m_peerField->hasError();
    const bool peerPathError = m_peerPathField != nullptr && m_peerPathField->hasError();
    return existingError || peerError || peerPathError;
}

void SetupDialog::validateAndDetect() {
    m_existingField->clearError();
    m_peerField->clearError();
    m_peerPathField->clearError();

    if (m_branch == kExisting) {
        const QString path = m_existingPath->text().trimmed();
        if (path.isEmpty()) {
            m_existingField->setError(QStringLiteral("请选择酒馆目录，或切换到其他来源。"));
            updateNavigation();
            return;
        }
        if (!QFileInfo::exists(path)) {
            m_existingField->setError(
                QStringLiteral("目录不存在或不可访问：%1（请重新选择）").arg(path));
            updateNavigation();
            return;
        }
    } else if (m_branch == kGithub) {
        const QString path = m_githubPath->text().trimmed();
        if (path.isEmpty()) {
            m_githubPath->setPlaceholderText(QStringLiteral("请填写安装位置后再开始检测"));
            m_githubPath->setFocus();
            updateNavigation();
            return;
        }
    } else {
        const QString address = m_peerAddress->text().trimmed();
        const QString path = m_peerPath->text().trimmed();
        if (address.isEmpty() || !address.contains(QLatin1Char('.'))) {
            m_peerField->setError(QStringLiteral("请填写可用的局域网地址，例如 192.168.1.20:8443。"));
            updateNavigation();
            return;
        }
        if (path.isEmpty()) {
            m_peerPathField->setError(QStringLiteral("请选择本机映射目录。"));
            updateNavigation();
            return;
        }
    }
    beginDetection();
}

void SetupDialog::beginDetection() {
    m_progressValue = 0;
    m_detectionLog.clear();
    m_progressBar->setValue(0);
    m_progressLabel->setText(QStringLiteral("正在检测目录与权限…"));
    m_stack->setCurrentIndex(2);
    m_timer->start();
    updateNavigation();
}

bool SetupDialog::attemptDetection() {
    validateAndDetect();
    return detectionRunning();
}

bool SetupDialog::detectionRunning() const {
    return m_timer != nullptr && m_timer->isActive();
}

void SetupDialog::cancelDetection() {
    if (!detectionRunning()) {
        return;
    }
    m_timer->stop();
    m_progressLabel->setText(QStringLiteral("检测已取消，未写入任何档案。"));
    m_detectionLog.append(QStringLiteral("[已取消] 用户取消了检测，未修改任何目录或档案"));
    m_resultText->setContent(m_detectionLog.join(QLatin1Char('\n')));
    updateNavigation();
}

void SetupDialog::advanceDetection() {
    m_progressValue = qMin(100, m_progressValue + 7);
    m_progressBar->setValue(m_progressValue);
    if (m_progressValue < 40) {
        m_progressLabel->setText(QStringLiteral("正在检测目录与权限…"));
    } else if (m_progressValue < 75) {
        m_progressLabel->setText(QStringLiteral("正在核对入口与实际相对路径…"));
    } else if (m_progressValue < 100) {
        m_progressLabel->setText(QStringLiteral("正在准备档案与范围设置…"));
    } else {
        m_timer->stop();
        m_progressLabel->setText(QStringLiteral("检测完成"));
        m_detectionLog.clear();
        m_detectionLog.append(QStringLiteral("[信息] 目录检查完成"));
        if (m_branch == kExisting) {
            m_detectionLog.append(QStringLiteral("[信息] 入口：%1").arg(m_existingPath->text()));
            m_detectionLog.append(QStringLiteral("[信息] 识别到 1 个酒馆，可直接接管"));
        } else if (m_branch == kGithub) {
            m_detectionLog.append(QStringLiteral("[信息] 安装位置：%1").arg(m_githubPath->text()));
            m_detectionLog.append(
                QStringLiteral("[信息] 下载源：%1").arg(m_sourceBox->currentText()));
        } else {
            m_detectionLog.append(QStringLiteral("[信息] 另一端：%1").arg(m_peerAddress->text()));
            m_detectionLog.append(QStringLiteral("[信息] 本机映射：%1").arg(m_peerPath->text()));
        }
        m_detectionLog.append(
            QStringLiteral("[提示] 样机：真实检测接入平台适配器后按实际结果展示。"));
        m_resultText->setContent(m_detectionLog.join(QLatin1Char('\n')));
        m_stack->setCurrentIndex(3);
        updateNavigation();
    }
}

void SetupDialog::finishSetup() {
    AppSettings& settings = AppSettings::instance();
    const QString path = folderPath();
    settings.setProfilePath(path);
    settings.setProfileOrigin(m_branch == kGithub   ? QStringLiteral("github")
                              : m_branch == kPeer   ? QStringLiteral("peer")
                                                    : QStringLiteral("existing"));
    settings.setOnboardingCompleted(true);
    if (m_branch == kPeer) {
        settings.setPeerAddress(m_peerAddress->text().trimmed());
    }
    if (m_branch == kGithub && m_sourceBox != nullptr) {
        settings.setDownloadSource(m_sourceBox->currentIndex() == 1 ? QStringLiteral("mirror")
                                                                    : QStringLiteral("official"));
    }
    m_profileSaved = true;
    emit completed(path);
    accept();
}

}  // namespace stsync::desktop