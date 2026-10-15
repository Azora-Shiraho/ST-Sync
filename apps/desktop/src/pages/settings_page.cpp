#include "pages/settings_page.hpp"

#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QVBoxLayout>

#include "app/settings.hpp"
#include "app/theme.hpp"

namespace stsync::desktop {

SettingsPage::SettingsPage(QWidget* parent) : Page(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    auto* body = new PageBody(this);
    outer->addWidget(body);

    m_saveButton = new Button(QStringLiteral("保存配置"), this);
    m_saveButton->setVariant(Button::Variant::kPrimary);
    m_saveButton->setIcon(Icon::kCheck);
    connect(m_saveButton, &QAbstractButton::clicked, this, &SettingsPage::saveProfile);

    m_testButton = new Button(QStringLiteral("测试连接"), this);
    m_testButton->setVariant(Button::Variant::kSecondary);
    m_testButton->setIcon(Icon::kLink);
    connect(m_testButton, &QAbstractButton::clicked, this, &SettingsPage::testConnection);

    // Appearance and accessibility.
    auto* appearanceCard = new Card(body);
    appearanceCard->body()->addWidget(new SectionHeader(
        QStringLiteral("外观与辅助功能"),
        QStringLiteral("浅色与深色共用同一套层级；跟随系统时监听系统颜色方案与动画设置"),
        nullptr, appearanceCard));
    appearanceCard->body()->addWidget(new Divider(appearanceCard));

    m_themeControl = new SegmentedControl(appearanceCard);
    m_themeControl->addSegment(QStringLiteral("跟随系统"));
    m_themeControl->addSegment(QStringLiteral("浅色"));
    m_themeControl->addSegment(QStringLiteral("深色"));
    connect(m_themeControl, &SegmentedControl::currentChanged, this, [this](int index) {
        if (m_updating) {
            return;
        }
        AppSettings::instance().setThemeMode(static_cast<ThemeMode>(index));
        refreshSystemFacts();
    });
    appearanceCard->body()->addWidget(
        new FormField(QStringLiteral("主题"), m_themeControl, appearanceCard));

    m_motionControl = new SegmentedControl(appearanceCard);
    m_motionControl->addSegment(QStringLiteral("跟随系统"));
    m_motionControl->addSegment(QStringLiteral("减少动态"));
    m_motionControl->addSegment(QStringLiteral("完整动效"));
    connect(m_motionControl, &SegmentedControl::currentChanged, this, [this](int index) {
        if (m_updating) {
            return;
        }
        AppSettings::instance().setMotionOverride(static_cast<MotionOverride>(index));
        refreshSystemFacts();
    });
    auto* motionField =
        new FormField(QStringLiteral("动态效果"), m_motionControl, appearanceCard);
    motionField->setHint(QStringLiteral("减少动态时改用直接切换或短淡入，不移动位置。"));
    appearanceCard->body()->addWidget(motionField);

    m_transparencyControl = new SegmentedControl(appearanceCard);
    m_transparencyControl->addSegment(QStringLiteral("跟随系统"));
    m_transparencyControl->addSegment(QStringLiteral("减少透明度"));
    m_transparencyControl->addSegment(QStringLiteral("完整透明度"));
    connect(m_transparencyControl, &SegmentedControl::currentChanged, this, [this](int index) {
        if (m_updating) {
            return;
        }
        AppSettings::instance().setTransparencyOverride(static_cast<TransparencyOverride>(index));
        refreshSystemFacts();
    });
    auto* transparencyField =
        new FormField(QStringLiteral("透明度"), m_transparencyControl, appearanceCard);
    transparencyField->setHint(QStringLiteral("减少透明度或高对比度时使用实色表面与明确边界。"));
    appearanceCard->body()->addWidget(transparencyField);

    m_textScaleControl = new SegmentedControl(appearanceCard);
    m_textScaleControl->addSegment(QStringLiteral("85%"));
    m_textScaleControl->addSegment(QStringLiteral("标准"));
    m_textScaleControl->addSegment(QStringLiteral("120%"));
    m_textScaleControl->addSegment(QStringLiteral("150%"));
    connect(m_textScaleControl, &SegmentedControl::currentChanged, this, [this](int index) {
        if (m_updating) {
            return;
        }
        const int clamped = qBound(0, index, kTextScaleStepCount - 1);
        AppSettings::instance().setTextScale(kTextScaleSteps[clamped]);
        refreshSystemFacts();
    });
    auto* textField = new FormField(QStringLiteral("文字大小"), m_textScaleControl, appearanceCard);
    textField->setHint(QStringLiteral("布局随文字缩放调整，行高与间距按同一比例变化。"));
    appearanceCard->body()->addWidget(textField);

    auto* materialsRow = new QWidget(appearanceCard);
    auto* materialsLayout = new QHBoxLayout(materialsRow);
    materialsLayout->setContentsMargins(0, 0, 0, 0);
    materialsLayout->setSpacing(theme.scaled(t.spaceMd));
    auto* materialsText = new QVBoxLayout();
    materialsText->setContentsMargins(0, 0, 0, 0);
    materialsText->setSpacing(theme.scaled(2.0));
    materialsText->addWidget(new Label(QStringLiteral("材料半透明（实验）"), TextRole::kBody, materialsRow));
    auto* materialsHint = new Label(
        QStringLiteral("当前实现为色调层次，真实背景模糊待性能与辅助功能验证后再作为增强效果。"),
        TextRole::kCaption, materialsRow);
    materialsHint->setWordWrap(true);
    materialsText->addWidget(materialsHint);
    materialsLayout->addLayout(materialsText, 1);
    m_materialsSwitch = new Switch(materialsRow);
    m_materialsSwitch->setAccessibleName(QStringLiteral("材料半透明"));
    connect(m_materialsSwitch, &QAbstractButton::toggled, this, [this](bool checked) {
        if (m_updating) {
            return;
        }
        AppSettings::instance().setExperimentalMaterials(checked);
        refreshSystemFacts();
    });
    materialsLayout->addWidget(m_materialsSwitch, 0, Qt::AlignVCenter);
    appearanceCard->body()->addWidget(materialsRow);

    auto* contrastRow = new QWidget(appearanceCard);
    auto* contrastLayout = new QHBoxLayout(contrastRow);
    contrastLayout->setContentsMargins(0, 0, 0, 0);
    contrastLayout->setSpacing(theme.scaled(t.spaceMd));
    auto* contrastText = new QVBoxLayout();
    contrastText->setContentsMargins(0, 0, 0, 0);
    contrastText->setSpacing(theme.scaled(2.0));
    contrastText->addWidget(new Label(QStringLiteral("高对比度"), TextRole::kBody, contrastRow));
    auto* contrastHint = new Label(
        QStringLiteral("表面改为实色、边界与焦点环加粗；与 Windows 高对比度设置取并集，"
                       "系统开启时不受此处影响。"),
        TextRole::kCaption, contrastRow);
    contrastHint->setWordWrap(true);
    contrastText->addWidget(contrastHint);
    contrastLayout->addLayout(contrastText, 1);
    m_contrastSwitch = new Switch(contrastRow);
    m_contrastSwitch->setAccessibleName(QStringLiteral("高对比度"));
    connect(m_contrastSwitch, &QAbstractButton::toggled, this, [this](bool checked) {
        if (m_updating) {
            return;
        }
        AppSettings::instance().setHighContrastOverride(checked);
        refreshSystemFacts();
    });
    contrastLayout->addWidget(m_contrastSwitch, 0, Qt::AlignVCenter);
    appearanceCard->body()->addWidget(contrastRow);

    m_systemFacts = new Label(QString(), TextRole::kCaption, appearanceCard);
    m_systemFacts->setWordWrap(true);
    m_systemFacts->setSelectable(true);
    appearanceCard->body()->addWidget(m_systemFacts);
    body->content()->insertWidget(0, appearanceCard);

    // Directory profile.
    auto* profileCard = new Card(body);
    profileCard->body()->addWidget(new SectionHeader(
        QStringLiteral("目录档案"), QStringLiteral("档案随目录保存，首次设置后可以在这里修改"), nullptr,
        profileCard));
    profileCard->body()->addWidget(new Divider(profileCard));

    m_profileNameEdit = new QLineEdit(profileCard);
    m_profileNameEdit->setPlaceholderText(QStringLiteral("例如：主资料空间"));
    profileCard->body()->addWidget(
        new FormField(QStringLiteral("档案名称"), m_profileNameEdit, profileCard));

    m_profilePathEdit = new QLineEdit(profileCard);
    m_profilePathEdit->setPlaceholderText(QStringLiteral("选择酒馆目录或资料空间"));
    auto* pathRow = new QWidget(profileCard);
    auto* pathLayout = new QHBoxLayout(pathRow);
    pathLayout->setContentsMargins(0, 0, 0, 0);
    pathLayout->setSpacing(theme.scaled(t.spaceSm));
    pathLayout->addWidget(m_profilePathEdit, 1);
    auto* browse = new Button(QStringLiteral("浏览"), pathRow);
    browse->setVariant(Button::Variant::kSecondary);
    browse->setIcon(Icon::kFolder);
    connect(browse, &QAbstractButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getExistingDirectory(this, QStringLiteral("选择目录"),
                                                                 m_profilePathEdit->text());
        if (!chosen.isEmpty()) {
            m_profilePathEdit->setText(chosen);
            m_profilePathField->clearError();
        }
    });
    pathLayout->addWidget(browse);
    m_profilePathField = new FormField(QStringLiteral("目录路径"), pathRow, profileCard);
    m_profilePathField->setErrorTarget(m_profilePathEdit);
    profileCard->body()->addWidget(m_profilePathField);

    m_originBox = new QComboBox(profileCard);
    m_originBox->addItem(QStringLiteral("已有文件夹"));
    m_originBox->addItem(QStringLiteral("GitHub 下载"));
    m_originBox->addItem(QStringLiteral("从另一端同步"));
    profileCard->body()->addWidget(
        new FormField(QStringLiteral("档案来源"), m_originBox, profileCard));
    body->content()->insertWidget(1, profileCard);

    // Network.
    auto* networkCard = new Card(body);
    m_connectionPill = new StatusPill(networkCard);
    networkCard->body()->addWidget(new SectionHeader(
        QStringLiteral("网络与下载源"), QStringLiteral("下载与更新任务使用这里的选择"), m_connectionPill,
        networkCard));
    networkCard->body()->addWidget(new Divider(networkCard));

    m_sourceBox = new QComboBox(networkCard);
    m_sourceBox->addItem(QStringLiteral("官方源"));
    m_sourceBox->addItem(QStringLiteral("镜像源"));
    m_sourceBox->addItem(QStringLiteral("自定义 Git 地址"));
    networkCard->body()->addWidget(new FormField(QStringLiteral("下载源"), m_sourceBox, networkCard));

    m_proxyEdit = new QLineEdit(networkCard);
    m_proxyEdit->setPlaceholderText(QStringLiteral("留空表示不使用代理，例如 http://127.0.0.1:7890"));
    m_proxyField = new FormField(QStringLiteral("代理"), m_proxyEdit, networkCard);
    networkCard->body()->addWidget(m_proxyField);

    auto* networkActions = new QWidget(networkCard);
    auto* networkLayout = new QHBoxLayout(networkActions);
    networkLayout->setContentsMargins(0, 0, 0, 0);
    networkLayout->setSpacing(theme.scaled(t.spaceSm));
    m_testButton->setParent(networkActions);
    networkLayout->addWidget(m_testButton);
    networkLayout->addStretch(1);
    networkCard->body()->addWidget(networkActions);
    body->content()->insertWidget(2, networkCard);

    connect(&AppSettings::instance(), &AppSettings::changed, this, [this] { syncFromSettings(); });
    connect(&Theme::instance(), &Theme::changed, this, [this] { refreshSystemFacts(); });
    syncFromSettings();
}

void SettingsPage::activate() {
    syncFromSettings();
    refreshSystemFacts();
}

void SettingsPage::syncFromSettings() {
    const AppSettings& settings = AppSettings::instance();
    m_updating = true;
    m_themeControl->setCurrentIndex(static_cast<int>(settings.themeMode()));
    m_motionControl->setCurrentIndex(static_cast<int>(settings.motionOverride()));
    m_transparencyControl->setCurrentIndex(static_cast<int>(settings.transparencyOverride()));
    const double scale = settings.textScale();
    int scaleIndex = 1;
    for (int i = 0; i < kTextScaleStepCount; ++i) {
        if (qAbs(kTextScaleSteps[i] - scale) < 0.01) {
            scaleIndex = i;
        }
    }
    m_textScaleControl->setCurrentIndex(scaleIndex);
    m_materialsSwitch->setChecked(settings.experimentalMaterials());
    m_contrastSwitch->setChecked(settings.highContrastOverride() ||
                                Theme::instance().highContrast());
    m_profileNameEdit->setText(settings.profileName());
    m_profilePathEdit->setText(settings.profilePath());
    const QString origin = settings.profileOrigin();
    m_originBox->setCurrentIndex(origin == QLatin1String("github")   ? 1
                                 : origin == QLatin1String("peer") ? 2
                                                                  : 0);
    m_sourceBox->setCurrentIndex(settings.downloadSource() == QLatin1String("mirror")   ? 1
                                 : settings.downloadSource() == QLatin1String("custom") ? 2
                                                                                       : 0);
    m_proxyEdit->setText(settings.proxy());
    m_updating = false;
}

void SettingsPage::refreshSystemFacts() {
    const Theme& theme = Theme::instance();
    const int screenDpr = static_cast<int>(qRound(devicePixelRatioF() * 100.0));
    m_systemFacts->setText(QStringLiteral(
                               "当前：%1主题 · %2 · %3 · 显示缩放 %4% · 系统动画%5 · 系统透明效果%6")
                               .arg(theme.isDark() ? QStringLiteral("深色") : QStringLiteral("浅色"))
                               .arg(theme.reduceMotion() ? QStringLiteral("减少动态")
                                                         : QStringLiteral("完整动效"))
                               .arg(theme.reduceTransparency() ? QStringLiteral("实色表面")
                                                               : QStringLiteral("允许材料层次"))
                               .arg(screenDpr)
                               .arg(theme.systemAnimationsEnabled() ? QStringLiteral("已开启")
                                                                    : QStringLiteral("已关闭"))
                               .arg(theme.systemTransparencyEnabled() ? QStringLiteral("已开启")
                                                                      : QStringLiteral("已关闭")));
    if (theme.highContrast()) {
        m_systemFacts->setText(m_systemFacts->text() +
                               QStringLiteral(" · 高对比度已开启（实色表面与明确边界）"));
    } else {
        m_systemFacts->setText(m_systemFacts->text() + QStringLiteral(" · 高对比度未开启"));
    }
}

void SettingsPage::saveProfile() {
    const QString path = m_profilePathEdit->text().trimmed();
    if (path.isEmpty()) {
        m_profilePathField->setError(QStringLiteral("请选择目录路径，或先在首次设置中创建档案。"));
        return;
    }
    if (!QFileInfo::exists(path)) {
        m_profilePathField->setError(QStringLiteral("目录不存在或不可访问：%1").arg(path));
        return;
    }
    m_profilePathField->clearError();

    const QString proxy = m_proxyEdit->text().trimmed();
    if (!proxy.isEmpty() && !proxy.startsWith(QLatin1String("http://")) &&
        !proxy.startsWith(QLatin1String("https://")) && !proxy.startsWith(QLatin1String("socks5://"))) {
        m_proxyField->setError(
            QStringLiteral("代理需要以 http://、https:// 或 socks5:// 开头。"));
        return;
    }
    m_proxyField->clearError();

    AppSettings& settings = AppSettings::instance();
    settings.setProfilePath(path);
    settings.setProfileName(m_profileNameEdit->text().trimmed());
    settings.setProfileOrigin(m_originBox->currentIndex() == 1   ? QStringLiteral("github")
                              : m_originBox->currentIndex() == 2 ? QStringLiteral("peer")
                                                                 : QStringLiteral("existing"));
    settings.setDownloadSource(m_sourceBox->currentIndex() == 1   ? QStringLiteral("mirror")
                               : m_sourceBox->currentIndex() == 2 ? QStringLiteral("custom")
                                                                  : QStringLiteral("official"));
    settings.setProxy(proxy);
    m_connectionPill->setStatus(Icon::kCheck, QStringLiteral("配置已保存"), StatusPill::Tone::kSuccess);
}

void SettingsPage::testConnection() {
    const QString proxy = m_proxyEdit->text().trimmed();
    if (!proxy.isEmpty() && !proxy.startsWith(QLatin1String("http://")) &&
        !proxy.startsWith(QLatin1String("https://")) && !proxy.startsWith(QLatin1String("socks5://"))) {
        m_proxyField->setError(QStringLiteral("代理需要以 http://、https:// 或 socks5:// 开头。"));
        return;
    }
    m_proxyField->clearError();
    // The sample build has no live peer; the state says so instead of claiming a
    // connection that was not verified.
    m_connectionPill->setStatus(Icon::kAlert, QStringLiteral("样机：未接入真实连接"),
                                StatusPill::Tone::kWarning);
}

}  // namespace stsync::desktop