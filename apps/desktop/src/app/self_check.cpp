#include "app/self_check.hpp"

#include <QApplication>
#include <atomic>
#include <QComboBox>
#include <QGuiApplication>
#include <QPixmap>
#include <QScreen>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QProcess>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTableView>
#include <QTcpServer>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QTextCursor>
#include <QShortcut>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <optional>

#include "app/settings.hpp"
#include "app/spring.hpp"
#include "app/theme.hpp"
#include "engine/toolchain.hpp"
#include "engine/transaction.hpp"
#include "engine/profile_store.hpp"
#include "main_window.hpp"
#include "onboarding/setup_dialog.hpp"
#include "pages/install_page.hpp"
#include "pages/logs_page.hpp"
#include "pages/sync_page.hpp"
#include "pages/legacy_receive_dialog.hpp"
#include "pages/native_connection_dialog.hpp"
#include "runtime/sync_controller.hpp"
#include "runtime/install_controller.hpp"
#include "runtime/verification_policy.hpp"
#include "runtime/service_probe.hpp"
#include "runtime/native_discovery.hpp"
#include "runtime/legacy_http_client.hpp"
#include "runtime/tavern_runner.hpp"
#include "sync/diff_model.hpp"
#include "sync/demo_data.hpp"
#include "widgets/primitives.hpp"

using stsync::core::DecisionChoice;

namespace stsync::desktop {
namespace {

// Runs the event loop for a while so timers and springs advance.
void pump(int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(2);
    }
}

// Captures the real top-level window (frame included). The widget render is only
// the fallback for windows the platform does not let us grab.
QPixmap captureWindow(QWidget* target) {
    QPixmap shot;
    QScreen* screen = target->screen() != nullptr ? target->screen() : QGuiApplication::primaryScreen();
    if (screen != nullptr && target->winId() != 0) {
        shot = screen->grabWindow(target->winId());
    }
    if (shot.isNull()) {
        shot = target->grab();
    }
    return shot;
}

void sendMouse(QWidget* widget, QEvent::Type type, const QPointF& local) {
    const QPointF global = widget->mapToGlobal(local);
    QMouseEvent event(type, local, global, Qt::LeftButton,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                      Qt::NoModifier);
    QApplication::sendEvent(widget, &event);
}

// Absolute path of a file below the repository's build/evidence tree.
//
// The self check runs both from the repository root and from the build tree under
// ctest, and a relative path would silently write the evidence somewhere else in
// the second case. The repository is recognised by its preset file together with
// the source directories, which a build directory does not have, so the
// screenshots always land in the documented location.
QString evidence_path(const QString& relative) {
    const auto is_repository_root = [](const std::filesystem::path& candidate) {
        std::error_code code;
        return std::filesystem::exists(candidate / "CMakePresets.json", code) &&
               std::filesystem::is_directory(candidate / "core", code) &&
               std::filesystem::is_directory(candidate / "apps", code);
    };

    std::error_code code;
    std::filesystem::path candidate = std::filesystem::current_path(code);
    for (int level = 0; level < 6 && !code; ++level) {
        if (is_repository_root(candidate)) {
            return QDir(QString::fromStdString(path_to_utf8(candidate))).filePath(relative);
        }
        if (!candidate.has_parent_path()) {
            break;
        }
        candidate = candidate.parent_path();
    }
    return QDir(QDir::currentPath()).filePath(relative);
}

struct Recorder {
    SelfCheckReport report;

    void check(bool condition, const QString& label, const QString& detail = QString()) {
        if (condition) {
            ++report.passed;
            report.lines.append(QStringLiteral("[通过] %1%2").arg(
                label, detail.isEmpty() ? QString() : QStringLiteral(" — %1").arg(detail)));
        } else {
            ++report.failed;
            report.lines.append(QStringLiteral("[失败] %1%2").arg(
                label, detail.isEmpty() ? QString() : QStringLiteral(" — %1").arg(detail)));
        }
    }
};

}  // namespace

QString SelfCheckReport::toText() const {
    QString text;
    for (const QString& line : lines) {
        text += line;
        text += QLatin1Char('\n');
    }
    text += QStringLiteral("\n合计：通过 %1 项，失败 %2 项\n").arg(passed).arg(failed);
    return text;
}

SelfCheckReport runSelfCheck(MainWindow* window, bool withDemoData) {
    Recorder recorder;
    Theme& theme = Theme::instance();
    AppSettings& settings = AppSettings::instance();

    if (window == nullptr) {
        recorder.check(false, QStringLiteral("窗口已创建"));
        return recorder.report;
    }
    // A reset may move or remove a row while its detail is still visible.
    // Decisions must bind to the displayed path, never its previous row number.
    {
        SyncPage probe;
        DiffRecord a;
        a.path = QStringLiteral("characters/one/Same.png");
        a.action = stsync::core::SyncAction::kConflictContent;
        a.requiresDecision = true;
        DiffRecord b = a;
        b.path = QStringLiteral("characters/two/Same.png");
        probe.model()->setRecords({a, b});
        probe.detailPanel()->showRecord(probe.model()->record(0), 0, 0.0, false);
        probe.model()->setRecords({b, a});
        const bool rebound = probe.detailPanel()->isRecordShown() &&
            probe.detailPanel()->record().path == a.path && probe.detailPanel()->sourceRow() == 1;
        probe.detailPanel()->decisionRequested(a.path, DecisionChoice::kKeepLocal);
        const bool correctTarget = probe.model()->record(0).decision == DecisionChoice::kUnresolved &&
            probe.model()->record(1).decision == DecisionChoice::kKeepLocal;
        const QString tooltip = probe.model()->data(probe.model()->index(0, 0), Qt::ToolTipRole).toString();
        probe.model()->setRecords({b});
        const bool dismissed = !probe.detailPanel()->isRecordShown() && probe.detailPanel()->sourceRow() == -1;
        probe.detailPanel()->decisionRequested(a.path, DecisionChoice::kKeepRemote);
        const bool staleIgnored = probe.model()->record(0).decision == DecisionChoice::kUnresolved;
        probe.detailPanel()->showRecord(probe.model()->record(0), 0, 0.0, false);
        probe.model()->setRecords({b, b});
        recorder.check(rebound && correctTarget && dismissed && staleIgnored &&
                           !probe.detailPanel()->isRecordShown() && tooltip.contains(b.path),
            QStringLiteral("详情按稳定路径裁决：重排仍指向原项、消失或歧义关闭、同名可核对位置"));
    }
    {
        SyncItem item;
        item.path = "characters/original-file.png";
        item.local_summary = {true, "角色名：<img src=untrusted>", "未展示正文。"};
        item.remote_summary = {true, "角色名：Different", "关联未核验。"};
        DiffTableModel summaryModel;
        summaryModel.setRecords({record_from_session_item(item)});
        const auto& record = summaryModel.record(0);
        const QString label = summaryModel.data(summaryModel.index(0, 0)).toString();
        const QString tip = summaryModel.data(summaryModel.index(0, 0), Qt::ToolTipRole).toString();
        SyncDetailPanel panel;
        panel.showRecord(record, 0, 0.0, false);
        bool plainMetadata = false;
        for (const auto* text : panel.findChildren<QLabel*>()) {
            if (text->text().contains(QStringLiteral("<img src=untrusted>"))) {
                plainMetadata = true;
                if (text->textFormat() != Qt::PlainText) { plainMetadata = false; break; }
            }
        }
        recorder.check(record.path == QStringLiteral("characters/original-file.png") &&
            record.displayName == QStringLiteral("original-file.png") &&
            label.contains(QStringLiteral("本机")) && label.contains(QStringLiteral("另一端")) &&
            tip.contains(QStringLiteral("&lt;img")) && !tip.contains(QStringLiteral("<img")) && plainMetadata,
            QStringLiteral("对象摘要保留原始路径与文件名，双端名称分别显示，元数据不解释为富文本"));
        panel.closePanel(false);
    }
    if (verification::is_offline()) {
        const QString root = qEnvironmentVariable("STSYNC_OFFLINE_TEST_ROOT");
        const QString expected = QDir(root).filePath(QStringLiteral("profile.json"));
        QFile audit(QDir(root).filePath(QStringLiteral("bootstrap.json")));
        const bool readable = audit.open(QIODevice::ReadOnly);
        const auto bootstrap = readable ? QJsonDocument::fromJson(audit.readAll()).object() : QJsonObject{};
        recorder.check(!root.isEmpty() && window->profileFile() == expected &&
                           bootstrap.value("profile").toString() == expected &&
                           bootstrap.value("networkDisabledBeforeWindow").toBool() &&
                           !bootstrap.value("profileExistedBeforeWindow").toBool() &&
                           window->profile().data_space_root.empty(),
                       QStringLiteral("离线启动：首次档案加载使用全新显式路径，策略先于主窗口启用"), root);
        NativeDiscovery discovery;
        const auto blockedBefore = verification::denied_network.load();
        LegacyHttpClient client(QUrl(QStringLiteral("http://203.0.113.1:9")));
        const bool discoveryRefused = !discovery.start();
        const auto http = client.inspect(QString(), QByteArray(), "offline-fixture");
        const auto port = probe_port(9, 1);
        const auto probe = probe_http("http://203.0.113.1:9/", 1);
        recorder.check(discoveryRefused && !http.ok && port.state == PortState::kUnknown &&
                           !probe.reachable && verification::denied_network.load() >= blockedBefore + 4,
                       QStringLiteral("离线策略：发现、HTTP、端口及服务探测在套接字操作前被拒绝"));
        ProcessStartRequest processRequest;
#ifdef Q_OS_WIN
        processRequest.executable = path_from_utf8(QDir(qEnvironmentVariable("SystemRoot"))
            .filePath(QStringLiteral("System32/cmd.exe")).toStdString());
        processRequest.arguments = {"/d", "/c", "exit", "/b", "0"};
#else
        processRequest.executable = "/bin/sh";
        processRequest.arguments = {"-c", "exit 0"};
#endif
        Command command;
        command.executable = processRequest.executable;
        command.arguments = processRequest.arguments;
        const auto deniedBefore = verification::denied_process.load();
        const auto captured = run_command_capture(command);
        const auto started = start_process(processRequest);
        const auto processCaptured = run_process_capture(processRequest);
        recorder.check(std::filesystem::is_regular_file(processRequest.executable) &&
                           !captured.started && !captured.ok() && !started.ok() &&
                           !processCaptured.started && !processCaptured.ok() &&
                           verification::denied_process.load() == deniedBefore + 3,
                       QStringLiteral("离线策略：有效命令的三个进程入口均在创建前被拒绝"));
    }
    pump(120);

    // 1. Pages and the context toolbar.
    const QVector<QString> expectedTitles{QStringLiteral("我的酒馆"), QStringLiteral("安装与更新"),
                                          QStringLiteral("设备与同步"), QStringLiteral("应用设置"),
                                          QStringLiteral("运行记录")};
    bool pagesOk = window->pageCount() == expectedTitles.size();
    QString pageDetail;
    for (int i = 0; i < window->pageCount(); ++i) {
        window->switchToPage(i, false);
        pump(20);
        const bool indexOk = window->pageStack()->currentIndex() == i;
        const QString title = window->toolbar()->titleText();
        const bool titleOk = i < expectedTitles.size() && title == expectedTitles.at(i);
        const bool actionOk = window->toolbar()->primaryActionCount() == 1;
        if (!(indexOk && titleOk && actionOk)) {
            pagesOk = false;
            pageDetail += QStringLiteral("第%1页(index=%2,title=%3,action=%4) ")
                              .arg(i + 1)
                              .arg(indexOk)
                              .arg(title)
                              .arg(actionOk);
        }
    }
    recorder.check(pagesOk, QStringLiteral("五个页面可切换且标题与主操作始终可见"), pageDetail);
    window->switchToPage(0, true);
    recorder.check(window->pageAt(0)->graphicsEffect() == nullptr &&
                       window->toolbar()->graphicsEffect() == nullptr &&
                       (Theme::instance().reduceMotion() || window->toolbar()->titleSurface()->graphicsEffect() != nullptr),
                   QStringLiteral("页面切换：正文与操作不做整树透明重绘，过渡仅用于标题"));

    // 1b. Header structure: exactly one primary action, global tools carried by
    // labeled text buttons, and no unlabeled icon button left in the chrome.
    bool labeledTools = window->toolbar()->globalToolsVisible();
    QStringList unlabeledChrome;
    for (auto* button : window->toolbar()->findChildren<Button*>()) {
        if (button->isVisible() && button->text().trimmed().isEmpty()) {
            unlabeledChrome.append(button->accessibleName().isEmpty()
                                       ? QStringLiteral("(no-name)")
                                       : button->accessibleName());
        }
    }
    const bool entryStates =
        window->toolbar()->findChild<Button*>(QStringLiteral("previewDataEntry")) != nullptr &&
        window->toolbar()->findChild<Button*>(QStringLiteral("moreToolsEntry")) != nullptr;
    recorder.check(labeledTools && entryStates && unlabeledChrome.isEmpty(),
                   QStringLiteral("页头：唯一主操作，次要工具均有可见文字"),
                   unlabeledChrome.isEmpty()
                       ? QStringLiteral("无未标记图标按钮")
                       : QStringLiteral("无文字按钮：%1").arg(unlabeledChrome.join(QStringLiteral("; "))));

    // 2. Keyboard navigation inside the sidebar.
    window->sidebar()->setFocus(Qt::OtherFocusReason);
    window->sidebar()->setCurrentIndex(0);
    const int before = window->sidebar()->currentIndex();
    QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QApplication::sendEvent(window->sidebar(), &down);
    pump(30);
    recorder.check(window->sidebar()->currentIndex() == before + 1,
                   QStringLiteral("键盘导航：方向键切换导航项"),
                   QStringLiteral("index %1 -> %2").arg(before).arg(window->sidebar()->currentIndex()));

    // 3. Light and dark themes.
    theme.apply(ThemeMode::kLight, MotionOverride::kOff, TransparencyOverride::kOff, 1.0);
    const QColor lightWindow = theme.tokens().window;
    const QColor lightSurface = theme.tokens().surface;
    const bool lightDark = theme.isDark();
    theme.apply(ThemeMode::kDark, MotionOverride::kOff, TransparencyOverride::kOff, 1.0);
    const QColor darkWindow = theme.tokens().window;
    pump(40);
    recorder.check(!lightDark && theme.isDark() && lightWindow != darkWindow &&
                       lightSurface != theme.tokens().surface,
                   QStringLiteral("浅色与深色主题可切换且令牌随之变化"),
                   QStringLiteral("light=%1 dark=%2")
                       .arg(lightWindow.name(), darkWindow.name()));

    // 4. Text scaling drives layout metrics.
    theme.apply(ThemeMode::kLight, MotionOverride::kOff, TransparencyOverride::kOff, 1.0);
    const int base = theme.scaled(24.0);
    theme.apply(ThemeMode::kLight, MotionOverride::kOff, TransparencyOverride::kOff, 1.5);
    const int large = theme.scaled(24.0);
    const int baseRow = theme.scaled(theme.tokens().rowHeight);
    recorder.check(large > base && baseRow > 0,
                   QStringLiteral("文字缩放自适应（间距与行高按比例变化）"),
                   QStringLiteral("24 -> %1, 行高 %2").arg(large).arg(baseRow));
    // A paired-device label and the normal scope explanation must not force
    // the connection actions past the viewport at large text sizes.
    {
        const QSize previousSize = window->size();
        auto* device = window->findChild<StatusPill*>(QStringLiteral("syncDeviceChip"));
        auto* scope = window->findChild<StatusPill*>(QStringLiteral("syncScopeChip"));
        auto* viewport = window->findChild<QScrollArea*>(QStringLiteral("syncLeftScroll"));
        const QString oldDevice = device ? device->text() : QString();
        const QString oldScope = scope ? scope->text() : QString();
        const auto oldDeviceTone = device ? device->tone() : StatusPill::Tone::kNeutral;
        const auto oldScopeTone = scope ? scope->tone() : StatusPill::Tone::kNeutral;
        bool contained = device && scope && viewport;
        QString details;
        window->showPageByKey(QStringLiteral("sync"));
        auto* page = window->syncPage();
        auto* entry = page->findChild<Button*>(QStringLiteral("syncOpenComparison"));
        auto* back = page->findChild<Button*>(QStringLiteral("syncComparisonBack"));
        auto* home = page->findChild<QWidget*>(QStringLiteral("syncHomeView"));
        auto* legacyEntry = page->findChild<Button*>(QStringLiteral("syncOpenLegacy"));
        auto* legacyBack = page->findChild<Button*>(QStringLiteral("syncLegacyBack"));
        const bool startsOnHome = home && home->isVisible() && viewport && !viewport->isVisible();
        if (entry) entry->click();
        const bool opensComparison = back && back->isVisible() && viewport && viewport->isVisible();
        if (back) back->click();
        const bool returnsToHome = entry && entry->isVisible() && entry->hasFocus();
        if (legacyEntry) legacyEntry->click();
        const bool opensCompatibility = legacyBack && legacyBack->isVisible() && home && !home->isVisible();
        if (legacyBack) legacyBack->click();
        recorder.check(startsOnHome && opensComparison && returnsToHome &&
                       opensCompatibility && legacyEntry && legacyEntry->hasFocus(),
                       QStringLiteral("设备与同步默认打开主页，次级页面可返回并恢复焦点"));
        page->showDirectoryComparison();
        window->resize(1200, 800);
        for (const auto mode : {ThemeMode::kLight, ThemeMode::kDark}) {
            theme.apply(mode, MotionOverride::kOn, TransparencyOverride::kOff, 1.5);
            if (device) device->setStatus(Icon::kDevice, QStringLiteral("23049rad8c · st-sync"), StatusPill::Tone::kSuccess);
            if (scope) scope->setStatus(Icon::kFolder, QStringLiteral("在设备窗口中选择共享内容"), StatusPill::Tone::kInfo);
            pump(160);
            if (contained) {
                const auto controls = device->parentWidget()->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly);
                for (auto* control : controls) {
                    const auto position = control->mapTo(viewport->viewport(), QPoint());
                    const bool fits = position.x() >= 0 &&
                        position.x() + control->width() <= viewport->viewport()->width() &&
                        control->width() >= control->minimumSizeHint().width();
                    if (!fits) details += control->objectName() + QStringLiteral(" x=%1 width=%2 viewport=%3; ")
                        .arg(position.x()).arg(control->width()).arg(viewport->viewport()->width());
                    contained = contained && fits;
                }
            }
            if (verification::is_offline()) {
                const auto image = QDir(qEnvironmentVariable("STSYNC_OFFLINE_TEST_ROOT")).filePath(
                    mode == ThemeMode::kLight ? QStringLiteral("sync-summary-light-150.png") : QStringLiteral("sync-summary-dark-150.png"));
                contained = window->grab().save(image) && contained;
            }
        }
        recorder.check(contained, QStringLiteral("同步范围：已配对长标签在深浅色150%字号下不挤出连接操作"), details);
        if (device) device->setStatus(Icon::kDevice, oldDevice, oldDeviceTone);
        if (scope) scope->setStatus(Icon::kFolder, oldScope, oldScopeTone);
        window->resize(previousSize);
    }
    theme.apply(ThemeMode::kLight, MotionOverride::kOff, TransparencyOverride::kOff, 1.0);

    // 5. Reduced motion switches to a direct change.
    theme.apply(ThemeMode::kLight, MotionOverride::kOn, TransparencyOverride::kOff, 1.0);
    SpringAnimator spring;
    spring.setImmediate(theme.reduceMotion());
    spring.setResponse(0.35);
    spring.animateTo(1.0);
    const double immediateValue = spring.value();
    recorder.check(theme.reduceMotion() && qFuzzyCompare(immediateValue + 1.0, 2.0),
                   QStringLiteral("减少动态时改为直接切换"),
                   QStringLiteral("reduceMotion=%1 value=%2")
                       .arg(theme.reduceMotion())
                       .arg(immediateValue));
    theme.apply(ThemeMode::kLight, MotionOverride::kOff, TransparencyOverride::kOff, 1.0);
    recorder.check(!theme.reduceMotion(), QStringLiteral("减少动态可关闭（恢复完整动效）"));

    // 6. Preview data set and its effect on the table.
    SyncPage* syncPage = window->syncPage();
    if (withDemoData) {
        QElapsedTimer loadTimer;
        loadTimer.start();
        window->loadDemoData(true);
        pump(60);
        const qint64 loadMs = loadTimer.elapsed();
        const int total = syncPage->model()->recordCount();
        recorder.check(total == demo::kDefaultRecordCount,
                       QStringLiteral("预览数据入口独立（%1 条模拟差异）").arg(demo::kDefaultRecordCount),
                       QStringLiteral("rowCount=%1, 载入 %2 ms").arg(total).arg(loadMs));

        DiffFilterProxy* proxy = syncPage->proxy();
        proxy->setActionFilter(DiffTableModel::kFilterAll);
        proxy->setSearchText(QString());
        const int all = proxy->rowCount();
        proxy->setSearchText(QStringLiteral("角色卡"));
        const int searched = proxy->rowCount();
        recorder.check(all == total && searched > 0 && searched < total,
                       QStringLiteral("路径筛选在大列表上生效"),
                       QStringLiteral("全部 %1，命中 %2").arg(all).arg(searched));

        proxy->setSearchText(QString());
        proxy->setActionFilter(DiffTableModel::kFilterPending);
        bool allPending = true;
        int sampled = 0;
        for (int row = 0; row < proxy->rowCount() && row < 400; ++row) {
            const QModelIndex source = proxy->mapToSource(proxy->index(row, 0));
            if (!source.isValid()) {
                allPending = false;
                break;
            }
            const DiffRecord& record = syncPage->model()->record(source.row());
            ++sampled;
            if (!isConflictAction(record.action) || record.decision != DecisionChoice::kUnresolved) {
                allPending = false;
            }
        }
        recorder.check(sampled > 0 && allPending,
                       QStringLiteral("状态筛选：待裁决只包含未裁决冲突"),
                       QStringLiteral("抽样 %1 行").arg(sampled));
        proxy->setActionFilter(DiffTableModel::kFilterAll);

        // 7. Interruptible detail spring: retarget mid-flight from the live value.
        syncPage->selectRows({0});
        syncPage->openDetailForProxyRow(0);
        pump(70);
        SyncDetailPanel* panel = syncPage->detailPanel();
        const double midFlight = panel->progress();
        recorder.check(midFlight > 0.0 && midFlight < 0.999,
                       QStringLiteral("文件详情区由来源区域展开（弹簧在途）"),
                       QStringLiteral("progress=%1").arg(midFlight, 0, 'f', 3));
        panel->closePanel(true);
        // Retargeting keeps the velocity that is already on screen: the value
        // must continue from where it is (no teleport) and settle on the new
        // target. A brief continuation in the old direction is expected.
        const double rightAfter = panel->progress();
        const bool noJump = qAbs(rightAfter - midFlight) < 1e-6;
        double last = rightAfter;
        double maxStep = 0.0;
        for (int i = 0; i < 70 && panel->isOpen(); ++i) {
            pump(10);
            const double value = panel->progress();
            maxStep = std::max(maxStep, qAbs(value - last));
            last = value;
        }
        recorder.check(noJump && maxStep < 0.10 && last < 0.02,
                       QStringLiteral("动效可从当前显示值重新定向（无跳变、速度连续、可打断）"),
                       QStringLiteral("起 %1 → 末 %2，单步最大变化 %3")
                           .arg(midFlight, 0, 'f', 3)
                           .arg(last, 0, 'f', 3)
                           .arg(maxStep, 0, 'f', 3));
        pump(120);
    } else {
        recorder.check(!syncPage->demoLoaded(),
                       QStringLiteral("未载入预览数据时同步页只展示业务状态占位"));
    }

    // 8. Press feedback: instant on press, animated out on cancel.
    Button probe(QString(), window);
    probe.setVariant(Button::Variant::kSecondary);
    probe.setText(QStringLiteral("自检按钮"));
    probe.resize(probe.sizeHint());
    sendMouse(&probe, QEvent::MouseButtonPress, QPointF(6.0, 6.0));
    const double pressedAmount = probe.pressAmount();
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&probe, &leave);
    pump(260);
    const double releasedAmount = probe.pressAmount();
    recorder.check(pressedAmount > 0.99 && releasedAmount < 0.05,
                   QStringLiteral("按下即时反馈、移出可取消、释放 80-120ms 淡出"),
                   QStringLiteral("press=%1 -> %2").arg(pressedAmount, 0, 'f', 2)
                       .arg(releasedAmount, 0, 'f', 2));

    // 9. Hover feedback is animated, not instant.
    Button hoverProbe(QString(), window);
    hoverProbe.setText(QStringLiteral("悬停"));
    hoverProbe.resize(hoverProbe.sizeHint());
    QEvent enter(QEvent::Enter);
    QApplication::sendEvent(&hoverProbe, &enter);
    pump(20);
    const double hoverEarly = hoverProbe.hoverAmount();
    pump(260);
    const double hoverSettled = hoverProbe.hoverAmount();
    recorder.check(hoverEarly >= 0.0 && hoverEarly < 0.9 && hoverSettled > 0.9,
                   QStringLiteral("悬停反馈 100-140ms 渐进"),
                   QStringLiteral("%1 -> %2").arg(hoverEarly, 0, 'f', 2).arg(hoverSettled, 0, 'f', 2));

    // 10. Task area: expand, task entry, cancel entry.
    window->enqueuePreviewTask(QStringLiteral("self-check-task"),
                               QStringLiteral("自检任务 · 扫描差异"),
                               QStringLiteral("样机任务：阶段与结果在任务区可见"));
    pump(150);
    const bool hasTask = window->taskCenter()->taskCount() > 0;
    const bool summaryOk = window->taskCenter()->summaryText().contains(QStringLiteral("任务"));
    window->taskCenter()->setExpanded(true);
    pump(420);
    const bool expanded = window->taskCenter()->isExpanded();
    const int expandedHeight = window->taskCenter()->height();
    const QWidget* contentArea = window->pageStack();
    const int contentHeight = window->taskCenter()->parentWidget() != nullptr
                                  ? window->taskCenter()->parentWidget()->height()
                                  : window->height();
    auto* toggle = window->taskCenter()->findChild<Button*>(QStringLiteral("taskCenterToggle"));
    const bool toggleLabel = toggle != nullptr && toggle->text() == QStringLiteral("收起");
    const bool persistedExpanded = AppSettings::instance().taskCenterExpanded();
    // The page stack must never be covered: both share the same column layout, so
    // the task area starts at or below the stack's bottom edge.
    const bool stackAboveTasks =
        contentArea != nullptr &&
        contentArea->mapTo(window->taskCenter()->parentWidget(), QPoint(0, contentArea->height())).y() <=
            window->taskCenter()->geometry().top() + 1;
    window->taskCenter()->setExpanded(false);
    pump(420);
    const int collapsedHeight = window->taskCenter()->height();
    const bool collapsedToggle = toggle != nullptr && toggle->text() == QStringLiteral("展开");
    const bool persistedCollapsed = !AppSettings::instance().taskCenterExpanded();
    const int allowedHeight = qMax(collapsedHeight, contentHeight / 3) + 1;
    recorder.check(hasTask && summaryOk && expanded && expandedHeight > collapsedHeight &&
                       expandedHeight <= allowedHeight && stackAboveTasks && toggleLabel &&
                       collapsedToggle && persistedExpanded && persistedCollapsed,
                   QStringLiteral("任务区：默认折叠摘要、展开不超过内容区 1/3、不遮挡内容并可记住状态"),
                   QStringLiteral("展开 %1 px / 内容区 %2 px，收起 %3 px，按钮 %4/%5，记忆 %6/%7")
                       .arg(expandedHeight)
                       .arg(contentHeight)
                       .arg(collapsedHeight)
                       .arg(toggleLabel)
                       .arg(collapsedToggle)
                       .arg(persistedExpanded)
                       .arg(persistedCollapsed));

    // 11. Menu: it must appear, and the reveal must stay inside its budget.
    SpringMenu menu(window);
    menu.addAction(QStringLiteral("预览动作"));
    QElapsedTimer menuClock;
    menuClock.start();
    menu.popup(window->mapToGlobal(QPoint(12, 12)));
    double lowestOpacity = 1.0;
    qint64 settledMs = -1;
    while (menuClock.elapsed() < 450) {
        pump(10);
        if (!menu.isVisible()) {
            continue;
        }
        const double opacity = menu.windowOpacity();
        lowestOpacity = std::min(lowestOpacity, opacity);
        if (settledMs < 0 && opacity > 0.99 && !menu.revealRunning()) {
            settledMs = menuClock.elapsed();
        }
    }
    const bool menuShown = menu.isVisible();
    const bool menuSettled = settledMs >= 0 && menu.windowOpacity() > 0.99;
    // Two acceptable outcomes: the fade was observable and finished, or the
    // blocked-clock rule showed the menu in full straight away. The budget is
    // generous here because this check pumps the event loop recursively while a
    // popup holds input, which slows timer delivery; the same reveal measured
    // from the application event loop is recorded in menu-probe.txt.
    const bool insideBudget = lowestOpacity > 0.98 || (settledMs >= 0 && settledMs <= 400);
    menu.hide();
    recorder.check(menuShown && menuSettled && insideBudget,
                   QStringLiteral("菜单渐显：弹出可见、从不可见到完全可见"),
                   QStringLiteral("显示=%1 最低不透明度=%2 落定=%3 ms（预算内=%4；本检查循环下计时器偏慢）")
                       .arg(menuShown)
                       .arg(lowestOpacity, 0, 'f', 2)
                       .arg(settledMs)
                       .arg(insideBudget));

    // 13. Decision column semantics on a deterministic record set: a row that
    // cannot be decided shows a placeholder instead of "待裁决".
    DiffTableModel* model = syncPage->model();
    QVector<DiffRecord> probeRecords;
    {
        DiffRecord identical;
        identical.path = QStringLiteral(
            "public/scripts/extensions/third-party/SillyTavern-Archive/📦 备份/index.js");
        identical.action = stsync::core::SyncAction::kConfirmIdentical;
        identical.direction = stsync::core::SyncDirection::kNone;
        identical.executable = true;
        probeRecords.append(identical);

        DiffRecord push;
        push.path = QStringLiteral("public/scripts/extensions/third-party/角色卡助手/dist/bundle.js");
        push.action = stsync::core::SyncAction::kCopyLocalToRemote;
        push.direction = stsync::core::SyncDirection::kToRemote;
        push.executable = true;
        probeRecords.append(push);

        DiffRecord pull;
        pull.path = QStringLiteral("data/default-user/settings.json");
        pull.action = stsync::core::SyncAction::kCopyRemoteToLocal;
        pull.direction = stsync::core::SyncDirection::kToLocal;
        pull.executable = true;
        probeRecords.append(pull);

        DiffRecord removal;
        removal.path = QStringLiteral("data/default-user/characters/旧版存档/backup.png");
        removal.action = stsync::core::SyncAction::kPropagateDeleteToLocal;
        removal.direction = stsync::core::SyncDirection::kToLocal;
        removal.executable = true;
        probeRecords.append(removal);

        DiffRecord conflict;
        conflict.path = QStringLiteral("data/default-user/worlds/世界书.json");
        conflict.action = stsync::core::SyncAction::kConflictContent;
        conflict.direction = stsync::core::SyncDirection::kBoth;
        conflict.requiresDecision = true;
        conflict.decision = DecisionChoice::kUnresolved;
        probeRecords.append(conflict);

        DiffRecord deferred = removal;
        deferred.path = QStringLiteral("data/default-user/characters/暂缓删除.png");
        deferred.decision = DecisionChoice::kSkip;
        deferred.executable = false;
        probeRecords.append(deferred);
    }
    model->setRecords(probeRecords);
    window->showPageByKey(QStringLiteral("sync"));
    pump(200);

    const auto tableDecisionText = [model](int row) {
        return model->data(model->index(row, DiffTableModel::kDecision), Qt::DisplayRole).toString();
    };
    const QString dash = QStringLiteral("—");
    const bool plainRowsDash = tableDecisionText(0) == dash && tableDecisionText(1) == dash &&
                               tableDecisionText(2) == dash;
    const bool deletionExplicit = tableDecisionText(3) == QStringLiteral("将删除本机副本（先回收）") &&
                                  tableDecisionText(5) == QStringLiteral("暂缓，不推进共识");
    const bool conflictPending = tableDecisionText(4) == QStringLiteral("待裁决");
    // A bulk decision must not turn an undecidable row into a decided one.
    model->setDecisions({0, 1}, DecisionChoice::kKeepLocal);
    const bool bulkIgnored = tableDecisionText(0) == dash && tableDecisionText(1) == dash;
    model->setDecision(4, DecisionChoice::kKeepLocal);
    const bool decidedShown = tableDecisionText(4) == QStringLiteral("保留本机");
    recorder.check(plainRowsDash && deletionExplicit && conflictPending && bulkIgnored && decidedShown,
                   QStringLiteral("裁决列语义：普通行显示「—」，删除明确区分暂缓与先回收，冲突显示裁决"),
                   QStringLiteral("一致/推送/拉取=%1 冲突=%2 批量不改写非冲突行=%3 已裁决=%4 删除语义=%5")
                       .arg(plainRowsDash)
                       .arg(conflictPending)
                       .arg(bulkIgnored)
                       .arg(decidedShown)
                       .arg(deletionExplicit));

    // 13b. The detail panel must describe the selected row exactly like the
    // table column does, including explicit deletion and deferred-copy states
    // as well as the ordinary placeholder and conflict decisions.
    {
        QVector<DiffRecord> panelProbes;
        DiffRecord plain;
        plain.path = QStringLiteral("data/default-user/characters/旧版存档/backup.png");
        plain.action = stsync::core::SyncAction::kPropagateDeleteToLocal;
        plain.direction = stsync::core::SyncDirection::kToLocal;
        plain.executable = true;
        panelProbes.append(plain);

        DiffRecord pending;
        pending.path = QStringLiteral("data/default-user/worlds/世界书.json");
        pending.action = stsync::core::SyncAction::kConflictContent;
        pending.direction = stsync::core::SyncDirection::kBoth;
        pending.requiresDecision = true;
        panelProbes.append(pending);

        DiffRecord decided = pending;
        decided.path = QStringLiteral("data/default-user/worlds/角色设定.json");
        decided.decision = DecisionChoice::kKeepLocal;
        panelProbes.append(decided);

        DiffRecord unchanged;
        unchanged.path = QStringLiteral("data/default-user/worlds/一致.json");
        panelProbes.append(unchanged);
        DiffRecord deferred = plain;
        deferred.path = QStringLiteral("data/default-user/characters/暂缓删除.png");
        deferred.decision = DecisionChoice::kSkip;
        deferred.executable = false;
        panelProbes.append(deferred);

        model->setRecords(panelProbes);
        pump(120);
        bool agree = true;
        bool panelShows = true;
        bool coversStates = false;
        QStringList shown;
        QSet<QString> states;
        for (int row = 0; row < panelProbes.size(); ++row) {
            syncPage->openDetailForProxyRow(row);
            pump(160);
            const QString panelValue = syncPage->detailPanel()->shownDecisionText();
            const DiffRecord& shownRecord = syncPage->detailPanel()->record();
            // The shared function is the reference: table column, accessible
            // text and panel must all agree with it for the shown record.
            const QString sharedValue = stsync::desktop::decisionText(shownRecord);
            const QAbstractItemModel* shownModel = syncPage->tableView()->model();
            const QString tableValue =
                shownModel->data(shownModel->index(row, DiffTableModel::kDecision),
                                 Qt::DisplayRole)
                    .toString();
            panelShows = panelShows && syncPage->detailPanel()->isRecordShown();
            shown.append(QStringLiteral("%1=%2").arg(row).arg(panelValue));
            states.insert(panelValue);
            agree = agree && panelValue == tableValue && panelValue == sharedValue;
        }
        coversStates = states.contains(QStringLiteral("—")) &&
                       states.contains(QStringLiteral("待裁决")) &&
                       states.contains(QStringLiteral("保留本机")) &&
                       states.contains(QStringLiteral("将删除本机副本（先回收）")) &&
                       states.contains(QStringLiteral("暂缓，不推进共识"));
        syncPage->detailPanel()->closePanel(false);
        pump(80);
        model->setRecords(probeRecords);
        pump(60);
        recorder.check(agree && coversStates && panelShows,
                       QStringLiteral("详情面板与表格一致：普通、冲突、已裁决、删除确认和暂缓五种状态"),
                       QStringLiteral("%1 与表格一致=%2 覆盖五种状态=%3 面板已选中行=%4")
                           .arg(shown.join(QStringLiteral(" ")))
                           .arg(agree)
                           .arg(coversStates)
                           .arg(panelShows));
    }

    // 14. Path column keeps the leaf name at the default width.
    const Qt::TextElideMode elideMode = syncPage->tableView()->textElideMode();
    const int pathColumnWidth = syncPage->tableView()->columnWidth(DiffTableModel::kPath);
    const QString longPath = probeRecords.at(0).path;
    const QString leaf = longPath.section(QLatin1Char('/'), -1);
    const int textWidth = std::max(1, pathColumnWidth - theme.scaled(14.0));
    const QString rendered =
        QFontMetrics(theme.fontMono()).elidedText(longPath, elideMode, textWidth);
    recorder.check(elideMode == Qt::ElideMiddle && !leaf.isEmpty() && rendered.contains(leaf),
                   QStringLiteral("路径列中间省略：默认宽度下叶子名可见"),
                   QStringLiteral("省略模式=%1 列宽=%2 渲染=%3")
                       .arg(elideMode == Qt::ElideMiddle ? QStringLiteral("ElideMiddle")
                                                         : QStringLiteral("其他"))
                       .arg(pathColumnWidth)
                       .arg(rendered));

    // 15. Narrow layout: the filter bar wraps in whole blocks, so no control
    // overlaps another and the summary line is never clipped.
    window->resize(1024, 680);
    syncPage->openDetailForProxyRow(0);
    pump(420);
    auto* filterBar = syncPage->findChild<QWidget*>(QStringLiteral("syncFilterBar"));
    auto* statusFilter = syncPage->findChild<QWidget*>(QStringLiteral("syncFilterStatus"));
    auto* directionFilter = syncPage->findChild<QWidget*>(QStringLiteral("syncFilterDirection"));
    auto* searchFilter = syncPage->findChild<QWidget*>(QStringLiteral("syncFilterSearch"));
    auto* countLabel = syncPage->findChild<QLabel*>(QStringLiteral("syncFilterCount"));
    const QVector<QWidget*> filterWidgets{statusFilter, directionFilter, searchFilter, countLabel};
    bool noOverlap = filterBar != nullptr && filterWidgets.indexOf(nullptr) < 0;
    bool insideBar = noOverlap;
    if (noOverlap) {
        for (int i = 0; i < filterWidgets.size(); ++i) {
            for (int j = i + 1; j < filterWidgets.size(); ++j) {
                if (filterWidgets.at(i)->geometry().intersects(filterWidgets.at(j)->geometry())) {
                    noOverlap = false;
                }
            }
            if (!filterBar->rect().contains(filterWidgets.at(i)->geometry())) {
                insideBar = false;
            }
        }
    }
    bool countComplete = false;
    if (countLabel != nullptr) {
        const QFontMetrics metrics(countLabel->font());
        const int advance = metrics.horizontalAdvance(countLabel->text());
        countComplete = countLabel->width() >= advance ||
                        countLabel->height() >= 2 * metrics.height();
    }
    const int narrowWidth = syncPage->width();
    syncPage->detailPanel()->closePanel(false);
    window->resize(1200, 800);
    pump(80);
    recorder.check(noOverlap && insideBar && countComplete,
                   QStringLiteral("窄宽度下筛选行按整块换行：无重叠、无越界、计数完整"),
                   QStringLiteral("页面宽=%1 重叠=%2 越界=%3 计数完整=%4")
                       .arg(narrowWidth)
                       .arg(!noOverlap)
                       .arg(!insideBar)
                       .arg(countComplete));

    // 16. In-app high contrast: solid surfaces with explicit boundaries.
    const bool contrastBefore = settings.highContrastOverride();
    const double baselineAlpha = theme.tokens().materialAlpha;
    settings.setHighContrastOverride(true);
    pump(60);
    const bool contrastOn = theme.highContrast();
    const double contrastAlpha = theme.tokens().materialAlpha;
    const bool solidSurface = contrastAlpha >= 0.999;
    const bool explicitBorder = theme.tokens().border == theme.tokens().borderStrong;
    const int focusWidth = theme.tokens().focusRingWidth;
    settings.setHighContrastOverride(false);
    pump(60);
    const bool contrastOff = !theme.highContrast();
    settings.setHighContrastOverride(contrastBefore);
    recorder.check(contrastOn && contrastOff && solidSurface && explicitBorder && focusWidth >= 3,
                   QStringLiteral("高对比度开关：实色表面、明确边界、加粗焦点环"),
                   QStringLiteral("开关=%1/%2 不透明度 %3→%4 边界加粗=%5 焦点环=%6 px")
                       .arg(contrastOn)
                       .arg(contrastOff)
                       .arg(baselineAlpha, 0, 'f', 2)
                       .arg(contrastAlpha, 0, 'f', 2)
                       .arg(explicitBorder)
                       .arg(focusWidth));

    // 17. Shortcuts: navigation and the current page's primary action.
    QShortcut* navShortcut = nullptr;
    QShortcut* refreshShortcut = nullptr;
    for (QShortcut* candidate : window->findChildren<QShortcut*>()) {
        if (candidate->key() == QKeySequence(QStringLiteral("Ctrl+2"))) {
            navShortcut = candidate;
        } else if (candidate->key() == QKeySequence(QStringLiteral("Ctrl+R"))) {
            refreshShortcut = candidate;
        }
    }
    bool navShortcutWorks = false;
    if (navShortcut != nullptr && navShortcut->isEnabled()) {
        window->switchToPage(0, false);
        pump(40);
        navShortcut->activated();
        pump(60);
        navShortcutWorks = window->currentPageIndex() == 1;
    }
    bool refreshShortcutWorks = false;
    if (refreshShortcut != nullptr && refreshShortcut->isEnabled()) {
        window->showPageByKey(QStringLiteral("sync"));
        pump(60);
        // The sync page's primary action now runs the real preview. Without a
        // configured mapping it answers with the reason instead of doing nothing,
        // so the check asserts that the shortcut reached the action and that the
        // page published a state the user can see.
        const QString progressBefore = window->syncPage()->progressText();
        refreshShortcut->activated();
        pump(80);
        const QString progressAfter = window->syncPage()->progressText();
        // The shortcut reached the page's primary action when the page either
        // started a real preview or published a state the user can read.
        refreshShortcutWorks = window->toolbar()->primaryActionCount() == 1 &&
                               (progressAfter != progressBefore ||
                                window->syncController()->busy());
    }
    recorder.check(navShortcutWorks && refreshShortcutWorks,
                   QStringLiteral("快捷键：Ctrl+2 切换导航，Ctrl+R 触发当前页主操作"),
                   QStringLiteral("导航=%1（页 %2）刷新/扫描=%3 任务 %4")
                       .arg(navShortcutWorks)
                       .arg(window->currentPageIndex())
                       .arg(refreshShortcutWorks)
                       .arg(window->taskCenter()->taskCount()));

    // 18. A log update keeps the scroll position and the selection.
    LogsPage* logs = window->logsPage();
    QStringList filler;
    for (int i = 0; i < 120; ++i) {
        filler.append(QStringLiteral("[2026-10-15 09:%1:%2] [信息] [同步] 历史记录 %3")
                          .arg(i % 60, 2, 10, QLatin1Char('0'))
                          .arg(i % 60, 2, 10, QLatin1Char('0'))
                          .arg(i));
    }
    logs->appendLines(filler, true);
    window->showPageByKey(QStringLiteral("logs"));
    pump(120);
    SelectableText* logView = logs->findChild<SelectableText*>();
    bool logsKept = false;
    QString logsDetail;
    if (logView != nullptr) {
        QScrollBar* bar = logView->verticalScrollBar();
        QTextCursor cursor = logView->textCursor();
        cursor.setPosition(20);
        cursor.setPosition(90, QTextCursor::KeepAnchor);
        logView->setTextCursor(cursor);
        bar->setValue(bar->maximum() / 2);
        pump(40);
        const int scrollBefore = bar->value();
        const int selectionStart = logView->textCursor().selectionStart();
        const int selectionEnd = logView->textCursor().selectionEnd();
        logs->appendLines(QStringList{QStringLiteral("[2026-10-15 10:00:00] [信息] [同步] 新记录")},
                          true);
        pump(80);
        const QTextCursor after = logView->textCursor();
        const bool scrollKept = std::abs(bar->value() - scrollBefore) <= 2;
        const bool selectionKept = after.selectionStart() == selectionStart &&
                                   after.selectionEnd() == selectionEnd &&
                                   selectionEnd > selectionStart;
        logsKept = scrollKept && selectionKept;
        logsDetail = QStringLiteral("滚动 %1→%2 选择 %3..%4→%5..%6")
                         .arg(scrollBefore)
                         .arg(bar->value())
                         .arg(selectionStart)
                         .arg(selectionEnd)
                         .arg(after.selectionStart())
                         .arg(after.selectionEnd());
    }
    recorder.check(logsKept, QStringLiteral("日志更新后滚动位置与选择保留"), logsDetail);

    bool incrementalLogs = false;
    bool filteredLogs = false;
    bool immutableLogHistory = false;
    if (logView != nullptr) {
        const QString historyBeforeAppend = logView->toPlainText();
        const QString first = QStringLiteral("[信息] [任务] qa-incremental-唯一标记");
        const QString second = QStringLiteral("[警告] [同步] qa-incremental-第二条");
        int removed = 0;
        const auto connection = QObject::connect(logView->document(), &QTextDocument::contentsChange,
            logView, [&removed](int, int count, int) { removed += count; });
        logs->appendLines({first, second}, true);
        QObject::disconnect(connection);
        incrementalLogs = removed == 0 && logView->toPlainText() == historyBeforeAppend + first + '\n' + second + '\n';
        if (auto* search = logs->findChild<QLineEdit*>()) {
            search->setText(QStringLiteral("qa-incremental-唯一标记"));
            const QString filtered = logView->toPlainText();
            logs->appendLines({QStringLiteral("[信息] [任务] qa-unmatched-必须保留")}, true);
            const bool unmatchedKept = logView->toPlainText() == filtered;
            logs->appendLines({first}, true);
            filteredLogs = unmatchedKept && logView->toPlainText() == first + '\n' + first + '\n';
            search->clear();
            filteredLogs = filteredLogs && logView->toPlainText().contains(QStringLiteral("qa-unmatched-必须保留")) &&
                logView->toPlainText().endsWith(first + '\n');
        }
        const QString contentBeforeUndo = logView->toPlainText();
        const int recordsBeforeUndo = logs->lineCount();
        logView->document()->undo();
        immutableLogHistory = !logView->document()->isUndoRedoEnabled() &&
            logView->document()->availableUndoSteps() == 0 &&
            logView->toPlainText() == contentBeforeUndo && logs->lineCount() == recordsBeforeUndo;
    }
    recorder.check(incrementalLogs, QStringLiteral("追加日志不删除或重建历史文档且内容完整"));
    recorder.check(filteredLogs, QStringLiteral("增量日志遵守当前筛选且切回全部仍保留所有记录"));
    recorder.check(immutableLogHistory, QStringLiteral("只读日志追加不积累撤销命令且撤销请求不丢记录"));

    model->clearRecords();
    pump(40);

    // 19. Selectable, copyable text.
    LogsPage* logsPage = window->logsPage();
    SelectableText* text = logsPage->findChild<SelectableText*>();
    const bool selectable = text != nullptr &&
                            (text->textInteractionFlags() & Qt::TextSelectableByMouse) != 0;
    recorder.check(selectable, QStringLiteral("路径与错误信息文本可选择复制"));

    // 13. Setup field validation and cancellable detection.
    SetupDialog dialog(window);
    dialog.selectBranch(SetupDialog::kExisting);
    dialog.setFolderPath(QString());
    const bool refusedEmpty = !dialog.attemptDetection();
    const bool fieldError = dialog.hasFieldError();
    dialog.setFolderPath(QDir::currentPath());
    const bool started = dialog.attemptDetection();
    pump(60);
    const bool running = dialog.detectionRunning();
    dialog.cancelDetection();
    pump(60);
    recorder.check(refusedEmpty && fieldError && started && running && !dialog.detectionRunning(),
                   QStringLiteral("首次设置：字段级错误提示与可取消的检测进度"),
                   QStringLiteral("空路径拒绝=%1 字段错误=%2 检测启动=%3 取消=%4")
                       .arg(refusedEmpty)
                       .arg(fieldError)
                       .arg(started)
                       .arg(!dialog.detectionRunning()));

    // 13b. Download targets with existing contents are previewed and left
    // untouched before the install controller can create or replace anything.
    bool nonEmptyTargetProtected = false;
    QTemporaryDir installSandbox;
    if (installSandbox.isValid()) {
        const QString installRoot = installSandbox.filePath(QStringLiteral("资料空间"));
        const QString target = QDir(installRoot).filePath(QStringLiteral("SillyTavern"));
        QDir().mkpath(target);
        const QString sentinel = QDir(target).filePath(QStringLiteral("已有资料.txt"));
        QFile preserved(sentinel);
        if (preserved.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            preserved.write("keep-existing-content");
            preserved.close();
        }

        InstallPage installPage;
        QLineEdit* directoryEdit = nullptr;
        for (QLineEdit* edit : installPage.findChildren<QLineEdit*>()) {
            if (edit->accessibleName() == QStringLiteral("酒馆目录")) directoryEdit = edit;
        }
        QComboBox* installMode = nullptr;
        for (QComboBox* combo : installPage.findChildren<QComboBox*>()) {
            if (combo->findText(QStringLiteral("安装官方 ST（直接获取）")) >= 0) installMode = combo;
        }
        if (directoryEdit != nullptr && installMode != nullptr) {
            directoryEdit->setText(installRoot);
            installMode->setCurrentIndex(installMode->findText(QStringLiteral("安装官方 ST（直接获取）")));
            auto* startButton = qobject_cast<QAbstractButton*>(installPage.primaryAction());
            if (startButton != nullptr) startButton->click();
            FormField* directoryField = nullptr;
            for (FormField* field : installPage.findChildren<FormField*>()) {
                if (field->findChild<QLineEdit*>() == directoryEdit) directoryField = field;
            }
            QFile verify(sentinel);
            const bool filePreserved = verify.open(QIODevice::ReadOnly) &&
                                       verify.readAll() == QByteArray("keep-existing-content");
            nonEmptyTargetProtected = directoryField != nullptr && directoryField->hasError() &&
                                      directoryField->errorText().contains(QStringLiteral("已有内容")) &&
                                      directoryField->errorText().contains(QStringLiteral("已有资料.txt")) &&
                                      filePreserved;
        }
    }
    recorder.check(nonEmptyTargetProtected,
                   QStringLiteral("首次安装：非空目标显示内容预览并保持原文件"),
                   nonEmptyTargetProtected ? QStringLiteral("目标内容未修改，安装任务未启动")
                                           : QStringLiteral("目标预览或保留检查未通过"));

    // Recovery uses a real native page and an isolated cancelled request. Only
    // the dependency process is replaced; no source or package is downloaded.
    QTemporaryDir recoverySandbox;
    if (recoverySandbox.isValid()) {
        const QString instanceRoot = recoverySandbox.filePath(QStringLiteral("资料空间/酒馆"));
        QDir().mkpath(instanceRoot);
        QFile entry(QDir(instanceRoot).filePath(QStringLiteral("server.js")));
        if (entry.open(QIODevice::WriteOnly)) { entry.write("// isolated fixture\n"); entry.close(); }
        InstallRequest request;
        request.source = InstallSource::kExistingDirectory;
        request.instance_id = "native-recovery-fixture";
        request.instance_directory = path_from_utf8(instanceRoot.toStdString());
        request.data_space_root = request.instance_directory.parent_path();
        request.entry_relative_path = "server.js";
        const QString journal = recoverySandbox.filePath(QStringLiteral("install.json"));
        TaskController recoveryTasks;
        {
            InstallController interrupted(&recoveryTasks);
            interrupted.set_journal_file(journal);
            interrupted.start(request);
            interrupted.cancel();
            pump(30);
        }
        InstallController resumed(&recoveryTasks);
        resumed.set_journal_file(journal);
        int processCalls = 0;
        resumed.set_step_runner([&](const InstallStep& step, const std::function<bool()>&) {
            ++processCalls;
            if (step.stage == InstallStage::kPrepareDependencies) {
                std::filesystem::create_directories(request.instance_directory / "node_modules");
            }
            CommandResult result;
            result.started = true;
            result.exit_code = 0;
            return result;
        });
        QWidget recoveryWindow;
        auto* recoveryLayout = new QVBoxLayout(&recoveryWindow);
        auto* recoveryActions = new QHBoxLayout;
        InstallPage recoveredPage(&recoveryWindow);
        recoveredPage.setControllers(&recoveryTasks, &resumed);
        auto* continueButton = qobject_cast<QAbstractButton*>(recoveredPage.primaryAction());
        recoveryActions->addStretch(1);
        if (continueButton) recoveryActions->addWidget(continueButton);
        recoveryLayout->addLayout(recoveryActions);
        recoveryLayout->addWidget(&recoveredPage);
        recoveryWindow.resize(1024, 680);
        recoveryWindow.show();
        recoveryWindow.raise();
        recoveryWindow.activateWindow();
        pump(80);
        QLineEdit* recoveredPath = nullptr;
        for (QLineEdit* edit : recoveredPage.findChildren<QLineEdit*>()) {
            if (edit->accessibleName() == QStringLiteral("酒馆目录")) recoveredPath = edit;
        }
        recoveredPage.confirmFirstInstallProfileStored(true);
        recorder.check(recoveredPath != nullptr &&
                           QDir::cleanPath(QDir::fromNativeSeparators(recoveredPath->text())) == QDir::cleanPath(instanceRoot) &&
                           continueButton != nullptr && continueButton->text() == QStringLiteral("继续安装或更新") &&
                           processCalls == 0 && QFileInfo::exists(journal),
                       QStringLiteral("安装恢复：重开还原表单，等待确认，普通设置保存不清除任务"));
        bool recoveryAppearance = continueButton != nullptr;
        const QString evidence = QDir(qEnvironmentVariable("STSYNC_RUN_STORE_DIR",
            recoverySandbox.path())).filePath(QStringLiteral("install-recovery-ui"));
        QDir().mkpath(evidence);
        for (const auto mode : {ThemeMode::kLight, ThemeMode::kDark}) {
            theme.apply(mode, MotionOverride::kOff, TransparencyOverride::kOff, 1.5);
            if (continueButton) continueButton->setFocus(Qt::TabFocusReason);
            pump(80);
            const QPixmap shot = captureWindow(&recoveryWindow);
            const QString imageFile = QDir(evidence).filePath(mode == ThemeMode::kLight ?
                QStringLiteral("light-150.png") : QStringLiteral("dark-150.png"));
            recoveryAppearance = recoveryAppearance && continueButton->hasFocus() &&
                continueButton->isVisible() && continueButton->width() >= continueButton->sizeHint().width() &&
                !shot.isNull() && shot.save(imageFile);
        }
        recorder.check(recoveryAppearance,
                       QStringLiteral("安装恢复：原生窗口深浅主题、150%字号与继续按钮焦点"), evidence);
        std::optional<Profile> recoveredProfile;
        QObject::connect(&recoveredPage, &InstallPage::profileSaveRequested,
            [&](const Profile& profile) {
                recoveredProfile = profile;
                recoveredPage.confirmFirstInstallProfileStored(false, QStringLiteral("isolated injected save failure"));
            });
        if (continueButton) continueButton->click();
        QElapsedTimer installWait;
        installWait.start();
        while (resumed.running() && installWait.elapsed() < 10000) pump(10);
        pump(10);
        recorder.check(recoveredProfile.has_value() && processCalls > 0 &&
                           !resumed.running() && QFileInfo::exists(journal),
                       QStringLiteral("安装恢复：显式继续执行，档案保存失败保留任务"));
        bool acknowledged = false;
        if (recoveredProfile) {
            ProfileStore store(path_from_utf8(recoverySandbox.filePath(QStringLiteral("profile.json")).toStdString()));
            const StoreResult saved = store.save(*recoveredProfile);
            recoveredPage.confirmFirstInstallProfileStored(saved.ok, QString::fromStdString(saved.message));
            acknowledged = saved.ok && store.load().has_value() && !QFileInfo::exists(journal);
        }
        recorder.check(acknowledged, QStringLiteral("安装恢复：档案原子保存并读回后清除任务"));
        recoveryWindow.close();
        // A stalled synthetic dependency verifies real native-window delivery,
        // task reservation and deferred close without starting any process.
        if (verification::is_offline()) {
            MainWindow workerWindow(nullptr, recoverySandbox.filePath(QStringLiteral("profile.json")));
            workerWindow.resize(1024, 680);
            workerWindow.show();
            auto* controller = workerWindow.installController();
            std::atomic_bool entered{false};
            std::atomic_bool workerThread{false};
            controller->set_step_runner([&](const InstallStep&, const std::function<bool()>& cancelled) {
                workerThread.store(QThread::currentThread() != qApp->thread());
                entered.store(true);
                QElapsedTimer timeout;
                timeout.start();
                while (!cancelled() && timeout.elapsed() < 5000) QThread::msleep(1);
                CommandResult result;
                result.started = true;
                result.exit_code = 1;
                return result;
            });
            const bool workerStarted = controller->start(request);
            const bool exclusive = !controller->start(request) && workerWindow.taskController()->busy() &&
                !workerWindow.pageStack()->isEnabled() && !workerWindow.toolbar()->isEnabled() &&
                workerWindow.taskCenter()->isEnabled();
            QElapsedTimer timeout;
            timeout.start();
            while (!entered.load() && timeout.elapsed() < 5000) pump(10);
            const QString screenshot = QDir(evidence).filePath(QStringLiteral("worker-busy.png"));
            const bool captured = captureWindow(&workerWindow).save(screenshot);
            bool heartbeat = false;
            bool deferredClose = false;
            QTimer::singleShot(0, &workerWindow, [&] {
                heartbeat = controller->running();
                deferredClose = !workerWindow.close();
            });
            while (controller->running() && timeout.elapsed() < 10000) pump(10);
            pump(30);
            recorder.check(workerStarted && exclusive && entered.load() && workerThread.load() &&
                               heartbeat && deferredClose && !controller->running() &&
                               !workerWindow.isVisible() && captured,
                           QStringLiteral("安装工作线程：原生窗口响应、互斥、取消后安全关闭"), screenshot);
        }
    } else {
        recorder.check(false, QStringLiteral("安装恢复：无法创建隔离样本目录"));
    }

    if (verification::is_offline()) {
        settings.applyAppearance();
        recorder.report.lines.append(QStringLiteral(
            "[未执行] 离线模式跳过运行进程、服务探测、P3 后续集成及 P4a/P4b 网络窗口场景；不等同于普通模式完整矩阵。"));
        return recorder.report;
    }

    // Restore the user's stored appearance.
    settings.applyAppearance();
    window->switchToPage(0, false);
    pump(60);

    // 20. Real directory detection: the tree is built here, scanned by the real
    // scanner, judged by the core and written as a profile through ProfileStore.
    QTemporaryDir sandbox;
    if (sandbox.isValid()) {
        const QString spaceRoot = sandbox.filePath(QStringLiteral("资料空间"));
        const QString tavernRoot = QDir(spaceRoot).filePath(QStringLiteral("另一个名字"));
        QDir().mkpath(QDir(tavernRoot).filePath(QStringLiteral("public")));
        QDir().mkpath(QDir(tavernRoot).filePath(QStringLiteral("data/default-user")));
        QDir().mkpath(QDir(tavernRoot).filePath(QStringLiteral("node_modules/left-pad")));
        QDir().mkpath(QDir(tavernRoot).filePath(QStringLiteral(".git")));
        const auto write_text = [](const QString& path, const QByteArray& content) {
            QFile file(path);
            if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                file.write(content);
            }
        };
        write_text(QDir(tavernRoot).filePath(QStringLiteral("server.js")), "// entry\n");
        write_text(QDir(tavernRoot).filePath(QStringLiteral("package.json")),
                   "{\n  \"name\": \"sillytavern\",\n  \"version\": \"1.19.0\"\n}\n");
        write_text(QDir(tavernRoot).filePath(QStringLiteral("config.yaml")), "port: 8000\n");
        write_text(QDir(tavernRoot).filePath(QStringLiteral("data/config.yaml")),
                   "port: 18766 # isolated runtime\n");
        write_text(QDir(tavernRoot).filePath(QStringLiteral("public/index.html")), "<html></html>\n");
        write_text(QDir(tavernRoot).filePath(QStringLiteral("data/default-user/settings.json")), "{}\n");
        write_text(QDir(tavernRoot).filePath(QStringLiteral("node_modules/left-pad/index.js")),
                   "module.exports = 1;\n");
        write_text(QDir(tavernRoot).filePath(QStringLiteral(".git/HEAD")),
                   "ref: refs/heads/release\n");

        SetupDialog detection(window);
        detection.setProfileFile(sandbox.filePath(QStringLiteral("profile.json")));
        detection.selectBranch(SetupDialog::kExisting);
        detection.setFolderPath(spaceRoot);
        const bool detectionStarted = detection.attemptDetection();
        bool finished = false;
        for (int i = 0; i < 200 && !finished; ++i) {
            pump(20);
            finished = !detection.detectionScanning();
        }
        const QString summary = detection.detectionSummary();
        const Profile detected = detection.currentProfile();
        const bool candidatesOk = detection.candidateCount() >= 1;
        const bool detectedByContent = detected.active_instance() != nullptr &&
                                       !detected.active_instance()->relative_path.empty() &&
                                       detected.active_instance()->version_hint == "1.19.0" &&
                                       detected.active_instance()->entry_relative_path == "server.js";
        // The conclusion names the instance, its version, the marker strength and
        // the entry the run would use; the official package declaration shows up
        // as a marker, which is what makes the directory recognized by content.
        const bool summaryMatches = summary.contains(QStringLiteral("1.19.0")) &&
                               summary.contains(QStringLiteral("官方软件包")) &&
                               summary.contains(QStringLiteral("server.js"));
        recorder.check(detectionStarted && finished && candidatesOk && detectedByContent && summaryMatches,
                       QStringLiteral("真实目录检测：按内容识别实例、入口、资料根与版本"),
                       QStringLiteral("启动=%1 扫描结束=%2 候选=%3 活动实例=%4 版本=%5 目录=%6")
                           .arg(detectionStarted)
                           .arg(finished)
                           .arg(detection.candidateCount())
                           .arg(detection.activeCandidateRelativePath())
                           .arg(detected.active_instance() != nullptr
                                    ? QString::fromStdString(detected.active_instance()->version_hint)
                                    : QStringLiteral("(无)"))
                           .arg(QString::fromStdString(detected.data_space_root)));

        // The management directories must not disqualify the tavern: a real
        // checkout carries .git and node_modules.
        recorder.check(detection.candidateCount() == 1,
                       QStringLiteral("含 .git 与 node_modules 的酒馆仍是候选"),
                       QStringLiteral("候选数=%1").arg(detection.candidateCount()));

        // 21. Profile persistence: the window is the single writer.
        const QString profileFile = sandbox.filePath(QStringLiteral("profile.json"));
        const QString previousFile = window->profileFile();
        window->setProfileFile(profileFile);
        const bool stored = window->saveProfile(detected);
        const bool reloaded = window->reloadProfile();
        const Profile storedProfile = window->profile();
        const bool persisted = stored && reloaded &&
                               storedProfile.data_space_root == detected.data_space_root &&
                               storedProfile.active_instance_id() == detected.active_instance_id();
        recorder.check(persisted, QStringLiteral("目录档案原子保存后可由窗口读回"),
                       QStringLiteral("保存=%1 读回=%2 根目录=%3 活动实例=%4")
                           .arg(stored)
                           .arg(reloaded)
                           .arg(QString::fromStdString(storedProfile.data_space_root))
                           .arg(QString::fromStdString(storedProfile.active_instance_id())));

        // 22. Start, process identity and stop through the real runner. The
        // instance is the detected tavern; its entry is replaced by a controlled
        // child so no real service is started during a check run.
        const QString pingExecutable =
            QStandardPaths::findExecutable(QStringLiteral("ping.exe"));
        const QString prepared = window->prepareRunnerForActiveInstance(QString(), 0);
        TavernRunner* runner = window->tavernRunner();
        const bool specReady = runner->spec().has_value();
        const std::filesystem::path expectedDataDirectory =
            detected.active_instance() != nullptr
                ? path_from_utf8(resolve_relative(
                      detected.data_space_root,
                      detected.active_instance()->data_relative_path))
                : std::filesystem::path();
        const ToolInfo node = [&] {
            ToolQuery query;
            query.kind = ToolKind::kNode;
            return locate_tool(query);
        }();
        const bool preparationOk =
            specReady && runner->spec()->instance_id == detected.active_instance_id() &&
            runner->spec()->port == 18766 &&
            runner->spec()->data_directory == expectedDataDirectory &&
            std::filesystem::exists(runner->spec()->instance_directory) &&
            (!node.ok() ? !prepared.isEmpty() : prepared.isEmpty());
        recorder.check(preparationOk,
                       QStringLiteral("运行准备：资料根、监听端口与运行组件对应活动实例"),
                       QStringLiteral("描述=%1 实例=%2 端口=%3 资料根=%4 目录存在=%5 Node=%6 说明=%7")
                           .arg(specReady)
                           .arg(QString::fromStdString(specReady ? runner->spec()->instance_id
                                                                 : std::string()))
                           .arg(specReady ? runner->spec()->port : 0)
                           .arg(specReady ? QString::fromStdString(path_to_utf8(
                                                runner->spec()->data_directory))
                                          : QStringLiteral("(无)"))
                           .arg(specReady &&
                                std::filesystem::exists(runner->spec()->instance_directory))
                           .arg(node.ok())
                           .arg(prepared.isEmpty() ? QStringLiteral("(无)") : prepared));

        if (specReady && !pingExecutable.isEmpty()) {
            // The controlled child replaces the node entry so the check never
            // starts a real service; everything after this point is the real
            // process layer, the real store and the real identity rules.
            TavernLaunchSpec spec = *runner->spec();
            spec.executable = path_from_utf8(pingExecutable.toStdString());
            spec.data_directory.clear();
            // A controlled child that lives a few seconds: long enough for the
            // identity, generation and recovery checks, short enough to keep the
            // check run bounded.
            spec.arguments = {"-n", "14", "127.0.0.1"};
            runner->set_spec(spec);

            const QString startError = runner->start(false);
            pump(120);
            const TavernStatus startedStatus = runner->status();
            const bool runningOk = startError.isEmpty() && startedStatus.process_live &&
                                   startedStatus.process_managed && startedStatus.pid != 0 &&
                                   startedStatus.generation >= 1;
            recorder.check(runningOk, QStringLiteral("启动：真实进程、身份与启动代次已记录"),
                           QStringLiteral("错误=%1 存活=%2 身份匹配=%3 PID=%4 代次=%5 意图版本=%6")
                               .arg(startError.isEmpty() ? QStringLiteral("无") : startError)
                               .arg(startedStatus.process_live)
                               .arg(startedStatus.process_managed)
                               .arg(startedStatus.pid)
                               .arg(startedStatus.generation)
                               .arg(startedStatus.intent_version));

            // A process receipt with a different creation time must not be
            // treated as ours, so a stop cannot end an unrelated process.
            const std::uint64_t recorded_generation = startedStatus.generation;
            const QString stopError = runner->stop(true);
            pump(150);
            const TavernStatus stopped = runner->status();
            const bool stoppedOk = stopError.isEmpty() && !stopped.process_live &&
                                   stopped.intent_version > startedStatus.intent_version &&
                                   stopped.generation == recorded_generation;
            recorder.check(stoppedOk,
                           QStringLiteral("手工停止：核验身份后结束进程并推进运行意图版本"),
                           QStringLiteral("错误=%1 存活=%2 意图版本 %3 -> %4 代次=%5")
                               .arg(stopError.isEmpty() ? QStringLiteral("无") : stopError)
                               .arg(stopped.process_live)
                               .arg(startedStatus.intent_version)
                               .arg(stopped.intent_version)
                               .arg(stopped.generation));

            // 23. Run intent recovery: a fresh runner reading the same store must
            // adopt a live managed process instead of starting a second one, and
            // must not restart an instance the user stopped.
            const QString restartError = runner->start(false);
            pump(120);
            const TavernStatus live = runner->status();
            std::optional<TavernLaunchSpec> liveSpec = runner->spec();
            const ReconciledRun adopted = window->recoverRunIntent();
            const ReconciledRun stoppedReconcile = [&] {
                runner->stop(true);
                pump(150);
                return window->recoverRunIntent();
            }();
            const bool recoveryOk =
                restartError.isEmpty() && live.process_live &&
                adopted.action == RunReconcileAction::kAdoptLive &&
                (stoppedReconcile.action == RunReconcileAction::kStayStopped ||
                 stoppedReconcile.action == RunReconcileAction::kRecordStale) &&
                !stoppedReconcile.process_is_managed;
            recorder.check(recoveryOk,
                           QStringLiteral("运行意图恢复：采纳存活实例且不自动重启已停止实例"),
                           QStringLiteral("存活=%1 恢复动作=%2 停止后动作=%3 代次=%4")
                               .arg(live.process_live)
                               .arg(QString::fromLatin1(to_string(adopted.action)))
                               .arg(QString::fromLatin1(to_string(stoppedReconcile.action)))
                               .arg(live.generation));
        }

        window->setProfileFile(previousFile);
    } else {
        recorder.check(false, QStringLiteral("真实目录检测可在临时目录中运行"),
                       QStringLiteral("临时目录不可用"));
    }

    // ------------------------------------------------------------------
    // 24. P3: the sync workspace drives the real engine. One temporary
    // material space holds a local mapping root and a peer directory, so the
    // scan, the preview, the decisions, the pre-execution re-check, the
    // execution, the cancellation, the failure report and the transaction
    // recovery are all exercised through the page and the worker thread. The
    // user's own profile is restored at the end.
    // ------------------------------------------------------------------
    {
        QTemporaryDir workspace;
        if (!workspace.isValid()) {
            recorder.check(false, QStringLiteral("P3：真实同步场景可在临时目录中运行"),
                           QStringLiteral("临时目录不可用"));
            return recorder.report;
        }

        const QString spaceRoot = workspace.filePath(QStringLiteral("资料空间"));
        const QString localRoot = QDir(spaceRoot).filePath(QStringLiteral("本端"));
        const QString peerRoot = QDir(spaceRoot).filePath(QStringLiteral("对端"));
        const auto write_file = [](const QString& path, const QByteArray& content) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return false;
            }
            file.write(content);
            file.close();
            return true;
        };
        const auto read_file = [](const QString& path) {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) {
                return QByteArray();
            }
            return file.readAll();
        };

        // A valid tavern instance keeps the profile acceptable; the mapping is
        // what the sync page actually scans.
        QDir().mkpath(QDir(spaceRoot).filePath(QStringLiteral("酒馆")));
        write_file(QDir(spaceRoot).filePath(QStringLiteral("酒馆/server.js")), "// entry\n");
        write_file(QDir(localRoot).filePath(QStringLiteral("一致.txt")), "same\n");
        write_file(QDir(peerRoot).filePath(QStringLiteral("一致.txt")), "same\n");
        write_file(QDir(localRoot).filePath(QStringLiteral("冲突A.json")), "{\"side\":\"local\"}\n");
        write_file(QDir(peerRoot).filePath(QStringLiteral("冲突A.json")), "{\"side\":\"peer\"}\n");
        write_file(QDir(localRoot).filePath(QStringLiteral("冲突B.json")), "{\"side\":\"local\"}\n");
        write_file(QDir(peerRoot).filePath(QStringLiteral("冲突B.json")), "{\"side\":\"peer\"}\n");
        write_file(QDir(localRoot).filePath(QStringLiteral("推送.txt")), "push\n");
        write_file(QDir(peerRoot).filePath(QStringLiteral("拉取.txt")), "pull\n");
        // Management directories are excluded by the default rules and reported as
        // facts, which is what the exclusion part of the issues panel shows.
        write_file(QDir(localRoot).filePath(QStringLiteral("node_modules/left-pad/index.js")),
                   "module.exports = 1;\n");
        write_file(QDir(localRoot).filePath(QStringLiteral(".git/HEAD")),
                   "ref: refs/heads/release\n");

        Profile syncProfile;
        syncProfile.profile_id = "self-check-p3";
        syncProfile.display_name = "自检资料空间";
        syncProfile.data_space_root = spaceRoot.toStdString();
        TavernInstance instance;
        instance.instance_id = "self-check-tavern";
        instance.display_name = "自检酒馆";
        instance.relative_path = "酒馆";
        instance.entry_relative_path = "server.js";
        instance.active = true;
        syncProfile.instances.push_back(instance);
        syncProfile.scope.kind = stsync::core::ScopeKind::kWholeMaterialSpace;
        ProfileMapping mapping;
        mapping.mapping_id = "self-check-sync";
        mapping.device_id = "self-check-peer";
        mapping.device_name = "自检对端";
        mapping.range.mapping_id = mapping.mapping_id;
        mapping.range.source_relative = "本端";
        mapping.range.target_relative = "对端";
        syncProfile.mappings.push_back(mapping);

        const QString previousProfileFile = window->profileFile();
        window->setProfileFile(workspace.filePath(QStringLiteral("profile.json")));
        const bool profileStored = window->saveProfile(syncProfile);
        const bool profileLoaded = window->reloadProfile();
        SyncPage* page = window->syncPage();
        SyncController* controller = window->syncController();
        window->showPageByKey(QStringLiteral("sync"));
        page->setPeerRoot(peerRoot);
        pump(80);
        const bool sourceSelected = profileStored && profileLoaded &&
                                    page->currentMappingId() == QStringLiteral("self-check-sync");
        recorder.check(sourceSelected,
                       QStringLiteral("P3：同步页用档案的同步范围与映射选择真实来源"),
                       QStringLiteral("保存=%1 读回=%2 映射=%3")
                           .arg(profileStored)
                           .arg(profileLoaded)
                           .arg(page->currentMappingId()));

        // 24a2. Layout: the connection strip is compact by default, its scope
        // details are one labeled toggle away, and the editable source controls
        // never overlap inside the expanded card.
        {
            QWidget* card = page->contextCard();
            auto* contextToggle = page->findChild<Button*>(QStringLiteral("syncContextToggle"));
            QWidget* details = page->findChild<QWidget*>(QStringLiteral("syncContextDetails"));
            QWidget* mappingCombo = page->findChild<QWidget*>(QStringLiteral("syncMappingCombo"));
            QWidget* peerEdit = page->findChild<QWidget*>(QStringLiteral("syncPeerEdit"));
            QWidget* skipSwitch = page->findChild<QWidget*>(QStringLiteral("syncSkipPeerSwitch"));
            const Theme& currentTheme = Theme::instance();
            const bool controlsPresent = card != nullptr && contextToggle != nullptr &&
                                         details != nullptr && mappingCombo != nullptr &&
                                         peerEdit != nullptr && skipSwitch != nullptr;
            const bool compactByDefault =
                controlsPresent && !details->isVisible() && !contextToggle->isChecked() &&
                card->height() <= currentTheme.scaled(220.0);
            bool whole = controlsPresent;
            QString layoutDetail;
            if (controlsPresent) {
                contextToggle->setChecked(true);
                auto* validation =
                    page->findChild<Button*>(QStringLiteral("syncLocalValidationToggle"));
                if (validation != nullptr && !validation->isChecked()) {
                    validation->setChecked(true);
                }
                pump(90);
                const auto rectInCard = [card](QWidget* widget) {
                    return QRect(widget->mapTo(card, QPoint(0, 0)), widget->size());
                };
                const QRect comboRect = rectInCard(mappingCombo);
                const QRect peerRect = rectInCard(peerEdit);
                const QRect skipRect = rectInCard(skipSwitch);
                whole = compactByDefault && details->isVisible() &&
                        card->height() >= card->minimumSizeHint().height() &&
                        card->width() <= page->width() &&
                        !comboRect.intersects(peerRect) && !comboRect.intersects(skipRect) &&
                        !peerRect.intersects(skipRect) && card->rect().contains(comboRect) &&
                        card->rect().contains(peerRect) && card->rect().contains(skipRect);
                layoutDetail = QStringLiteral("默认紧凑=%1 展开可见=%2 卡片 %3x%4（最小高 %5，页宽 %6）；"
                                              "组合框 %7,%8 %9x%10 对端框 %11,%12 %13x%14 "
                                              "开关 %15,%16 %17x%18")
                                   .arg(compactByDefault)
                                   .arg(details->isVisible())
                                   .arg(card->width())
                                   .arg(card->height())
                                   .arg(card->minimumSizeHint().height())
                                   .arg(page->width())
                                   .arg(comboRect.x())
                                   .arg(comboRect.y())
                                   .arg(comboRect.width())
                                   .arg(comboRect.height())
                                   .arg(peerRect.x())
                                   .arg(peerRect.y())
                                   .arg(peerRect.width())
                                   .arg(peerRect.height())
                                   .arg(skipRect.x())
                                   .arg(skipRect.y())
                                   .arg(skipRect.width())
                                   .arg(skipRect.height());
                contextToggle->setChecked(false);
                pump(40);
            }
            recorder.check(whole,
                           QStringLiteral("P3：连接区默认紧凑、范围详情可展开且来源控件不重叠"),
                           layoutDetail);
        }

        const auto wait_idle = [](SyncController* sync, int timeoutMs) {
            for (int waited = 0; waited < timeoutMs && sync->busy(); waited += 10) {
                pump(10);
            }
            return !sync->busy();
        };

        // 24a. Real scan and preview across two directories on the worker thread.
        const bool previewStarted = page->requestPreview();
        auto* back = page->findChild<Button*>(QStringLiteral("syncComparisonBack"));
        auto* cancel = page->findChild<Button*>(QStringLiteral("syncProgressCancel"));
        if (back) back->click();
        recorder.check(previewStarted && back && controller->busy() && cancel && cancel->isVisible() &&
                       page->peerRoot() == peerRoot,
                       QStringLiteral("返回设备页不丢失目录选择，进行中的任务仍可取消"));
        page->showDirectoryComparison();
        const bool previewFinished = wait_idle(controller, 30000);
        const int previewItems = page->model()->recordCount();
        recorder.check(previewStarted && previewFinished && controller->has_preview() &&
                           previewItems == 5 && controller->preview_conflict_count() == 2 &&
                           controller->preview_pending_count() == 2 &&
                           controller->preview_executable_count() == 2,
                       QStringLiteral("P3：真实扫描与预览（本端目录 + 对端目录，worker 线程）"),
                       QStringLiteral("启动=%1 完成=%2 条目=%3 冲突=%4 待裁决=%5 可执行=%6")
                           .arg(previewStarted)
                           .arg(previewFinished)
                           .arg(previewItems)
                           .arg(controller->preview_conflict_count())
                           .arg(controller->preview_pending_count())
                           .arg(controller->preview_executable_count()));

        // 24b. Problems and excluded paths are the same facts the controller
        // reports; the panel may only be hidden when there is nothing to show.
        // The fixture carries node_modules and .git, so at least one exclusion has
        // to appear here as a real fact from the scan.
        const QStringList problems = controller->preview_problems();
        const QStringList exclusions = controller->preview_exclusions();
        const QString issues = page->issuesText();
        bool issuesConsistent = true;
        for (const QString& line : problems) {
            issuesConsistent = issuesConsistent && issues.contains(line);
        }
        for (const QString& line : exclusions) {
            issuesConsistent = issuesConsistent && issues.contains(line);
        }
        const bool issuesHiddenWhenEmpty =
            !(problems.isEmpty() && exclusions.isEmpty()) || issues.isEmpty();
        recorder.check(issuesConsistent && issuesHiddenWhenEmpty && !exclusions.isEmpty(),
                       QStringLiteral("P3：扫描问题项与排除项与引擎报告一致"),
                       QStringLiteral("问题 %1 条，排除 %2 条（%3），面板字符 %4")
                           .arg(problems.size())
                           .arg(exclusions.size())
                           .arg(exclusions.isEmpty() ? QStringLiteral("无")
                                                     : exclusions.join(QStringLiteral("、")))
                           .arg(issues.size()));

        // 24c. One conflict is decided per item, the other in a batch.
        const auto recordForPath = [page](const QString& path) {
            for (const DiffRecord& record : page->model()->records()) {
                if (record.path == path) {
                    return record;
                }
            }
            return DiffRecord{};
        };
        const QString conflictA = QStringLiteral("冲突A.json");
        const QString conflictB = QStringLiteral("冲突B.json");
        const bool conflictKnown = recordForPath(conflictA).requiresDecision &&
                                   recordForPath(conflictB).requiresDecision;
        const bool decidedOne = page->applyDecisionForPath(conflictA, DecisionChoice::kKeepLocal);
        const int pendingAfterOne = controller->preview_pending_count();
        const bool singleDecisionShown =
            recordForPath(conflictA).decision == DecisionChoice::kKeepLocal &&
            recordForPath(conflictA).executable;
        int batchSourceRow = -1;
        for (int row = 0; row < page->model()->recordCount(); ++row) {
            if (page->model()->record(row).path == conflictB) {
                batchSourceRow = row;
            }
        }
        const int batchApplied = page->applyBatchDecision({batchSourceRow}, DecisionChoice::kKeepRemote);
        const bool batchDecisionShown = controller->preview_pending_count() == 0 &&
                                        controller->preview_executable_count() == 4 &&
                                        recordForPath(conflictB).decision ==
                                            DecisionChoice::kKeepRemote;
        recorder.check(conflictKnown && decidedOne && pendingAfterOne == 1 &&
                           singleDecisionShown && batchApplied == 1 && batchDecisionShown,
                       QStringLiteral("P3：逐项裁决与批量裁决都写回引擎计划"),
                       QStringLiteral("逐项=%1 剩余=%2 批量=%3 可执行=%4")
                           .arg(decidedOne)
                           .arg(pendingAfterOne)
                           .arg(batchApplied)
                           .arg(controller->preview_executable_count()));

        // 24d. Pre-execution re-check: a file that changed after the preview is
        // listed and the run is refused instead of using the old plan.
        const QString pushPath = QStringLiteral("推送.txt");
        write_file(QDir(localRoot).filePath(pushPath), "push-changed\n");
        const bool preflightStarted = page->requestExecution();
        const bool refused = preflightStarted && wait_idle(controller, 30000) && page->recheckRequired();
        const bool recheckShown = page->recheckRequired() && page->recheckVisible() &&
                                  page->recheckText().contains(pushPath);
        const bool nothingWritten =
            !QFileInfo::exists(QDir(peerRoot).filePath(pushPath)) && !controller->busy();
        recorder.check(refused && recheckShown && nothingWritten,
                       QStringLiteral("P3：执行前复核发现变化项并停止执行，未写入任何内容"),
                       QStringLiteral("拒绝=%1 列出变化=%2 未写入=%3")
                           .arg(refused)
                           .arg(recheckShown)
                           .arg(nothingWritten));

        // 24e. Re-preview, decide again and execute for real.
        const bool secondPreview =
            page->requestPreview() && wait_idle(controller, 30000) && controller->has_preview();
        page->applyDecisionForPath(conflictA, DecisionChoice::kKeepLocal);
        page->applyDecisionForPath(conflictB, DecisionChoice::kKeepRemote);
        const int executableBeforeRun = controller->preview_executable_count();
        const bool runStarted = page->requestExecution();
        const bool runFinished = wait_idle(controller, 60000);
        const QString runSummary = page->resultSummaryText();
        const QString runDetail = page->resultDetailText();
        const bool journalLine = runDetail.contains(QStringLiteral("事务日志："));
        const bool peerGotPush = read_file(QDir(peerRoot).filePath(pushPath)) == "push-changed\n";
        const bool localGotPull =
            read_file(QDir(localRoot).filePath(QStringLiteral("拉取.txt"))) == "pull\n";
        const bool runOk = secondPreview && runStarted && runFinished && page->resultVisible() &&
                           runSummary.contains(QStringLiteral("失败 0")) &&
                           runSummary.contains(QStringLiteral("确认 1")) &&
                           peerGotPush && localGotPull && journalLine &&
                           runDetail.contains(QStringLiteral("回收站"));
        // The first failing line of the result panel is the executor's own reason
        // (read back from the journal), which is what makes a failure diagnosable.
        const auto failureReason = [](const QString& detail) {
            for (const QString& line : detail.split(QLatin1Char('\n'))) {
                if (line.contains(QStringLiteral(" — "))) {
                    return line.trimmed();
                }
            }
            return QString();
        };
        recorder.check(runOk,
                       QStringLiteral("P3：执行同步（复制/确认/跳过计数、事务日志与备份位置）"),
                       QStringLiteral("启动=%1 完成=%2 可执行=%3 摘要=%4 对端已收到=%5 本端已拉取=%6 %7")
                           .arg(runStarted)
                           .arg(runFinished)
                           .arg(executableBeforeRun)
                           .arg(runSummary)
                           .arg(peerGotPush)
                           .arg(localGotPull)
                           .arg(failureReason(runDetail)));        recorder.check(page->previewStale() && !page->requestExecution(),
                       QStringLiteral("P3：执行结束后必须重新扫描才能再次执行"),
                       QStringLiteral("过期=%1").arg(page->previewStale()));

        // 24e2. Real window evidence: the sync page is captured while it shows a
        // real preview, the real result panel and the excluded paths. The column
        // must keep its required height, otherwise a card is squeezed below its
        // own text and two of its lines end up drawn on top of each other.
        const QString shotPath =
            evidence_path(QStringLiteral("build/evidence/desktop/self-check-p3-sync.png"));
        QDir().mkpath(QFileInfo(shotPath).absolutePath());
        const bool shotSaved = window->grab().save(shotPath);
        const QImage shot(shotPath);
        QWidget* leftScroll = page->findChild<QWidget*>(QStringLiteral("syncLeftScroll"));
        QWidget* columnWidget = nullptr;
        if (auto* area = qobject_cast<QScrollArea*>(leftScroll)) {
            columnWidget = area->widget();
        }
        const QWidget* card = page->contextCard();
        const bool columnWhole =
            columnWidget != nullptr && columnWidget->height() >= columnWidget->minimumSizeHint().height() &&
            card != nullptr && card->height() >= card->minimumSizeHint().height();
        const QString scrollDetail = QStringLiteral("；列 %1/%2 卡片 %3/%4")
                                         .arg(columnWidget != nullptr ? columnWidget->height() : 0)
                                         .arg(columnWidget != nullptr
                                                  ? columnWidget->minimumSizeHint().height()
                                                  : 0)
                                         .arg(card != nullptr ? card->height() : 0)
                                         .arg(card != nullptr ? card->minimumSizeHint().height() : 0);
        recorder.check(shotSaved && !shot.isNull() && shot.width() > 400 && shot.height() > 300 &&
                           columnWhole,
                       QStringLiteral("P3：同步页真实窗口截图已保存（含差异表与执行结果）"),
                       QStringLiteral("%1 %2x%3%4")
                           .arg(shotPath)
                           .arg(shot.width())
                           .arg(shot.height())
                           .arg(scrollDetail));

        // 24f. A changed target type is blocked by the read-only preflight,
        // before any other row or transaction metadata can be written.
        const QString blockedRelative = QStringLiteral("阻塞/说明.txt");
        write_file(QDir(localRoot).filePath(blockedRelative), "blocked\n");
        write_file(QDir(peerRoot).filePath(QStringLiteral("阻塞")), "not a directory\n");
        const bool failurePreview =
            page->requestPreview() && wait_idle(controller, 30000) && controller->has_preview();
        const bool failureRunStarted = page->requestExecution();
        const bool failureRunFinished = wait_idle(controller, 60000);
        const bool failureShown = failureRunStarted && failureRunFinished && page->recheckRequired() &&
                                  page->changedPaths().contains(blockedRelative) &&
                                  !QFileInfo::exists(QDir(peerRoot).filePath(blockedRelative));
        recorder.check(failurePreview && failureShown,
                       QStringLiteral("P3：目标路径类型变化在执行前复核列出，并保持原文件"),
                       QStringLiteral("预览=%1 启动=%2 完成=%3 变化项=%4")
                           .arg(failurePreview).arg(failureRunStarted).arg(failureRunFinished)
                           .arg(page->changedPaths().join(QStringLiteral("、"))));
        // Clean the obstruction so the cancellation scenario starts from a
        // consistent state: both the blocking file and the local directory.
        QDir(QDir(localRoot).filePath(QStringLiteral("阻塞"))).removeRecursively();
        QDir(QDir(peerRoot).filePath(QStringLiteral("阻塞"))).removeRecursively();

        // 24g. Cancellation: the completed items stay committed, the rest keep
        // their previous state, and the journal stays readable.
        QStringList cancelPaths;
        for (int i = 1; i <= 8; ++i) {
            const QString relative = QStringLiteral("取消/文件%1.txt").arg(i);
            write_file(QDir(localRoot).filePath(relative), QByteArray("cancel\n"));
            cancelPaths.append(relative);
        }
        const bool cancelPreview =
            page->requestPreview() && wait_idle(controller, 30000) && controller->has_preview();
        const int cancelPlanned = controller->preview_executable_count();
        const bool cancelStarted = page->requestExecution();
        page->cancelCurrentTask();
        const bool cancelFinished = wait_idle(controller, 60000);
        int notCopied = 0;
        for (const QString& relative : cancelPaths) {
            if (!QFileInfo::exists(QDir(peerRoot).filePath(relative))) {
                ++notCopied;
            }
        }
        const QString cancelDetail = page->resultDetailText();
        recorder.check(cancelPreview && cancelStarted && cancelFinished && notCopied > 0 &&
                           page->resultSummaryText().contains(QStringLiteral("已取消")) &&
                           (cancelDetail.contains(QStringLiteral("执行前复核已取消")) ||
                            cancelDetail.contains(QStringLiteral("事务日志："))),
                       QStringLiteral("P3：取消保持未执行项；执行前取消不创建事务日志"),
                       QStringLiteral("计划 %1 项，未执行 %2 项，摘要=%3")
                           .arg(cancelPlanned)
                           .arg(notCopied)
                           .arg(page->resultSummaryText()));

        // 24h. Transaction recovery: an unfinished journal written into the
        // material space is recovered when the profile is loaded, and both the
        // sync page and the log report it.
        const std::filesystem::path spacePath = path_from_utf8(spaceRoot.toStdString());
        const std::string recoveryTask = "self-check-recover";
        const std::filesystem::path journalPath = tx_journal_path(spacePath, recoveryTask);
        TxHeader header;
        header.task_id = recoveryTask;
        header.mapping_id = mapping.mapping_id;
        header.device_pair = mapping.device_id;
        header.source_root = localRoot.toStdString();
        header.target_root = peerRoot.toStdString();
        header.created_utc = QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString();
        TxEntry entry;
        entry.path = "推送.txt";
        entry.phase = TxPhase::kPlanned;
        const bool journalWritten =
            append_tx_header(journalPath, header) && append_tx_entry(journalPath, header, entry);
        const int logsBefore = window->logsPage()->lineCount();
        const QStringList recoveryNotes = window->recoverSyncTransactions();
        const QString recoveryText = page->recoveryText();
        const bool recoveryShown =
            journalWritten && !recoveryNotes.isEmpty() &&
            recoveryNotes.join(QLatin1Char('\n')).contains(QString::fromStdString(recoveryTask)) &&
            page->recoveryVisible() &&
            recoveryText.contains(QString::fromStdString(recoveryTask)) &&
            window->logsPage()->lineCount() > logsBefore;
        recorder.check(recoveryShown,
                       QStringLiteral("P3：启动事务恢复提示进入同步页与日志页"),
                       QStringLiteral("日志写入=%1 提示 %2 条，日志行 %3→%4")
                           .arg(journalWritten)
                           .arg(recoveryNotes.size())
                           .arg(logsBefore)
                           .arg(window->logsPage()->lineCount()));

        window->setProfileFile(previousProfileFile);
        pump(60);
    }

    // P4a's receive surface has a separate task store and never supplies a
    // remote filesystem path to the P3 executor.
    {
        QTemporaryDir workspace;
        LegacyReceiveDialog receiveDialog(workspace.path(), QStringLiteral("ui-legacy"), window);
        receiveDialog.show();
        pump(60);
        auto* address = receiveDialog.findChild<QLineEdit*>(QStringLiteral("legacyAddress"));
        auto* username = receiveDialog.findChild<QLineEdit*>(QStringLiteral("legacyUsername"));
        auto* password = receiveDialog.findChild<QLineEdit*>(QStringLiteral("legacyPassword"));
        auto* receive = receiveDialog.findChild<Button*>(QStringLiteral("legacyReceive"));
        recorder.check(window->findChild<Button*>(QStringLiteral("legacyReceiveEntry")) &&
                       receive && !receive->isEnabled() && !receiveDialog.receive_selected(),
                       QStringLiteral("P4a：正式接收入口与读取能力门槛"));
        address->setFocus();
        pump(20);
        QKeyEvent tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
        QApplication::sendEvent(address, &tab);
        pump(20);
        recorder.check(receiveDialog.focusWidget() == username && password->echoMode() == QLineEdit::Password,
                       QStringLiteral("P4a：原生表单键盘导航与密码遮蔽"));
        bool geometry = true;
        for (int variant = 0; variant < 3; ++variant) {
            theme.apply(variant == 1 ? ThemeMode::kDark : ThemeMode::kLight,
                        MotionOverride::kOn, TransparencyOverride::kOn, variant == 2 ? 1.5 : 1.0);
            pump(40);
            auto* scroll = receiveDialog.findChild<QScrollArea*>();
            for (QWidget* control : {static_cast<QWidget*>(address), static_cast<QWidget*>(username),
                                     static_cast<QWidget*>(password)}) {
                scroll->ensureWidgetVisible(control); pump(30);
                const QRect bounds(control->mapTo(scroll->viewport(), QPoint()), control->size());
                geometry = geometry && scroll->viewport()->rect().contains(bounds) &&
                    control->height() >= control->sizeHint().height();
            }
            // The committed action lives in the sticky footer outside the scroll
            // area: it must stay inside the window at every text scale.
            for (QWidget* action : {static_cast<QWidget*>(receive),
                                    static_cast<QWidget*>(receiveDialog.findChild<Button*>(
                                        QStringLiteral("legacyInspect")))}) {
                const QRect bounds(action->mapTo(&receiveDialog, QPoint()), action->size());
                geometry = geometry && receiveDialog.rect().contains(bounds) &&
                    action->height() >= action->minimumSizeHint().height() && action->isVisible();
            }
            scroll->verticalScrollBar()->setValue(0); pump(30);
            const QString shot = evidence_path(QStringLiteral("build/evidence/desktop/p4a-receive-%1.png").arg(variant));
            QDir().mkpath(QFileInfo(shot).absolutePath());
            geometry = receiveDialog.grab().save(shot) && geometry;
        }
        recorder.check(geometry && theme.reduceMotion(),
                       QStringLiteral("P4a：深浅色、150% 文字缩放与减少动态的窗口证据"));
        address->setText(QStringLiteral("file:///invalid"));
        password->setText(QStringLiteral("transient-test-password"));
        const bool receiveStarted = receiveDialog.inspect_node();
        QElapsedTimer wait;
        wait.start();
        while (receiveDialog.busy() && wait.elapsed() < 5000) pump(5);
        recorder.check(receiveStarted && !receiveDialog.busy() && password->text().isEmpty() &&
                       receiveDialog.entry_count() == 0 && !receive->isEnabled(),
                       QStringLiteral("P4a：非法节点异步失败并清空密码输入"));
        receiveDialog.close();

        // Opt-in real service run. The source path is read-only; all server
        // configuration and data live in this test's dedicated directory.
        const QString reference = qEnvironmentVariable("STSYNC_LEGACY_REFERENCE");
        if (!reference.isEmpty()) {
            const QString source = workspace.filePath(QStringLiteral("source"));
            QDir().mkpath(source);
            QFile file(source + QStringLiteral("/手机样本.txt"));
            const QByteArray payload("native-window-receive\n");
            const bool prepared = file.open(QIODevice::WriteOnly) && file.write(payload) == payload.size();
            file.close();
            QFile additional(source + QStringLiteral("/追加样本.txt"));
            const bool additionalPrepared = additional.open(QIODevice::WriteOnly) &&
                additional.write(payload) == payload.size();
            additional.close();
            QProcess service;
            service.setProgram(QStringLiteral("C:/Program Files/nodejs/node.exe"));
            service.setArguments({evidence_path(QStringLiteral("tools/fixtures/legacy-agent.cjs")), reference, source});
            service.start();
            const bool serviceRunning = prepared && additionalPrepared && service.waitForStarted(5000) && service.waitForReadyRead(10000);
            const auto credentials = QJsonDocument::fromJson(service.readLine()).object();
            const QString endpoint = QStringLiteral("http://127.0.0.1:%1/").arg(credentials.value("port").toInt());
            const auto awaitDialog = [](LegacyReceiveDialog& surface) {
                QElapsedTimer timeout;
                timeout.start();
                while (surface.busy() && timeout.elapsed() < 15000) pump(5);
                return !surface.busy();
            };
            LegacyReceiveDialog connected(workspace.path(), QStringLiteral("ui-legacy"), window);
            connected.show();
            auto* node = connected.findChild<QLineEdit*>(QStringLiteral("legacyAddress"));
            auto* user = connected.findChild<QLineEdit*>(QStringLiteral("legacyUsername"));
            auto* secret = connected.findChild<QLineEdit*>(QStringLiteral("legacyPassword"));
            node->setText(endpoint);
            user->setText(credentials.value("username").toString());
            secret->setText(QStringLiteral("wrong"));
            const bool rejected = serviceRunning && connected.inspect_node() && awaitDialog(connected);
            recorder.check(rejected && connected.entry_count() == 0 && !connected.receive_selected(),
                           QStringLiteral("P4a：真实窗口拒绝错误认证并阻止接收"));
            secret->setText(credentials.value("password").toString());
            const bool inspected = connected.inspect_node() && awaitDialog(connected);
            recorder.check(inspected && connected.entry_count() == 2 && secret->text().isEmpty(),
                           QStringLiteral("P4a：真实窗口读取专用服务清单"));
            const bool received = connected.receive_selected() && awaitDialog(connected);
            const auto tasks = legacy_receive_tasks(workspace.path());
            bool saved = false;
            if (!tasks.isEmpty()) {
                QFile result(workspace.path() + "/.stsync/legacy-receive/" + tasks.front().id + "/content");
                saved = result.open(QIODevice::ReadOnly) && result.readAll() == payload && tasks.front().received;
            }
            recorder.check(received && saved && connected.status_text().contains(QStringLiteral("已校验")),
                           QStringLiteral("P4a：真实窗口完成暂存且保存接收回执"));
            auto* table = connected.findChild<QTableView*>(QStringLiteral("legacyManifest"));
            table->setFocus();
            QKeyEvent selectAll(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
            QApplication::sendEvent(table, &selectAll);
            recorder.check(table->selectionModel()->selectedRows().size() == 2,
                           QStringLiteral("P4a：键盘全选可同时选择多个文件"));
            const bool batchReceived = connected.receive_selected() && awaitDialog(connected);
            const auto batchTasks = legacy_receive_tasks(workspace.path());
            bool batchSaved = batchReceived && batchTasks.size() == 2;
            for (const auto& task : batchTasks) {
                QFile result(workspace.path() + "/.stsync/legacy-receive/" + task.id + "/content");
                batchSaved = batchSaved && task.received && result.open(QIODevice::ReadOnly) && result.readAll() == payload;
            }
            recorder.check(batchSaved, QStringLiteral("P4a：真实窗口多文件接收逐项校验并复用已有任务"));
            connected.close();
            LegacyReceiveDialog reopened(workspace.path(), QStringLiteral("ui-legacy"), window);
            reopened.show();
            auto* selector = reopened.findChild<QComboBox*>(QStringLiteral("legacyRecoveryTasks"));
            const bool listed = selector->count() == 3;
            if (listed) selector->setCurrentIndex(1);
            reopened.findChild<QLineEdit*>(QStringLiteral("legacyUsername"))->setText(credentials.value("username").toString());
            reopened.findChild<QLineEdit*>(QStringLiteral("legacyPassword"))->setText(credentials.value("password").toString());
            const bool resumed = listed && reopened.inspect_node() && awaitDialog(reopened) &&
                reopened.receive_selected() && awaitDialog(reopened);
            recorder.check(resumed && reopened.status_text().contains(QStringLiteral("已校验")),
                           QStringLiteral("P4a：重开窗口后核对节点并恢复已有任务"));
            const QString shot = evidence_path(QStringLiteral("build/evidence/desktop/p4a-receive-result.png"));
            recorder.check(reopened.grab().save(shot),
                           QStringLiteral("P4a：真实接收结果窗口截图"));
            reopened.close();
            service.kill();
            service.waitForFinished(5000);
        }
    }
    {
        QTemporaryDir workspace;
        const auto identityPath = workspace.filePath("client.identity");
        NativeConnectionDialog nativeDialog(identityPath, window);
        nativeDialog.show();
        pump(60);
        auto* connectButton = nativeDialog.findChild<Button*>("nativeConnect");
        auto* confirm = nativeDialog.findChild<Button*>("nativeConfirmPairing");
        auto* host = nativeDialog.findChild<QLineEdit*>("nativeHost");
        auto* pin = nativeDialog.findChild<QLineEdit*>("nativePeerFingerprint");
        auto* port = nativeDialog.findChild<QSpinBox*>("nativePort");
        recorder.check(window->findChild<Button*>("nativeConnectionEntry") &&
            !confirm->isEnabled() && !nativeDialog.connect_node() &&
            !nativeDialog.findChild<QWidget*>("nativeDiagnostics")->isVisible(),
            QStringLiteral("P4b：正式连接入口在身份准备与配对前保持能力门槛"));
        auto* shareChoose = nativeDialog.findChild<Button*>("nativeShareChoose");
        auto* shareStop = nativeDialog.findChild<Button*>("nativeShareStop");
        auto* queryButton = nativeDialog.findChild<Button*>("nativeQueryTasks");
        auto* shareStatus = nativeDialog.findChild<QLabel*>("nativeShareStatus");
        auto* shareProgress = nativeDialog.findChild<QWidget*>("nativeShareProgress");
        auto* remoteTasksEmpty = nativeDialog.findChild<QLabel*>("nativeRemoteTasksEmpty");
        recorder.check(shareChoose != nullptr && shareStop != nullptr && queryButton != nullptr &&
                           shareStatus != nullptr && shareProgress != nullptr &&
                           remoteTasksEmpty != nullptr && !shareChoose->isEnabled() &&
                           !shareStop->isEnabled() && !shareProgress->isVisible() &&
                           shareStatus->text().contains(QStringLiteral("连接手机后")),
                       QStringLiteral("P4b：共享给手机区块在连接前保持门槛、进度隐藏并有空状态"));
        const auto waitFor = [](const std::function<bool()>& predicate) {
            QElapsedTimer timer; timer.start();
            while (!predicate() && timer.elapsed() < 10000) pump(5);
            return predicate();
        };
        NativeIdentity local;
        QString error;
        const bool prepared = (nativeDialog.preparing() || nativeDialog.prepare_identity() || !nativeDialog.preparing()) && waitFor([&] { return !nativeDialog.preparing(); }) &&
            load_native_identity(identityPath, &local, &error);
        recorder.check(prepared && connectButton->isEnabled() &&
            nativeDialog.findChild<QLabel*>("nativeLocalIdentity")->text().contains(native_fingerprint(local.certificate)),
            QStringLiteral("P4b：自动准备连接并将完整身份收进开发诊断"));
        nativeDialog.findChild<Button*>("nativeDiagnosticsToggle")->click();
        host->setFocus();
        QKeyEvent tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
        QApplication::sendEvent(host, &tab);
        pump(20);
        recorder.check((port->hasFocus() || port->isAncestorOf(nativeDialog.focusWidget())) && pin->maxLength() == 64,
            QStringLiteral("P4b：手动连接表单键盘导航与完整指纹输入"));
        host->setText("127.0.0.1");
        pin->setText("invalid");
        recorder.check(!nativeDialog.connect_node() && !nativeDialog.authenticated(),
            QStringLiteral("P4b：非法指纹在建立连接前被拒绝"));
        class Server : public QTcpServer {
        public:
            QString path, pin;
            NativeSession* session{nullptr};
            void incomingConnection(qintptr descriptor) override {
                auto* socket = new QSslSocket(this);
                session = new NativeSession(*socket, path, pin, false, socket);
                if (socket->setSocketDescriptor(descriptor)) socket->startServerEncryption();
            }
        } server;
        server.path = workspace.filePath("server.identity");
        server.pin = QString{};
        NativeIdentity peer;
        const bool peerReady = ensure_native_identity(server.path, &peer, &error) && server.listen(QHostAddress::LocalHost, 0);
        pin->clear();
        port->setValue(server.serverPort());
        const bool waiting = peerReady && nativeDialog.connect_node() && waitFor([&] {
            return confirm->isEnabled() && server.session &&
                server.session->state() == NativeSession::State::AwaitingConfirmation;
        });
        const auto sessionState = [](const NativeSession* session) {
            if (session == nullptr) return QStringLiteral("missing");
            switch (session->state()) {
            case NativeSession::State::Connecting: return QStringLiteral("connecting");
            case NativeSession::State::AwaitingConfirmation: return QStringLiteral("awaiting_confirmation");
            case NativeSession::State::Ready: return QStringLiteral("ready");
            case NativeSession::State::Failed: return QStringLiteral("failed");
            case NativeSession::State::Closed: return QStringLiteral("closed");
            }
            return QStringLiteral("unknown");
        };
        const QString pairingDetail = QStringLiteral(
            "peerReady=%1 listen=%2 port=%3 button=%4 client=%5 "
            "serverState=%6 serverError=%7 codeLength=%8")
            .arg(peerReady)
            .arg(server.isListening())
            .arg(server.serverPort())
            .arg(confirm->isEnabled())
            .arg(nativeDialog.connection_diagnostic())
            .arg(sessionState(server.session))
            .arg(server.session != nullptr ? server.session->error() : QStringLiteral("no server session"))
            .arg(server.session != nullptr ? server.session->confirmation_code().size() : 0);
        recorder.check(waiting && !nativeDialog.authenticated() &&
            nativeDialog.findChild<QLabel*>("nativeVerifiedPeer")->text().contains(native_fingerprint(peer.certificate)) &&
            nativeDialog.findChild<QLabel*>("nativeConfirmationCode")->text() == server.session->confirmation_code() &&
            !server.session->confirmation_code().isEmpty(),
            QStringLiteral("P4b：首次连接两端确认码一致且确认前保持等待"), pairingDetail);
        if (waiting) { confirm->click(); server.session->confirm_pairing(true); }
        const bool verified = waitFor([&] { return nativeDialog.authenticated() &&
            nativeDialog.status_text().contains(QStringLiteral("已连接")); });
        recorder.check(verified, QStringLiteral("P4b：真实窗口双方配对与原生会话探测完成"));
        recorder.check(load_native_identity(identityPath, &local, &error) &&
            local.peers.contains(peer.device_id()), QStringLiteral("P4b：窗口配对结果写入受保护凭据"));

        // §14 serve side: grant a folder, show the authorization, then stop it.
        const QString shareRoot = workspace.filePath("shared-folder");
        QDir().mkpath(shareRoot);
        {
            QFile sample(QDir(shareRoot).filePath(QStringLiteral("共享样本.txt")));
            if (sample.open(QIODevice::WriteOnly)) sample.write("shared-content\n");
        }
        const bool granted = nativeDialog.grant_share(shareRoot);
        const bool shareShown = granted && nativeDialog.share_active() &&
            nativeDialog.share_status_text().contains(QStringLiteral("共享已开启")) &&
            shareStop->isEnabled() && !shareChoose->isEnabled() &&
            !shareProgress->isVisible();
        if (shareShown) {
            // Evidence of the authorized state: the share card scrolled to its top.
            auto* shareScroll = nativeDialog.findChild<QScrollArea*>();
            QWidget* cardWidget = nativeDialog.findChild<QWidget*>("nativeShareStatus");
            while (cardWidget != nullptr && qobject_cast<Card*>(cardWidget) == nullptr) {
                cardWidget = cardWidget->parentWidget();
            }
            if (shareScroll != nullptr && cardWidget != nullptr) {
                shareScroll->ensureWidgetVisible(cardWidget);
                shareScroll->verticalScrollBar()->setValue(
                    qMax(0, cardWidget->mapTo(shareScroll->widget(), QPoint()).y() - 8));
                pump(40);
                const QString shot = evidence_path(QStringLiteral(
                    "build/evidence/ui-hig-20261019/share/connection-share-granted.png"));
                QDir().mkpath(QFileInfo(shot).absolutePath());
                nativeDialog.grab().save(shot);
            }
        }
        // Cross-device task query needs the peer to declare task.query. Before the
        // peer attaches a task store the dialog must explain the missing ability.
        nativeDialog.query_remote_tasks();
        const bool missingCapabilityDone =
            waitFor([&] { return !nativeDialog.task_query_pending(); });
        const bool missingCapabilityExplained =
            missingCapabilityDone &&
            (nativeDialog.task_query_error().contains(QStringLiteral("任务查询")) ||
             (remoteTasksEmpty != nullptr &&
              remoteTasksEmpty->text().contains(QStringLiteral("任务查询"))));
        // Now attach a peer task store: an empty result first, then one record.
        NativeTaskStore serverTasks(workspace.filePath("server-tasks"));
        QString taskError;
        bool peerTasks = serverTasks.load(&taskError) && server.session != nullptr;
        if (peerTasks) {
            server.session->attach_task_store(&serverTasks);
            peerTasks = server.session->report_capabilities();
            pump(200);
        }
        nativeDialog.query_remote_tasks();
        const bool emptyQueried = waitFor([&] { return !nativeDialog.task_query_pending(); }) && peerTasks;
        const bool emptyShown = emptyQueried && nativeDialog.remote_task_count() == 0 &&
                                remoteTasksEmpty != nullptr && remoteTasksEmpty->isVisible();
        bool recordSaved = false;
        if (peerTasks) {
            NativeTaskRecord record;
            record.task_id = QStringLiteral("phone-task-1");
            record.peer = local.device_id();
            record.direction = QStringLiteral("receive");
            record.mapping_id = QStringLiteral("phone-mapping");
            record.root_id = QStringLiteral("phone-root");
            record.path = QStringLiteral("手机资料/接收.txt");
            record.digest = QStringLiteral("sha256:") + QString(64, QLatin1Char('a'));
            record.state = QStringLiteral("verified");
            record.size_bytes = 12;
            record.transferred_bytes = 12;
            record.updated_utc = static_cast<quint64>(QDateTime::currentMSecsSinceEpoch()) * 1000000ULL;
            recordSaved = serverTasks.upsert(record, &taskError);
        }
        nativeDialog.query_remote_tasks();
        const bool recordQueried = waitFor([&] { return !nativeDialog.task_query_pending(); }) && recordSaved;
        const bool recordListed = recordQueried && nativeDialog.remote_task_count() == 1 &&
                                  remoteTasksEmpty != nullptr && !remoteTasksEmpty->isVisible();
        const bool stopped = nativeDialog.stop_sharing();
        const bool stopShown = stopped && !nativeDialog.share_active() &&
                               nativeDialog.share_status_text().contains(QStringLiteral("尚未共享"));
        recorder.check(shareShown && missingCapabilityExplained && emptyShown && recordListed && stopShown,
                       QStringLiteral("P4b：共享授权/停止、接收进度区域与跨端任务查询"),
                       QStringLiteral("授权=%1 能力缺失说明=%2 空态=%3 记录=%4 停止=%5")
                           .arg(shareShown)
                           .arg(missingCapabilityExplained)
                           .arg(emptyShown)
                           .arg(recordListed)
                           .arg(stopShown));
        bool geometry = true;
        for (int variant = 0; variant < 3; ++variant) {
            theme.apply(variant == 1 ? ThemeMode::kDark : ThemeMode::kLight,
                MotionOverride::kOn, TransparencyOverride::kOn, variant == 2 ? 1.5 : 1.0);
            nativeDialog.findChild<Button*>("nativeDiagnosticsToggle")->setChecked(true);
            pump(60);
            // The manual form scrolls; the connection action is a sticky footer.
            for (QWidget* widget : {static_cast<QWidget*>(host), static_cast<QWidget*>(pin)}) {
                auto* scroll = nativeDialog.findChild<QScrollArea*>();
                scroll->ensureWidgetVisible(widget);
                pump(20);
                const auto bounds = QRect(widget->mapTo(scroll->viewport(), QPoint(0, 0)), widget->size());
                const bool accessible = scroll->viewport()->rect().intersects(bounds) &&
                    widget->height() >= widget->minimumSizeHint().height();
                if (!accessible) recorder.report.lines.append(QStringLiteral("布局诊断 variant=%1 widget=%2 rect=%3,%4,%5,%6 viewport=%7,%8 minimum=%9")
                    .arg(variant).arg(widget->objectName()).arg(bounds.x()).arg(bounds.y()).arg(bounds.width()).arg(bounds.height())
                    .arg(scroll->viewport()->width()).arg(scroll->viewport()->height()).arg(widget->minimumSizeHint().height()));
                geometry = geometry && accessible;
            }
            // Whichever footer action is currently shown stays inside the sheet.
            for (QWidget* action : {static_cast<QWidget*>(connectButton), static_cast<QWidget*>(confirm),
                                    static_cast<QWidget*>(nativeDialog.findChild<Button*>(
                                        QStringLiteral("nativeDisconnect")))}) {
                if (!action->isVisible()) {
                    continue;
                }
                const auto bounds = QRect(action->mapTo(&nativeDialog, QPoint(0, 0)), action->size());
                const bool accessible = nativeDialog.rect().contains(bounds) &&
                    action->height() >= action->minimumSizeHint().height();
                if (!accessible) recorder.report.lines.append(QStringLiteral("布局诊断 variant=%1 footer=%2 rect=%3,%4,%5,%6 sheet=%7,%8")
                    .arg(variant).arg(action->objectName()).arg(bounds.x()).arg(bounds.y()).arg(bounds.width()).arg(bounds.height())
                    .arg(nativeDialog.width()).arg(nativeDialog.height()));
                geometry = geometry && accessible;
            }
            // Evidence for the new share section: scroll it into view and capture
            // the real dialog at each theme/text-scale variant.
            auto* shareStatusWidget = nativeDialog.findChild<QWidget*>("nativeShareStatus");
            if (shareStatusWidget != nullptr) {
                auto* dialogScroll = nativeDialog.findChild<QScrollArea*>();
                QWidget* shareCard = shareStatusWidget;
                while (shareCard != nullptr && qobject_cast<Card*>(shareCard) == nullptr) {
                    shareCard = shareCard->parentWidget();
                }
                QWidget* cardTarget = shareCard != nullptr ? shareCard : shareStatusWidget;
                dialogScroll->ensureWidgetVisible(cardTarget);
                dialogScroll->verticalScrollBar()->setValue(
                    qMax(0, cardTarget->mapTo(dialogScroll->widget(), QPoint()).y() - 8));
                pump(40);
                const QString shareShot = evidence_path(QStringLiteral(
                    "build/evidence/ui-hig-20261019/share/connection-share-variant%1.png").arg(variant));
                QDir().mkpath(QFileInfo(shareShot).absolutePath());
                geometry = nativeDialog.grab().save(shareShot) && geometry;
            }
            nativeDialog.findChild<Button*>("nativeDiagnosticsToggle")->setChecked(false);
            nativeDialog.findChild<QScrollArea*>()->verticalScrollBar()->setValue(0);
            pump(20);
            const auto shot = evidence_path(QStringLiteral("build/evidence/desktop/p4b-connect-%1.png").arg(variant));
            geometry = nativeDialog.grab().save(shot) && geometry;
        }
        recorder.check(geometry && theme.reduceMotion(),
            QStringLiteral("P4b：深浅色、150% 文字缩放与减少动态的连接窗口证据"));
        nativeDialog.disconnect_node();
        recorder.check(!nativeDialog.authenticated() && !confirm->isEnabled(),
            QStringLiteral("P4b：主动断开收回会话能力并保留设备身份"));
        nativeDialog.close();
    }
    window->switchToPage(0, false);
    pump(60);
    return recorder.report;
}

SelfCheckReport runVisualCheck(MainWindow* window, const QString& directory) {
    Recorder recorder;
    QDir().mkpath(directory);
    Theme& theme = Theme::instance();
    QTemporaryDir workspace;
    const double requestedDpr = qEnvironmentVariable("STSYNC_UI_EXPECTED_DPR",
        qEnvironmentVariable("QT_SCALE_FACTOR")).toDouble();
    recorder.check(requestedDpr > 0 && qAbs(window->devicePixelRatioF() - requestedDpr) < 0.01,
        QStringLiteral("实际窗口像素比例与请求一致"),
        QStringLiteral("requested=%1 actual=%2").arg(requestedDpr).arg(window->devicePixelRatioF()));
    window->loadDemoData(true);
    window->enqueuePreviewTask(QStringLiteral("visual-check"), QStringLiteral("检查任务结果"), QStringLiteral("专用界面验证"));
    window->taskCenter()->setExpanded(true);
    const auto capture = [&](QWidget* target, const QString& name) {
        target->show(); target->raise(); target->activateWindow(); pump(100);
        QStringList problems;
        for (auto* card : target->findChildren<Card*>()) {
            if (card->isVisible() && card->height() < card->minimumSizeHint().height())
                problems.append(QStringLiteral("card-height:%1<%2").arg(card->height()).arg(card->minimumSizeHint().height()));
        }
        for (auto* button : target->findChildren<Button*>()) {
            if (!button->isVisible()) continue;
            const auto minimum = button->minimumSizeHint();
            if (button->width() < minimum.width() || button->height() < minimum.height())
                problems.append(QStringLiteral("%1:%2x%3<%4x%5").arg(button->text())
                    .arg(button->width()).arg(button->height()).arg(minimum.width()).arg(minimum.height()));
        }
        if (target == window) {
            for (auto* button : window->toolbar()->findChildren<Button*>()) {
                if (!button->isVisible()) continue;
                const QRect bounds(button->mapTo(window->toolbar(), QPoint()), button->size());
                if (!window->toolbar()->rect().contains(bounds)) problems.append("toolbar:" + button->text());
            }
        }
        recorder.check(problems.isEmpty(), name + QStringLiteral(" 控件完整尺寸"), problems.join("; "));
        const QPixmap shot = captureWindow(target);
        recorder.check(!shot.isNull() && shot.save(directory + "/" + name + ".png"),
                       name + QStringLiteral(" 真实原生窗口截图"),
                       QStringLiteral("%1x%2").arg(shot.width()).arg(shot.height()));
    };
    for (const auto mode : {ThemeMode::kLight, ThemeMode::kDark}) {
        for (double scale : {1.0, 1.5}) {
            theme.apply(mode, MotionOverride::kOn, TransparencyOverride::kOff, scale);
            for (const QSize size : {QSize(1024, 680), QSize(1440, 1000)}) {
                window->resize(size); pump(100);
                const auto prefix = QStringLiteral("%1-text%2-%3x%4")
                    .arg(mode == ThemeMode::kDark ? "dark" : "light")
                    .arg(qRound(scale * 100)).arg(size.width()).arg(size.height());
                for (const auto& page : {QStringLiteral("tavern"), QStringLiteral("install"),
                     QStringLiteral("sync"), QStringLiteral("settings"), QStringLiteral("logs")}) {
                    window->showPageByKey(page);
                    if (page == "sync") {
                        window->syncPage()->showDirectoryComparison();
                        window->syncPage()->selectRows({0});
                        window->syncPage()->openDetailForProxyRow(0);
                    }
                    capture(window, prefix + "-" + page);
                    if (page == "sync") {
                        window->syncPage()->detailPanel()->closePanel(false);
                        pump(100);
                        auto* scroll = window->findChild<QScrollArea*>("syncLeftScroll");
                        recorder.check(scroll && scroll->isVisible() &&
                            scroll->viewport()->width() >= theme.scaled(300) &&
                            scroll->viewport()->height() >= theme.scaled(140),
                            prefix + QStringLiteral(" 关闭详情后列表保留可用宽度"));
                        capture(window, prefix + "-sync-list");
                    }
                }
                SetupDialog setup(window); setup.show(); capture(&setup, prefix + "-setup"); setup.close();
                LegacyReceiveDialog receive(workspace.path(), "visual-check", window);
                capture(&receive, prefix + "-receive");
                receive.findChild<QScrollArea*>()->verticalScrollBar()->setValue(
                    receive.findChild<QScrollArea*>()->verticalScrollBar()->maximum());
                capture(&receive, prefix + "-receive-actions"); receive.close();
                NativeConnectionDialog connection(workspace.filePath("identity"), window);
                capture(&connection, prefix + "-connection");
                connection.findChild<QScrollArea*>()->verticalScrollBar()->setValue(
                    connection.findChild<QScrollArea*>()->verticalScrollBar()->maximum());
                capture(&connection, prefix + "-connection-actions"); connection.close();
            }
        }
    }
    // An icon-only button must render identically whether its accessible label
    // is also stored as button text or supplied separately.
    Button icon(QStringLiteral("复制完整文件路径"));
    icon.setIcon(Icon::kCopy); icon.setIconOnly(true);
    icon.setTooltipAndName(QStringLiteral("复制完整文件路径"));
    icon.resize(icon.sizeHint());
    const auto labelled = icon.grab().toImage();
    icon.setText(QString());
    recorder.check(labelled == icon.grab().toImage(), QStringLiteral("图标按钮隐藏文字不参与绘制与居中"));
    recorder.check(!icon.toolTip().isEmpty() && !icon.accessibleName().isEmpty(),
        QStringLiteral("图标按钮具备提示与无障碍名称"));
    icon.setIconOnly(false); icon.setText(QStringLiteral("接收到暂存区"));
    recorder.check(icon.minimumSizeHint() == icon.sizeHint(), QStringLiteral("操作按钮最小宽度保留完整文字"));
    for (const auto mode : {ThemeMode::kLight, ThemeMode::kDark}) {
      theme.apply(mode, MotionOverride::kOn, TransparencyOverride::kOff, 1.5);
      for (bool iconOnly : {false, true}) {
       icon.setIconOnly(iconOnly);
       icon.show();
       for (const auto& state : {QStringLiteral("default"), QStringLiteral("hover"),
          QStringLiteral("pressed"), QStringLiteral("disabled"), QStringLiteral("focus")}) {
        icon.setEnabled(state != "disabled");
        icon.clearFocus();
        QEvent leave(QEvent::Leave); QApplication::sendEvent(&icon, &leave);
        if (state == "hover") { QEvent enter(QEvent::Enter); QApplication::sendEvent(&icon, &enter); pump(200); }
        if (state == "pressed") sendMouse(&icon, QEvent::MouseButtonPress, icon.rect().center());
        if (state == "focus") icon.setFocus(Qt::TabFocusReason);
        icon.resize(icon.sizeHint());
        const auto name = QStringLiteral("%1-%2-%3").arg(mode == ThemeMode::kDark ? "dark" : "light")
            .arg(iconOnly ? "icon" : "button", state);
        recorder.check(icon.grab().save(directory + "/" + name + ".png"), name + QStringLiteral(" 按钮状态截图"));
        if (state == "pressed") sendMouse(&icon, QEvent::MouseButtonRelease, icon.rect().center());
       }
      }
    }
    icon.close();
    const auto cachedIcon = iconPixmap(Icon::kSync, 29, Qt::black, 1.0);
    const auto cacheHit = iconPixmap(Icon::kSync, 29, Qt::black, 1.0);
    const auto denseIcon = iconPixmap(Icon::kSync, 29, Qt::black, 2.0);
    const auto tintedIcon = iconPixmap(Icon::kSync, 29, Qt::red, 1.0);
    const auto resizedIcon = iconPixmap(Icon::kSync, 30, Qt::black, 1.0);
    recorder.check(!cachedIcon.isNull() && cachedIcon.cacheKey() == cacheHit.cacheKey(),
                   QStringLiteral("相同图标尺寸、颜色与像素比例复用已栅格化缓存"));
    recorder.check(denseIcon.width() == 58 && denseIcon.devicePixelRatio() == 2.0 &&
                   denseIcon.cacheKey() != cachedIcon.cacheKey() &&
                   tintedIcon.cacheKey() != cachedIcon.cacheKey() &&
                   resizedIcon.cacheKey() != cachedIcon.cacheKey(),
                   QStringLiteral("图标缓存区分尺寸、颜色与高像素比例"));
    QPixmap detached = cacheHit;
    detached.fill(Qt::transparent);
    recorder.check(iconPixmap(Icon::kSync, 29, Qt::black, 1.0).cacheKey() == cachedIcon.cacheKey(),
                   QStringLiteral("修改返回图标不会污染缓存中的共享图像"));
    bool glyphs = true;
    for (int value = 0; value <= static_cast<int>(Icon::kArrowRight); ++value) {
        const auto glyph = iconPixmap(static_cast<Icon>(value), 24, Qt::black).toImage();
        int ink = 0;
        bool edge = false;
        for (int y = 0; y < glyph.height(); ++y) for (int x = 0; x < glyph.width(); ++x) {
            if (qAlpha(glyph.pixel(x, y)) == 0) continue;
            ++ink;
            edge = edge || x == 0 || y == 0 || x == glyph.width() - 1 || y == glyph.height() - 1;
        }
        glyphs = glyphs && ink > 0 && !edge;
        glyph.save(directory + QStringLiteral("/icon-%1.png").arg(value));
    }
    recorder.check(glyphs, QStringLiteral("全部 SVG 图标在当前像素比例下有内容且笔画未触及裁切边界"));
    return recorder.report;
}

}  // namespace stsync::desktop
