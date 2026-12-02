#include "runtime/user_error.hpp"
#include "pages/tavern_page.hpp"

#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QShowEvent>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "engine/toolchain.hpp"
#include "widgets/flow_layout.hpp"
#include "widgets/toast_host.hpp"
#include "runtime/service_probe.hpp"

namespace stsync::desktop {
namespace {

QString text_from_utf8(const std::string& text) {
    if (text.empty()) {
        return QString();
    }
    const QByteArray bytes(text.data(), static_cast<int>(text.size()));
    return QString::fromUtf8(bytes);
}

QWidget* infoRow(const QString& caption, QWidget* value, QWidget* parent) {
    const Theme& theme = Theme::instance();
    auto* row = new QWidget(parent);
    auto* layout = new QVBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(2.0));
    layout->addWidget(new Label(caption, TextRole::kCaption, row));
    value->setParent(row);
    layout->addWidget(value);
    return row;
}

Button* copyButton(QWidget* parent, const QString& tooltip, Label* source) {
    auto* button = new Button(QString(), parent);
    button->setVariant(Button::Variant::kGhost);
    button->setIcon(Icon::kCopy);
    button->setIconOnly(true);
    button->setCompact(true);
    button->setTooltipAndName(tooltip);
    QObject::connect(button, &QAbstractButton::clicked, button, [button, source] {
        QGuiApplication::clipboard()->setText(source->text());
        ToastHost::show(button, QStringLiteral("已复制"), source->text(), ToastTone::kSuccess);
    });
    return button;
}

StatusPill::Tone tone_for_state(InstanceState state) {
    switch (state) {
        case InstanceState::kRunning:
            return StatusPill::Tone::kSuccess;
        case InstanceState::kStarting:
        case InstanceState::kStopping:
        case InstanceState::kPreparing:
            return StatusPill::Tone::kInfo;
        case InstanceState::kFaulted:
        case InstanceState::kHostUnavailable:
            return StatusPill::Tone::kDanger;
        case InstanceState::kMaintenancePaused:
            return StatusPill::Tone::kWarning;
        case InstanceState::kStopped:
        case InstanceState::kUnconfigured:
            return StatusPill::Tone::kNeutral;
    }
    return StatusPill::Tone::kNeutral;
}

Icon icon_for_state(InstanceState state) {
    switch (state) {
        case InstanceState::kRunning:
            return Icon::kPlay;
        case InstanceState::kStarting:
            return Icon::kRefresh;
        case InstanceState::kStopping:
            return Icon::kClock;
        case InstanceState::kFaulted:
        case InstanceState::kHostUnavailable:
            return Icon::kAlert;
        case InstanceState::kMaintenancePaused:
            return Icon::kPause;
        case InstanceState::kPreparing:
            return Icon::kSync;
        case InstanceState::kStopped:
        case InstanceState::kUnconfigured:
            return Icon::kStop;
    }
    return Icon::kStop;
}

}  // namespace

TavernPage::TavernPage(QWidget* parent) : Page(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* body = new PageBody(this);
    body->setContentMaxWidth(760);
    outer->addWidget(body);
    QWidget* container = body->widget();
    QVBoxLayout* content = body->content();

    // Keep lifecycle actions with their instance and live status.
    m_startButton = new Button(QStringLiteral("启动酒馆"), this);
    m_startButton->setVariant(Button::Variant::kPrimary);
    m_startButton->setIcon(Icon::kPlay);
    m_startButton->setTooltipAndName(QStringLiteral("启动本机酒馆进程"));
    connect(m_startButton, &QAbstractButton::clicked, this, [this]{startProcess(false);});
    m_managedStart=new Button(QStringLiteral("测试：受管启动"),this);
    m_managedStart->setVariant(Button::Variant::kSecondary);
    m_managedStart->setTooltipAndName(QStringLiteral("仅对已停止、完整源码核验通过的候选启用本次私有控制；不代表完整接续已开放"));
    connect(m_managedStart,&QAbstractButton::clicked,this,[this]{startProcess(true);});

    m_stopButton = new Button(QStringLiteral("停止"), this);
    m_stopButton->setVariant(Button::Variant::kSecondary);
    m_stopButton->setIcon(Icon::kStop);
    connect(m_stopButton, &QAbstractButton::clicked, this, &TavernPage::stopProcess);

    m_openButton = new Button(QStringLiteral("打开酒馆"), this);
    m_openButton->setVariant(Button::Variant::kSecondary);
    m_openButton->setIcon(Icon::kExternal);
    connect(m_openButton, &QAbstractButton::clicked, this, [this] {
        if (!m_address.isEmpty()) {
            emit openServiceRequested(m_address);
        }
    });

    auto* setupButton = new Button(QStringLiteral("完成设置"), this);
    m_setupButton = setupButton;
    setupButton->setVariant(Button::Variant::kPrimary);
    connect(setupButton, &QAbstractButton::clicked, this, &Page::setupRequested);
    m_empty = new EmptyState(Icon::kTavern, QStringLiteral("尚未配置酒馆"),
                             QString(),
                             setupButton, container);
    content->insertWidget(qMax(0, content->count() - 1), m_empty);

    m_details = new QWidget(container);
    auto* detailsLayout = new QVBoxLayout(m_details);
    detailsLayout->setContentsMargins(0, 0, 0, 0);
    detailsLayout->setSpacing(theme.scaled(t.spaceLg));

    auto* profileCard = new Card(m_details);
    auto* profileHeader = new QWidget(profileCard);
    auto* profileHeaderLayout = new QHBoxLayout(profileHeader);
    profileHeaderLayout->setContentsMargins(0, 0, 0, 0);
    profileHeaderLayout->setSpacing(theme.scaled(t.spaceSm));
    profileHeaderLayout->addWidget(new Label(QStringLiteral("实例信息"), TextRole::kSection, profileHeader));
    profileHeaderLayout->addStretch(1);
    m_profilePill = new StatusPill(profileHeader);
    profileHeaderLayout->addWidget(m_profilePill, 0, Qt::AlignVCenter);
    profileCard->body()->addWidget(profileHeader);

    m_pathValue = new Label(QString(), TextRole::kPath, profileCard);
    m_pathValue->setSelectable(true);
    m_pathValue->setWordWrap(true);
    m_versionValue = new Label(QString(), TextRole::kMono, profileCard);
    m_versionValue->setSelectable(true);
    m_versionValue->setWordWrap(true);

    auto* infoGrid = new QWidget(profileCard);
    auto* infoGridLayout = new QHBoxLayout(infoGrid);
    infoGridLayout->setContentsMargins(0, 0, 0, 0);
    infoGridLayout->setSpacing(theme.scaled(t.spaceXl));

    auto* pathRow = new QWidget(infoGrid);
    auto* pathLayout = new QHBoxLayout(pathRow);
    pathLayout->setContentsMargins(0, 0, 0, 0);
    pathLayout->setSpacing(theme.scaled(t.spaceSm));
    pathLayout->addWidget(infoRow(QStringLiteral("实例目录"), m_pathValue, pathRow), 1);
    pathLayout->addWidget(copyButton(pathRow, QStringLiteral("复制实例目录"), m_pathValue));
    infoGridLayout->addWidget(pathRow, 3);
    infoGridLayout->addWidget(infoRow(QStringLiteral("当前版本"), m_versionValue, infoGrid), 2);
    profileCard->body()->addWidget(infoGrid);

    auto* processCard = new Card(m_details);
    processCard->setElevated(true);
    auto* processHeader = new QWidget(processCard);
    auto* processHeaderLayout = new QHBoxLayout(processHeader);
    processHeaderLayout->setContentsMargins(0, 0, 0, 0);
    processHeaderLayout->setSpacing(theme.scaled(t.spaceSm));
    processHeaderLayout->addWidget(new Label(QStringLiteral("酒馆运行状态"), TextRole::kTitle, processHeader));
    processHeaderLayout->addStretch(1);
    m_processPill = new StatusPill(processHeader);
    processHeaderLayout->addWidget(m_processPill, 0, Qt::AlignVCenter);
    processCard->body()->addWidget(processHeader);

    m_servicePill = new StatusPill(processCard);
    m_servicePill->hide();
    m_processDetail = new Label(QString(), TextRole::kSecondary, processCard);
    m_processDetail->setWordWrap(true);
    m_processDetail->setSelectable(true);
    m_processDetail->hide();
    processCard->body()->addWidget(m_processDetail);

    m_identityDetail = new Label(QString(), TextRole::kCaption, processCard);
    m_identityDetail->setWordWrap(true);
    m_identityDetail->setSelectable(true);
    m_identityDetail->hide();
    processCard->body()->addWidget(m_identityDetail);

    auto* processActions = new QWidget(processCard);
    auto* processLayout = new FlowLayout(processActions);
    processLayout->setContentsMargins(0, 0, 0, 0);
    processLayout->setSpacing(theme.scaled(t.spaceMd));
    m_stopButton->setParent(processActions);
    m_openButton->setParent(processActions);
    processLayout->addWidget(m_startButton);
    processLayout->addWidget(m_openButton);
    processLayout->addWidget(m_stopButton);
#ifdef STSYNC_ISOLATED_CONTINUITY_CANDIDATE
    if (qEnvironmentVariable("STSYNC_UI_PREVIEW") == QStringLiteral("1")) {
        processLayout->addWidget(m_managedStart);
    } else {
        m_managedStart->hide();
    }
#else
    m_managedStart->hide();
#endif
    processCard->body()->addWidget(processActions);

    m_addressValue = new Label(QString(), TextRole::kPath, processCard);
    m_addressValue->setSelectable(true);
    auto* addressRow = new QWidget(processCard);
    auto* addressLayout = new QHBoxLayout(addressRow);
    addressLayout->setContentsMargins(0, 0, 0, 0);
    addressLayout->setSpacing(theme.scaled(t.spaceSm));
    addressLayout->addWidget(infoRow(QStringLiteral("本机访问地址"), m_addressValue, addressRow), 1);
    addressLayout->addWidget(copyButton(addressRow, QStringLiteral("复制服务地址"), m_addressValue));
    processCard->body()->addWidget(addressRow);

    detailsLayout->addWidget(processCard);
    detailsLayout->addWidget(profileCard);

    m_errorLabel = new Label(QString(), TextRole::kDanger, m_details);
    m_errorLabel->setWordWrap(true);
    m_errorLabel->setSelectable(true);
    m_errorLabel->hide();
    detailsLayout->addWidget(m_errorLabel);
    m_userError = new Label({}, TextRole::kDanger, m_details);
    m_userError->setWordWrap(true);
    m_userError->hide();
    detailsLayout->addWidget(m_userError);
    detailsLayout->addStretch(1);

    content->insertWidget(qMax(0, content->count() - 1), m_details);

    connect(&AppSettings::instance(), &AppSettings::profileChanged, this, &TavernPage::refresh);
    connect(&Theme::instance(), &Theme::changed, this, [this] { updateGeometry(); });
    m_statusPoll = new QTimer(this);
    m_statusPoll->setInterval(1000);
    m_statusPoll->setSingleShot(true);
    connect(m_statusPoll, &QTimer::timeout, this, [this] {
        if (m_runner != nullptr) {
            if (m_runner->busy() || m_runner->maintenance()) {
                m_statusPoll->start();
                return;
            }
            const auto status = m_runner->status();
            // A stopped instance has no service to poll. Page activation and
            // each start still perform fresh probes, including port ownership.
            if (status.state == InstanceState::kStopped && !status.process_live)
                return;
            m_runner->request_refresh();
        }
    });
    refresh();
}

void TavernPage::setProfile(const Profile& profile) {
    m_profile = profile;
    refresh();
}

void TavernPage::activate() {
    if (m_runner != nullptr) {
        m_runner->request_refresh();
    }
    refresh();
}

void TavernPage::showEvent(QShowEvent* event) {
    Page::showEvent(event);
    if (m_statusPoll != nullptr) {
        m_statusPoll->start();
    }
}

void TavernPage::hideEvent(QHideEvent* event) {
    if (m_statusPoll != nullptr) {
        m_statusPoll->stop();
    }
    Page::hideEvent(event);
}

void TavernPage::setRunner(TavernRunner* runner) {
    if (m_runner == runner) {
        return;
    }
    if (m_runner != nullptr) {
        disconnect(m_runner, nullptr, this, nullptr);
    }
    m_runner = runner;
    if (m_runner != nullptr) {
        connect(m_runner, &TavernRunner::state_changed, this,
                [this](const TavernStatus& status) { applyStatus(status); });
        connect(m_runner, &TavernRunner::attention_required, this,
                [this](const QString& detail) { showError(detail); });
        connect(m_runner, &TavernRunner::operation_finished, this,
                [this](const QString&, const QString&) {
                    // Leave an idle interval after a slow probe so lifecycle
                    // actions are available before the next status refresh.
                    if (isVisible()) m_statusPoll->start();
                });
    }
    refresh();
}

QString TavernPage::pageSubtitle() const {
    // Live status belongs to the instance card. The navigation toolbar reads
    // its subtitle only on page selection, so it must not cache runtime facts.
    return {};
}

QVector<QWidget*> TavernPage::secondaryActions() {
    return {};
}

void TavernPage::showError(const QString& message) {
    m_lastError = message;
    if (m_errorLabel != nullptr) {
        m_errorLabel->setText(user_error_diagnostic(message));
        m_errorLabel->hide();
        const QString userText = logged_user_error(message);
        m_userError->setText(userText);
        m_userError->hide();
        if (!message.isEmpty()) {
            ToastHost::show(this, QStringLiteral("操作未完成"),
                            userText.isEmpty() ? message : userText, ToastTone::kDanger);
        }
    }
}

void TavernPage::startProcess(bool managed) {
    m_lastError.clear();
    if (m_errorLabel != nullptr) {
        m_errorLabel->setText(QString());
        m_userError->clear();
    }
    if (m_runner == nullptr) {
        showError(QStringLiteral("运行层尚未接入，无法启动；请重新打开应用后再试。"));
        return;
    }
    if(managed && !m_prepareLaunch) {showError(QStringLiteral("受管候选验证入口未接入。"));return;}
    if(m_prepareLaunch) {
        const auto problem=m_prepareLaunch(managed);
        if(!problem.isEmpty()){showError(problem);return;}
    }
    const QString error = m_runner->request_start(false) ? QString() : QStringLiteral("实例操作进行中，请稍候。");
    if (!error.isEmpty()) {
        showError(error);
    }
    m_startPending = m_runner->start_pending();
    refresh();
}

void TavernPage::stopProcess() {
    m_lastError.clear();
    if (m_errorLabel != nullptr) {
        m_errorLabel->setText(QString());
        m_userError->clear();
    }
    if (m_runner == nullptr) {
        showError(QStringLiteral("运行层尚未接入，无法停止。"));
        return;
    }
    // A manual stop advances the intent version inside the runner; the runner
    // re-checks the recorded process identity before it ends anything.
    const QString error = m_runner->request_stop(true) ? QString() : QStringLiteral("停止请求未能开始。");
    if (!error.isEmpty()) {
        showError(error);
    }
    m_stopPending = m_runner->stop_pending();
    refresh();
}

void TavernPage::applyStatus(const TavernStatus& status) {
    m_state = status.state;
    m_serviceReachable = status.service_reachable;
    m_processDetailText = text_from_utf8(status.detail);
    m_startPending = m_runner != nullptr && m_runner->start_pending();
    m_stopPending = m_runner != nullptr && m_runner->stop_pending();
    refresh();
}

void TavernPage::setOnboardingReady(bool ready) {
    m_onboardingReady = ready;
    m_startButton->setVariant(ready ? Button::Variant::kPrimary : Button::Variant::kSecondary);
    refresh();
}

void TavernPage::refresh() {
    const TavernInstance* instance = m_profile.active_instance();
    const bool configured = instance != nullptr;

    m_empty->setVisible(!m_onboardingReady || !configured);
    m_details->setVisible(configured);
    // A status probe briefly owns the runner every second. An already-live
    // instance cannot be started again, even between probes: keep this action
    // disabled instead of flashing between enabled and disabled colors.
    const bool processLive = m_runner && m_runner->status().process_live;
    m_startButton->setEnabled(configured && !processLive &&
        !(m_runner && (m_runner->busy() || m_runner->maintenance())));
    m_managedStart->setEnabled(configured && m_prepareLaunch && m_runner &&
        !m_runner->busy() && !m_runner->maintenance() && !processLive);
    m_startButton->setToolTip(processLive ? QStringLiteral("酒馆已运行，无需重复启动")
                                         : configured ? QStringLiteral("启动本机酒馆进程")
                                         : QStringLiteral("请先在首次设置中接管酒馆目录"));
    m_stopButton->setEnabled(configured);
    m_openButton->setEnabled(configured && !m_address.isEmpty());

    if (!configured) {
        m_profilePill->setStatus(Icon::kFolder, QStringLiteral("未配置"), StatusPill::Tone::kNeutral);
        m_processPill->setStatus(Icon::kStop, QStringLiteral("未运行"), StatusPill::Tone::kNeutral);
        m_servicePill->setStatus(Icon::kInfo, QStringLiteral("服务未探测"),
                                 StatusPill::Tone::kNeutral);
        m_instanceDirectory.clear();
        m_address.clear();
        m_processDetailText.clear();
        return;
    }

    m_profilePill->setStatus(
        Icon::kFolder,
        instance->branch.empty() ? QStringLiteral("已接管") : text_from_utf8(instance->branch),
        StatusPill::Tone::kInfo);

    // The instance directory is the material space root plus the stored relative
    // path; the version identity is the manifest version and the checkout commit.
    QString directory = QDir::toNativeSeparators(text_from_utf8(
        resolve_relative(m_profile.data_space_root, instance->relative_path)));
    if (m_runner != nullptr && m_runner->spec().has_value() &&
        !m_runner->spec()->instance_directory.empty()) {
        directory = QDir::toNativeSeparators(
            text_from_utf8(path_to_utf8(m_runner->spec()->instance_directory)));
    }
    m_instanceDirectory = directory;
    m_pathValue->setText(directory);

    QString version = instance->version_hint.empty() ? QStringLiteral("未记录版本")
                                                     : text_from_utf8(instance->version_hint);
    if (!instance->commit.empty()) {
        version += QStringLiteral(" · 提交 %1").arg(text_from_utf8(instance->commit));
    } else {
        version += QStringLiteral(" · 未记录提交");
    }
    if (!instance->data_relative_path.empty()) {
        version += QStringLiteral(" · 资料根 %1").arg(text_from_utf8(instance->data_relative_path));
    }
    m_versionDetails = version;
    m_versionValue->setText(instance->version_hint.empty() ? QStringLiteral("未记录版本") : text_from_utf8(instance->version_hint));

    std::uint16_t port = 8000;
    if (m_runner != nullptr && m_runner->spec().has_value()) {
        port = m_runner->spec()->port;
    }
    m_address = text_from_utf8(local_service_url(port));
    m_addressValue->setText(m_address);
    m_openButton->setEnabled(!m_address.isEmpty());

    TavernStatus status;
    bool has_status = false;
    if (m_runner != nullptr) {
        status = m_runner->status();
        has_status = true;
        m_state = status.state;
        m_serviceReachable = status.service_reachable;
        if (!status.detail.empty()) {
            m_processDetailText = text_from_utf8(status.detail);
        }
        m_startPending = m_runner->start_pending();
        m_stopPending = m_runner->stop_pending();
    }

    m_processPill->setStatus(icon_for_state(m_state), instance_state_label(m_state),
                             tone_for_state(m_state));
    if (m_serviceReachable) {
        m_servicePill->setStatus(Icon::kCheck, QStringLiteral("服务可用"),
                                 StatusPill::Tone::kSuccess);
    } else if (has_status && status.process_live) {
        m_servicePill->setStatus(Icon::kRefresh, QStringLiteral("服务未就绪"),
                                 StatusPill::Tone::kWarning);
    } else {
        m_servicePill->setStatus(Icon::kInfo, QStringLiteral("服务未探测"),
                                 StatusPill::Tone::kNeutral);
    }

    QStringList processLines;
    if (!m_processDetailText.isEmpty()) {
        processLines.append(m_processDetailText);
    } else {
        processLines.append(QStringLiteral("尚未读取进程状态。"));
    }
    if (has_status) {
        processLines.append(QStringLiteral("进程存活：%1 · 身份匹配：%2")
                                .arg(status.process_live ? QStringLiteral("是") : QStringLiteral("否"),
                                     status.process_managed ? QStringLiteral("是")
                                                            : QStringLiteral("否")));
    }
    m_processDetail->setText(processLines.join(QLatin1Char('\n')));

    QStringList identity;
    identity.append(m_versionDetails);
    if (has_status) {
        identity.append(QStringLiteral("PID %1 · 启动代次 %2 · 意图版本 %3")
                            .arg(status.pid)
                            .arg(status.generation)
                            .arg(status.intent_version));
    }
    if (m_startPending) {
        identity.append(QStringLiteral("启动请求处理中…"));
    }
    if (m_stopPending) {
        identity.append(QStringLiteral("停止请求处理中…"));
    }
    if (m_runner == nullptr) {
        identity.append(QStringLiteral("运行层尚未接入：这里只展示档案信息。"));
    }
    m_identityDetail->setText(identity.join(QStringLiteral(" · ")));
}

}  // namespace stsync::desktop
