#include "pages/sync_page.hpp"
#include "widgets/flow_layout.hpp"

#include <QApplication>
#include <QButtonGroup>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPair>
#include <QPainter>
#include <QPointer>
#include <QProgressBar>
#include <QRadioButton>
#include <QSet>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "engine/toolchain.hpp"
#include "engine/transaction.hpp"
#include "pages/legacy_receive_dialog.hpp"
#include "pages/native_connection_dialog.hpp"
#include "app/native_connection_coordinator.hpp"
#include "runtime/verification_policy.hpp"
#include "stsync/core/judgement.hpp"
#include "sync/demo_data.hpp"

using stsync::core::DecisionChoice;

namespace stsync::desktop {
namespace {

QString describe_tone(StatusPill::Tone tone) {
    switch (tone) {
        case StatusPill::Tone::kSuccess:
            return QStringLiteral("成功");
        case StatusPill::Tone::kWarning:
            return QStringLiteral("注意");
        case StatusPill::Tone::kDanger:
            return QStringLiteral("失败");
        case StatusPill::Tone::kInfo:
            return QStringLiteral("进行中");
        case StatusPill::Tone::kNeutral:
        default:
            return QStringLiteral("信息");
    }
}

// A card that carries one state message: a pill, a title, optional action and a
// copyable body. Every panel on this page is built from it, so the three states
// (problems, changed items, result) look like the same surface.
struct MessageCard {
    Card* card = nullptr;
    Label* title = nullptr;
    SelectableText* text = nullptr;
    Button* action = nullptr;
};

MessageCard make_message_card(QWidget* parent, const QString& objectName, Icon icon,
                              StatusPill::Tone tone, const QString& title,
                              const QString& actionText, const ThemeTokens& tokens,
                              int spacing) {
    MessageCard parts;
    parts.card = new Card(parent);
    parts.card->setObjectName(objectName);
    parts.card->setPadded(true);
    parts.card->setVisible(false);

    auto* header = new QWidget(parts.card);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(spacing > 0 ? spacing : 8);
    auto* pill = new StatusPill(header);
    pill->setStatus(icon, describe_tone(tone), tone);
    headerLayout->addWidget(pill);
    parts.title = new Label(title, TextRole::kSection, header);
    parts.title->setWordWrap(true);
    headerLayout->addWidget(parts.title, 1);
    if (!actionText.isEmpty()) {
        parts.action = new Button(actionText, header);
        parts.action->setVariant(Button::Variant::kSecondary);
        parts.action->setCompact(true);
        headerLayout->addWidget(parts.action);
    }
    parts.card->body()->addWidget(header);
    parts.card->body()->addWidget(new Divider(parts.card));

    parts.text = new SelectableText(parts.card);
    parts.text->setObjectName(objectName + QStringLiteral("Text"));
    parts.text->setWrapEnabled(true);
    // A state card reports; it never grows to take the table's room, and its own
    // surface scrolls when the text is longer than two lines.
    parts.text->setMaximumHeight(static_cast<int>(tokens.rowHeight * 2.0));
    parts.text->setAccessibleName(title);
    parts.card->body()->addWidget(parts.text);
    return parts;
}

// Isolated fixture: no profile, paths, controller, device or transport.
class OfflinePairedSyncPreview final : public Card {
public:
    explicit OfflinePairedSyncPreview(QWidget* parent) : Card(parent) {
        setObjectName(QStringLiteral("offlinePairedSyncPreview"));
        setPadded(true);
        const auto& theme = Theme::instance();
        const auto& t = theme.tokens();
        body()->addWidget(new Label(QStringLiteral("离线同步预览"), TextRole::kSection, this));
        auto* note = new Label(QStringLiteral("只使用示例文件，不连接设备，也不写入资料。"),
                               TextRole::kCaption, this);
        note->setWordWrap(true);
        body()->addWidget(note);

        m_fixture = new QComboBox(this);
        m_fixture->setAccessibleName(QStringLiteral("预览场景"));
        m_fixture->addItem(QStringLiteral("示例：自动同步，无冲突"), false);
        m_fixture->addItem(QStringLiteral("示例：有需要取舍的文件"), true);
        body()->addWidget(m_fixture, 0, Qt::AlignLeft);

        m_status = new Label(QStringLiteral("未配对"), TextRole::kBody, this);
        m_status->setObjectName(QStringLiteral("offlinePairedSyncStatus"));
        m_status->setWordWrap(true);
        body()->addWidget(m_status);

        m_conflictsView = new QWidget(this);
        m_conflictsView->setObjectName(QStringLiteral("offlinePairedSyncConflicts"));
        auto* conflicts = new QVBoxLayout(m_conflictsView);
        conflicts->setContentsMargins(0, 0, 0, 0);
        conflicts->setSpacing(theme.scaled(t.spaceSm));
        for (auto& conflict : m_conflicts) {
            auto* row = new QWidget(m_conflictsView);
            auto* rowLayout = new QVBoxLayout(row);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            conflict.path = new Label(QString{}, TextRole::kBody, row);
            rowLayout->addWidget(conflict.path);
            auto* choices = new QWidget(row);
            auto* flow = new FlowLayout(choices);
            flow->setContentsMargins(0, 0, 0, 0);
            flow->setSpacing(theme.scaled(t.spaceMd));
            conflict.computer = new QRadioButton(QStringLiteral("保留电脑"), choices);
            conflict.phone = new QRadioButton(QStringLiteral("保留手机"), choices);
            conflict.selection = new QButtonGroup(row);
            conflict.selection->addButton(conflict.computer);
            conflict.selection->addButton(conflict.phone);
            flow->addWidget(conflict.computer);
            flow->addWidget(conflict.phone);
            rowLayout->addWidget(choices);
            conflicts->addWidget(row);
            for (auto* choice : {conflict.computer, conflict.phone})
                connect(choice, &QRadioButton::toggled, this, [this] { updateAction(); });
        }
        body()->addWidget(m_conflictsView);
        m_conflictsView->hide();

        auto* actions = new QWidget(this);
        auto* flow = new FlowLayout(actions);
        flow->setContentsMargins(0, 0, 0, 0);
        flow->setSpacing(theme.scaled(t.spaceSm));
        m_action = new Button(QStringLiteral("连接手机"), actions);
        m_action->setObjectName(QStringLiteral("offlinePairedSyncAction"));
        m_action->setVariant(Button::Variant::kPrimary);
        flow->addWidget(m_action);
        m_cancel = new Button(QStringLiteral("取消"), actions);
        m_cancel->setVariant(Button::Variant::kGhost);
        flow->addWidget(m_cancel);
        body()->addWidget(actions);
        connect(m_action, &QAbstractButton::clicked, this, [this] {
            if (!verification::is_offline()) return;
            switch (m_stage) {
            case Stage::kUnpaired:
                enter(Stage::kReady, QStringLiteral("已配对（示例手机）"));
                break;
            case Stage::kReady:
                check();
                break;
            case Stage::kConflicts:
                if (allResolved()) apply(true);
                break;
            case Stage::kDone:
                enter(Stage::kReady, QStringLiteral("已配对（示例手机）"));
                break;
            default:
                break;
            }
        });
        connect(m_cancel, &QAbstractButton::clicked, this, [this] {
            if (!verification::is_offline()) return;
            ++m_generation;
            enter(Stage::kReady, QStringLiteral("预览已取消"));
            m_action->setFocus();
        });
        updateAction();
    }

private:
    enum class Stage { kUnpaired, kReady, kChecking, kConflicts, kApplying, kDone };
    struct Conflict {
        Label* path = nullptr;
        QRadioButton* computer = nullptr;
        QRadioButton* phone = nullptr;
        QButtonGroup* selection = nullptr;
    };

    bool allResolved() const {
        for (int i = 0; i < m_conflictCount; ++i)
            if (!m_conflicts[i].selection->checkedButton()) return false;
        return m_conflictCount > 0;
    }

    void updateAction() {
        const bool busy = m_stage == Stage::kChecking || m_stage == Stage::kApplying;
        const bool deciding = m_stage == Stage::kConflicts;
        m_cancel->setVisible(busy || deciding);
        m_action->setVisible(!busy);
        m_action->setEnabled(!deciding || allResolved());
        m_fixture->setEnabled(m_stage == Stage::kUnpaired || m_stage == Stage::kReady ||
                              m_stage == Stage::kDone);
        switch (m_stage) {
        case Stage::kUnpaired: m_action->setText(QStringLiteral("连接手机")); break;
        case Stage::kReady: m_action->setText(QStringLiteral("同步")); break;
        case Stage::kConflicts: m_action->setText(QStringLiteral("继续同步")); break;
        case Stage::kDone: m_action->setText(QStringLiteral("重新演示")); break;
        default: break;
        }
    }

    void enter(Stage stage, const QString& text) {
        m_stage = stage;
        m_status->setText(text);
        m_conflictsView->setVisible(stage == Stage::kConflicts);
        updateAction();
    }

    static core::EntrySnapshot content(std::string_view bytes) {
        return core::EntrySnapshot::present({
            static_cast<std::uint64_t>(bytes.size()), core::ContentDigest::from_bytes(bytes), 0
        });
    }

    void check() {
        enter(Stage::kChecking, QStringLiteral("正在检查示例文件…"));
        m_cancel->setFocus();
        const auto generation = ++m_generation;
        QTimer::singleShot(350, this, [this, generation] {
            if (!verification::is_offline() || generation != m_generation) return;
            const auto base = content("base");
            const bool hasConflicts = m_fixture->currentData().toBool();
            const std::array<core::ItemStates, 5> entries{{
                {"仅电脑更新.json", base, content("computer update"), base},
                {"仅手机更新.json", base, base, content("phone update")},
                {"两端内容相同.json", base, content("same update"), content("same update")},
                {"角色卡.json", base, content("computer edit"), hasConflicts ? content("phone edit") : base},
                {"世界书.json", base, hasConflicts ? content("computer edit") : base, content("phone edit")},
            }};
            m_conflictCount = m_automaticCount = 0;
            for (const auto& item : entries) {
                const auto result = core::judge_item(item);
                if (result.requires_decision) {
                    auto& conflict = m_conflicts.at(m_conflictCount++);
                    conflict.selection->setExclusive(false);
                    conflict.computer->setChecked(false);
                    conflict.phone->setChecked(false);
                    conflict.selection->setExclusive(true);
                    const QString path = QString::fromStdString(item.path);
                    conflict.path->setText(path);
                    conflict.computer->setAccessibleName(QStringLiteral("%1：保留电脑").arg(path));
                    conflict.phone->setAccessibleName(QStringLiteral("%1：保留手机").arg(path));
                } else if (result.action == core::SyncAction::kCopyLocalToRemote ||
                           result.action == core::SyncAction::kCopyRemoteToLocal) {
                    ++m_automaticCount;
                }
            }
            if (m_conflictCount > 0) {
                enter(Stage::kConflicts, QStringLiteral("%1 项模拟自动同步，%2 项待选择")
                      .arg(m_automaticCount).arg(m_conflictCount));
                m_conflicts.front().computer->setFocus();
            } else {
                apply(false);
            }
        });
    }

    void apply(bool resolvedConflicts) {
        // Keep choices local to the fixture result. There is no execution adapter.
        QStringList resolutions;
        if (resolvedConflicts) {
            for (int i = 0; i < m_conflictCount; ++i) {
                const auto& conflict = m_conflicts[i];
                resolutions.append(QStringLiteral("%1：%2").arg(
                    conflict.path->text(), conflict.computer->isChecked()
                        ? QStringLiteral("保留电脑") : QStringLiteral("保留手机")));
            }
        }
        enter(Stage::kApplying, QStringLiteral("正在模拟同步…"));
        m_cancel->setFocus();
        const auto generation = ++m_generation;
        QTimer::singleShot(400, this, [this, generation, resolutions] {
            if (!verification::is_offline() || generation != m_generation) return;
            const int processed = m_automaticCount + static_cast<int>(resolutions.size());
            QString summary = QStringLiteral("预览完成：%1 项模拟同步，未写入资料").arg(processed);
            if (!resolutions.isEmpty()) summary += QStringLiteral("\n") + resolutions.join(QChar(u'\n'));
            enter(Stage::kDone, summary);
            m_action->setFocus();
        });
    }

    Stage m_stage = Stage::kUnpaired;
    std::uint64_t m_generation = 0;
    int m_conflictCount = 0;
    int m_automaticCount = 0;
    QComboBox* m_fixture = nullptr;
    Label* m_status = nullptr;
    QWidget* m_conflictsView = nullptr;
    Button* m_action = nullptr;
    Button* m_cancel = nullptr;
    std::array<Conflict, 2> m_conflicts{};
};

}  // namespace

SyncPage::SyncPage(QWidget* parent) : Page(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    m_views = new QStackedWidget(this);
    outer->addWidget(m_views, 1);

    m_scanButton = new Button(QStringLiteral("扫描差异"), this);
    m_scanButton->setVariant(Button::Variant::kPrimary);
    m_scanButton->setIcon(Icon::kSync);
    m_scanButton->setTooltipAndName(QStringLiteral("扫描电脑和手机的差异并预览"));
    connect(m_scanButton, &QAbstractButton::clicked, this, &SyncPage::startScan);

    m_executeButton = new Button(QStringLiteral("执行目录同步"), this);
    m_executeButton->setVariant(Button::Variant::kSecondary);
    m_executeButton->setIcon(Icon::kArrowRight);
    connect(m_executeButton, &QAbstractButton::clicked, this, &SyncPage::runExecution);

    m_legacyButton = new Button(QStringLiteral("打开接收窗口"), this);
    m_legacyButton->setObjectName(QStringLiteral("legacyReceiveEntry"));
    m_legacyButton->setVariant(Button::Variant::kSecondary);
    connect(m_legacyButton, &QAbstractButton::clicked, this, [this] {
        if (m_controller && m_controller->busy()) return;
        LegacyReceiveDialog dialog(QString::fromStdString(m_profile.data_space_root),
                                   currentMappingId(), this);
        dialog.exec();
        m_legacyButton->setFocus();
    });

    m_model = new DiffTableModel(this);
    m_nativeButton = new Button(QStringLiteral("连接手机"), this);
    m_nativeButton->setObjectName("nativeConnectionEntry");
    m_nativeButton->setVariant(Button::Variant::kPrimary);
    m_nativeButton->setIcon(Icon::kPhone);
    m_nativeButton->setEnabled(false);
    connect(m_nativeButton, &QAbstractButton::clicked, this, [this] {
        if (m_controller && m_controller->busy()) return;
        ensureNativeConnection();
        if (m_nativeDialog && m_nativeDialog->authenticated()) {
            const QString currentName = m_nativeDialog->device_name().isEmpty()
                                            ? QStringLiteral("当前手机")
                                            : m_nativeDialog->device_name();
            if (QMessageBox::question(
                    this, QStringLiteral("切换设备？"),
                    QStringLiteral("切换设备将会断开与 %1 的当前连接。\n\n确定要断开并选择其他手机吗？").arg(currentName),
                    QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Ok) {
                return;
            }
            m_nativeDialog->disconnect_node();
            m_nativeDialog->setSwitchMode(true);
        } else if (m_nativeDialog) {
            m_nativeDialog->setSwitchMode(false);
        }
        if (m_connections) m_connections->showConnection();
        refreshScopeLabels();
    });
    m_proxy = new DiffFilterProxy(this);
    m_proxy->setSourceModel(m_model);

    m_homeView = buildHomeView();
    m_views->addWidget(m_homeView);

    m_comparisonView = buildSecondaryView(QStringLiteral("本地文件夹对比"), &m_comparisonBack);
    m_views->addWidget(m_comparisonView);
    m_comparisonBack->setObjectName(QStringLiteral("syncComparisonBack"));
    connect(m_comparisonEntry, &QAbstractButton::clicked, this, &SyncPage::showDirectoryComparison);
    connect(m_comparisonBack, &QAbstractButton::clicked, this, [this] {
        showView(m_homeView, m_comparisonEntry);
    });
    auto* content = new QWidget(m_comparisonView);
    auto* contentLayout = new QHBoxLayout(content);
    contentLayout->setContentsMargins(theme.scaled(t.contentMargin), 0,
                                      theme.scaled(t.contentMargin), theme.scaled(t.spaceMd));
    contentLayout->setSpacing(theme.scaled(t.spaceMd));

    auto* leftColumn = new QWidget(content);
    auto* leftLayout = new QVBoxLayout(leftColumn);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(theme.scaled(t.spaceMd));
    leftLayout->addWidget(buildContextStrip());

    auto* filterBar = new QWidget(leftColumn);
    auto* filterBarLayout = new QVBoxLayout(filterBar);
    filterBarLayout->setContentsMargins(0, 0, 0, 0);
    filterBarLayout->setSpacing(theme.scaled(t.spaceSm));
    auto* topFilterRow = new QWidget(filterBar);
    auto* topFilterLayout = new QHBoxLayout(topFilterRow);
    topFilterLayout->setContentsMargins(0, 0, 0, 0);
    topFilterLayout->setSpacing(theme.scaled(t.spaceSm));
    m_displayGroupFilter = new QComboBox(topFilterRow);
    m_displayGroupFilter->setObjectName(QStringLiteral("syncContentGroups"));
    m_displayGroupFilter->setAccessibleName(QStringLiteral("按资料类型分组筛选"));
    m_displayGroupFilter->setMinimumWidth(theme.scaled(200.0));
    m_displayGroupFilter->addItem(QStringLiteral("全部类型"), -1);
    for (int group = 0; group <= static_cast<int>(TavernDisplayGroup::kUnknown); ++group)
        m_displayGroupFilter->addItem(QString::fromUtf8(tavern_display_group_label(
            static_cast<TavernDisplayGroup>(group))), group);
    topFilterLayout->addWidget(m_displayGroupFilter, 0);
    topFilterLayout->addStretch(1);
    filterBarLayout->addWidget(topFilterRow);
    filterBarLayout->addWidget(buildFilterRow());
    leftLayout->addWidget(filterBar);
    leftLayout->addWidget(new Divider(leftColumn));
    connect(m_displayGroupFilter, &QComboBox::currentIndexChanged, this, [this] { applyFilters(); });
    leftLayout->addWidget(buildIssuesCard());
    leftLayout->addWidget(buildRecheckCard());
    leftLayout->addWidget(buildResultCard());
    leftLayout->addWidget(buildRecoveryCard());
    leftLayout->addWidget(buildTableArea(), 1);
    leftLayout->addWidget(buildBulkBar());
    // The column scrolls as a whole. A window too short for the scope card, the
    // state panels and the table then scrolls instead of squeezing a card below
    // its own text height, which would overlap two lines of the same card.
    auto* leftScroll = new QScrollArea(content);
    leftScroll->setObjectName(QStringLiteral("syncLeftScroll"));
    leftScroll->setWidgetResizable(true);
    leftScroll->setFrameShape(QFrame::NoFrame);
    leftScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    leftScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    leftScroll->setWidget(leftColumn);
    contentLayout->addWidget(leftScroll, 1);
    m_leftScroll = leftScroll;
    m_leftColumn = leftColumn;

    m_detail = new SyncDetailPanel(content);
    contentLayout->addWidget(m_detail, 0);
    connect(m_detail, &SyncDetailPanel::decisionRequested, this,
            [this](const QString& path, DecisionChoice choice) {
                const int sourceRow = m_model->rowForPath(path);
                if (sourceRow < 0 || !m_detail->isRecordShown() || m_detail->record().path != path) {
                    refreshShownDetail();
                    return;
                }
                if (!applyDecisionForPath(path, choice)) {
                    // Demo-only choices never select a different row after reset.
                    if (!m_controller || !m_controller->has_preview())
                        m_model->setDecision(sourceRow, choice);
                }
                refreshShownDetail();
                refreshSummary();
            });
    connect(m_model, &QAbstractItemModel::modelReset, this, &SyncPage::refreshShownDetail);
    connect(m_detail, &SyncDetailPanel::closed, this, [this] {
        refreshColumnGeometry();
        if (m_views->currentWidget() == m_comparisonView) m_table->setFocus();
    });

    static_cast<QVBoxLayout*>(m_comparisonView->layout())->addWidget(content, 1);

    Button* legacyBack = nullptr;
    m_legacyView = buildSecondaryView(QStringLiteral("旧版客户端接收"), &legacyBack);
    m_views->addWidget(m_legacyView);
    legacyBack->setObjectName(QStringLiteral("syncLegacyBack"));
    auto* legacyLayout = static_cast<QVBoxLayout*>(m_legacyView->layout());
    auto* legacyBody = new QScrollArea(m_legacyView);
    legacyBody->setWidgetResizable(true);
    legacyBody->setFrameShape(QFrame::NoFrame);
    auto* legacyContent = new QWidget(legacyBody);
    auto* legacyContentLayout = new QVBoxLayout(legacyContent);
    legacyContentLayout->setContentsMargins(theme.scaled(t.contentMargin), 0,
                                           theme.scaled(t.contentMargin), theme.scaled(t.spaceMd));
    auto* legacyCard = new Card(legacyContent);
    legacyCard->setPadded(true);
    auto* legacyNotice = new Label(QStringLiteral("接收旧版客户端发来的文件。"),
                                   TextRole::kBody, legacyCard);
    legacyNotice->setWordWrap(true);
    legacyCard->body()->addWidget(legacyNotice);
    legacyCard->body()->addWidget(m_legacyButton, 0, Qt::AlignLeft);
    legacyContentLayout->addWidget(legacyCard);
    legacyContentLayout->addStretch(1);
    legacyBody->setWidget(legacyContent);
    legacyLayout->addWidget(legacyBody, 1);
    connect(m_legacyEntry, &QAbstractButton::clicked, this, [this, legacyBack] {
        showView(m_legacyView, legacyBack);
    });
    connect(legacyBack, &QAbstractButton::clicked, this, [this] {
        showView(m_homeView, m_legacyEntry);
    });
    outer->addWidget(buildProgressRow());
    showView(m_homeView);

    connect(m_model, &DiffTableModel::summaryChanged, this, &SyncPage::refreshSummary);
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        m_table->verticalHeader()->setDefaultSectionSize(scaledRowHeight());
        m_detail->refreshFromTheme();
        refreshSummary();
        // Text scaling changes every row height, so the column's required height
        // is recomputed instead of keeping the value of the previous scale.
        refreshColumnGeometry();
    });
    refreshSummary();
    reflowFilterRow();
    refreshColumnGeometry();
}

void SyncPage::setConnectionCoordinator(NativeConnectionCoordinator* coordinator) {
    if (m_connections == coordinator) return;
    if (m_connections) disconnect(m_connections, nullptr, this, nullptr);
    m_connections = coordinator;
    m_nativeDialog = nullptr;
    m_nativeButton->setEnabled(m_connections && (!m_controller || !m_controller->busy()));
    if (!m_connections) {
        refreshScopeLabels();
        refreshPairedDevices();
        return;
    }
    m_connections->setDeploymentContext(m_profile, m_runner);
    connect(m_connections, &NativeConnectionCoordinator::connectionStateChanged, this, [this] {
        m_nativeDialog = m_connections->existingDialog();
        refreshScopeLabels();
        refreshPairedDevices();
        emit nativeConnectionChanged();
    });
    connect(m_connections, &NativeConnectionCoordinator::pairedDevicesChanged, this,
            &SyncPage::refreshPairedDevices);
    if (QFileInfo::exists(NativeConnectionCoordinator::defaultIdentityPath())) ensureNativeConnection();
    refreshScopeLabels();
    refreshPairedDevices();
}

void SyncPage::ensureNativeConnection() {
    if (!m_connections) return;
    m_nativeDialog = m_connections->dialog();
}

void SyncPage::setDeploymentRunner(TavernRunner* runner) {
    m_runner = runner;
    if (m_connections) m_connections->setDeploymentContext(m_profile, m_runner);
}

QString SyncPage::nativeConnectionSummary() const {
    return m_nativeDialog ? m_nativeDialog->connection_summary() : QString{};
}

QString SyncPage::pageSubtitle() const {
    return {};
}

QWidget* SyncPage::primaryAction() {
    // Ctrl+R remains a refresh shortcut for comparison, not a connection command.
    return m_views->currentWidget() == m_comparisonView ? m_scanButton : nullptr;
}

void SyncPage::showDirectoryComparison() {
    showView(m_comparisonView, m_comparisonBack);
}

void SyncPage::showOfflinePairedSyncPreview() {
    if (!verification::is_offline() || m_offlinePairedSyncPreview) return;
    auto* home = m_homeDeviceCard->parentWidget();
    auto* layout = static_cast<QVBoxLayout*>(home->layout());
    m_offlinePairedSyncPreview = new OfflinePairedSyncPreview(home);
    layout->insertWidget(layout->indexOf(m_homeDeviceCard), m_offlinePairedSyncPreview);
    m_homeDeviceCard->hide();
    showView(m_homeView);
}

void SyncPage::setPairedSyncHandlers(PairedSyncHandlers handlers) {
    m_pairedSyncHandlers = std::move(handlers);
    refreshPairedSyncView();
}

void SyncPage::setPairedSyncView(const PairedSyncViewState& state) {
    const bool wasDeciding = m_pairedSyncState.phase == PairedSyncPhase::kConflicts;
    const bool isDeciding = state.phase == PairedSyncPhase::kConflicts;
    const bool newPlan = state.operationId != m_pairedSyncState.operationId ||
                         state.conflictPaths != m_pairedSyncState.conflictPaths;
    const auto* focus = QApplication::focusWidget();
    const bool phaseChanged = state.phase != m_pairedSyncState.phase;
    const bool restoreFocus = focus && (phaseChanged || newPlan) && m_livePairedSyncView &&
                              m_livePairedSyncView->isAncestorOf(focus);
    m_pairedSyncState = state;
    m_pairedSyncDispatching = false;
    if (wasDeciding != isDeciding || newPlan) rebuildPairedSyncConflicts();
    refreshPairedSyncView();
    if (restoreFocus && m_livePairedSyncView->isVisible()) {
        if (auto* choice = m_pairedSyncConflicts->findChild<QRadioButton*>();
            isDeciding && choice && choice->isVisible()) {
            choice->setFocus();
        } else if (m_pairedSyncAction->isVisible()) {
            m_pairedSyncAction->setFocus();
        } else if (m_pairedSyncCancel->isVisible()) {
            m_pairedSyncCancel->setFocus();
        }
    }
}

void SyncPage::rebuildPairedSyncConflicts() {
    m_pairedSyncChoices.clear();
    if (!m_pairedSyncConflicts) return;
    auto* column = static_cast<QVBoxLayout*>(m_pairedSyncConflicts->layout());
    while (auto* item = column->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    if (m_pairedSyncState.phase != PairedSyncPhase::kConflicts) return;
    const auto& theme = Theme::instance();
    QSet<QString> seen;
    for (const QString& path : std::as_const(m_pairedSyncState.conflictPaths)) {
        if (path.isEmpty() || seen.contains(path)) continue;
        seen.insert(path);
        auto* row = new QWidget(m_pairedSyncConflicts);
        auto* stack = new QVBoxLayout(row);
        stack->setContentsMargins(0, 0, 0, 0);
        stack->setSpacing(theme.scaled(theme.tokens().spaceSm));
        auto* name = new Label(path, TextRole::kBody, row);
        name->setTextFormat(Qt::PlainText);
        name->setWordWrap(true);
        name->setSelectable(true);
        stack->addWidget(name);
        auto* choices = new QWidget(row);
        auto* options = new FlowLayout(choices);
        options->setContentsMargins(0, 0, 0, 0);
        options->setSpacing(theme.scaled(theme.tokens().spaceSm));
        auto* computer = new QRadioButton(QStringLiteral("保留电脑"), choices);
        auto* phone = new QRadioButton(QStringLiteral("保留手机"), choices);
        computer->setAccessibleName(QStringLiteral("%1：保留电脑").arg(path));
        phone->setAccessibleName(QStringLiteral("%1：保留手机").arg(path));
        auto* group = new QButtonGroup(row);
        group->addButton(computer, 1);
        group->addButton(phone, 0);
        options->addWidget(computer);
        options->addWidget(phone);
        stack->addWidget(choices);
        column->addWidget(row);
        connect(group, &QButtonGroup::idToggled, this, [this, path](int id, bool checked) {
            if (!checked || m_pairedSyncDispatching ||
                m_pairedSyncState.phase != PairedSyncPhase::kConflicts) return;
            m_pairedSyncChoices.insert(path, id == 1);
            refreshPairedSyncAction();
        });
    }
}

void SyncPage::refreshPairedSyncAction() {
    using Phase = PairedSyncPhase;
    if (!m_pairedSyncAction) return;
    const auto phase = m_pairedSyncState.phase;
    const auto& paths = m_pairedSyncState.conflictPaths;
    const bool decisionsReady = !m_pairedSyncState.operationId.isEmpty() &&
                                !paths.isEmpty() &&
                                m_pairedSyncChoices.size() == paths.size();
    QString action;
    bool enabled = !m_pairedSyncDispatching;
    const bool isCompleted = phase == Phase::kCompleted;
    const bool isBusy = phase == Phase::kChecking || phase == Phase::kApplying;
    const bool isCancelled = (phase == Phase::kRetry || phase == Phase::kBlocked) &&
        (m_pairedSyncState.message.contains(QStringLiteral("已取消")) ||
         m_pairedSyncState.message.contains(QStringLiteral("ST-E2003")));
    if (phase == Phase::kReady && m_pairedSyncHandlers.start) {
        action = QStringLiteral("确认并开始同步");
    } else if (isCompleted && m_pairedSyncState.canStart && m_pairedSyncHandlers.start) {
        action = QStringLiteral("再次同步");
    } else if (phase == Phase::kConflicts && m_pairedSyncHandlers.resolve) {
        action = QStringLiteral("继续同步");
        enabled = enabled && decisionsReady;
    } else if (phase == Phase::kRetry && m_pairedSyncHandlers.retry) {
        action = isCancelled ? QStringLiteral("开始同步") : QStringLiteral("重试同步");
    } else if (phase == Phase::kBlocked && m_pairedSyncHandlers.start) {
        action = isCancelled ? QStringLiteral("开始同步") : QStringLiteral("重试同步");
    }
    m_pairedSyncAction->setText(action);
    m_pairedSyncAction->setVisible(!action.isEmpty());
    m_pairedSyncAction->setEnabled(!action.isEmpty() && enabled);
    m_pairedSyncAction->setVariant(isCompleted ? Button::Variant::kSecondary
                                               : Button::Variant::kPrimary);
    if (m_pairedSyncCloseButton != nullptr) {
        m_pairedSyncCloseButton->setText(isCompleted ? QStringLiteral("完成")
                                         : isBusy    ? QStringLiteral("后台运行")
                                                     : QStringLiteral("关闭"));
        m_pairedSyncCloseButton->setVariant(isCompleted ? Button::Variant::kPrimary
                                                        : Button::Variant::kSecondary);
        // When completed, place primary "完成" as the rightmost button and secondary "再次同步" to its left.
        if (m_pairedSyncFooterLayout != nullptr) {
            m_pairedSyncFooterLayout->removeWidget(m_pairedSyncCloseButton);
            m_pairedSyncFooterLayout->removeWidget(m_pairedSyncAction);
            if (isCompleted) {
                m_pairedSyncFooterLayout->addWidget(m_pairedSyncAction);
                m_pairedSyncFooterLayout->addWidget(m_pairedSyncCloseButton);
            } else {
                m_pairedSyncFooterLayout->addWidget(m_pairedSyncCloseButton);
                m_pairedSyncFooterLayout->addWidget(m_pairedSyncAction);
            }
        }
    }
    m_pairedSyncCancel->setVisible(m_pairedSyncState.canCancel && bool(m_pairedSyncHandlers.cancel));
    m_pairedSyncCancel->setEnabled(!m_pairedSyncDispatching);
    m_pairedSyncConflicts->setEnabled(!m_pairedSyncDispatching);
    if (m_pairedSyncOpenButton != nullptr) {
        QString openText = QStringLiteral("开始同步");
        bool openEnabled = true;
        QString disabledTip;
        switch (phase) {
        case Phase::kChecking:
        case Phase::kApplying: openText = QStringLiteral("查看同步进度"); break;
        case Phase::kConflicts: openText = QStringLiteral("处理冲突"); break;
        case Phase::kRetry:
        case Phase::kBlocked: {
            const bool cancelled = m_pairedSyncState.message.contains(QStringLiteral("已取消")) ||
                                   m_pairedSyncState.message.contains(QStringLiteral("ST-E2003"));
            openText = cancelled ? QStringLiteral("开始同步") : QStringLiteral("重试同步");
            break;
        }
        case Phase::kCompleted: openText = QStringLiteral("再次同步"); break;
        case Phase::kReady: openText = QStringLiteral("开始同步"); break;
        case Phase::kUnavailable:
        default: {
            openText = QStringLiteral("开始同步");
            openEnabled = false;
            const bool connected = m_nativeDialog && m_nativeDialog->authenticated();
            if (!m_pairedSyncState.message.isEmpty()) {
                disabledTip = QStringLiteral("未就绪：%1").arg(m_pairedSyncState.message);
            } else if (!connected) {
                disabledTip = QStringLiteral("未就绪：请先连接手机设备");
            } else {
                disabledTip = QStringLiteral("未就绪：当前暂不可开始双向同步");
            }
            break;
        }
        }
        m_pairedSyncOpenButton->setText(openText);
        m_pairedSyncOpenButton->setVisible(true);
        m_pairedSyncOpenButton->setEnabled(openEnabled);
        m_pairedSyncOpenButton->setToolTip(disabledTip);
    }
    const bool connected = m_nativeDialog && m_nativeDialog->authenticated();
    m_nativeButton->setVariant(connected ? Button::Variant::kSecondary : Button::Variant::kPrimary);
}

void SyncPage::refreshPairedSyncView() {
    if (!m_livePairedSyncView) return;
    const auto phase = m_pairedSyncState.phase;
    if (verification::is_offline() || m_offlinePairedSyncPreview) {
        m_livePairedSyncView->hide();
        m_nativeButton->setVariant(Button::Variant::kPrimary);
        return;
    }
    QString status = m_pairedSyncState.message;
    using Phase = PairedSyncPhase;
    if (phase == Phase::kCompleted) {
        if (status.contains(QStringLiteral("部分资料保留"))) {
            status = QStringLiteral("已完成双向同步。部分本机或系统保留文件未改动。");
        } else if (status.isEmpty() || status == QStringLiteral("同步完成")) {
            status = QStringLiteral("已完成双向同步，两端酒馆资料已保持一致。");
        } else {
            status = QStringLiteral("已完成双向同步：%1").arg(status);
        }
    } else if (status.isEmpty()) {
        switch (phase) {
        case Phase::kUnavailable:
        case Phase::kReady: status.clear(); break;
        case Phase::kChecking: status = QStringLiteral("正在检查文件…"); break;
        case Phase::kConflicts: status = QStringLiteral("选择每个冲突文件要保留的一侧"); break;
        case Phase::kApplying: status = QStringLiteral("正在同步…"); break;
        case Phase::kRetry: status = QStringLiteral("同步中断"); break;
        case Phase::kBlocked: status = QStringLiteral("暂时无法同步"); break;
        default: break;
        }
    }
    const bool isCancelled = (phase == Phase::kRetry || phase == Phase::kBlocked) &&
        (status.contains(QStringLiteral("已取消")) || status.contains(QStringLiteral("ST-E2003")));
    if (isCancelled) {
        status = QStringLiteral("同步已取消，如需同步可重新开始。");
    }
    auto applyPill = [&](StatusPill* pill) {
        if (pill == nullptr) return;
        if (isCancelled) {
            pill->setStatus(Icon::kInfo, QStringLiteral("已取消"), StatusPill::Tone::kNeutral);
            pill->show();
            return;
        }
        switch (phase) {
        case Phase::kChecking:
        case Phase::kApplying:
            pill->setStatus(Icon::kRefresh, QStringLiteral("同步中"), StatusPill::Tone::kInfo);
            pill->show();
            break;
        case Phase::kConflicts:
            pill->setStatus(Icon::kAlert, QStringLiteral("待处理冲突"), StatusPill::Tone::kWarning);
            pill->show();
            break;
        case Phase::kCompleted:
            pill->setStatus(Icon::kCheck, QStringLiteral("已同步"), StatusPill::Tone::kSuccess);
            pill->show();
            break;
        case Phase::kRetry:
        case Phase::kBlocked:
            pill->setStatus(Icon::kAlert, QStringLiteral("未完成"), StatusPill::Tone::kDanger);
            pill->show();
            break;
        case Phase::kReady:
        case Phase::kUnavailable:
        default:
            pill->hide();
            break;
        }
    };
    applyPill(m_pairedSyncPill);
    applyPill(m_pairedSyncDialogPill);
    m_pairedSyncStatus->setText(status);
    m_pairedSyncStatus->setVisible(!status.isEmpty());
    if (m_pairedSyncDialogStatus != nullptr) {
        const QString dialogMsg = (phase == Phase::kReady && m_pairedSyncState.message.isEmpty())
            ? QStringLiteral("点击下方按钮后，将自动停止电脑和手机上正在运行的酒馆，待两端均停止后开始比对与同步。\n请确保网页中未提交的对话已保存。")
            : status;
        m_pairedSyncDialogStatus->setText(dialogMsg);
        m_pairedSyncDialogStatus->setVisible(!dialogMsg.isEmpty());
    }
    if (m_pairedSyncDialogHelp != nullptr) {
        const bool showHelp = phase == Phase::kCompleted;
        m_pairedSyncDialogHelp->setVisible(showHelp);
        if (showHelp) {
            const bool hasHeld = m_pairedSyncState.message.contains(QStringLiteral("部分资料保留"));
            m_pairedSyncDialogHelp->setToolTip(
                hasHeld
                    ? QStringLiteral("以下内容未纳入本次同步，保留在各自本机：\n"
                                     "1. 缓存与运行产物：backups、vectors、thumbnails、_storage、node_modules、隐藏文件（.*）\n"
                                     "2. 仅单端存在的账号目录或受保护的本机会话文件")
                    : QStringLiteral("已自动跳过本机缓存与运行产物：\n"
                                     "backups、vectors、thumbnails、_storage、node_modules、隐藏文件（.*）"));
        }
    }
    const bool isError = !isCancelled && (phase == Phase::kBlocked || phase == Phase::kRetry);
    const bool isBusy = phase == Phase::kChecking || phase == Phase::kApplying;
    const bool isDone = phase == Phase::kCompleted;
    const QString calloutStyle = isError
        ? QStringLiteral("QLabel { background: rgba(220, 38, 38, 0.08); border: 1px solid rgba(220, 38, 38, 0.25); border-radius: 8px; padding: 10px 12px; color: #b91c1c; }")
        : isDone
        ? QStringLiteral("QLabel { color: #15803d; font-weight: 500; }")
        : isBusy
        ? QStringLiteral("QLabel { color: #2563eb; }")
        : QStringLiteral("QLabel { color: rgba(100, 116, 139, 0.95); }");
    m_pairedSyncStatus->setStyleSheet(isError ? QStringLiteral("QLabel { color: #b91c1c; }")
                                              : isDone ? QStringLiteral("QLabel { color: #15803d; }")
                                                       : QStringLiteral("QLabel { color: rgba(100, 116, 139, 0.95); }"));
    if (m_pairedSyncDialogStatus != nullptr) {
        m_pairedSyncDialogStatus->setStyleSheet(calloutStyle);
    }
    if (m_pairedSyncSteps != nullptr && m_pairedSyncStepLabels.size() == 4) {
        m_pairedSyncSteps->setVisible(true);
        int activeIdx = 0;
        if (phase == Phase::kReady || isCancelled) {
            activeIdx = -1;
        } else if (phase == Phase::kChecking) {
            activeIdx = status.contains(QStringLiteral("停止电脑")) ? 0 : 1;
        } else if (phase == Phase::kConflicts) {
            activeIdx = 1;
        } else if (phase == Phase::kApplying) {
            activeIdx = 2;
        } else if (isDone) {
            activeIdx = 4;
        } else if (isError) {
            activeIdx = status.contains(QStringLiteral("停止")) ? 0 : 1;
        }
        for (int i = 0; i < 4; ++i) {
            QString style;
            if (activeIdx >= 0 && i < activeIdx) {
                style = QStringLiteral("QLabel { color: #15803d; font-weight: 600; padding: 3px 8px; }");
            } else if (i == activeIdx && isError) {
                style = QStringLiteral("QLabel { background: rgba(220, 38, 38, 0.12); color: #b91c1c; font-weight: 600; border-radius: 6px; padding: 3px 10px; }");
            } else if (i == activeIdx) {
                style = QStringLiteral("QLabel { background: rgba(37, 99, 235, 0.12); color: #2563eb; font-weight: 600; border-radius: 6px; padding: 3px 10px; }");
            } else {
                style = QStringLiteral("QLabel { color: rgba(120, 120, 128, 0.72); padding: 3px 8px; }");
            }
            m_pairedSyncStepLabels[i]->setStyleSheet(style);
        }
    }
    if (m_pairedSyncProgress != nullptr) {
        m_pairedSyncProgress->setVisible(isBusy);
    }
    m_pairedSyncConflicts->setVisible(phase == Phase::kConflicts &&
                                      !m_pairedSyncState.conflictPaths.isEmpty());
    refreshPairedSyncAction();
    m_livePairedSyncView->show();
}

void SyncPage::openPairedSyncDialog() {
    if (m_pairedSyncDialog == nullptr) return;
    if (m_pairedSyncDialogSubtitle != nullptr) {
        const QString dev = (m_nativeDialog && m_nativeDialog->authenticated() && !m_nativeDialog->device_name().isEmpty())
            ? m_nativeDialog->device_name()
            : QStringLiteral("已连接手机");
        m_pairedSyncDialogSubtitle->setText(QStringLiteral("与 %1 双向同步酒馆资料").arg(dev));
    }
    refreshPairedSyncView();
    m_pairedSyncDialog->show();
    m_pairedSyncDialog->raise();
    m_pairedSyncDialog->activateWindow();
}

void SyncPage::dispatchPairedSyncAction() {
    if (verification::is_offline() || m_offlinePairedSyncPreview ||
        m_pairedSyncDispatching || !m_pairedSyncAction->isVisible() ||
        !m_pairedSyncAction->isEnabled()) return;
    using Phase = PairedSyncPhase;
    const auto phase = m_pairedSyncState.phase;
    const auto resolve = m_pairedSyncHandlers.resolve;
    const auto handler = phase == Phase::kRetry ? m_pairedSyncHandlers.retry : m_pairedSyncHandlers.start;
    if (phase == Phase::kConflicts) {
        if (!resolve) return;
        const auto operationId = m_pairedSyncState.operationId;
        const auto choices = m_pairedSyncChoices;
        m_pairedSyncDispatching = true;
        refreshPairedSyncAction();
        resolve(operationId, choices);
    } else if (handler && (phase == Phase::kReady || phase == Phase::kRetry || phase == Phase::kBlocked ||
                           (phase == Phase::kCompleted && m_pairedSyncState.canStart))) {
        m_pairedSyncDispatching = true;
        refreshPairedSyncAction();
        handler();
    }
}

QVector<QWidget*> SyncPage::secondaryActions() {
    // Actions live beside their device, scope and preview state.
    return {};
}

void SyncPage::setOnboardingReady(bool ready) {
    if (m_setupButton) m_setupButton->setVisible(!ready);
}

void SyncPage::activate() {
    rebuildMappingSelector();
    refreshScopeLabels();
    refreshPairedDevices();
    refreshSummary();
    refreshColumnGeometry();
}

QWidget* SyncPage::buildHomeView() {
    const auto& theme = Theme::instance();
    const auto& t = theme.tokens();
    auto* body = new PageBody(m_views);
    body->setObjectName(QStringLiteral("syncHomeView"));
    body->setContentMaxWidth(760);
    QWidget* home = body->widget();
    QVBoxLayout* layout = body->content();
    layout->insertWidget(qMax(0, layout->count() - 1),
                         new Label(QStringLiteral("同步"), TextRole::kTitle, home));

    auto* deviceCard = new Card(home);
    deviceCard->setElevated(true);
    auto* deviceBody = deviceCard->body();
    m_homeDeviceCard = deviceCard;
    auto* row = new QWidget(deviceCard);
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    rowLayout->setSpacing(theme.scaled(t.spaceSm));
    m_homeDeviceLabel = new Label(QStringLiteral("未连接手机"), TextRole::kSection, row);
    rowLayout->addWidget(m_homeDeviceLabel);
    m_connectionPill = new StatusPill(row);
    m_connectionPill->hide();
    rowLayout->addWidget(m_connectionPill, 0, Qt::AlignVCenter);
    rowLayout->addStretch(1);
    m_nativeButton->setParent(row);
    rowLayout->addWidget(m_nativeButton, 0, Qt::AlignVCenter);
    deviceBody->addWidget(row);

    auto* pairedSection = new QWidget(deviceCard);
    m_livePairedSyncView = pairedSection;
    pairedSection->setObjectName(QStringLiteral("livePairedSyncView"));
    auto* pairedLayout = new QVBoxLayout(pairedSection);
    pairedLayout->setContentsMargins(0, 0, 0, 0);
    pairedLayout->setSpacing(theme.scaled(t.spaceMd));
    pairedLayout->addWidget(new Divider(pairedSection));

    auto* pairedHeader = new QWidget(pairedSection);
    auto* pairedHeaderLayout = new QHBoxLayout(pairedHeader);
    pairedHeaderLayout->setContentsMargins(0, 0, 0, 0);
    pairedHeaderLayout->setSpacing(theme.scaled(t.spaceSm));
    pairedHeaderLayout->addWidget(new Label(QStringLiteral("双向同步"), TextRole::kSection, pairedHeader));
    pairedHeaderLayout->addStretch(1);
    m_pairedSyncPill = new StatusPill(pairedHeader);
    m_pairedSyncPill->hide();
    pairedHeaderLayout->addWidget(m_pairedSyncPill, 0, Qt::AlignVCenter);
    pairedLayout->addWidget(pairedHeader);

    m_pairedSyncStatus = new Label(QString(), TextRole::kBody, pairedSection);
    m_pairedSyncStatus->setObjectName(QStringLiteral("livePairedSyncStatus"));
    m_pairedSyncStatus->setTextFormat(Qt::PlainText);
    m_pairedSyncStatus->setWordWrap(true);
    m_pairedSyncStatus->hide();
    pairedLayout->addWidget(m_pairedSyncStatus);

    m_pairedSyncOpenButton = new Button(QStringLiteral("开始同步"), pairedSection);
    m_pairedSyncOpenButton->setVariant(Button::Variant::kPrimary);
    m_pairedSyncOpenButton->setIcon(Icon::kSync);
    m_pairedSyncOpenButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(m_pairedSyncOpenButton, &QAbstractButton::clicked, this, &SyncPage::openPairedSyncDialog);
    pairedLayout->addWidget(m_pairedSyncOpenButton);
    deviceBody->addWidget(pairedSection);
    layout->insertWidget(qMax(0, layout->count() - 1), deviceCard);

    // Paired devices card directly below the top Hero card.
    auto* pairedDevicesCard = new Card(home);
    pairedDevicesCard->setObjectName(QStringLiteral("pairedDevicesCard"));
    m_pairedDevicesCard = pairedDevicesCard;
    auto* pdBody = pairedDevicesCard->body();
    pdBody->addWidget(new SectionHeader(QStringLiteral("已配对设备"), QString(), nullptr, pairedDevicesCard));
    auto* pdList = new QWidget(pairedDevicesCard);
    m_pairedDevicesLayout = new QVBoxLayout(pdList);
    m_pairedDevicesLayout->setContentsMargins(0, 0, 0, 0);
    m_pairedDevicesLayout->setSpacing(theme.scaled(t.spaceSm));
    pdBody->addWidget(pdList);
    layout->insertWidget(qMax(0, layout->count() - 1), pairedDevicesCard);
    refreshPairedDevices();

    // Dedicated PairedSyncDialog for the 4-step sync workflow, conflict resolution, and status details.
    auto* syncDialog = new QDialog(this);
    m_pairedSyncDialog = syncDialog;
    syncDialog->setWindowTitle(QStringLiteral("双向同步"));
    syncDialog->setMinimumSize(theme.scaled(560.0), theme.scaled(400.0));
    syncDialog->resize(theme.scaled(600.0), theme.scaled(460.0));
    auto* dlgOuter = new QVBoxLayout(syncDialog);
    dlgOuter->setContentsMargins(0, 0, 0, 0);
    dlgOuter->setSpacing(0);

    const int dlgMargin = theme.scaled(t.spaceLg);
    auto* dlgHeader = new QWidget(syncDialog);
    auto* dlgHeaderLayout = new QHBoxLayout(dlgHeader);
    dlgHeaderLayout->setContentsMargins(dlgMargin, theme.scaled(t.spaceMd), dlgMargin, theme.scaled(t.spaceSm));
    dlgHeaderLayout->setSpacing(theme.scaled(t.spaceSm));
    auto* dlgTitleCol = new QVBoxLayout();
    dlgTitleCol->setContentsMargins(0, 0, 0, 0);
    dlgTitleCol->setSpacing(theme.scaled(2.0));
    dlgTitleCol->addWidget(new Label(QStringLiteral("双向同步"), TextRole::kTitle, dlgHeader));
    m_pairedSyncDialogSubtitle = new Label(QStringLiteral("同步电脑与手机的酒馆资料"), TextRole::kCaption, dlgHeader);
    dlgTitleCol->addWidget(m_pairedSyncDialogSubtitle);
    dlgHeaderLayout->addLayout(dlgTitleCol, 1);
    m_pairedSyncDialogPill = new StatusPill(dlgHeader);
    m_pairedSyncDialogPill->hide();
    dlgHeaderLayout->addWidget(m_pairedSyncDialogPill, 0, Qt::AlignVCenter);
    dlgOuter->addWidget(dlgHeader);

    m_pairedSyncSteps = new QWidget(syncDialog);
    auto* stepsLayout = new QHBoxLayout(m_pairedSyncSteps);
    stepsLayout->setContentsMargins(dlgMargin, theme.scaled(t.spaceXs), dlgMargin, theme.scaled(t.spaceSm));
    stepsLayout->setSpacing(theme.scaled(t.spaceSm));
    const QStringList stepTitles = {
        QStringLiteral("1 停止酒馆"),
        QStringLiteral("2 比对变更"),
        QStringLiteral("3 同步文件"),
        QStringLiteral("4 完成"),
    };
    m_pairedSyncStepLabels.clear();
    for (int i = 0; i < stepTitles.size(); ++i) {
        if (i > 0) {
            auto* arrow = new QLabel(QStringLiteral("→"), m_pairedSyncSteps);
            arrow->setStyleSheet(QStringLiteral("QLabel { color: rgba(120, 120, 128, 0.45); }"));
            stepsLayout->addWidget(arrow);
        }
        auto* stepLbl = new QLabel(stepTitles[i], m_pairedSyncSteps);
        m_pairedSyncStepLabels.append(stepLbl);
        stepsLayout->addWidget(stepLbl);
    }
    stepsLayout->addStretch(1);
    dlgOuter->addWidget(m_pairedSyncSteps);
    dlgOuter->addWidget(new Divider(syncDialog));

    auto* dlgScroll = new QScrollArea(syncDialog);
    dlgScroll->setWidgetResizable(true);
    dlgScroll->setFrameShape(QFrame::NoFrame);
    auto* dlgContent = new QWidget(dlgScroll);
    auto* dlgBody = new QVBoxLayout(dlgContent);
    dlgBody->setContentsMargins(dlgMargin, theme.scaled(t.spaceMd), dlgMargin, theme.scaled(t.spaceMd));
    dlgBody->setSpacing(theme.scaled(t.spaceMd));

    auto* dlgCard = new Card(dlgContent);
    dlgCard->setElevated(true);
    auto* dlgCardBody = dlgCard->body();
    auto* dlgStatusRow = new QWidget(dlgCard);
    auto* dlgStatusLayout = new QHBoxLayout(dlgStatusRow);
    dlgStatusLayout->setContentsMargins(0, 0, 0, 0);
    dlgStatusLayout->setSpacing(theme.scaled(6.0));
    m_pairedSyncDialogStatus = new Label(QString(), TextRole::kBody, dlgStatusRow);
    m_pairedSyncDialogStatus->setTextFormat(Qt::PlainText);
    m_pairedSyncDialogStatus->setWordWrap(true);
    dlgStatusLayout->addWidget(m_pairedSyncDialogStatus, 1);

    // Static circle '?' help icon (intentionally zero hover animation) showing skipped items on hover.
    class StaticHelpIcon final : public QWidget {
    public:
        explicit StaticHelpIcon(QWidget* parent = nullptr) : QWidget(parent) {
            const int sz = Theme::instance().scaled(18.0);
            setFixedSize(sz, sz);
            setAttribute(Qt::WA_AlwaysShowToolTips, true);
        }
    protected:
        void paintEvent(QPaintEvent*) override {
            const ThemeTokens& t = Theme::instance().tokens();
            QPainter painter(this);
            painter.setRenderHint(QPainter::Antialiasing, true);
            const QRectF r = QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5);
            QPen pen(t.textSecondary, 1.4);
            painter.setPen(pen);
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(r);
            QFont f = Theme::instance().fontCaption();
            f.setWeight(QFont::DemiBold);
            painter.setFont(f);
            painter.setPen(t.textSecondary);
            painter.drawText(r, Qt::AlignCenter, QStringLiteral("?"));
        }
    };
    m_pairedSyncDialogHelp = new StaticHelpIcon(dlgStatusRow);
    m_pairedSyncDialogHelp->hide();
    dlgStatusLayout->addWidget(m_pairedSyncDialogHelp, 0, Qt::AlignVCenter);
    dlgCardBody->addWidget(dlgStatusRow);

    m_pairedSyncProgress = new QProgressBar(dlgCard);
    m_pairedSyncProgress->setRange(0, 0);
    m_pairedSyncProgress->setFixedHeight(4);
    m_pairedSyncProgress->setTextVisible(false);
    m_pairedSyncProgress->hide();
    dlgCardBody->addWidget(m_pairedSyncProgress);

    m_pairedSyncConflicts = new QWidget(dlgCard);
    m_pairedSyncConflicts->setObjectName(QStringLiteral("livePairedSyncConflicts"));
    auto* conflictLayout = new QVBoxLayout(m_pairedSyncConflicts);
    conflictLayout->setContentsMargins(0, 0, 0, 0);
    conflictLayout->setSpacing(theme.scaled(t.spaceMd));
    dlgCardBody->addWidget(m_pairedSyncConflicts);
    dlgBody->addWidget(dlgCard);
    dlgBody->addStretch(1);
    dlgScroll->setWidget(dlgContent);
    dlgOuter->addWidget(dlgScroll, 1);

    dlgOuter->addWidget(new Divider(syncDialog));
    auto* dlgFooter = new QWidget(syncDialog);
    auto* dlgFooterLayout = new QHBoxLayout(dlgFooter);
    m_pairedSyncFooterLayout = dlgFooterLayout;
    dlgFooterLayout->setContentsMargins(dlgMargin, theme.scaled(t.spaceSm), dlgMargin, theme.scaled(t.spaceMd));
    dlgFooterLayout->setSpacing(theme.scaled(t.spaceSm));
    m_pairedSyncCancel = new Button(QStringLiteral("取消同步"), dlgFooter);
    m_pairedSyncCancel->setObjectName(QStringLiteral("livePairedSyncCancel"));
    m_pairedSyncCancel->setVariant(Button::Variant::kGhost);
    dlgFooterLayout->addWidget(m_pairedSyncCancel);
    dlgFooterLayout->addStretch(1);
    m_pairedSyncCloseButton = new Button(QStringLiteral("关闭"), dlgFooter);
    m_pairedSyncCloseButton->setVariant(Button::Variant::kSecondary);
    connect(m_pairedSyncCloseButton, &QAbstractButton::clicked, syncDialog, &QDialog::hide);
    dlgFooterLayout->addWidget(m_pairedSyncCloseButton);
    m_pairedSyncAction = new Button(QStringLiteral("确认并开始同步"), dlgFooter);
    m_pairedSyncAction->setObjectName(QStringLiteral("livePairedSyncAction"));
    m_pairedSyncAction->setVariant(Button::Variant::kPrimary);
    dlgFooterLayout->addWidget(m_pairedSyncAction);
    dlgOuter->addWidget(dlgFooter);

    connect(m_pairedSyncAction, &QAbstractButton::clicked, this, &SyncPage::dispatchPairedSyncAction);
    connect(m_pairedSyncCancel, &QAbstractButton::clicked, this, [this] {
        if (verification::is_offline() || m_offlinePairedSyncPreview || m_pairedSyncDispatching ||
            !m_pairedSyncState.canCancel || !m_pairedSyncCancel->isVisible()) return;
        const auto cancel = m_pairedSyncHandlers.cancel;
        if (!cancel) return;
        m_pairedSyncDispatching = true;
        refreshPairedSyncAction();
        cancel();
    });
    pairedSection->hide();

    m_setupButton = new Button(QStringLiteral("先完成酒馆设置"), home);
    m_setupButton->setVariant(Button::Variant::kSecondary);
    m_setupButton->setCompact(true);
    connect(m_setupButton, &QAbstractButton::clicked, this, &Page::setupRequested);
    layout->insertWidget(qMax(0, layout->count() - 1), m_setupButton, 0, Qt::AlignLeft);

    auto* advancedToggle = new Button(QStringLiteral("高级工具"), home);
    advancedToggle->setVariant(Button::Variant::kGhost);
    advancedToggle->setIcon(Icon::kChevronDown);
    advancedToggle->setCompact(true);
    advancedToggle->setCheckable(true);
    layout->insertWidget(qMax(0, layout->count() - 1), advancedToggle, 0, Qt::AlignLeft);

    auto* tools = new QWidget(home);
    tools->hide();
    auto* toolsLayout = new FlowLayout(tools);
    toolsLayout->setContentsMargins(0, 0, 0, 0);
    toolsLayout->setSpacing(theme.scaled(t.spaceSm));
    m_comparisonEntry = new Button(QStringLiteral("本地文件夹对比"), tools);
    m_comparisonEntry->setObjectName(QStringLiteral("syncOpenComparison"));
    m_comparisonEntry->setVariant(Button::Variant::kSecondary);
    m_comparisonEntry->setIcon(Icon::kArrowRight);
    toolsLayout->addWidget(m_comparisonEntry);
    m_legacyEntry = new Button(QStringLiteral("旧版客户端接收"), tools);
    m_legacyEntry->setObjectName(QStringLiteral("syncOpenLegacy"));
    m_legacyEntry->setVariant(Button::Variant::kSecondary);
    m_legacyEntry->setIcon(Icon::kArrowRight);
    toolsLayout->addWidget(m_legacyEntry);
    connect(advancedToggle, &QAbstractButton::toggled, this, [advancedToggle, tools](bool checked) {
        tools->setVisible(checked);
        advancedToggle->setIcon(checked ? Icon::kChevronUp : Icon::kChevronDown);
    });
    layout->insertWidget(qMax(0, layout->count() - 1), tools);
    return body;
}

void SyncPage::refreshPairedDevices() {
    if (m_pairedDevicesLayout == nullptr) return;
    while (QLayoutItem* item = m_pairedDevicesLayout->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }

    const QVector<PairedDeviceEntry> devices =
        m_connections != nullptr ? m_connections->pairedDevices() : QVector<PairedDeviceEntry>{};
    if (devices.isEmpty()) {
        auto* emptyLbl = new Label(
            QStringLiteral("暂无已配对设备，点击上方「连接手机」完成局域网配对。"),
            TextRole::kSecondary, m_pairedDevicesCard);
        emptyLbl->setWordWrap(true);
        m_pairedDevicesLayout->addWidget(emptyLbl);
        return;
    }

    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    for (int i = 0; i < devices.size(); ++i) {
        const PairedDeviceEntry& dev = devices[i];
        if (i > 0) {
            m_pairedDevicesLayout->addWidget(new Divider(m_pairedDevicesCard));
        }
        auto* row = new QWidget(m_pairedDevicesCard);
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, theme.scaled(4.0), 0, theme.scaled(4.0));
        rowLayout->setSpacing(theme.scaled(t.spaceSm));

        auto* iconLbl = new QLabel(row);
        iconLbl->setPixmap(iconPixmap(Icon::kPhone, theme.scaled(18.0),
                                      dev.connected ? t.accent : t.textSecondary,
                                      devicePixelRatioF()));
        rowLayout->addWidget(iconLbl, 0, Qt::AlignVCenter);

        auto* textCol = new QVBoxLayout();
        textCol->setContentsMargins(0, 0, 0, 0);
        textCol->setSpacing(theme.scaled(2.0));
        auto* nameLbl = new Label(dev.displayName, TextRole::kBody, row);
        QFont nf = theme.fontBody();
        nf.setWeight(QFont::DemiBold);
        nameLbl->setFont(nf);
        textCol->addWidget(nameLbl);

        QString subText;
        if (dev.connected) {
            subText = QStringLiteral("当前已连接");
        } else if (!dev.lastSeen.isEmpty()) {
            subText = QStringLiteral("上次连接：%1").arg(dev.lastSeen);
        } else if (!dev.lastAddress.isEmpty()) {
            subText = dev.lastAddress;
        } else {
            subText = QStringLiteral("已配对设备");
        }
        auto* subLbl = new Label(subText, dev.connected ? TextRole::kBody : TextRole::kCaption, row);
        if (dev.connected) {
            subLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(t.accent.name(QColor::HexArgb)));
        }
        textCol->addWidget(subLbl);
        rowLayout->addLayout(textCol, 1);

        auto* renameBtn = new Button(QStringLiteral("备注"), row);
        renameBtn->setVariant(Button::Variant::kGhost);
        renameBtn->setCompact(true);
        connect(renameBtn, &QAbstractButton::clicked, this, [this, peerId = dev.peerId] {
            if (m_connections != nullptr) m_connections->renamePairedDevice(peerId);
        });
        rowLayout->addWidget(renameBtn, 0, Qt::AlignVCenter);

        auto* transferBtn = new Button(QStringLiteral("传收文件"), row);
        transferBtn->setVariant(Button::Variant::kGhost);
        transferBtn->setCompact(true);
        connect(transferBtn, &QAbstractButton::clicked, this, [this, peerId = dev.peerId] {
            if (m_connections != nullptr) m_connections->openFileTransferForPeer(peerId);
        });
        rowLayout->addWidget(transferBtn, 0, Qt::AlignVCenter);

        auto* removeBtn = new Button(QString(), row);
        removeBtn->setVariant(Button::Variant::kGhost);
        removeBtn->setIcon(Icon::kTrash);
        removeBtn->setIconOnly(true);
        removeBtn->setCompact(true);
        removeBtn->setTooltipAndName(QStringLiteral("移除此已配对设备"));
        connect(removeBtn, &QAbstractButton::clicked, this,
                [this, peerId = dev.peerId, name = dev.displayName] {
                    if (m_connections != nullptr) m_connections->removePairedDevice(peerId, name);
                });
        rowLayout->addWidget(removeBtn, 0, Qt::AlignVCenter);

        m_pairedDevicesLayout->addWidget(row);
    }
}

QWidget* SyncPage::buildSecondaryView(const QString& title, Button** back) {
    const auto& theme = Theme::instance();
    const auto& t = theme.tokens();
    auto* view = new QWidget(m_views);
    auto* layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));
    auto* header = new QWidget(view);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(theme.scaled(t.contentMargin), theme.scaled(t.spaceMd),
                                     theme.scaled(t.contentMargin), 0);
    headerLayout->setSpacing(theme.scaled(t.spaceSm));
    *back = new Button(QStringLiteral("← 返回"), header);
    (*back)->setVariant(Button::Variant::kGhost);
    (*back)->setCompact(true);
    (*back)->setFocusPolicy(Qt::ClickFocus);
    headerLayout->addWidget(*back, 0, Qt::AlignVCenter);
    headerLayout->addWidget(new Label(title, TextRole::kSection, header), 0, Qt::AlignVCenter);
    headerLayout->addStretch(1);
    layout->addWidget(header);
    return view;
}

void SyncPage::showView(QWidget* view, QWidget* focus) {
    m_views->setCurrentWidget(view);
    updateProgressVisibility();
    if (view == m_comparisonView) {
        reflowFilterRow();
        refreshColumnGeometry();
    }
    if (focus) focus->setFocus(Qt::OtherFocusReason);
}

void SyncPage::updateProgressVisibility() {
    if (!m_progressRow) return;
    const bool busy = m_controller && m_controller->busy();
    m_progressRow->setVisible(busy || m_views->currentWidget() == m_comparisonView);
}

// ---------------------------------------------------------------- context strip

QWidget* SyncPage::buildContextStrip() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* card = new Card(this);
    card->setObjectName(QStringLiteral("syncContextCard"));
    card->setPadded(true);
    m_contextCard = card;

    m_demoPill = new StatusPill(card);
    m_demoPill->setStatus(Icon::kInfo, QStringLiteral("演示数据"), StatusPill::Tone::kNeutral);
    card->body()->addWidget(m_demoPill, 0, Qt::AlignLeft);

    auto* summaryRow = new QWidget(card);
    auto* summaryLayout = new FlowLayout(summaryRow);
    summaryLayout->setContentsMargins(0, 0, 0, 0);
    summaryLayout->setSpacing(theme.scaled(t.spaceSm));
    m_deviceChip = new StatusPill(summaryRow);
    m_deviceChip->setObjectName(QStringLiteral("syncDeviceChip"));
    m_deviceChip->setStatus(Icon::kDevice, QStringLiteral("尚未选择映射"),
                            StatusPill::Tone::kNeutral);
    m_scopeChip = new StatusPill(summaryRow);
    m_scopeChip->setObjectName(QStringLiteral("syncScopeChip"));
    m_scopeChip->setStatus(Icon::kFolder, QStringLiteral("未选择目标目录"),
                           StatusPill::Tone::kNeutral);
    summaryLayout->addWidget(m_deviceChip);
    summaryLayout->addWidget(m_scopeChip);
    m_contextToggle = new Button(QStringLiteral("目录范围"), summaryRow);
    m_contextToggle->setObjectName(QStringLiteral("syncContextToggle"));
    m_contextToggle->setVariant(Button::Variant::kGhost);
    m_contextToggle->setCompact(true);
    m_contextToggle->setCheckable(true);
    m_contextToggle->setTooltipAndName(QStringLiteral("查看目录范围与开发验证选项"));
    summaryLayout->addWidget(m_contextToggle);
    card->body()->addWidget(summaryRow);

    auto* previewActions = new QWidget(card);
    auto* previewLayout = new FlowLayout(previewActions);
    previewLayout->setContentsMargins(0, 0, 0, 0);
    previewLayout->setSpacing(theme.scaled(t.spaceSm));
    previewLayout->addWidget(m_scanButton);
    previewLayout->addWidget(m_executeButton);
    m_previewPill = new StatusPill(previewActions);
    m_previewPill->setStatus(Icon::kInfo, QStringLiteral("尚未预览"), StatusPill::Tone::kNeutral);
    previewLayout->addWidget(m_previewPill);
    card->body()->addWidget(previewActions);

    m_contextDetails = new QWidget(card);
    m_contextDetails->setObjectName(QStringLiteral("syncContextDetails"));
    auto* detailsLayout = new QVBoxLayout(m_contextDetails);
    detailsLayout->setContentsMargins(0, 0, 0, 0);
    detailsLayout->setSpacing(theme.scaled(t.spaceMd));
    connect(m_contextToggle, &QAbstractButton::toggled, m_contextDetails, &QWidget::setVisible);
    // The expanded view supplies selectable identity and complete paths;
    // do not repeat the same values in the compact summary at the same time.
    connect(m_contextToggle, &QAbstractButton::toggled, m_deviceChip,
            [this](bool expanded) { m_deviceChip->setVisible(!expanded); });
    connect(m_contextToggle, &QAbstractButton::toggled, m_scopeChip,
            [this](bool expanded) { m_scopeChip->setVisible(!expanded); });
    m_contextDetails->hide();
    card->body()->addWidget(m_contextDetails);

    auto* infoRow = new QWidget(card);
    auto* infoLayout = new QHBoxLayout(infoRow);
    infoLayout->setContentsMargins(0, 0, 0, 0);
    infoLayout->setSpacing(theme.scaled(t.spaceXl));
    auto* deviceColumn = new QVBoxLayout();
    deviceColumn->setSpacing(theme.scaled(2.0));
    deviceColumn->addWidget(new Label(QStringLiteral("映射"), TextRole::kCaption, infoRow));
    m_deviceLabel = new Label(QString(), TextRole::kBody, infoRow);
    m_deviceLabel->setSelectable(true);
    deviceColumn->addWidget(m_deviceLabel);
    infoLayout->addLayout(deviceColumn);
    auto* scopeColumn = new QVBoxLayout();
    scopeColumn->setSpacing(theme.scaled(2.0));
    scopeColumn->addWidget(new Label(QStringLiteral("目录范围"), TextRole::kCaption, infoRow));
    // Two elided lines instead of one very long line: a long material-space path
    // would otherwise force the card wider than the window and push the source
    // controls out of sight. The full path stays in the tooltip and in the
    // selectable text of the copy entry.
    m_localScopeLabel = new Label(QString(), TextRole::kPath, infoRow);
    m_localScopeLabel->setSelectable(true);
    m_localScopeLabel->setMinimumWidth(theme.scaled(80.0));
    m_localScopeLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    scopeColumn->addWidget(m_localScopeLabel);
    m_peerScopeLabel = new Label(QString(), TextRole::kPath, infoRow);
    m_peerScopeLabel->setSelectable(true);
    m_peerScopeLabel->setMinimumWidth(theme.scaled(80.0));
    m_peerScopeLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    scopeColumn->addWidget(m_peerScopeLabel);
    infoLayout->addLayout(scopeColumn, 1);
    detailsLayout->addWidget(infoRow);
    detailsLayout->addWidget(new Divider(card));

    // Real source selection: the scope and the mapping come from the loaded
    // profile, never from a typed path alone.
    auto* sourceRow = new QWidget(card);
    sourceRow->setObjectName(QStringLiteral("syncSourceGrid"));
    auto* sourceLayout = new QGridLayout(sourceRow);
    sourceLayout->setContentsMargins(0, 0, 0, 0);
    sourceLayout->setHorizontalSpacing(theme.scaled(t.spaceSm));
    sourceLayout->setVerticalSpacing(theme.scaled(t.spaceXs));
    sourceLayout->addWidget(new Label(QStringLiteral("同步内容"), TextRole::kCaption, sourceRow), 0,
                            0);
    m_mappingCombo = new QComboBox(sourceRow);
    m_mappingCombo->setObjectName(QStringLiteral("syncMappingCombo"));
    m_mappingCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_mappingCombo->setMinimumContentsLength(8);
    // The labels and the mapped names are long; the controls take the space the
    // card has instead of asking for the width of their text.
    m_mappingCombo->setMinimumWidth(theme.scaled(160.0));
    m_mappingCombo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_mappingCombo->setAccessibleName(QStringLiteral("同步内容"));
    connect(m_mappingCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        // A different mapping is a different preview; the old rows stay visible
        // for reference but must not be executed.
        ++m_contextRevision;
        m_previewStale = true;
        refreshScopeLabels();
        refreshSummary();
        // The combo's own width follows its text, which can change the scope
        // card's required height; re-apply it before the next paint.
        refreshColumnGeometry();
    });
    sourceLayout->addWidget(m_mappingCombo, 0, 1, 1, 2);

    sourceLayout->addWidget(new Label(QStringLiteral("验证用目标文件夹"), TextRole::kCaption, sourceRow),
                            1, 0);
    m_peerEdit = new QLineEdit(sourceRow);
    m_peerEdit->setObjectName(QStringLiteral("syncPeerEdit"));
    m_peerEdit->setPlaceholderText(
        QStringLiteral("选择专用测试目录"));
    m_peerEdit->setClearButtonEnabled(true);
    m_peerEdit->setMinimumWidth(theme.scaled(160.0));
    m_peerEdit->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_peerEdit->setAccessibleName(QStringLiteral("验证用目标文件夹"));
    connect(m_peerEdit, &QLineEdit::textChanged, this, [this](const QString&) {
        ++m_contextRevision;
        m_previewStale = true;
        refreshScopeLabels();
        refreshSummary();
        refreshColumnGeometry();
    });
    sourceLayout->addWidget(m_peerEdit, 1, 1);
    auto* browseButton = new Button(QStringLiteral("选择…"), sourceRow);
    browseButton->setVariant(Button::Variant::kSecondary);
    browseButton->setCompact(true);
    connect(browseButton, &QAbstractButton::clicked, this, [this] {
        const QString start = m_peerEdit->text().isEmpty() ? QDir::homePath() : m_peerEdit->text();
        const QString chosen = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择验证用目标文件夹"), start);
        if (!chosen.isEmpty()) {
            setPeerRoot(chosen);
        }
    });
    sourceLayout->addWidget(browseButton, 1, 2);

    auto* skipRow = new QWidget(sourceRow);
    auto* skipLayout = new QHBoxLayout(skipRow);
    skipLayout->setContentsMargins(0, 0, 0, 0);
    skipLayout->setSpacing(theme.scaled(t.spaceXs));
    m_skipPeerSwitch = new Switch(skipRow);
    connect(m_skipPeerSwitch, &QAbstractButton::toggled, this, [this] {
        ++m_contextRevision;
        m_previewStale = true;
        refreshSummary();
    });
    m_skipPeerSwitch->setObjectName(QStringLiteral("syncSkipPeerSwitch"));
    m_skipPeerSwitch->setAccessibleName(QStringLiteral("仅预览本端"));
    m_skipPeerSwitch->setToolTip(QStringLiteral(
        "仅用于单端调试：对端清单为空，本端独有项都按单向新增处理，不写入任何内容。"));
    auto* skipLabel = new Label(QStringLiteral("仅预览本端（调试）"), TextRole::kCaption, skipRow);
    skipLayout->addWidget(m_skipPeerSwitch);
    skipLayout->addWidget(skipLabel);
    skipLayout->addStretch(1);
    // The debug switch rides on the header line: a third grid row would cost the
    // scope card more height than the two real source rows need.
    auto* validation = new Button(QStringLiteral("开发验证：本机文件夹"), m_contextDetails);
    validation->setObjectName("syncLocalValidationToggle");
    validation->setCheckable(true);
    validation->setVariant(Button::Variant::kGhost);
    detailsLayout->addWidget(validation);
    skipRow->hide(); sourceRow->hide();
    connect(validation, &QAbstractButton::toggled, skipRow, &QWidget::setVisible);
    connect(validation, &QAbstractButton::toggled, sourceRow, &QWidget::setVisible);
    sourceLayout->setColumnStretch(1, 1);
    detailsLayout->addWidget(sourceRow);

    rebuildMappingSelector();
    refreshScopeLabels();
    return card;
}

void SyncPage::rebuildMappingSelector() {
    if (m_mappingCombo == nullptr) {
        return;
    }
    const QString previous = m_mappingCombo->currentData().toString();
    QSignalBlocker blocker(m_mappingCombo);
    m_mappingCombo->clear();
    int enabled = 0;
    for (const ProfileMapping& mapping : m_profile.mappings) {
        if (!mapping.range.enabled) {
            continue;
        }
        ++enabled;
        const QString label =
            QStringLiteral("%1 · %2 → %3")
                .arg(mapping.device_name.empty() ? QStringLiteral("未命名设备")
                                                 : QString::fromStdString(mapping.device_name),
                     QString::fromStdString(mapping.range.source_relative),
                     QString::fromStdString(mapping.range.target_relative));
        m_mappingCombo->addItem(label, QString::fromStdString(mapping.mapping_id));
    }
    if (enabled == 0) {
        m_mappingCombo->addItem(QStringLiteral("尚未配置同步内容"), QString());
        m_mappingCombo->setEnabled(false);
    } else {
        m_mappingCombo->setEnabled(true);
        const int index = m_mappingCombo->findData(previous);
        m_mappingCombo->setCurrentIndex(index >= 0 ? index : 0);
    }
}

void SyncPage::refreshScopeLabels() {
    if (m_homeDeviceLabel && m_nativeButton) {
        const bool connected = m_nativeDialog && m_nativeDialog->authenticated();
        const QString name = connected ? m_nativeDialog->device_name() : QString{};
        m_homeDeviceLabel->setText(connected ? (name.isEmpty() ? QStringLiteral("已连接手机") : name)
                                             : QStringLiteral("未连接手机"));
        m_nativeButton->setText(connected ? QStringLiteral("切换设备") : QStringLiteral("连接手机"));
        const QString state = nativeConnectionSummary();
        const bool transientState = !connected && !state.isEmpty() && state != QStringLiteral("未连接");
        if (transientState) {
            m_connectionPill->setStatus(Icon::kLink, state, StatusPill::Tone::kInfo);
            m_connectionPill->show();
        } else {
            m_connectionPill->hide();
        }
    }
    const ProfileMapping* mapping = currentMapping();
    if (mapping == nullptr) {
        m_deviceLabel->setText(m_profile.mappings.empty()
                                   ? QStringLiteral("尚未选择映射")
                                   : QStringLiteral("映射已停用"));
        m_localScopeText = m_profile.data_space_root.empty()
                               ? QStringLiteral("尚未选择资料空间")
                               : QString::fromStdString(m_profile.data_space_root);
        m_peerScopeText = QStringLiteral("未选择目标目录");
        updateScopeElide();
        updateScopeChips();
        return;
    }
    const QString device = !mapping->device_name.empty()
                               ? QString::fromStdString(mapping->device_name)
                               : QString::fromStdString(mapping->device_id);
    m_deviceLabel->setText(device.isEmpty() ? QStringLiteral("未命名映射") : device);
    m_localScopeText = QStringLiteral("本端 %1").arg(QString::fromStdString(
        resolve_relative(m_profile.data_space_root, mapping->range.source_relative)));
    m_peerScopeText = QStringLiteral("对端 %1")
                          .arg(m_peerEdit != nullptr && !m_peerEdit->text().isEmpty()
                                   ? m_peerEdit->text()
                                   : QStringLiteral("（未选择对端目录）"));
    updateScopeElide();
    updateScopeChips();
}

void SyncPage::updateScopeChips() {
    if (m_deviceChip == nullptr || m_scopeChip == nullptr || m_deviceLabel == nullptr) {
        return;
    }
    const ProfileMapping* mapping = currentMapping();
    const QString device = m_deviceLabel->text().isEmpty() ? QStringLiteral("尚未选择映射")
                                                            : m_deviceLabel->text();
    m_deviceChip->setStatus(Icon::kDevice, device,
                            mapping ? StatusPill::Tone::kInfo : StatusPill::Tone::kNeutral);
    const QString scope = m_peerScopeText.isEmpty() ? QStringLiteral("未选择目标目录")
                                                    : m_peerScopeText;
    m_scopeChip->setStatus(Icon::kFolder, scope,
                           !peerRoot().isEmpty() ? StatusPill::Tone::kInfo
                                                             : StatusPill::Tone::kNeutral);
    m_scopeChip->setToolTip(
        QStringLiteral("本端：%1\n另一端：%2").arg(m_localScopeText, m_peerScopeText));
}

void SyncPage::updateScopeElide() {
    if (m_localScopeLabel == nullptr || m_peerScopeLabel == nullptr) {
        return;
    }
    const Theme& theme = Theme::instance();
    const int cardWidth = m_contextCard != nullptr ? m_contextCard->width() : 0;
    // The device column and the card margins are reserved; whatever is left is
    // what the two path lines may use.
    const int available =
        std::max(theme.scaled(80.0),
                 cardWidth - theme.scaled(theme.tokens().spaceLg * 2.0) - theme.scaled(140.0));
    const QFontMetrics metrics(theme.fontMono());
    m_localScopeLabel->setText(metrics.elidedText(m_localScopeText, Qt::ElideMiddle, available));
    m_peerScopeLabel->setText(metrics.elidedText(m_peerScopeText, Qt::ElideMiddle, available));
    m_localScopeLabel->setToolTip(m_localScopeText);
    m_peerScopeLabel->setToolTip(m_peerScopeText);
}

QString SyncPage::currentMappingId() const {
    if (m_mappingCombo == nullptr || m_mappingCombo->count() == 0) {
        return {};
    }
    return m_mappingCombo->currentData().toString();
}

void SyncPage::selectMappingById(const QString& mappingId) {
    if (m_mappingCombo == nullptr) {
        return;
    }
    const int index = m_mappingCombo->findData(mappingId);
    if (index >= 0) {
        m_mappingCombo->setCurrentIndex(index);
    }
}

QString SyncPage::peerRoot() const {
    return m_peerEdit == nullptr ? QString() : m_peerEdit->text().trimmed();
}

void SyncPage::setPeerRoot(const QString& path) {
    if (!path.isEmpty()) {
        if (auto* toggle = findChild<Button*>("syncLocalValidationToggle")) toggle->setChecked(true);
    }
    if (m_peerEdit == nullptr) {
        return;
    }
    m_peerEdit->setText(path);
    refreshScopeLabels();
}

bool SyncPage::skipPeer() const {
    return m_skipPeerSwitch != nullptr && m_skipPeerSwitch->isChecked();
}

const ProfileMapping* SyncPage::currentMapping() const {
    const QString id = currentMappingId();
    if (id.isEmpty()) {
        return nullptr;
    }
    for (const ProfileMapping& mapping : m_profile.mappings) {
        if (QString::fromStdString(mapping.mapping_id) == id) {
            return &mapping;
        }
    }
    return nullptr;
}

void SyncPage::setProfile(const Profile& profile) {
    // Rebuilding the selector intentionally suppresses signals; invalidate the
    // whole profile context explicitly, including scope/exclusion-only edits.
    ++m_contextRevision;
    m_previewStale = true;
    m_profile = profile;
    if (m_connections) m_connections->setDeploymentContext(m_profile, m_runner);
    rebuildMappingSelector();
    refreshScopeLabels();
    refreshSummary();
    // The mapping list changes the scope card's content, so its required height
    // has to be re-applied before the next paint.
    refreshColumnGeometry();
}

void SyncPage::setConnectionState(const QString&, StatusPill::Tone) {
    refreshScopeLabels();
}

void SyncPage::setController(SyncController* controller) {
    if (m_controller == controller) {
        return;
    }
    if (m_controller != nullptr) {
        disconnect(m_controller, nullptr, this, nullptr);
    }
    ++m_contextRevision;
    m_previewStale = true;
    m_controller = controller;
    if (m_controller == nullptr) {
        updateBusyUi(false);
        return;
    }
    const QPointer<SyncController> bound(controller);
    connect(m_controller, &QObject::destroyed, this, [this, controller] {
        if (m_controller != controller) return;
        ++m_contextRevision;
        m_previewStale = true;
        m_controller = nullptr;
        updateBusyUi(false);
    });
    connect(m_controller, &SyncController::previewStarted, this, [this, bound](const QString& mappingId) {
        if (!bound || m_controller != bound.data()) return;
        Q_UNUSED(mappingId);
        setProgress(QStringLiteral("正在扫描并预览…"));
    });
    connect(m_controller, &SyncController::previewProgress, this,
            [this, bound](int visited, const QString& current) {
                if (!bound || m_controller != bound.data()) return;
                setProgress(QStringLiteral("已访问 %1 个文件 · %2").arg(visited).arg(current));
            });
    connect(m_controller, &SyncController::previewReady, this, [this, bound](const QString&, int count) {
        if (!bound || m_controller != bound.data()) return;
        m_demoMode = false;
        m_realPreviewLoaded = true;
        m_previewStale = m_previewContextRevision != m_contextRevision;
        m_recheckRequired = false;
        clearRecheck();
        m_resultCard->setVisible(false);
        applyControllerRecords();
        const QStringList problems = m_controller->preview_problems();
        showIssues(problems, m_controller->preview_exclusions());
        m_lastMessage = QStringLiteral("预览完成：%1 条差异，可执行 %2 项")
                            .arg(count)
                            .arg(m_controller->preview_executable_count());
        if (m_previewStale) m_lastMessage = QStringLiteral("同步范围已变化，此预览不可执行，请重新扫描。");
        m_lastMessageTone = m_previewStale ? StatusPill::Tone::kWarning : StatusPill::Tone::kInfo;
        setProgress(m_lastMessage);
        refreshSummary();
    });
    connect(m_controller, &SyncController::previewFailed, this, [this, bound](const QString& error) {
        if (!bound || m_controller != bound.data()) return;
        m_lastMessage = QStringLiteral("预览失败：%1").arg(error);
        m_lastMessageTone = StatusPill::Tone::kDanger;
        setProgress(m_lastMessage);
        showMessage(m_lastMessage, StatusPill::Tone::kDanger);
        refreshSummary();
    });
    connect(m_controller, &SyncController::executionStarted, this, [this, bound](const QString& taskId) {
        if (!bound || m_controller != bound.data()) return;
        Q_UNUSED(taskId);
        setProgress(QStringLiteral("正在核对同步内容…"));
    });
    connect(m_controller, &SyncController::executionVerificationProgress, this,
            [this, bound](int done, int total, const QString& path) {
                if (!bound || m_controller != bound.data()) return;
                if (!m_controller->cancel_requested())
                    setProgress(QStringLiteral("执行前复核 %1 / %2 · %3").arg(done).arg(total).arg(path));
            });
    connect(m_controller, &SyncController::executionBlocked, this, [this, bound](const QStringList& changed) {
        if (!bound || m_controller != bound.data()) return;
        applyControllerRecords();
        m_recheckRequired = true;
        showRecheck(changed);
        showMessage(QStringLiteral("复核发现 %1 项已变化，未执行写入，请重新预览。").arg(changed.size()),
                    StatusPill::Tone::kWarning);
        setProgress(m_lastMessage);
        refreshSummary();
    });
    connect(m_controller, &SyncController::executionProgress, this,
            [this, bound](int done, int total, const QString& path) {
                if (!bound || m_controller != bound.data()) return;
                setProgress(QStringLiteral("已完成 %1 / %2 · %3").arg(done).arg(total).arg(path));
            });
    connect(m_controller, &SyncController::executionFinished, this,
            [this, bound](const SyncExecuteSummary& summary) {
                if (!bound || m_controller != bound.data()) return;
                showResult(summary);
            });
    connect(m_controller, &SyncController::executionFailed, this, [this, bound](const QString& error) {
        if (!bound || m_controller != bound.data()) return;
        m_lastMessage = QStringLiteral("执行失败：%1").arg(error);
        m_lastMessageTone = StatusPill::Tone::kDanger;
        setProgress(m_lastMessage);
        showMessage(m_lastMessage, StatusPill::Tone::kDanger);
    });
    connect(m_controller, &SyncController::busyChanged, this,
            [this, bound](bool busy) {
                if (!bound || m_controller != bound.data()) return;
                updateBusyUi(busy);
            });
    updateBusyUi(m_controller->busy());
}

// ---------------------------------------------------------------- progress

QWidget* SyncPage::buildProgressRow() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    m_progressRow = new QWidget(this);
    m_progressRow->setObjectName(QStringLiteral("syncProgressRow"));
    auto* layout = new QHBoxLayout(m_progressRow);
    layout->setContentsMargins(theme.scaled(t.contentMargin), 0,
                               theme.scaled(t.contentMargin), theme.scaled(t.spaceSm));
    layout->setSpacing(theme.scaled(t.spaceSm));
    m_progressLabel = new Label(QStringLiteral("尚未扫描"), TextRole::kCaption, m_progressRow);
    m_progressLabel->setObjectName(QStringLiteral("syncProgressLabel"));
    m_progressLabel->setSelectable(true);
    m_progressLabel->setWordWrap(true);
    layout->addWidget(m_progressLabel, 1);
    m_progressCancel = new Button(QStringLiteral("取消"), m_progressRow);
    m_progressCancel->setVariant(Button::Variant::kGhost);
    m_progressCancel->setCompact(true);
    m_progressCancel->setObjectName(QStringLiteral("syncProgressCancel"));
    m_progressCancel->setVisible(false);
    connect(m_progressCancel, &QAbstractButton::clicked, this, [this] { cancelCurrentTask(); });
    layout->addWidget(m_progressCancel);
    // Keep the task and its cancel action reachable on every view while busy.
    return m_progressRow;
}

void SyncPage::setProgress(const QString& text) {
    m_progressText = text;
    if (m_progressLabel != nullptr) {
        m_progressLabel->setText(text);
    }
    if (m_progressCancel != nullptr) {
        m_progressCancel->setVisible(m_controller != nullptr && m_controller->busy());
    }
}

QString SyncPage::progressText() const {
    return m_progressText;
}

void SyncPage::updateBusyUi(bool busy) {
    m_nativeButton->setEnabled(m_connections && !busy);
    m_legacyButton->setEnabled(!busy);
    updateProgressVisibility();
    if (m_progressCancel != nullptr) {
        m_progressCancel->setVisible(busy);
    }
    if (!busy && m_controller != nullptr && m_controller->has_preview() && !m_recheckRequired &&
        m_lastMessage.isEmpty()) {
        setProgress(QStringLiteral("预览就绪：%1 条差异").arg(m_model->recordCount()));
    }
    refreshColumnGeometry();
    refreshSummary();
}

// ---------------------------------------------------------------- state cards

QWidget* SyncPage::buildIssuesCard() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const MessageCard parts = make_message_card(this, QStringLiteral("syncIssuesCard"), Icon::kAlert,
                                                StatusPill::Tone::kWarning,
                                                QStringLiteral("扫描问题与排除项"), QString(), t,
                                                theme.scaled(t.spaceSm));
    m_issuesCard = parts.card;
    m_issuesTitle = parts.title;
    m_issuesText = parts.text;
    return m_issuesCard;
}

QWidget* SyncPage::buildRecheckCard() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const MessageCard parts =
        make_message_card(this, QStringLiteral("syncRecheckCard"), Icon::kAlert,
                          StatusPill::Tone::kWarning, QStringLiteral("执行前复核"),
                          QStringLiteral("重新扫描"), t, theme.scaled(t.spaceSm));
    m_recheckCard = parts.card;
    m_recheckTitle = parts.title;
    m_recheckText = parts.text;
    m_recheckButton = parts.action;
    connect(m_recheckButton, &QAbstractButton::clicked, this, [this] { requestPreview(); });
    return m_recheckCard;
}

QWidget* SyncPage::buildResultCard() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const MessageCard parts = make_message_card(this, QStringLiteral("syncResultCard"), Icon::kCheck,
                                                StatusPill::Tone::kSuccess,
                                                QStringLiteral("执行结果"), QString(), t,
                                                theme.scaled(t.spaceSm));
    m_resultCard = parts.card;
    m_resultTitle = parts.title;
    m_resultText = parts.text;
    return m_resultCard;
}

QWidget* SyncPage::buildRecoveryCard() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const MessageCard parts =
        make_message_card(this, QStringLiteral("syncRecoveryCard"), Icon::kInfo,
                          StatusPill::Tone::kInfo, QStringLiteral("事务恢复提示"), QString(), t,
                          theme.scaled(t.spaceSm));
    m_recoveryCard = parts.card;
    m_recoveryTitle = parts.title;
    m_recoveryText = parts.text;
    return m_recoveryCard;
}

void SyncPage::showIssues(const QStringList& problems, const QStringList& exclusions) {
    QStringList lines;
    for (const QString& problem : problems) {
        lines.append(QStringLiteral("问题：%1").arg(problem));
    }
    if (!exclusions.isEmpty()) {
        lines.append(QStringLiteral("排除项（不参与同步，共 %1 条）：").arg(exclusions.size()));
        constexpr int kMaxListedExclusions = 50;
        for (int i = 0; i < exclusions.size() && i < kMaxListedExclusions; ++i) {
            lines.append(QStringLiteral("  %1").arg(exclusions.at(i)));
        }
        if (exclusions.size() > kMaxListedExclusions) {
            lines.append(QStringLiteral("  …其余 %1 条见资料空间的同步元数据。")
                             .arg(exclusions.size() - kMaxListedExclusions));
        }
    }
    m_issuesText->setContent(lines.join(QLatin1Char('\n')));
    m_issuesTitle->setText(QStringLiteral("扫描问题 %1 · 排除项 %2")
                               .arg(problems.size())
                               .arg(exclusions.size()));
    m_issuesCard->setVisible(!lines.isEmpty());
    refreshColumnGeometry();
}

QString SyncPage::issuesText() const {
    return m_issuesText == nullptr ? QString() : m_issuesText->toPlainText();
}

void SyncPage::showRecheck(const QStringList& paths) {
    QStringList lines;
    lines.append(QStringLiteral("以下 %1 项在预览后发生了变化，本次执行已停止：").arg(paths.size()));
    for (const QString& path : paths) {
        lines.append(QStringLiteral("  %1").arg(path));
    }
    lines.append(QStringLiteral("请重新扫描生成新的预览，再执行同步。"));
    m_recheckText->setContent(lines.join(QLatin1Char('\n')));
    m_recheckTitle->setText(QStringLiteral("发现 %1 项需要重新预览").arg(paths.size()));
    m_recheckCard->setVisible(true);
    refreshColumnGeometry();
}

void SyncPage::clearRecheck() {
    if (m_recheckCard != nullptr) {
        m_recheckCard->setVisible(false);
    }
    refreshColumnGeometry();
}

bool SyncPage::recheckVisible() const {
    return m_recheckCard != nullptr && m_recheckCard->isVisible();
}

QString SyncPage::recheckText() const {
    return m_recheckText == nullptr ? QString() : m_recheckText->toPlainText();
}

QStringList SyncPage::changedPaths() const {
    QStringList paths;
    for (const DiffRecord& record : m_model->records()) {
        if (record.needsRecheck) {
            paths.append(record.path);
        }
    }
    return paths;
}

void SyncPage::showResult(const SyncExecuteSummary& summary) {
    m_lastFailedPaths = summary.failedPaths;
    m_previewStale = true;
    m_recheckRequired = false;
    clearRecheck();

    QString summaryLine = QStringLiteral("复制 %1 · 删除 %2 · 确认 %3 · 跳过 %4 · 失败 %5")
                              .arg(summary.copied)
                              .arg(summary.deleted)
                              .arg(summary.confirmed)
                              .arg(summary.skipped)
                              .arg(summary.failed);
    if (summary.baselineAdvanced > 0 || summary.baselineRejected > 0) {
        summaryLine += QStringLiteral(" · 共识推进 %1（拒绝 %2）")
                           .arg(summary.baselineAdvanced)
                           .arg(summary.baselineRejected);
    }
    if (summary.cancelled) {
        summaryLine = QStringLiteral("已取消：") + summaryLine;
    }
    m_resultTitle->setText(summary.ok ? QStringLiteral("执行结果")
                                      : QStringLiteral("执行结果（未全部完成）"));
    m_resultSummaryText = summaryLine;

    QStringList details;
    details.append(summaryLine);
    if (!summary.failure.isEmpty()) {
        details.append(QStringLiteral("失败原因：%1").arg(summary.failure));
    }
    // Failure reasons come from the journal the executor wrote, so the interface
    // reports what actually happened to each path instead of a generic message.
    const auto reasons = [&summary](const QStringList& paths) {
        QHash<QString, QString> found;
        if (summary.journal.isEmpty() || paths.isEmpty()) {
            return found;
        }
        const std::optional<TxRecord> record =
            read_tx_journal(path_from_utf8(summary.journal.toStdString()));
        if (!record.has_value()) {
            return found;
        }
        for (const QString& path : paths) {
            const std::optional<TxEntry> entry =
                last_entry_for(*record, path.toStdString());
            if (entry.has_value() && !entry->detail.empty()) {
                found.insert(path, QString::fromStdString(entry->detail));
            }
        }
        return found;
    };
    const QHash<QString, QString> failureReasons = reasons(summary.failedPaths);
    if (!summary.failedPaths.isEmpty()) {
        details.append(QStringLiteral("失败项 %1：").arg(summary.failedPaths.size()));
        for (const QString& path : summary.failedPaths) {
            const QString reason = failureReasons.value(path);
            details.append(reason.isEmpty() ? QStringLiteral("  %1").arg(path)
                                            : QStringLiteral("  %1 — %2").arg(path, reason));
        }
    }
    if (!summary.journal.isEmpty()) {
        details.append(QStringLiteral("事务日志：%1").arg(summary.journal));
    }
    const std::filesystem::path dataSpace = path_from_utf8(m_profile.data_space_root);
    if (!dataSpace.empty()) {
        details.append(QStringLiteral("覆盖前备份：%1")
                           .arg(QString::fromStdString(
                               path_to_utf8(tx_backup_root(dataSpace, summary.taskId.toStdString())))));
        details.append(QStringLiteral("删除项回收站：%1")
                           .arg(QString::fromStdString(path_to_utf8(tx_recycle_root(dataSpace)))));
    }
    details.append(QStringLiteral("本次执行已结束，请重新扫描核对结果。"));
    m_resultText->setContent(details.join(QLatin1Char('\n')));
    m_resultCard->setVisible(true);
    refreshColumnGeometry();
    m_lastMessage = summaryLine;
    m_lastMessageTone = summary.failed > 0 ? StatusPill::Tone::kWarning
                                           : StatusPill::Tone::kSuccess;
    setProgress(m_lastMessage);
    refreshSummary();
}

QString SyncPage::resultSummaryText() const {
    return m_resultSummaryText;
}

QString SyncPage::resultDetailText() const {
    return m_resultText == nullptr ? QString() : m_resultText->toPlainText();
}

bool SyncPage::resultVisible() const {
    return m_resultCard != nullptr && m_resultCard->isVisible();
}

void SyncPage::showMessage(const QString& message, StatusPill::Tone tone) {
    Q_UNUSED(tone);
    m_lastMessage = message;
    m_lastMessageTone = tone;
}

void SyncPage::setRecoveryNotes(const QStringList& notes) {
    m_recoveryNotes = notes;
    if (m_recoveryCard == nullptr) {
        return;
    }
    const bool actionable = !notes.isEmpty() &&
        !(notes.size() == 1 && notes.first().contains(QStringLiteral("无需恢复")));
    m_recoveryText->setContent(notes.join(QLatin1Char('\n')));
    m_recoveryTitle->setText(QStringLiteral("启动事务恢复（%1 条）").arg(notes.size()));
    m_recoveryCard->setVisible(actionable);
    refreshColumnGeometry();
}

QString SyncPage::recoveryText() const {
    return m_recoveryText == nullptr ? QString() : m_recoveryText->toPlainText();
}

bool SyncPage::recoveryVisible() const {
    return m_recoveryCard != nullptr && m_recoveryCard->isVisible();
}

// ---------------------------------------------------------------- filters

QWidget* SyncPage::buildFilterRow() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* row = new QWidget(this);
    row->setObjectName(QStringLiteral("syncFilterBar"));
    m_filterGrid = new QGridLayout(row);
    m_filterGrid->setContentsMargins(0, 0, 0, 0);
    m_filterGrid->setSpacing(theme.scaled(t.spaceSm));

    m_statusFilter = new SegmentedControl(row);
    m_statusFilter->setObjectName(QStringLiteral("syncFilterStatus"));
    m_statusFilter->addSegment(QStringLiteral("全部"));
    m_statusFilter->addSegment(QStringLiteral("待裁决"));
    m_statusFilter->addSegment(QStringLiteral("推送"));
    m_statusFilter->addSegment(QStringLiteral("拉取"));
    m_statusFilter->addSegment(QStringLiteral("删除"));
    m_statusFilter->addSegment(QStringLiteral("一致"));
    connect(m_statusFilter, &SegmentedControl::currentChanged, this, [this](int) { applyFilters(); });
    m_filterGrid->addWidget(m_statusFilter, 0, 0);

    m_directionFilter = new SegmentedControl(row);
    m_directionFilter->setObjectName(QStringLiteral("syncFilterDirection"));
    m_directionFilter->addSegment(QStringLiteral("全部方向"));
    m_directionFilter->addSegment(QStringLiteral("→ 另一端"));
    m_directionFilter->addSegment(QStringLiteral("→ 本机"));
    m_directionFilter->addSegment(QStringLiteral("两端"));
    connect(m_directionFilter, &SegmentedControl::currentChanged, this,
            [this](int) { applyFilters(); });
    m_filterGrid->addWidget(m_directionFilter, 0, 1);

    m_searchEdit = new QLineEdit(row);
    m_searchEdit->setObjectName(QStringLiteral("syncFilterSearch"));
    m_searchEdit->setPlaceholderText(QStringLiteral("搜索资料名称、类型或路径"));
    m_searchEdit->setClearButtonEnabled(true);
    m_searchEdit->setMinimumWidth(theme.scaled(150.0));
    connect(m_searchEdit, &QLineEdit::textChanged, this, [this](const QString&) { applyFilters(); });
    m_filterGrid->addWidget(m_searchEdit, 0, 2);
    m_filterGrid->setColumnStretch(2, 1);

    m_countLabel = new Label(QString(), TextRole::kCaption, row);
    m_countLabel->setObjectName(QStringLiteral("syncFilterCount"));
    m_countLabel->setSelectable(true);
    // The summary is a whole line of text: it wraps instead of being clipped by
    // the window edge when the detail panel narrows the table.
    m_countLabel->setWordWrap(true);
    m_filterGrid->addWidget(m_countLabel, 1, 0, 1, 3);
    m_filterRow = row;
    return row;
}

void SyncPage::reflowFilterRow() {
    if (m_filterRow == nullptr || m_filterGrid == nullptr) {
        return;
    }
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const int gap = theme.scaled(t.spaceSm);
    // The grid can ask for more width than the page grants; measuring its own
    // (possibly clipped) width would keep the search box on a line that cannot
    // hold it. Bound the decision by the page's real content width.
    const int pageContent = width() - theme.scaled(2 * theme.tokens().contentMargin);
    const int available = qMin(m_filterRow->width(), pageContent);
    const int statusWidth = m_statusFilter->sizeHint().width();
    const int directionWidth = m_directionFilter->sizeHint().width();
    const int searchWidth = theme.scaled(150.0);
    // The filter row wraps in whole blocks instead of squeezing its controls:
    // every visible control keeps its own rect and the count line stays whole.
    const bool filtersSideBySide = available >= statusWidth + directionWidth + gap;
    const bool searchOnFilterLine =
        filtersSideBySide && available >= statusWidth + directionWidth + searchWidth + 2 * gap;
    if (searchOnFilterLine) {
        // One line for both filters, the search and (when the text is short
        // enough) the result count, so the filter block costs one line only.
        const int countWidth = m_countLabel->fontMetrics().horizontalAdvance(m_countLabel->text()) + 8;
        const bool countOnLine = available >= statusWidth + directionWidth + searchWidth +
                                                  countWidth + 3 * gap;
        m_filterGrid->addWidget(m_statusFilter, 0, 0);
        m_filterGrid->addWidget(m_directionFilter, 0, 1);
        m_filterGrid->addWidget(m_searchEdit, 0, 2);
        if (countOnLine) {
            m_filterGrid->addWidget(m_countLabel, 0, 3);
        } else {
            m_filterGrid->addWidget(m_countLabel, 1, 0, 1, 3);
        }
        m_filterGrid->setColumnStretch(0, 0);
        m_filterGrid->setColumnStretch(1, 0);
        m_filterGrid->setColumnStretch(2, 1);
        m_filterGrid->setColumnStretch(3, 0);
        return;
    }
    if (filtersSideBySide) {
        // The filters still fit next to each other; the search moves below them.
        m_filterGrid->addWidget(m_statusFilter, 0, 0);
        m_filterGrid->addWidget(m_directionFilter, 0, 1);
        m_filterGrid->addWidget(m_searchEdit, 1, 0, 1, 2);
        m_filterGrid->addWidget(m_countLabel, 2, 0, 1, 2);
        m_filterGrid->setColumnStretch(0, 0);
        m_filterGrid->setColumnStretch(1, 1);
        m_filterGrid->setColumnStretch(2, 0);
        return;
    }
    // Very narrow: every block takes its own line.
    m_filterGrid->addWidget(m_statusFilter, 0, 0);
    m_filterGrid->addWidget(m_directionFilter, 1, 0);
    m_filterGrid->addWidget(m_searchEdit, 2, 0);
    m_filterGrid->addWidget(m_countLabel, 3, 0);
    m_filterGrid->setColumnStretch(0, 1);
    m_filterGrid->setColumnStretch(1, 0);
    m_filterGrid->setColumnStretch(2, 0);
}

void SyncPage::refreshColumnGeometry() {
    if (m_leftColumn == nullptr) {
        return;
    }
    const auto& theme = Theme::instance();
    if (m_detail != nullptr && m_leftScroll != nullptr) {
        // At a large text scale the side-by-side arrangement cannot give the
        // table a readable path column, so the detail takes the content area and
        // offers the labeled way back. At normal text size the wide window keeps
        // both columns side by side.
        const bool narrow = width() < theme.scaled(1100.0);
        const bool detailShown = m_detail->isVisible() && m_detail->isRecordShown();
        m_leftScroll->setVisible(!narrow || !detailShown);
        const int available = width() - theme.scaled(2 * theme.tokens().contentMargin);
        m_detail->setTargetWidth(narrow ? available : theme.scaled(340.0));
    }
    // The scope card states its own required height: a profile or theme change can
    // make its rows need more room than the previous layout pass granted, and a
    // short card would draw two of its rows on top of each other.
    if (m_contextCard != nullptr && m_contextCard->layout() != nullptr) {
        m_contextCard->layout()->activate();
        m_contextCard->setMinimumHeight(m_contextCard->minimumSizeHint().height());
    }
    QLayout* layout = m_leftColumn->layout();
    if (layout == nullptr) {
        return;
    }
    layout->activate();
    const int needed = layout->minimumSize().height();
    m_leftColumn->setMinimumHeight(needed);
    const int width = m_leftScroll != nullptr ? m_leftScroll->viewport()->width()
                                              : m_leftColumn->width();
    m_leftColumn->resize(std::max(width, 1), std::max(needed, m_leftColumn->height()));
}

void SyncPage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    reflowFilterRow();
    // The filter row's own width is updated by the layout after this event, so
    // re-evaluate the wrapping once the geometry is final.
    QTimer::singleShot(0, this, [this] { reflowFilterRow(); });
    updateScopeElide();
    refreshColumnGeometry();
}

QWidget* SyncPage::buildTableArea() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    m_tableArea = new QWidget(this);
    auto* layout = new QVBoxLayout(m_tableArea);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));

    m_empty = new EmptyState(
        Icon::kSync, QStringLiteral("尚未扫描"),
        QStringLiteral("连接手机，选择同步内容，再点击“扫描差异”。确认预览后才会执行同步。"),
        nullptr, m_tableArea);
    layout->addWidget(m_empty, 1);

    m_table = new QTableView(m_tableArea);
    m_table->setModel(m_proxy);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->setShowGrid(false);
    m_table->setWordWrap(false);
    // The table always keeps a usable region: a short window scrolls the column
    // instead of collapsing the difference list to a few pixels.
    m_table->setMinimumHeight(theme.scaled(200.0));
    // Paths are long and share a common prefix; middle elision keeps the leaf
    // name, which is what tells two rows apart.
    m_table->setTextElideMode(Qt::ElideMiddle);
    m_table->setSortingEnabled(true);
    m_table->sortByColumn(DiffTableModel::kPath, Qt::AscendingOrder);
    m_table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_table->setFrameShape(QFrame::NoFrame);
    m_table->setAccessibleName(QStringLiteral("差异表"));
    QHeaderView* header = m_table->horizontalHeader();
    header->setSectionsMovable(false);
    header->setHighlightSections(false);
    header->setSectionResizeMode(QHeaderView::Fixed);
    header->setSectionResizeMode(DiffTableModel::kPath, QHeaderView::Stretch);
    header->setStretchLastSection(false);
    header->setSortIndicatorShown(true);
    // ResizeToContents would scan every row, which is unusable at 32000 rows.
    // Fixed columns stay compact and scale with the text size so the path column
    // keeps a readable share of the remaining width.
    header->resizeSection(DiffTableModel::kStatus, theme.scaled(132.0));
    header->resizeSection(DiffTableModel::kDirection, theme.scaled(104.0));
    header->resizeSection(DiffTableModel::kLocal, theme.scaled(124.0));
    header->resizeSection(DiffTableModel::kRemote, theme.scaled(124.0));
    header->resizeSection(DiffTableModel::kDecision, theme.scaled(104.0));
    m_table->verticalHeader()->setVisible(false);
    m_table->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_table->verticalHeader()->setDefaultSectionSize(scaledRowHeight());
    m_empty->setVisible(true);
    m_table->setVisible(false);
    layout->addWidget(m_table, 1);

    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this] { refreshSelection(); });
    connect(m_table, &QTableView::doubleClicked, this, [this] { openDetailForCurrent(); });
    return m_tableArea;
}

QWidget* SyncPage::buildBulkBar() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    m_bulkBar = new QWidget(this);
    auto* layout = new QHBoxLayout(m_bulkBar);
    layout->setContentsMargins(theme.scaled(t.spaceMd), theme.scaled(t.spaceSm),
                               theme.scaled(t.spaceMd), theme.scaled(t.spaceSm));
    layout->setSpacing(theme.scaled(t.spaceSm));
    m_bulkLabel = new Label(QString(), TextRole::kBody, m_bulkBar);
    layout->addWidget(m_bulkLabel);
    layout->addStretch(1);

    const QVector<QPair<QString, DecisionChoice>> choices{
        {QStringLiteral("保留本机"), DecisionChoice::kKeepLocal},
        {QStringLiteral("保留另一端"), DecisionChoice::kKeepRemote},
        {QStringLiteral("两者保留"), DecisionChoice::kKeepBothRenamed},
        {QStringLiteral("跳过"), DecisionChoice::kSkip},
    };
    for (const auto& item : choices) {
        auto* button = new Button(item.first, m_bulkBar);
        button->setVariant(Button::Variant::kSecondary);
        button->setCompact(true);
        connect(button, &QAbstractButton::clicked, this,
                [this, choice = item.second] { applyDecisionToSelection(choice); });
        layout->addWidget(button);
    }
    auto* clearButton = new Button(QStringLiteral("清除选择"), m_bulkBar);
    clearButton->setVariant(Button::Variant::kGhost);
    clearButton->setCompact(true);
    connect(clearButton, &QAbstractButton::clicked, this, [this] { m_table->clearSelection(); });
    layout->addWidget(clearButton);
    m_bulkBar->setVisible(false);
    return m_bulkBar;
}

int SyncPage::scaledRowHeight() const {
    return Theme::instance().scaled(Theme::instance().tokens().rowHeight);
}

int SyncPage::visibleRowCount() const {
    return m_proxy->rowCount();
}

void SyncPage::applyFilters() {
    m_proxy->setDisplayGroupFilter(m_displayGroupFilter->currentData().toInt());
    m_proxy->setActionFilter(m_statusFilter->currentIndex());
    m_proxy->setDirectionFilter(m_directionFilter->currentIndex());
    m_proxy->setSearchText(m_searchEdit->text());
    refreshSummary();
}

// ---------------------------------------------------------------- requests

SyncPreviewRequest SyncPage::previewRequest() const {
    SyncPreviewRequest request;
    const ProfileMapping* mapping = currentMapping();
    request.mappingId = currentMappingId();
    request.dataSpaceRoot = QString::fromStdString(m_profile.data_space_root);
    if (mapping != nullptr) {
        request.mappingRange = mapping->range;
        request.devicePair = QString::fromStdString(mapping->device_id.empty()
                                                        ? mapping->device_name
                                                        : mapping->device_id);
        request.sourceRoot = QString::fromStdString(
            resolve_relative(m_profile.data_space_root, mapping->range.source_relative));
    }
    for (const auto& instance : m_profile.instances) {
        if (instance.sync_method == SyncMethod::kGitSource) {
            request.managedInstanceRoots.append(QString::fromStdString(
                resolve_relative(m_profile.data_space_root, instance.relative_path)));
        }
    }
    // The peer mapping root is an absolute directory: a second local directory
    // while the connection adapter is not in place, and later the directory the
    // adapter materializes from the phone.
    request.targetRoot = peerRoot();
    request.remoteRoot = QString();
    request.skipPeer = skipPeer();
    return request;
}

SyncExecuteRequest SyncPage::executeRequest() const {
    const SyncPreviewRequest preview = previewRequest();
    SyncExecuteRequest request;
    request.mappingId = preview.mappingId;
    request.devicePair = preview.devicePair;
    request.sourceRoot = preview.sourceRoot;
    request.targetRoot = preview.targetRoot;
    request.dataSpaceRoot = preview.dataSpaceRoot;
    request.remoteRoot = preview.remoteRoot;
    request.skipPeer = preview.skipPeer;
    request.previewRevision = m_controller->preview_revision();
    request.taskId = QStringLiteral("sync-ui-%1").arg(QDateTime::currentMSecsSinceEpoch());
    // Every row of the table is sent: the engine needs the path and the decision
    // of the plan it is about to run, not a partial list.
    for (const DiffRecord& record : m_model->records()) {
        DiffRecord row;
        row.path = record.path;
        row.decision = record.decision;
        request.decisions.append(row);
    }
    return request;
}

bool SyncPage::canPreview() const {
    if (m_controller == nullptr || m_controller->busy()) {
        return false;
    }
    const ProfileMapping* mapping = currentMapping();
    if (mapping == nullptr) {
        return false;
    }
    if (previewRequest().sourceRoot.isEmpty()) {
        return false;
    }
    return skipPeer() || !peerRoot().isEmpty();
}

bool SyncPage::canExecute() const {
    if (m_controller == nullptr || m_controller->busy() || !m_controller->has_preview()) {
        return false;
    }
    if (m_previewStale || m_recheckRequired) {
        return false;
    }
    return m_model->pendingDecisionCount() == 0;
}

bool SyncPage::requestPreview() {
    if (m_controller == nullptr) {
        emit taskRequested(QStringLiteral("scan-diff"), QStringLiteral("扫描差异"),
                           QStringLiteral("同步服务尚未就绪，请稍后重试。"));
        return false;
    }
    if (m_controller->busy()) {
        return false;
    }
    const SyncPreviewRequest request = previewRequest();
    if (request.mappingId.isEmpty() || request.sourceRoot.isEmpty()) {
        showMessage(QStringLiteral("请先在「设置」中选择资料位置和同步内容。"),
                    StatusPill::Tone::kWarning);
        setProgress(m_lastMessage);
        return false;
    }
    if (!request.skipPeer && request.targetRoot.isEmpty()) {
        showMessage(QStringLiteral("请先连接手机并选择同步内容。本机文件夹测试请打开开发验证。"),
                    StatusPill::Tone::kWarning);
        setProgress(m_lastMessage);
        return false;
    }
    m_previewContextRevision = m_contextRevision;
    m_previewStale = false;
    m_recheckRequired = false;
    m_lastMessage.clear();
    m_controller->start_preview(request);
    return true;
}

bool SyncPage::requestExecution() {
    if (m_controller == nullptr || !m_controller->has_preview()) {
        showMessage(QStringLiteral("没有可执行的预览：请先扫描。"), StatusPill::Tone::kWarning);
        setProgress(m_lastMessage);
        return false;
    }
    if (m_controller->busy()) {
        return false;
    }
    if (m_previewStale || m_recheckRequired) {
        showMessage(QStringLiteral("本次执行已结束，请重新扫描后再执行。"),
                    StatusPill::Tone::kWarning);
        setProgress(m_lastMessage);
        return false;
    }
    const int pending = m_model->pendingDecisionCount();
    if (pending > 0) {
        showMessage(QStringLiteral("仍有 %1 项待裁决，请先完成裁决。").arg(pending),
                    StatusPill::Tone::kWarning);
        setProgress(m_lastMessage);
        return false;
    }
    // Capture before the confirmation dialog enters its nested event loop.
    // The controller rejects this request if the preview or decisions change.
    const SyncExecuteRequest request = executeRequest();
    const auto contextRevision = m_contextRevision;
    const QPointer<SyncController> requestedController(m_controller);
    const QPointer<SyncPage> pageGuard(this);
    QStringList deletePaths;
    for (int row = 0; row < m_model->recordCount(); ++row) {
        const auto& record = m_model->record(row);
        const auto action = record_effective_action(record);
        if (action == core::SyncAction::kPropagateDeleteToLocal)
            deletePaths.append(QStringLiteral("本机：") + record.path);
        if (action == core::SyncAction::kPropagateDeleteToRemote)
            deletePaths.append(QStringLiteral("另一端：") + record.path);
    }
    if (!deletePaths.isEmpty()) {
        const QPointer<QMessageBox> confirm = new QMessageBox(QMessageBox::Warning, QStringLiteral("确认移除文件？"),
            QStringLiteral("本次同步将移除 %1 个文件（会先备份到回收站），确定继续吗？").arg(deletePaths.size()),
            QMessageBox::Yes | QMessageBox::Cancel, this);
        confirm->setDefaultButton(QMessageBox::Cancel);
        confirm->setDetailedText(deletePaths.join(QLatin1Char('\n')));
        const auto answer = confirm->exec();
        if (confirm) delete confirm.data();
        if (!pageGuard || answer != QMessageBox::Yes) return false;
    }
    if (!requestedController || requestedController != m_controller || contextRevision != m_contextRevision ||
        m_previewStale || m_recheckRequired)
        return false;
    m_lastMessage.clear();
    requestedController->start_execution(request);
    return requestedController && requestedController->busy();
}

void SyncPage::startScan() {
    if (requestPreview()) {
        return;
    }
    // A refusal always leaves a visible reason on the page.
    setProgress(m_lastMessage.isEmpty() ? QStringLiteral("扫描未开始。") : m_lastMessage);
}

void SyncPage::runExecution() {
    const QPointer<SyncPage> guard(this);
    if (requestExecution() || !guard) {
        return;
    }
    setProgress(m_lastMessage.isEmpty() ? QStringLiteral("执行未开始。") : m_lastMessage);
}

void SyncPage::cancelCurrentTask() {
    if (m_controller == nullptr || !m_controller->busy()) {
        return;
    }
    m_controller->cancel();
    setProgress(QStringLiteral("已请求取消：已完成的项目保持提交，未执行的项目保持原状。"));
}

// ---------------------------------------------------------------- decisions

bool SyncPage::applyDecisionForPath(const QString& path, DecisionChoice choice) {
    if (m_controller == nullptr || !m_controller->has_preview() || m_controller->busy()) {
        return false;
    }
    if (!m_controller->decide(path, choice)) {
        return false;
    }
    updateRowFromController(path);
    refreshSummary();
    return true;
}

int SyncPage::applyBatchDecision(const QVector<int>& sourceRows, DecisionChoice choice) {
    if (m_controller == nullptr || !m_controller->has_preview() || m_controller->busy()) {
        return 0;
    }
    QStringList paths;
    for (int row : sourceRows) {
        if (row >= 0 && row < m_model->recordCount()) {
            paths.append(m_model->record(row).path);
        }
    }
    if (paths.isEmpty()) {
        return 0;
    }
    // The controller binds one generated target to each stable path, then applies
    // the entire batch with one engine refresh and one preview revision.
    const int applied = m_controller->decide_batch(paths, choice);
    applyControllerRecords(true);
    return applied;
}

QVector<DiffRecord> SyncPage::controllerRecords() const {
    if (m_controller == nullptr || !m_controller->has_preview()) {
        return {};
    }
    const std::vector<DiffRecord> records = m_controller->preview_records();
    return QVector<DiffRecord>(records.begin(), records.end());
}

QStringList SyncPage::selectedPaths() const {
    QStringList paths;
    const QModelIndexList selected = m_table->selectionModel()->selectedRows();
    for (const QModelIndex& index : selected) {
        const QModelIndex source = m_proxy->mapToSource(index);
        if (source.isValid()) {
            paths.append(m_model->record(source.row()).path);
        }
    }
    return paths;
}

void SyncPage::refreshShownDetail() {
    if (!m_detail || !m_detail->isRecordShown()) return;
    const int row = m_model->rowForPath(m_detail->record().path);
    if (row < 0) {
        m_detail->closePanel(false);
        return;
    }
    m_detail->updateRecord(m_model->record(row), row);
}

void SyncPage::applyControllerRecords(bool preserveRows) {
    if (m_controller == nullptr) {
        return;
    }
    auto records = controllerRecords();
    if (preserveRows && m_model->updateRecordsInPlace(std::move(records))) {
        refreshSelection();
        refreshShownDetail();
        return;
    }
    const QStringList selected = selectedPaths();
    const QSet<QString> keepSelected(selected.begin(), selected.end());
    // Resolve selection by stable path after replacing the model. Restoring one
    // row at a time emits selectionChanged for every row and repeatedly opens
    // the detail panel. Coalesce proxy rows and publish one complete selection.
    m_model->setRecords(std::move(records));
    if (!keepSelected.isEmpty()) {
        QVector<int> proxyRows;
        proxyRows.reserve(keepSelected.size());
        for (int row = 0; row < m_model->recordCount(); ++row) {
            if (!keepSelected.contains(m_model->record(row).path)) continue;
            const QModelIndex proxyIndex = m_proxy->mapFromSource(m_model->index(row, 0));
            if (proxyIndex.isValid()) proxyRows.append(proxyIndex.row());
        }
        std::sort(proxyRows.begin(), proxyRows.end());
        QItemSelection restored;
        for (qsizetype first = 0; first < proxyRows.size();) {
            qsizetype last = first;
            while (last + 1 < proxyRows.size() && proxyRows[last + 1] == proxyRows[last] + 1) ++last;
            restored.select(m_proxy->index(proxyRows[first], 0),
                            m_proxy->index(proxyRows[last], m_proxy->columnCount() - 1));
            first = last + 1;
        }
        m_table->selectionModel()->select(restored,
                                          QItemSelectionModel::ClearAndSelect |
                                              QItemSelectionModel::Rows);
        if (restored.isEmpty()) refreshSelection();
    }
    refreshShownDetail();
    refreshSummary();
}

void SyncPage::updateRowFromController(const QString& path) {
    const QVector<DiffRecord> records = controllerRecords();
    for (const DiffRecord& record : records) {
        if (record.path != path) {
            continue;
        }
        for (int row = 0; row < m_model->recordCount(); ++row) {
            if (m_model->record(row).path == path) {
                m_model->setRecord(row, record);
                if (m_detail->isRecordShown() && m_detail->record().path == path) {
                    m_detail->updateRecord(record, row);
                }
                break;
            }
        }
        break;
    }
}

// ---------------------------------------------------------------- summary

void SyncPage::refreshSummary() {
    if (m_displayGroupFilter) {
        int counts[9] = {};
        for (const auto& record : m_model->records())
            ++counts[static_cast<int>(record.displayGroup)];
        m_displayGroupFilter->setItemText(0, QStringLiteral("全部资料（按类型分组） · %1")
            .arg(m_model->recordCount()));
        for (int group = 0; group < 9; ++group)
            m_displayGroupFilter->setItemText(group + 1, QStringLiteral("%1 · %2")
                .arg(QString::fromUtf8(tavern_display_group_label(static_cast<TavernDisplayGroup>(group))))
                .arg(counts[group]));
    }

    const int total = m_model->recordCount();
    const bool loaded = total > 0;
    m_empty->setVisible(!loaded);
    m_table->setVisible(loaded);

    m_demoPill->setVisible(m_demoMode);
    if (m_demoMode) {
        m_demoPill->setStatus(Icon::kInfo, QStringLiteral("演示数据 %1 条").arg(total),
                              StatusPill::Tone::kWarning);
    } else {
        m_demoPill->setStatus(Icon::kInfo, QStringLiteral("预览数据未载入"),
                              StatusPill::Tone::kNeutral);
    }

    const bool hasPreview = m_controller != nullptr && m_controller->has_preview();
    // Normal counts already live with the filtered results. Keep only statuses
    // that require attention or mark completion beside the execution action.
    m_previewPill->setVisible((hasPreview && (m_previewStale || m_recheckRequired)) ||
                             (!hasPreview && m_realPreviewLoaded));
    m_countLabel->setVisible(loaded || hasPreview);
    if (hasPreview) {
        if (m_previewStale) {
            m_previewPill->setStatus(Icon::kAlert, QStringLiteral("预览已过期，请重新扫描"),
                                     StatusPill::Tone::kWarning);
        } else if (m_recheckRequired) {
            m_previewPill->setStatus(Icon::kAlert, QStringLiteral("复核发现变化"),
                                     StatusPill::Tone::kWarning);
        } else {
            m_previewPill->setStatus(Icon::kCheck, QStringLiteral("预览 %1 条").arg(total),
                                     StatusPill::Tone::kSuccess);
        }
    } else if (m_realPreviewLoaded) {
        m_previewPill->setStatus(Icon::kInfo, QStringLiteral("本次执行已结束"), StatusPill::Tone::kInfo);
    } else {
        m_previewPill->setStatus(Icon::kInfo, QStringLiteral("尚未预览"), StatusPill::Tone::kNeutral);
    }

    if (!loaded) {
        m_countLabel->setText(hasPreview ? QStringLiteral("预览无差异项") : QStringLiteral("无数据"));
        m_executeButton->setEnabled(canExecute());
        m_scanButton->setEnabled(m_controller == nullptr || !m_controller->busy());
        return;
    }

    const int visible = m_proxy->rowCount();
    QString summary = QStringLiteral("显示 %1 / 共 %2 · 冲突 %3 · 待裁决 %4")
                          .arg(visible)
                          .arg(total)
                          .arg(m_model->conflictCount())
                          .arg(m_model->pendingDecisionCount());
    if (hasPreview) {
        summary += QStringLiteral(" · 可执行 %1 · 受管理程序 %2")
                       .arg(m_controller->preview_executable_count())
                       .arg(m_controller->preview_managed_program_count());
    }
    const int recheck = changedPaths().size();
    if (recheck > 0) {
        summary += QStringLiteral(" · 需重新预览 %1").arg(recheck);
    }
    m_countLabel->setText(summary);

    m_scanButton->setEnabled(m_controller == nullptr || !m_controller->busy());
    // The scan button stays pressable without a mapping: a press answers with the
    // reason instead of doing nothing.
    m_scanButton->setToolTip(canPreview()
                                 ? QStringLiteral("扫描电脑和手机的差异并预览")
                                 : QStringLiteral("尚未选定可扫描的映射与对端目录；按下会说明原因"));
    m_executeButton->setEnabled(canExecute());
    m_executeButton->setToolTip(
        m_executeButton->isEnabled()
            ? QStringLiteral("按当前裁决执行推送、拉取、删除与跳过项")
            : m_previewStale
                  ? QStringLiteral("本次执行已结束，请重新扫描")
                  : m_recheckRequired ? QStringLiteral("有项目在预览后发生变化，必须先重新预览")
                                      : m_model->pendingDecisionCount() > 0
                                            ? QStringLiteral("仍有 %1 项待裁决").arg(
                                                  m_model->pendingDecisionCount())
                                            : QStringLiteral("需要先完成一次预览"));
}

SyncPage::SelectionSummary SyncPage::selectionSummary() const {
    const auto* selectionModel = m_table->selectionModel();
    const auto selection = selectionModel->selection();
    // This page owns a flat DiffTableModel/ DiffFilterProxy whose valid cells
    // are all enabled and selectable. A single full-width range therefore has
    // exactly the same complete rows and first row as selectedRows(). Keep Qt's
    // enumeration for partial or disjoint ranges, including their row order.
    if (selection.size() == 1 && selectionModel->model() == m_proxy &&
        m_proxy->sourceModel() == m_model) {
        const auto& range = selection.first();
        if (range.isValid() && range.model() == m_proxy && !range.parent().isValid() &&
            range.left() == 0 && range.right() == m_proxy->columnCount() - 1) {
            return {range.height(), range.top()};
        }
    }
    const QModelIndexList selected = selectionModel->selectedRows();
    return {selected.size(), selected.isEmpty() ? -1 : selected.first().row()};
}

void SyncPage::refreshSelection() {
    const auto selected = selectionSummary();
    if (selected.count < 2) {
        m_bulkBar->setVisible(false);
        if (selected.count == 1) {
            openDetailForProxyRow(selected.firstProxyRow);
        }
        return;
    }
    m_bulkBar->setVisible(true);
    m_bulkLabel->setText(QStringLiteral("已选 %1 项 · 批量保留只影响冲突，暂缓也适用于新增、更新和删除")
                             .arg(selected.count));
    openDetailForProxyRow(selected.firstProxyRow);
}

void SyncPage::openDetailForCurrent() {
    const auto selected = selectionSummary();
    if (selected.count == 0) {
        return;
    }
    openDetailForProxyRow(selected.firstProxyRow);
}

void SyncPage::openDetailForProxyRow(int proxyRow) {
    const QModelIndex proxyIndex = m_proxy->index(proxyRow, 0);
    if (!proxyIndex.isValid()) {
        return;
    }
    const QModelIndex sourceIndex = m_proxy->mapToSource(proxyIndex);
    if (!sourceIndex.isValid()) {
        return;
    }
    const QRect rect = m_table->visualRect(proxyIndex);
    const double anchor = m_table->mapTo(m_detail->parentWidget(), rect.center()).x();
    m_detail->showRecord(m_model->record(sourceIndex.row()), sourceIndex.row(), anchor, true);
    refreshColumnGeometry();
}

void SyncPage::selectRows(const QVector<int>& proxyRows) {
    m_table->clearSelection();
    for (int row : proxyRows) {
        const QModelIndex index = m_proxy->index(row, 0);
        if (index.isValid()) {
            m_table->selectionModel()->select(index,
                                              QItemSelectionModel::Select |
                                                  QItemSelectionModel::Rows);
        }
    }
    if (!proxyRows.isEmpty()) {
        m_table->scrollTo(m_proxy->index(proxyRows.first(), 0));
    }
}

void SyncPage::applyDecisionToSelection(DecisionChoice choice) {
    const QModelIndexList selected = m_table->selectionModel()->selectedRows();
    QVector<int> rows;
    rows.reserve(selected.size());
    QStringList paths;
    for (const QModelIndex& index : selected) {
        const QModelIndex source = m_proxy->mapToSource(index);
        if (source.isValid()) {
            rows.append(source.row());
            paths.append(m_model->record(source.row()).path);
        }
    }
    const int applied = applyBatchDecision(rows, choice);
    if (applied == 0 && !paths.isEmpty()) {
        // Without a live preview the rows still show the choice the user made, so
        // the interaction is never silently ignored.
        m_model->setDecisions(rows, choice);
        refreshSummary();
    }
    refreshShownDetail();
}

void SyncPage::setDemoData(bool enabled) {
    if (!enabled) {
        m_demoMode = false;
        m_model->clearRecords();
        m_detail->closePanel(false);
        m_statusFilter->setCurrentIndex(0);
        m_directionFilter->setCurrentIndex(0);
        m_searchEdit->clear();
        applyFilters();
        return;
    }
    m_demoMode = true;
    m_model->setRecords(demo::makeRecords(demo::kDefaultRecordCount));
    m_statusFilter->setCurrentIndex(0);
    m_directionFilter->setCurrentIndex(0);
    m_searchEdit->clear();
    applyFilters();
    if (m_detail->isOpen()) {
        m_detail->closePanel(false);
    }
}

}  // namespace stsync::desktop
