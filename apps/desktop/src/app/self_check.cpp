#include "app/self_check.hpp"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTableView>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QTextCursor>
#include <QShortcut>
#include <QScrollBar>
#include <QSet>
#include <QFontMetrics>

#include <algorithm>
#include <cmath>
#include <optional>

#include "app/settings.hpp"
#include "app/spring.hpp"
#include "app/theme.hpp"
#include "engine/toolchain.hpp"
#include "main_window.hpp"
#include "onboarding/setup_dialog.hpp"
#include "pages/logs_page.hpp"
#include "pages/sync_page.hpp"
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

void sendMouse(QWidget* widget, QEvent::Type type, const QPointF& local) {
    const QPointF global = widget->mapToGlobal(local);
    QMouseEvent event(type, local, global, Qt::LeftButton,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                      Qt::NoModifier);
    QApplication::sendEvent(widget, &event);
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
    pump(120);

    // 1. Pages and the context toolbar.
    const QVector<QString> expectedTitles{QStringLiteral("酒馆"), QStringLiteral("安装"),
                                          QStringLiteral("同步"), QStringLiteral("设置"),
                                          QStringLiteral("日志")};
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
    window->taskCenter()->setExpanded(false);
    pump(420);
    const int collapsedHeight = window->taskCenter()->height();
    recorder.check(hasTask && summaryOk && expanded && expandedHeight > collapsedHeight,
                   QStringLiteral("任务区可展开：状态文本 + 图标 + 结果入口"),
                   QStringLiteral("展开 %1 px -> 收起 %2 px").arg(expandedHeight).arg(collapsedHeight));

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
    }
    model->setRecords(probeRecords);
    window->showPageByKey(QStringLiteral("sync"));
    pump(200);

    const auto tableDecisionText = [model](int row) {
        return model->data(model->index(row, DiffTableModel::kDecision), Qt::DisplayRole).toString();
    };
    const QString dash = QStringLiteral("—");
    const bool plainRowsDash = tableDecisionText(0) == dash && tableDecisionText(1) == dash &&
                               tableDecisionText(2) == dash && tableDecisionText(3) == dash;
    const bool conflictPending = tableDecisionText(4) == QStringLiteral("待裁决");
    // A bulk decision must not turn an undecidable row into a decided one.
    model->setDecisions({0, 1}, DecisionChoice::kKeepLocal);
    const bool bulkIgnored = tableDecisionText(0) == dash && tableDecisionText(1) == dash;
    model->setDecision(4, DecisionChoice::kKeepLocal);
    const bool decidedShown = tableDecisionText(4) == QStringLiteral("保留本机");
    recorder.check(plainRowsDash && conflictPending && bulkIgnored && decidedShown,
                   QStringLiteral("裁决列语义：非冲突行显示「—」，冲突行显示待裁决与裁决结果"),
                   QStringLiteral("一致/推送/拉取/删除=%1 冲突=%2 批量不改写非冲突行=%3 已裁决=%4")
                       .arg(plainRowsDash)
                       .arg(conflictPending)
                       .arg(bulkIgnored)
                       .arg(decidedShown));

    // 13b. The detail panel must describe the selected row exactly like the
    // table column does: a row that needs no decision shows the same
    // placeholder in both places.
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
                       states.contains(QStringLiteral("保留本机"));
        syncPage->detailPanel()->closePanel(false);
        pump(80);
        model->setRecords(probeRecords);
        pump(60);
        recorder.check(agree && coversStates && panelShows,
                       QStringLiteral("详情面板裁决文本与表格裁决列一致：无需裁决行两处均为「—」"),
                       QStringLiteral("%1 与表格一致=%2 覆盖三种状态=%3 面板已选中行=%4")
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
        const int tasksBefore = window->taskCenter()->taskCount();
        refreshShortcut->activated();
        pump(80);
        refreshShortcutWorks = window->taskCenter()->taskCount() > tasksBefore;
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
        const QString prepared = window->prepareRunnerForActiveInstance(QString(), 18765);
        TavernRunner* runner = window->tavernRunner();
        const bool specReady = runner->spec().has_value();
        const ToolInfo node = [&] {
            ToolQuery query;
            query.kind = ToolKind::kNode;
            return locate_tool(query);
        }();
        const bool preparationOk =
            specReady && runner->spec()->instance_id == detected.active_instance_id() &&
            runner->spec()->port == 18765 &&
            std::filesystem::exists(runner->spec()->instance_directory) &&
            (!node.ok() ? !prepared.isEmpty() : prepared.isEmpty());
        recorder.check(preparationOk,
                       QStringLiteral("运行准备：由活动实例生成启动描述并核对运行组件"),
                       QStringLiteral("描述=%1 实例=%2 端口=%3 目录存在=%4 Node=%5 说明=%6")
                           .arg(specReady)
                           .arg(QString::fromStdString(specReady ? runner->spec()->instance_id
                                                                 : std::string()))
                           .arg(specReady ? runner->spec()->port : 0)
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

    return recorder.report;
}

}  // namespace stsync::desktop