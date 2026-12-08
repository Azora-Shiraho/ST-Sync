#pragma once

#include <QPointer>
#include <QString>
#include <QVector>
#include <QWidget>

#include <functional>

#include "app/icons.hpp"

class QVBoxLayout;
class QHBoxLayout;
class QScrollArea;
class QStackedWidget;
class QVariantAnimation;

namespace stsync::desktop {

class Button;
class Card;
class Label;
class ModalSheet;
class InfoSheet;
class TaskSheet;

enum class SheetLayer {
    kTask,
    kInfo,
};

enum class SheetResult {
    kNone = 0,
    kAccepted,
    kRejected,
    kClosed,
    kDontShowAgain,
    kApplied,
};

struct SheetSize {
    int preferredWidth = 520;
    int preferredHeight = 0;  // 0 = fit content up to available host height
    int minWidth = 380;
    int margin = 32;
};

struct GuideTip {
    Icon icon = Icon::kCheck;
    QString title;
    QString detail;
};

// Reusable Apple-style hero + icon-badge feature list widget suitable for InfoSheet bodies.
class GuideTipsView final : public QWidget {
    Q_OBJECT

public:
    GuideTipsView(Icon heroIcon, const QString& title, const QString& subtitle,
                  const QVector<GuideTip>& tips, QWidget* parent = nullptr);
};

// Window-level modal overlay coordinator.
// Guarantees strict Z-order: Window Content < ScrimLayer < TaskLayer < InfoLayer.
// Renders a single coordinated backdrop scrim so stacked sheets never double-darken.
class OverlayHost final : public QWidget {
    Q_OBJECT

public:
    static OverlayHost* of(QWidget* anyInWindow);
    static OverlayHost* existingOf(QWidget* anyInWindow);

    bool hasActiveSheet() const;
    ModalSheet* activeSheet() const;

    // Immediately closes all active & queued sheets (used during MainWindow::closeEvent).
    void abortAll();

    // Cancels any pending/queued InfoSheet matching guideKey.
    void cancelPendingInfo(const QString& guideKey);

    ~OverlayHost() override;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    friend class ModalSheet;
    friend class InfoSheet;
    friend class TaskSheet;

    explicit OverlayHost(QWidget* hostWindow);

    void presentSheet(ModalSheet* sheet);
    void onSheetExited(ModalSheet* sheet);
    void restackAndSync();
    void updateScrimTarget(bool instant = false);
    void relayoutSheets();
    void pumpInfoQueue();

    class ScrimLayer;

    QPointer<QWidget> m_hostWindow;
    ScrimLayer* m_scrim = nullptr;
    QWidget* m_taskLayer = nullptr;
    QWidget* m_infoLayer = nullptr;
    QVector<QPointer<ModalSheet>> m_taskStack;
    QPointer<ModalSheet> m_activeInfo;
    QVector<QPointer<ModalSheet>> m_infoQueue;
    bool m_appFilterInstalled = false;
    bool m_aborting = false;
};

// Base class for all in-window modal sheets managed by OverlayHost.
class ModalSheet : public QWidget {
    Q_OBJECT

public:
    enum class State {
        kIdle,
        kPending,
        kEntering,
        kShown,
        kExiting,
        kClosed,
    };

    ~ModalSheet() override;

    SheetLayer layer() const { return m_layer; }
    State state() const { return m_state; }
    const QString& sheetId() const { return m_sheetId; }
    void setSheetId(const QString& id) { m_sheetId = id; }
    const SheetSize& sheetSize() const { return m_size; }
    void setSheetSize(const SheetSize& size) { m_size = size; }
    void setDismissOnScrimClick(bool allow) { m_dismissOnScrimClick = allow; }
    bool dismissOnScrimClick() const { return m_dismissOnScrimClick; }
    void setCloseGuard(std::function<bool(SheetResult)> guard) { m_closeGuard = std::move(guard); }

    // Non-blocking presentation (preferred). Ownership transfers to OverlayHost.
    void showInWindow(QWidget* anyInWindow);

    // Blocking compatibility presentation using a safe local QEventLoop.
    SheetResult execInWindow(QWidget* anyInWindow);

    // Idempotent close request.
    void closeSheet(SheetResult result = SheetResult::kClosed);

    // Visual dimming applied by OverlayHost when an InfoSheet overlays a TaskSheet.
    void setDimmed(bool dimmed);

signals:
    void aboutToClose(SheetResult result);
    void finished(SheetResult result);

protected:
    ModalSheet(SheetLayer layer, const SheetSize& size, QWidget* parent = nullptr);

    virtual void handleEscape();
    void setCardWidget(Card* card);
    Card* cardWidget() const { return m_card; }

    void resizeEvent(QResizeEvent* event) override;
    bool focusNextPrevChild(bool next) override;

private:
    friend class OverlayHost;
    class TransitionProxy;
    class DimOverlay;

    void beginEnter(OverlayHost* host);
    void finishEnter();
    void beginExit();
    void finishExit();
    void abortImmediately();
    void syncCardGeometry();

    SheetLayer m_layer;
    SheetSize m_size;
    State m_state = State::kIdle;
    SheetResult m_result = SheetResult::kNone;
    QString m_sheetId;
    bool m_dismissOnScrimClick = false;
    bool m_dimmed = false;

    QPointer<OverlayHost> m_host;
    QPointer<QWidget> m_previousFocus;
    Card* m_card = nullptr;
    DimOverlay* m_dimOverlay = nullptr;
    QPointer<TransitionProxy> m_proxy;
    std::function<bool(SheetResult)> m_closeGuard;
};

struct InfoSheetConfig {
    enum class Variant {
        kCloseOnly,
        kAcknowledge,
    };

    Variant variant = Variant::kAcknowledge;
    QString title;  // Optional header title (when content doesn't render its own hero title)
    QString guideKey;
    QString dontShowText = QStringLiteral("不再显示");
    QString confirmText = QStringLiteral("确认");
    SheetSize size{520, 0, 380, 32};
    bool scrollableBody = false;
    bool dismissOnScrimClick = false;
};

// Category 1: Information / Tutorial / Rich-Media Display Sheet (always above TaskSheet).
class InfoSheet final : public ModalSheet {
    Q_OBJECT

public:
    InfoSheet(const InfoSheetConfig& config, QWidget* content, QWidget* parent = nullptr);

    // Convenience helper: checks AppSettings::isGuideDismissed(guideKey) first.
    // Returns nullptr if already dismissed.
    static InfoSheet* showOnce(QWidget* anyInWindow, const InfoSheetConfig& config,
                               QWidget* content,
                               std::function<void(SheetResult)> onFinished = {});

    // Convenience helper for CloseOnly or non-persisted info sheets.
    static InfoSheet* showInfo(QWidget* anyInWindow, const InfoSheetConfig& config,
                               QWidget* content,
                               std::function<void(SheetResult)> onFinished = {});

protected:
    void handleEscape() override;

private:
    InfoSheetConfig m_config;
};

struct TaskSheetConfig {
    enum class Variant {
        kWizard,
        kCloseOnly,
        kApplyOkCancel,
    };

    Variant variant = Variant::kWizard;
    QString title;
    SheetSize size{680, 600, 500, 32};
    // Wizard defaults
    QString cancelText = QStringLiteral("取消");
    QString backText = QStringLiteral("上一步");
    QString nextText = QStringLiteral("下一步");
    bool showStepText = false;
    // ApplyOkCancel defaults
    QString okText = QStringLiteral("确定");
    QString applyText = QStringLiteral("应用");
    bool useScrollArea = false;
    bool compactChrome = false;  // True when hosting an existing dialog that draws its own header/footer
};

// Category 2: Interactive Task / Wizard / Settings Sheet (full custom interactive body).
class TaskSheet final : public ModalSheet {
    Q_OBJECT

public:
    TaskSheet(const TaskSheetConfig& config, QWidget* content, QWidget* parent = nullptr);

    void setHeaderTitle(const QString& title);

    // Wizard controls
    void setCancelText(const QString& text);
    void setCancelVisible(bool visible);
    void setBackVisible(bool visible);
    void setBackEnabled(bool enabled);
    void setNextText(const QString& text);
    void setNextEnabled(bool enabled);
    void setBusy(bool busy);
    void setStepText(const QString& text);  // e.g. "第 2 步，共 4 步" (no indicator dots)

    // ApplyOkCancel controls
    void setDirty(bool dirty);
    void setOkEnabled(bool enabled);

    // Action handlers (return true to allow default close on Ok/Cancel/Apply where applicable).
    void setOnCancel(std::function<void()> cb) { m_onCancel = std::move(cb); }
    void setOnBack(std::function<void()> cb) { m_onBack = std::move(cb); }
    void setOnNext(std::function<void()> cb) { m_onNext = std::move(cb); }
    void setOnApply(std::function<bool()> cb) { m_onApply = std::move(cb); }
    void setOnOk(std::function<bool()> cb) { m_onOk = std::move(cb); }

protected:
    void handleEscape() override;

private:
    TaskSheetConfig m_config;
    Label* m_titleLabel = nullptr;
    Label* m_stepLabel = nullptr;
    Button* m_closeButton = nullptr;
    Button* m_cancelButton = nullptr;
    Button* m_backButton = nullptr;
    Button* m_nextButton = nullptr;
    Button* m_okButton = nullptr;
    Button* m_applyButton = nullptr;
    bool m_busy = false;
    bool m_dirty = false;

    std::function<void()> m_onCancel;
    std::function<void()> m_onBack;
    std::function<void()> m_onNext;
    std::function<bool()> m_onApply;
    std::function<bool()> m_onOk;
};

// Standardized page navigation transitions (strictly respects Theme::reduceMotion()).
// - kTabFade: lateral peer tab switch (crisp cross-fade + subtle vertical settle)
// - kDrillPush / kDrillPop: hierarchical subpage enter / back (directional slide)
enum class PageTransition {
    kTabFade,
    kDrillPush,
    kDrillPop,
};

void animateStackedSwitch(QStackedWidget* stack, QWidget* target, PageTransition transition);
void animateStackedSwitch(QStackedWidget* stack, int targetIndex, PageTransition transition);

}  // namespace stsync::desktop
