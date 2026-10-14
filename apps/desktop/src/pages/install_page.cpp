#include "pages/install_page.hpp"

#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPair>
#include <QVBoxLayout>

#include "app/settings.hpp"
#include "app/theme.hpp"

namespace stsync::desktop {
namespace {

struct StepSpec {
    QString title;
    QString description;
};

}  // namespace

InstallPage::InstallPage(QWidget* parent) : Page(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    auto* body = new PageBody(this);
    outer->addWidget(body);

    m_installButton = new Button(QStringLiteral("安装或更新"), this);
    m_installButton->setVariant(Button::Variant::kPrimary);
    m_installButton->setIcon(Icon::kInstall);
    connect(m_installButton, &QAbstractButton::clicked, this, &InstallPage::startInstall);

    m_chooseButton = new Button(QStringLiteral("选择目录"), this);
    m_chooseButton->setVariant(Button::Variant::kSecondary);
    m_chooseButton->setIcon(Icon::kFolder);
    connect(m_chooseButton, &QAbstractButton::clicked, this, &InstallPage::chooseFolder);

    m_cancelButton = new Button(QStringLiteral("取消检测"), this);
    m_cancelButton->setVariant(Button::Variant::kSecondary);
    m_cancelButton->setIcon(Icon::kClose);
    connect(m_cancelButton, &QAbstractButton::clicked, this, &InstallPage::cancelInstall);

    // Directory detection.
    auto* detectCard = new Card(body);
    m_detectionPill = new StatusPill(detectCard);
    detectCard->body()->addWidget(new SectionHeader(
        QStringLiteral("目录检测"),
        QStringLiteral("验证权限、入口与实际相对路径；识别到多个酒馆时提供候选列表"), m_detectionPill,
        detectCard));
    detectCard->body()->addWidget(new Divider(detectCard));

    m_pathEdit = new QLineEdit(detectCard);
    m_pathEdit->setPlaceholderText(QStringLiteral("选择酒馆目录或资料空间"));
    m_pathEdit->setAccessibleName(QStringLiteral("酒馆目录"));
    m_pathEdit->setText(AppSettings::instance().profilePath());
    auto* pathRow = new QWidget(detectCard);
    auto* pathLayout = new QHBoxLayout(pathRow);
    pathLayout->setContentsMargins(0, 0, 0, 0);
    pathLayout->setSpacing(theme.scaled(t.spaceSm));
    pathLayout->addWidget(m_pathEdit, 1);
    m_chooseButton->setParent(pathRow);
    pathLayout->addWidget(m_chooseButton);
    m_pathField = new FormField(QStringLiteral("酒馆目录"), pathRow, detectCard);
    m_pathField->setErrorTarget(m_pathEdit);
    m_pathField->setHint(QStringLiteral("支持中文长路径与表情名称；检测结果按实际目录给出。"));
    detectCard->body()->addWidget(m_pathField);

    m_modeBox = new QComboBox(detectCard);
    m_modeBox->addItem(QStringLiteral("接管已有目录"));
    m_modeBox->addItem(QStringLiteral("安装官方 ST（直接获取）"));
    m_modeBox->addItem(QStringLiteral("安装官方 Launcher"));
    m_modeField = new FormField(QStringLiteral("安装方式"), m_modeBox, detectCard);
    detectCard->body()->addWidget(m_modeField);

    m_sourceBox = new QComboBox(detectCard);
    m_sourceBox->addItem(QStringLiteral("官方源"));
    m_sourceBox->addItem(QStringLiteral("镜像源"));
    m_sourceBox->addItem(QStringLiteral("自定义 Git 地址"));
    m_sourceBox->setCurrentIndex(AppSettings::instance().downloadSource() == QLatin1String("mirror")
                                     ? 1
                                     : 0);
    detectCard->body()->addWidget(
        new FormField(QStringLiteral("下载源"), m_sourceBox, detectCard));
    body->content()->insertWidget(0, detectCard);

    // Install steps: stage, result and a cancel entry while running.
    auto* stepsCard = new Card(body);
    stepsCard->body()->addWidget(
        new SectionHeader(QStringLiteral("安装步骤"), QStringLiteral("阶段可观察，失败可重试，取消可安全收尾"),
                          m_cancelButton, stepsCard));
    stepsCard->body()->addWidget(new Divider(stepsCard));

    const QVector<StepSpec> steps{
        {QStringLiteral("检测目录与权限"), QStringLiteral("确认入口、相对路径与写入权限")},
        {QStringLiteral("准备运行组件"), QStringLiteral("Node、Git 与依赖工具定位")},
        {QStringLiteral("获取程序源码"), QStringLiteral("按所选来源下载或接管已有目录")},
        {QStringLiteral("安装依赖"), QStringLiteral("锁文件、原生模块与插件工具")},
        {QStringLiteral("校验与记录"), QStringLiteral("保存版本、工作区与恢复点信息")},
    };
    for (const StepSpec& spec : steps) {
        auto* row = new QWidget(stepsCard);
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(theme.scaled(t.spaceSm));
        auto* column = new QVBoxLayout();
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(theme.scaled(2.0));
        column->addWidget(new Label(spec.title, TextRole::kBody, row));
        column->addWidget(new Label(spec.description, TextRole::kCaption, row));
        layout->addLayout(column, 1);
        auto* pill = new StatusPill(row);
        pill->setStatus(Icon::kClock, QStringLiteral("待开始"), StatusPill::Tone::kNeutral);
        layout->addWidget(pill, 0, Qt::AlignVCenter);
        stepsCard->body()->addWidget(row);
        m_steps.append({spec.title, pill});
    }
    body->content()->insertWidget(1, stepsCard);

    auto* note = new Label(
        QStringLiteral("样机说明：正式页面的安装状态来自真实任务与探测结果；本页在未配置目录时只展示占位状态。"),
        TextRole::kCaption, body);
    note->setWordWrap(true);
    body->content()->insertWidget(2, note);

    connect(&AppSettings::instance(), &AppSettings::profileChanged, this, &InstallPage::refresh);
    refresh();
}

QString InstallPage::pageSubtitle() const {
    return m_running ? QStringLiteral("安装进行中") : QStringLiteral("目录检测、依赖与更新");
}

void InstallPage::activate() {
    refresh();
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

void InstallPage::startInstall() {
    const QString path = m_pathEdit->text().trimmed();
    if (path.isEmpty()) {
        // Field level validation instead of a dialog at submit time.
        m_pathField->setError(QStringLiteral("请先选择酒馆目录或资料空间。"));
        m_pathEdit->setFocus();
        return;
    }
    if (!QFileInfo::exists(path)) {
        m_pathField->setError(
            QStringLiteral("目录不存在或不可访问：%1（可在文件选择中重新指定）").arg(path));
        m_pathEdit->setFocus();
        return;
    }
    m_pathField->clearError();
    m_modeField->clearError();
    m_running = true;
    for (auto& step : m_steps) {
        step.second->setStatus(Icon::kSync, QStringLiteral("进行中"), StatusPill::Tone::kInfo);
    }
    AppSettings::instance().setProfilePath(path);
    AppSettings::instance().setProfileOrigin(
        m_modeBox->currentIndex() == 0 ? QStringLiteral("existing") : QStringLiteral("github"));
    emit taskRequested(QStringLiteral("install-tavern"), QStringLiteral("安装或更新酒馆"),
                       QStringLiteral("样机任务：阶段与结果会在任务区持续可见"));
    refresh();
}

void InstallPage::cancelInstall() {
    if (!m_running) {
        return;
    }
    m_running = false;
    for (auto& step : m_steps) {
        step.second->setStatus(Icon::kClose, QStringLiteral("已取消"), StatusPill::Tone::kNeutral);
    }
    emit taskRequested(QStringLiteral("install-tavern"), QStringLiteral("取消安装"),
                       QStringLiteral("样机任务：取消会清理自己创建的进程并保留可恢复阶段"));
    refresh();
}

void InstallPage::refresh() {
    const QString path = m_pathEdit->text().trimmed();
    if (path.isEmpty()) {
        m_detectionPill->setStatus(Icon::kInfo, QStringLiteral("未检测"), StatusPill::Tone::kNeutral);
    } else if (QFileInfo::exists(path)) {
        m_detectionPill->setStatus(Icon::kCheck, QStringLiteral("目录可用"), StatusPill::Tone::kSuccess);
    } else {
        m_detectionPill->setStatus(Icon::kAlert, QStringLiteral("目录不可用"), StatusPill::Tone::kDanger);
    }
    m_cancelButton->setVisible(m_running);
    m_installButton->setText(m_running ? QStringLiteral("安装进行中…") : QStringLiteral("安装或更新"));
    m_installButton->setEnabled(!m_running);
}

}  // namespace stsync::desktop