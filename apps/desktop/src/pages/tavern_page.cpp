#include "pages/tavern_page.hpp"

#include <QClipboard>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QPair>
#include <QVBoxLayout>

#include "app/settings.hpp"
#include "app/theme.hpp"

namespace stsync::desktop {
namespace {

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
    QObject::connect(button, &QAbstractButton::clicked, button, [source] {
        QGuiApplication::clipboard()->setText(source->text());
    });
    return button;
}

}  // namespace

TavernPage::TavernPage(QWidget* parent) : Page(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* body = new PageBody(this);
    outer->addWidget(body);
    m_body = body;

    // Primary action: available from every page state, disabled until the
    // directory profile exists.
    m_startButton = new Button(QStringLiteral("启动酒馆"), this);
    m_startButton->setVariant(Button::Variant::kPrimary);
    m_startButton->setIcon(Icon::kPlay);
    m_startButton->setTooltipAndName(QStringLiteral("启动本机酒馆进程"));
    connect(m_startButton, &QAbstractButton::clicked, this, &TavernPage::startProcess);

    m_stopButton = new Button(QStringLiteral("停止"), this);
    m_stopButton->setVariant(Button::Variant::kSecondary);
    m_stopButton->setIcon(Icon::kStop);
    connect(m_stopButton, &QAbstractButton::clicked, this, &TavernPage::stopProcess);

    m_openButton = new Button(QStringLiteral("打开酒馆"), this);
    m_openButton->setVariant(Button::Variant::kSecondary);
    m_openButton->setIcon(Icon::kExternal);
    connect(m_openButton, &QAbstractButton::clicked, this, [this] {
        emit taskRequested(QStringLiteral("open-tavern"), QStringLiteral("打开酒馆页面"),
                           QStringLiteral("样机：此处会在系统浏览器中打开服务地址"));
    });

    auto* setupButton = new Button(QStringLiteral("打开首次设置"), this);
    setupButton->setVariant(Button::Variant::kPrimary);
    connect(setupButton, &QAbstractButton::clicked, this, &Page::setupRequested);
    m_empty = new EmptyState(Icon::kTavern, QStringLiteral("尚未配置目录档案"),
                             QStringLiteral("首次设置选择已有文件夹、从 GitHub 下载或"
                                            "从另一端同步后，这里会展示真实的目录、"
                                            "版本与进程状态。"),
                             setupButton, this);
    body->content()->insertWidget(0, m_empty);

    m_details = new QWidget(body);
    auto* detailsLayout = new QVBoxLayout(m_details);
    detailsLayout->setContentsMargins(0, 0, 0, 0);
    detailsLayout->setSpacing(theme.scaled(t.spaceLg));

    auto* profileCard = new Card(m_details);
    auto* profileHeader = new SectionHeader(QStringLiteral("本机酒馆"), QStringLiteral("目录档案"),
                                            m_profilePill = new StatusPill(profileCard), profileCard);
    profileCard->body()->addWidget(profileHeader);
    profileCard->body()->addWidget(new Divider(profileCard));

    m_pathValue = new Label(QString(), TextRole::kPath, profileCard);
    m_pathValue->setSelectable(true);
    auto* pathRow = new QWidget(profileCard);
    auto* pathLayout = new QHBoxLayout(pathRow);
    pathLayout->setContentsMargins(0, 0, 0, 0);
    pathLayout->setSpacing(theme.scaled(t.spaceSm));
    pathLayout->addWidget(infoRow(QStringLiteral("酒馆目录"), m_pathValue, pathRow), 1);
    pathLayout->addWidget(copyButton(pathRow, QStringLiteral("复制目录路径"), m_pathValue));
    profileCard->body()->addWidget(pathRow);

    m_versionValue = new Label(QString(), TextRole::kMono, profileCard);
    m_versionValue->setSelectable(true);
    profileCard->body()->addWidget(
        infoRow(QStringLiteral("版本与提交"), m_versionValue, profileCard));

    m_addressValue = new Label(QString(), TextRole::kPath, profileCard);
    m_addressValue->setSelectable(true);
    auto* addressRow = new QWidget(profileCard);
    auto* addressLayout = new QHBoxLayout(addressRow);
    addressLayout->setContentsMargins(0, 0, 0, 0);
    addressLayout->setSpacing(theme.scaled(t.spaceSm));
    addressLayout->addWidget(infoRow(QStringLiteral("服务地址"), m_addressValue, addressRow), 1);
    addressLayout->addWidget(copyButton(addressRow, QStringLiteral("复制服务地址"), m_addressValue));
    profileCard->body()->addWidget(addressRow);
    detailsLayout->addWidget(profileCard);

    auto* processCard = new Card(m_details);
    processCard->body()->addWidget(new SectionHeader(
        QStringLiteral("进程与服务"), QStringLiteral("受管理实例"),
        m_processPill = new StatusPill(processCard), processCard));
    processCard->body()->addWidget(new Divider(processCard));
    m_processDetail = new Label(QString(), TextRole::kSecondary, processCard);
    m_processDetail->setWordWrap(true);
    m_processDetail->setSelectable(true);
    processCard->body()->addWidget(m_processDetail);
    auto* processActions = new QWidget(processCard);
    auto* processLayout = new QHBoxLayout(processActions);
    processLayout->setContentsMargins(0, 0, 0, 0);
    processLayout->setSpacing(theme.scaled(t.spaceSm));
    m_stopButton->setParent(processActions);
    m_openButton->setParent(processActions);
    processLayout->addWidget(m_stopButton);
    processLayout->addWidget(m_openButton);
    processLayout->addStretch(1);
    processCard->body()->addWidget(processActions);
    detailsLayout->addWidget(processCard);

    auto* tasksCard = new Card(m_details);
    tasksCard->body()->addWidget(
        new SectionHeader(QStringLiteral("最近任务"), QStringLiteral("任务区保留完整结果"), nullptr,
                          tasksCard));
    tasksCard->body()->addWidget(new Divider(tasksCard));
    const QVector<QPair<QString, StatusPill::Tone>> recent{
        {QStringLiteral("目录检测 · 已完成"), StatusPill::Tone::kSuccess},
        {QStringLiteral("依赖检查 · 已完成"), StatusPill::Tone::kSuccess},
        {QStringLiteral("启动实例 · 待重试"), StatusPill::Tone::kWarning},
    };
    for (const auto& item : recent) {
        auto* row = new QWidget(tasksCard);
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(theme.scaled(t.spaceSm));
        layout->addWidget(new Label(item.first, TextRole::kBody, row), 1);
        auto* pill = new StatusPill(row);
        const bool success = item.second == StatusPill::Tone::kSuccess;
        pill->setStatus(success ? Icon::kCheck : Icon::kRefresh,
                        success ? QStringLiteral("成功") : QStringLiteral("待重试"), item.second);
        layout->addWidget(pill, 0, Qt::AlignVCenter);
        tasksCard->body()->addWidget(row);
    }
    detailsLayout->addWidget(tasksCard);
    detailsLayout->addStretch(1);

    body->content()->insertWidget(1, m_details);

    connect(&AppSettings::instance(), &AppSettings::profileChanged, this, &TavernPage::refresh);
    connect(&Theme::instance(), &Theme::changed, this, [this] { updateGeometry(); });
    refresh();
}

QString TavernPage::pageSubtitle() const {
    return m_running ? QStringLiteral("进程运行中") : QStringLiteral("目录接管、进程与服务");
}

QVector<QWidget*> TavernPage::secondaryActions() {
    return {};
}

void TavernPage::startProcess() {
    if (!m_startButton->isEnabled()) {
        return;
    }
    m_running = true;
    emit taskRequested(QStringLiteral("start-tavern"), QStringLiteral("启动酒馆"),
                       QStringLiteral("样机：启动流程与真实进程管理将在 P2 接入"));
    refresh();
}

void TavernPage::stopProcess() {
    m_running = false;
    emit taskRequested(QStringLiteral("stop-tavern"), QStringLiteral("停止酒馆"),
                       QStringLiteral("样机：停止流程会核验进程身份后再结束"));
    refresh();
}

void TavernPage::refresh() {
    const AppSettings& settings = AppSettings::instance();
    const QString path = settings.profilePath();
    const bool configured = !path.isEmpty();

    m_empty->setVisible(!configured);
    m_details->setVisible(configured);
    m_startButton->setEnabled(configured);
    m_startButton->setToolTip(configured ? QStringLiteral("启动本机酒馆进程")
                                         : QStringLiteral("请先在首次设置中选择酒馆目录"));

    if (!configured) {
        m_profilePill->setStatus(Icon::kFolder, QStringLiteral("未配置"), StatusPill::Tone::kNeutral);
        m_processPill->setStatus(Icon::kStop, QStringLiteral("未运行"), StatusPill::Tone::kNeutral);
        return;
    }

    m_pathValue->setText(path);
    m_versionValue->setText(QStringLiteral("样机占位：提交与依赖状态在 P2 读取"));
    m_addressValue->setText(QStringLiteral("http://127.0.0.1:8000/"));
    const QString origin = settings.profileOrigin();
    QString originText = QStringLiteral("已有文件夹");
    if (origin == QLatin1String("github")) {
        originText = QStringLiteral("GitHub 下载");
    } else if (origin == QLatin1String("peer")) {
        originText = QStringLiteral("从另一端同步");
    }
    m_profilePill->setStatus(Icon::kFolder, originText, StatusPill::Tone::kInfo);
    if (m_running) {
        m_processPill->setStatus(Icon::kPlay, QStringLiteral("运行中"), StatusPill::Tone::kSuccess);
        m_processDetail->setText(
            QStringLiteral("样机状态：实例与端口占用将在 P2 通过实际探测确认，界面按实际结果显示。"));
    } else {
        m_processPill->setStatus(Icon::kStop, QStringLiteral("未运行"), StatusPill::Tone::kNeutral);
        m_processDetail->setText(QStringLiteral("当前没有由本应用启动的酒馆实例。"));
    }
}

}  // namespace stsync::desktop