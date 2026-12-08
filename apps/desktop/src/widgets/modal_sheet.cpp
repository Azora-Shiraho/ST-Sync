#include "widgets/modal_sheet.hpp"

#include <QApplication>
#include <QEasingCurve>
#include <QEvent>
#include <QEventLoop>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QShortcut>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariantAnimation>

#include <algorithm>
#include <cmath>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "widgets/primitives.hpp"

namespace stsync::desktop {
namespace {

constexpr const char* kOverlayHostProp = "_stsync_overlay_host";

class TintedBadge final : public QWidget {
public:
    TintedBadge(Icon icon, int boxSize, int iconSize, int radius, QWidget* parent)
        : QWidget(parent), m_icon(icon), m_iconSize(iconSize), m_radius(radius) {
        setFixedSize(boxSize, boxSize);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        QColor bg = theme.tokens().accent;
        bg.setAlphaF(theme.isDark() ? 0.18f : 0.10f);
        p.setPen(Qt::NoPen);
        p.setBrush(bg);
        p.drawRoundedRect(QRectF(rect()), m_radius, m_radius);
        paintAnimatedIcon(p, m_icon, QRectF(rect()).center(), m_iconSize,
                          theme.tokens().accent, 0.0, 0.0, true, 0.0);
    }

private:
    Icon m_icon;
    int m_iconSize;
    int m_radius;
};

}  // namespace

// ---------------------------------------------------------------------------
// GuideTipsView
// ---------------------------------------------------------------------------

GuideTipsView::GuideTipsView(Icon heroIcon, const QString& title, const QString& subtitle,
                             const QVector<GuideTip>& tips, QWidget* parent)
    : QWidget(parent) {
    const Theme& theme = Theme::instance();
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(theme.scaled(18.0));

    // Centered hero icon + title + subtitle.
    // Never call setAlignment(Qt::AlignHCenter) on a QVBoxLayout containing word-wrapped QLabels,
    // or Qt will miscalculate heightForWidth and overlap the title onto the badge.
    auto* hero = new QVBoxLayout();
    hero->setContentsMargins(0, 0, 0, theme.scaled(2.0));
    hero->setSpacing(theme.scaled(8.0));

    auto* heroBadge = new TintedBadge(
        heroIcon, theme.scaled(56.0), theme.scaled(26.0), theme.scaled(14.0), this);
    hero->addWidget(heroBadge, 0, Qt::AlignHCenter);
    hero->addSpacing(theme.scaled(6.0));

    if (!title.isEmpty()) {
        auto* titleLbl = new Label(title, TextRole::kTitle, this);
        titleLbl->setAlignment(Qt::AlignHCenter);
        titleLbl->setWordWrap(true);
        titleLbl->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        hero->addWidget(titleLbl);
    }
    if (!subtitle.isEmpty()) {
        auto* subLbl = new Label(subtitle, TextRole::kSecondary, this);
        subLbl->setWordWrap(true);
        subLbl->setAlignment(Qt::AlignHCenter);
        subLbl->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        hero->addWidget(subLbl);
    }
    root->addLayout(hero);

    if (!tips.isEmpty()) {
        auto* tipsWrap = new QVBoxLayout();
        tipsWrap->setContentsMargins(theme.scaled(4.0), theme.scaled(2.0),
                                     theme.scaled(4.0), theme.scaled(4.0));
        tipsWrap->setSpacing(theme.scaled(15.0));
        for (const GuideTip& tip : tips) {
            auto* row = new QHBoxLayout();
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(theme.scaled(14.0));
            auto* badge = new TintedBadge(
                tip.icon, theme.scaled(38.0), theme.scaled(18.0), theme.scaled(10.0), this);
            row->addWidget(badge, 0, Qt::AlignTop);

            auto* col = new QVBoxLayout();
            col->setContentsMargins(0, 0, 0, 0);
            col->setSpacing(theme.scaled(2.0));
            auto* tl = new Label(tip.title, TextRole::kBody, this);
            QFont tf = theme.fontBody();
            tf.setWeight(QFont::DemiBold);
            tl->setFont(tf);
            tl->setWordWrap(true);
            col->addWidget(tl);
            if (!tip.detail.isEmpty()) {
                auto* dl = new Label(tip.detail, TextRole::kCaption, this);
                dl->setWordWrap(true);
                col->addWidget(dl);
            }
            row->addLayout(col, 1);
            tipsWrap->addLayout(row);
        }
        root->addLayout(tipsWrap);
    }
}

// ---------------------------------------------------------------------------
// OverlayHost::ScrimLayer
// ---------------------------------------------------------------------------

class OverlayHost::ScrimLayer final : public QWidget {
public:
    explicit ScrimLayer(OverlayHost* parent) : QWidget(parent), m_host(parent) {
        m_anim = new QVariantAnimation(this);
        m_anim->setEasingCurve(QEasingCurve::OutCubic);
        connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
            m_alpha = v.toDouble();
            update();
        });
        connect(&Theme::instance(), &Theme::changed, this, [this] { update(); });
    }

    void animateTo(double targetAlpha, int durationMs) {
        if (durationMs <= 0 || Theme::instance().reduceMotion()) {
            m_anim->stop();
            m_alpha = targetAlpha;
            update();
            return;
        }
        if (std::abs(m_alpha - targetAlpha) < 0.002 && m_anim->state() != QAbstractAnimation::Running) {
            return;
        }
        m_anim->stop();
        m_anim->setDuration(durationMs);
        m_anim->setStartValue(m_alpha);
        m_anim->setEndValue(targetAlpha);
        m_anim->start();
    }

    double currentAlpha() const { return m_alpha; }

protected:
    void paintEvent(QPaintEvent*) override {
        if (m_alpha <= 0.001) return;
        QPainter p(this);
        const bool dark = Theme::instance().isDark();
        QColor tint = dark ? QColor(0, 0, 0) : QColor(15, 23, 42);
        tint.setAlphaF(std::clamp(m_alpha, 0.0, 1.0));
        p.fillRect(rect(), tint);
    }

    void mousePressEvent(QMouseEvent* event) override {
        event->accept();
        if (m_host == nullptr) return;
        if (ModalSheet* active = m_host->activeSheet()) {
            if (active->dismissOnScrimClick()) {
                active->closeSheet(SheetResult::kClosed);
            }
        }
    }

private:
    OverlayHost* m_host = nullptr;
    QVariantAnimation* m_anim = nullptr;
    double m_alpha = 0.0;
};

// ---------------------------------------------------------------------------
// ModalSheet::TransitionProxy & DimOverlay
// ---------------------------------------------------------------------------

class ModalSheet::TransitionProxy final : public QWidget {
public:
    TransitionProxy(const QPixmap& snapshot, const QRect& targetRect, SheetLayer layer, QWidget* parent)
        : QWidget(parent), m_snapshot(snapshot), m_targetRect(targetRect), m_layer(layer) {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_TranslucentBackground, true);
        setGeometry(parent->rect());
        m_anim = new QVariantAnimation(this);
        connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
            m_progress = v.toDouble();
            update();
        });
    }

    void start(double from, double to, int durationMs, QEasingCurve::Type curve, bool entering,
               std::function<void()> onDone) {
        m_entering = entering;
        m_onDone = std::move(onDone);
        m_anim->stop();
        m_anim->disconnect(this);
        connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
            m_progress = v.toDouble();
            update();
        });
        connect(m_anim, &QVariantAnimation::finished, this, [this] {
            if (auto cb = std::move(m_onDone)) {
                cb();
            }
        });
        m_progress = from;
        m_anim->setDuration(durationMs);
        m_anim->setEasingCurve(curve);
        m_anim->setStartValue(from);
        m_anim->setEndValue(to);
        m_anim->start();
        show();
        raise();
    }

    double progress() const { return m_progress; }

    void stopQuietly() {
        m_onDone = nullptr;
        m_anim->stop();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        if (m_snapshot.isNull() || m_targetRect.isEmpty()) return;
        const double p = std::clamp(m_progress, 0.0, 1.0);
        const Theme& theme = Theme::instance();

        // InfoSheet: gentle airy float-down ("飘落") from slightly above on enter, soft drift down on exit.
        // TaskSheet: crisp grounded lift-in from slightly below on enter, clean settle down on exit.
        double dy = 0.0;
        double scale = 1.0;
        if (m_layer == SheetLayer::kInfo) {
            dy = m_entering ? -theme.scaled(18.0) * (1.0 - p) : theme.scaled(8.0) * (1.0 - p);
            scale = m_entering ? (0.975 + 0.025 * p) : (0.985 + 0.015 * p);
        } else {
            dy = m_entering ? theme.scaled(14.0) * (1.0 - p) : theme.scaled(10.0) * (1.0 - p);
            scale = m_entering ? (0.970 + 0.030 * p) : (0.980 + 0.020 * p);
        }

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.setOpacity(p);

        const QPointF center = QRectF(m_targetRect).center() + QPointF(0.0, dy);
        painter.translate(center);
        painter.scale(scale, scale);
        const QRectF drawRect(-m_targetRect.width() / 2.0, -m_targetRect.height() / 2.0,
                              m_targetRect.width(), m_targetRect.height());
        painter.drawPixmap(drawRect, m_snapshot, QRectF(m_snapshot.rect()));
    }

private:
    QPixmap m_snapshot;
    QRect m_targetRect;
    SheetLayer m_layer = SheetLayer::kTask;
    bool m_entering = true;
    QVariantAnimation* m_anim = nullptr;
    double m_progress = 0.0;
    std::function<void()> m_onDone;
};

class ModalSheet::DimOverlay final : public QWidget {
public:
    explicit DimOverlay(QWidget* parent) : QWidget(parent) {
        setAttribute(Qt::WA_TranslucentBackground, true);
        setAttribute(Qt::WA_TransparentForMouseEvents, false);
        hide();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const Theme& theme = Theme::instance();
        QColor tint = theme.isDark() ? QColor(0, 0, 0, 64) : QColor(15, 23, 42, 34);
        p.setPen(Qt::NoPen);
        p.setBrush(tint);
        const double r = theme.tokens().radiusLayer;
        p.drawRoundedRect(QRectF(rect()), r, r);
    }

    void mousePressEvent(QMouseEvent* event) override { event->accept(); }
};

// ---------------------------------------------------------------------------
// OverlayHost
// ---------------------------------------------------------------------------

OverlayHost* OverlayHost::of(QWidget* anyInWindow) {
    if (anyInWindow == nullptr) return nullptr;
    QWidget* win = anyInWindow->window();
    if (win == nullptr) return nullptr;
    if (auto* existing = existingOf(win)) {
        return existing;
    }
    auto* host = new OverlayHost(win);
    win->setProperty(kOverlayHostProp, QVariant::fromValue<QObject*>(host));
    return host;
}

OverlayHost* OverlayHost::existingOf(QWidget* anyInWindow) {
    if (anyInWindow == nullptr) return nullptr;
    QWidget* win = anyInWindow->window();
    if (win == nullptr) return nullptr;
    const QVariant prop = win->property(kOverlayHostProp);
    return qobject_cast<OverlayHost*>(prop.value<QObject*>());
}

OverlayHost::OverlayHost(QWidget* hostWindow)
    : QWidget(hostWindow), m_hostWindow(hostWindow) {
    setAttribute(Qt::WA_TranslucentBackground, true);
    setGeometry(hostWindow->rect());

    // Strict physical container order: ScrimLayer < TaskLayer < InfoLayer.
    m_scrim = new ScrimLayer(this);
    m_taskLayer = new QWidget(this);
    m_taskLayer->setAttribute(Qt::WA_TranslucentBackground, true);
    m_infoLayer = new QWidget(this);
    m_infoLayer->setAttribute(Qt::WA_TranslucentBackground, true);

    m_scrim->setGeometry(rect());
    m_taskLayer->setGeometry(rect());
    m_infoLayer->setGeometry(rect());

    m_scrim->lower();
    m_taskLayer->raise();
    m_infoLayer->raise();

    hostWindow->installEventFilter(this);
    hide();
}

OverlayHost::~OverlayHost() {
    m_aborting = true;
    if (m_appFilterInstalled && qApp != nullptr) {
        qApp->removeEventFilter(this);
        m_appFilterInstalled = false;
    }
    if (m_hostWindow) {
        m_hostWindow->removeEventFilter(this);
    }
    abortAll();
}

bool OverlayHost::hasActiveSheet() const {
    return activeSheet() != nullptr;
}

ModalSheet* OverlayHost::activeSheet() const {
    if (m_activeInfo && m_activeInfo->state() != ModalSheet::State::kClosed) {
        return m_activeInfo;
    }
    for (int i = m_taskStack.size() - 1; i >= 0; --i) {
        if (m_taskStack[i] && m_taskStack[i]->state() != ModalSheet::State::kClosed) {
            return m_taskStack[i];
        }
    }
    return nullptr;
}

void OverlayHost::presentSheet(ModalSheet* sheet) {
    if (sheet == nullptr || m_aborting) return;

    // Deduplicate by non-empty sheetId.
    if (!sheet->sheetId().isEmpty()) {
        if (m_activeInfo && m_activeInfo->sheetId() == sheet->sheetId()) {
            sheet->deleteLater();
            return;
        }
        for (const auto& queued : m_infoQueue) {
            if (queued && queued->sheetId() == sheet->sheetId()) {
                sheet->deleteLater();
                return;
            }
        }
        for (const auto& task : m_taskStack) {
            if (task && task->sheetId() == sheet->sheetId()) {
                sheet->deleteLater();
                return;
            }
        }
    }

    if (sheet->layer() == SheetLayer::kInfo) {
        sheet->setParent(m_infoLayer);
        if (m_activeInfo && m_activeInfo->state() != ModalSheet::State::kClosed) {
            sheet->m_state = ModalSheet::State::kPending;
            sheet->hide();
            m_infoQueue.append(sheet);
            return;
        }
        m_activeInfo = sheet;
    } else {
        sheet->setParent(m_taskLayer);
        m_taskStack.append(sheet);
    }

    if (!m_appFilterInstalled && qApp != nullptr) {
        qApp->installEventFilter(this);
        m_appFilterInstalled = true;
    }

    if (m_hostWindow) {
        setGeometry(m_hostWindow->rect());
    }
    show();
    restackAndSync();
    updateScrimTarget(false);
    sheet->beginEnter(this);
}

void OverlayHost::onSheetExited(ModalSheet* sheet) {
    if (sheet == nullptr) return;
    if (m_activeInfo == sheet) {
        m_activeInfo = nullptr;
        pumpInfoQueue();
    } else {
        m_taskStack.erase(std::remove_if(m_taskStack.begin(), m_taskStack.end(),
                                         [sheet](const QPointer<ModalSheet>& ptr) {
                                             return !ptr || ptr == sheet;
                                         }),
                          m_taskStack.end());
    }

    restackAndSync();
    if (!hasActiveSheet()) {
        updateScrimTarget(true);
        hide();
        if (m_appFilterInstalled && qApp != nullptr) {
            qApp->removeEventFilter(this);
            m_appFilterInstalled = false;
        }
    } else {
        updateScrimTarget(false);
    }
}

void OverlayHost::pumpInfoQueue() {
    while (!m_infoQueue.isEmpty()) {
        QPointer<ModalSheet> next = m_infoQueue.takeFirst();
        if (!next || next->state() == ModalSheet::State::kClosed) continue;
        m_activeInfo = next;
        restackAndSync();
        updateScrimTarget(false);
        next->beginEnter(this);
        return;
    }
}

void OverlayHost::cancelPendingInfo(const QString& guideKey) {
    if (guideKey.isEmpty()) return;
    for (int i = m_infoQueue.size() - 1; i >= 0; --i) {
        if (m_infoQueue[i] && m_infoQueue[i]->sheetId() == guideKey) {
            QPointer<ModalSheet> doomed = m_infoQueue.takeAt(i);
            doomed->abortImmediately();
        }
    }
}

void OverlayHost::abortAll() {
    m_aborting = true;
    // Abort Info queue first, then active Info, then Task stack top-down.
    auto queued = m_infoQueue;
    m_infoQueue.clear();
    for (const auto& sheet : queued) {
        if (sheet) sheet->abortImmediately();
    }
    if (m_activeInfo) {
        QPointer<ModalSheet> info = m_activeInfo;
        m_activeInfo = nullptr;
        info->abortImmediately();
    }
    auto tasks = m_taskStack;
    m_taskStack.clear();
    for (int i = tasks.size() - 1; i >= 0; --i) {
        if (tasks[i]) tasks[i]->abortImmediately();
    }
    hide();
    if (m_appFilterInstalled && qApp != nullptr) {
        qApp->removeEventFilter(this);
        m_appFilterInstalled = false;
    }
    m_aborting = false;
}

void OverlayHost::restackAndSync() {
    raise();
    m_scrim->lower();
    m_taskLayer->raise();
    m_infoLayer->raise();

    const bool hasInfo = m_activeInfo && m_activeInfo->state() != ModalSheet::State::kClosed;
    for (int i = 0; i < m_taskStack.size(); ++i) {
        if (!m_taskStack[i]) continue;
        const bool isTopTask = (i == m_taskStack.size() - 1);
        // Dim TaskSheet softly whenever an InfoSheet sits above it (or another TaskSheet is on top).
        m_taskStack[i]->setDimmed(hasInfo || !isTopTask);
    }
    m_taskLayer->setAttribute(Qt::WA_TransparentForMouseEvents, m_taskStack.isEmpty());
    m_infoLayer->setAttribute(Qt::WA_TransparentForMouseEvents, !hasInfo);
}

void OverlayHost::updateScrimTarget(bool instant) {
    const bool hasAny = hasActiveSheet();
    if (!hasAny) {
        m_scrim->animateTo(0.0, instant ? 0 : 130);
        return;
    }
    const bool dark = Theme::instance().isDark();
    // Single coordinated scrim alpha (never double-darkened when Info overlays Task).
    const double target = dark ? 0.56 : 0.36;
    m_scrim->animateTo(target, instant ? 0 : 180);
}

void OverlayHost::relayoutSheets() {
    m_scrim->setGeometry(rect());
    m_taskLayer->setGeometry(rect());
    m_infoLayer->setGeometry(rect());
    for (const auto& task : m_taskStack) {
        if (task) {
            task->setGeometry(m_taskLayer->rect());
            task->syncCardGeometry();
        }
    }
    if (m_activeInfo) {
        m_activeInfo->setGeometry(m_infoLayer->rect());
        m_activeInfo->syncCardGeometry();
    }
}

void OverlayHost::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    relayoutSheets();
}

bool OverlayHost::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_hostWindow) {
        if (event->type() == QEvent::Resize) {
            setGeometry(m_hostWindow->rect());
        } else if ((event->type() == QEvent::ChildAdded || event->type() == QEvent::ZOrderChange) &&
                   isVisible()) {
            raise();
        }
        return false;
    }

    if (!isVisible() || !m_hostWindow || !m_hostWindow->isActiveWindow()) {
        return false;
    }
    ModalSheet* active = activeSheet();
    if (active == nullptr) {
        return false;
    }

    auto isInsideActiveSheet = [active](const QObject* obj) -> bool {
        if (obj == nullptr) return false;
        if (const auto* w = qobject_cast<const QWidget*>(obj)) {
            if (w == active || active->isAncestorOf(w)) return true;
            if (QWidget* popup = QApplication::activePopupWidget()) {
                if (w == popup || popup->isAncestorOf(w)) return true;
            }
            return false;
        }
        if (const auto* sc = qobject_cast<const QShortcut*>(obj)) {
            const QObject* p = sc->parent();
            while (p != nullptr) {
                if (p == active) return true;
                p = p->parent();
            }
            return false;
        }
        return false;
    };

    auto focusablesInSheet = [active]() -> QList<QWidget*> {
        QList<QWidget*> result;
        const auto children = active->findChildren<QWidget*>();
        for (QWidget* w : children) {
            if (w == nullptr || !w->isVisibleTo(active) || !w->isEnabled()) continue;
            if ((w->focusPolicy() & Qt::TabFocus) != 0) {
                result.append(w);
            }
        }
        return result;
    };

    if (event->type() == QEvent::Shortcut) {
        if (qobject_cast<const QShortcut*>(watched) != nullptr && !isInsideActiveSheet(watched)) {
            return true;
        }
        return false;
    }

    if (event->type() == QEvent::ShortcutOverride) {
        if (const auto* w = qobject_cast<const QWidget*>(watched)) {
            if (w->window() == m_hostWindow && !isInsideActiveSheet(w)) {
                return true;
            }
        }
        return false;
    }

    if (event->type() == QEvent::FocusIn) {
        if (const auto* w = qobject_cast<const QWidget*>(watched)) {
            if (w->window() == m_hostWindow && !isInsideActiveSheet(w) &&
                QApplication::activePopupWidget() == nullptr) {
                QPointer<ModalSheet> activeGuard(active);
                QTimer::singleShot(0, active, [activeGuard, focusablesInSheet]() {
                    if (!activeGuard || !activeGuard->isVisible()) return;
                    const auto list = focusablesInSheet();
                    if (!list.isEmpty()) {
                        list.first()->setFocus(Qt::ActiveWindowFocusReason);
                    } else {
                        activeGuard->setFocus(Qt::ActiveWindowFocusReason);
                    }
                });
            }
        }
        return false;
    }

    if (event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->key() == Qt::Key_Escape) {
            if (keyEvent->isAutoRepeat()) {
                return true;
            }
            // Only handle Esc if no child popup (e.g. QComboBox dropdown) is open.
            if (QApplication::activePopupWidget() == nullptr) {
                active->handleEscape();
                return true;
            }
        }
        if (QApplication::activePopupWidget() != nullptr) {
            return false;
        }
        if (const auto* w = qobject_cast<const QWidget*>(watched)) {
            if (w->window() == m_hostWindow && !isInsideActiveSheet(w)) {
                const auto list = focusablesInSheet();
                if (!list.isEmpty()) {
                    list.first()->setFocus(Qt::ActiveWindowFocusReason);
                } else {
                    active->setFocus(Qt::ActiveWindowFocusReason);
                }
                return true;
            }
        }
        if (keyEvent->key() == Qt::Key_Tab || keyEvent->key() == Qt::Key_Backtab) {
            const auto list = focusablesInSheet();
            if (list.isEmpty()) {
                active->setFocus(Qt::TabFocusReason);
                return true;
            }
            QWidget* current = QApplication::focusWidget();
            const int idx = list.indexOf(current);
            const bool backward = (keyEvent->key() == Qt::Key_Backtab) ||
                                  (keyEvent->modifiers() & Qt::ShiftModifier);
            int nextIdx = 0;
            if (idx < 0) {
                nextIdx = backward ? (list.size() - 1) : 0;
            } else {
                nextIdx = backward ? ((idx - 1 + list.size()) % list.size()) : ((idx + 1) % list.size());
            }
            list.at(nextIdx)->setFocus(backward ? Qt::BacktabFocusReason : Qt::TabFocusReason);
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// ModalSheet
// ---------------------------------------------------------------------------

ModalSheet::ModalSheet(SheetLayer layer, const SheetSize& size, QWidget* parent)
    : QWidget(parent), m_layer(layer), m_size(size) {
    setAttribute(Qt::WA_TranslucentBackground, true);
    setFocusPolicy(Qt::StrongFocus);
}

ModalSheet::~ModalSheet() = default;

void ModalSheet::setCardWidget(Card* card) {
    m_card = card;
    if (m_card != nullptr) {
        m_card->setParent(this);
        m_card->setElevated(true);
        m_dimOverlay = new DimOverlay(m_card);
    }
}

void ModalSheet::showInWindow(QWidget* anyInWindow) {
    OverlayHost* host = OverlayHost::of(anyInWindow);
    if (host == nullptr) {
        deleteLater();
        return;
    }
    m_previousFocus = QApplication::focusWidget();
    host->presentSheet(this);
}

SheetResult ModalSheet::execInWindow(QWidget* anyInWindow) {
    OverlayHost* host = OverlayHost::of(anyInWindow);
    if (host == nullptr) {
        deleteLater();
        return SheetResult::kClosed;
    }
    QPointer<ModalSheet> self(this);
    SheetResult finalResult = SheetResult::kClosed;
    QEventLoop loop;
    connect(this, &ModalSheet::finished, &loop, [&](SheetResult res) {
        finalResult = res;
        loop.quit();
    });
    connect(host, &QObject::destroyed, &loop, &QEventLoop::quit);
    showInWindow(host);
    if (self && m_state != State::kClosed) {
        loop.exec(QEventLoop::DialogExec);
    }
    return finalResult;
}

void ModalSheet::closeSheet(SheetResult result) {
    if (m_state == State::kExiting || m_state == State::kClosed) return;
    if (m_closeGuard && !m_closeGuard(result)) {
        return;
    }
    m_result = result;
    if (m_state == State::kPending || m_state == State::kIdle) {
        abortImmediately();
        return;
    }
    emit aboutToClose(m_result);
    beginExit();
}

void ModalSheet::handleEscape() {
    closeSheet(SheetResult::kClosed);
}

void ModalSheet::setDimmed(bool dimmed) {
    m_dimmed = dimmed;
    if (m_dimOverlay != nullptr && m_card != nullptr) {
        m_dimOverlay->setGeometry(m_card->rect());
        m_dimOverlay->setVisible(dimmed);
        if (dimmed) m_dimOverlay->raise();
    }
}

void ModalSheet::beginEnter(OverlayHost* host) {
    m_host = host;
    m_state = State::kEntering;
    QWidget* layerParent = parentWidget();
    if (layerParent != nullptr) {
        setGeometry(layerParent->rect());
    }
    syncCardGeometry();
    show();
    raise();

    if (Theme::instance().reduceMotion() || m_card == nullptr || m_card->size().isEmpty()) {
        finishEnter();
        return;
    }

    // Snapshot the laid-out card for crisp, effect-free entrance animation.
    m_card->show();
    if (QLayout* lay = m_card->layout()) {
        lay->activate();
    }
    const QPixmap snap = m_card->grab();
    const QRect targetRect = m_card->geometry();
    m_card->hide();

    if (m_proxy) {
        m_proxy->stopQuietly();
        m_proxy->deleteLater();
    }
    m_proxy = new TransitionProxy(snap, targetRect, m_layer, this);
    const int enterMs = (m_layer == SheetLayer::kInfo) ? 220 : 200;
    m_proxy->start(0.0, 1.0, enterMs, QEasingCurve::OutCubic, true, [this] {
        if (m_state == State::kEntering) {
            finishEnter();
        }
    });
}

void ModalSheet::finishEnter() {
    if (m_proxy) {
        m_proxy->stopQuietly();
        m_proxy->hide();
        m_proxy->deleteLater();
        m_proxy = nullptr;
    }
    if (m_card != nullptr) {
        syncCardGeometry();
        m_card->show();
        if (m_dimmed && m_dimOverlay != nullptr) {
            m_dimOverlay->setGeometry(m_card->rect());
            m_dimOverlay->show();
            m_dimOverlay->raise();
        }
    }
    m_state = State::kShown;
    setFocus(Qt::ActiveWindowFocusReason);
}

void ModalSheet::beginExit() {
    m_state = State::kExiting;
    if (Theme::instance().reduceMotion() || m_card == nullptr || !isVisible()) {
        finishExit();
        return;
    }

    double startProgress = 1.0;
    QPixmap snap;
    QRect targetRect = m_card->geometry();
    if (m_proxy && m_proxy->isVisible()) {
        startProgress = m_proxy->progress();
        m_proxy->stopQuietly();
        m_proxy->start(startProgress, 0.0, std::max(60, static_cast<int>(130 * startProgress)),
                       QEasingCurve::InCubic, false, [this] {
                           if (m_state == State::kExiting) {
                               finishExit();
                           }
                       });
        return;
    }

    snap = m_card->grab();
    m_card->hide();
    m_proxy = new TransitionProxy(snap, targetRect, m_layer, this);
    m_proxy->start(1.0, 0.0, 130, QEasingCurve::InCubic, false, [this] {
        if (m_state == State::kExiting) {
            finishExit();
        }
    });
}

void ModalSheet::finishExit() {
    if (m_state == State::kClosed) return;
    m_state = State::kClosed;
    if (m_proxy) {
        m_proxy->stopQuietly();
        m_proxy->deleteLater();
        m_proxy = nullptr;
    }
    hide();

    QPointer<OverlayHost> host = m_host;
    QPointer<QWidget> prevFocus = m_previousFocus;
    const SheetResult res = m_result;

    if (host) {
        host->onSheetExited(this);
    }
    if (prevFocus && prevFocus->isVisible() && prevFocus->isEnabled()) {
        prevFocus->setFocus(Qt::OtherFocusReason);
    }

    emit finished(res);
    deleteLater();
}

void ModalSheet::abortImmediately() {
    if (m_state == State::kClosed) return;
    m_state = State::kClosed;
    if (m_result == SheetResult::kNone) {
        m_result = SheetResult::kClosed;
    }
    if (m_proxy) {
        m_proxy->stopQuietly();
        m_proxy->deleteLater();
        m_proxy = nullptr;
    }
    hide();
    emit finished(m_result);
    deleteLater();
}

void ModalSheet::syncCardGeometry() {
    if (m_card == nullptr) return;
    const Theme& theme = Theme::instance();
    const int margin = theme.scaled(static_cast<double>(m_size.margin));
    const int availW = std::max(240, width() - margin * 2);
    const int availH = std::max(200, height() - margin * 2);

    const int prefW = theme.scaled(static_cast<double>(m_size.preferredWidth));
    const int minW = std::min(availW, theme.scaled(static_cast<double>(m_size.minWidth)));
    const int cardW = std::clamp(prefW, minW, availW);

    int cardH = 0;
    if (m_size.preferredHeight > 0) {
        const int prefH = theme.scaled(static_cast<double>(m_size.preferredHeight));
        cardH = std::min(prefH, availH);
    } else {
        m_card->setFixedWidth(cardW);
        if (QLayout* lay = m_card->layout()) {
            lay->activate();
        }
        const int hfw = m_card->hasHeightForWidth() ? m_card->heightForWidth(cardW)
                                                    : m_card->sizeHint().height();
        cardH = std::min(std::max(hfw, theme.scaled(180.0)), availH);
    }

    const int x = (width() - cardW) / 2;
    const int y = (height() - cardH) / 2;
    m_card->setMinimumSize(cardW, cardH);
    m_card->setMaximumSize(cardW, cardH);
    m_card->setGeometry(x, y, cardW, cardH);
    if (m_dimOverlay != nullptr) {
        m_dimOverlay->setGeometry(m_card->rect());
    }
}

void ModalSheet::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (m_proxy && m_state == State::kEntering) {
        // Only settle if the host actually changed dimensions; ignore the initial show() resize event!
        if (m_proxy->size() != size()) {
            finishEnter();
        }
        return;
    }
    syncCardGeometry();
}

bool ModalSheet::focusNextPrevChild(bool next) {
    if (m_card == nullptr) return QWidget::focusNextPrevChild(next);
    // Keep keyboard Tab cycling within this modal sheet.
    const bool moved = QWidget::focusNextPrevChild(next);
    if (QWidget* focused = QApplication::focusWidget()) {
        if (!m_card->isAncestorOf(focused) && focused != m_card) {
            m_card->setFocus(next ? Qt::TabFocusReason : Qt::BacktabFocusReason);
            return true;
        }
    }
    return moved;
}

// ---------------------------------------------------------------------------
// InfoSheet (Category 1)
// ---------------------------------------------------------------------------

InfoSheet::InfoSheet(const InfoSheetConfig& config, QWidget* content, QWidget* parent)
    : ModalSheet(SheetLayer::kInfo, config.size, parent), m_config(config) {
    setDismissOnScrimClick(config.dismissOnScrimClick);
    if (!config.guideKey.isEmpty()) {
        setSheetId(QStringLiteral("info:") + config.guideKey);
    }
    if (!config.title.isEmpty()) {
        setAccessibleName(config.title);
    }

    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* card = new Card(this);
    setCardWidget(card);
    auto* body = card->body();
    body->setContentsMargins(theme.scaled(32.0), theme.scaled(26.0),
                             theme.scaled(32.0), theme.scaled(24.0));
    body->setSpacing(theme.scaled(16.0));

    if (config.variant == InfoSheetConfig::Variant::kCloseOnly || !config.title.isEmpty()) {
        auto* topRow = new QHBoxLayout();
        topRow->setContentsMargins(0, 0, 0, 0);
        topRow->setSpacing(theme.scaled(t.spaceSm));
        if (!config.title.isEmpty()) {
            auto* titleLbl = new Label(config.title, TextRole::kTitle, card);
            titleLbl->setWordWrap(true);
            topRow->addWidget(titleLbl, 1, Qt::AlignVCenter);
        } else {
            topRow->addStretch(1);
        }
        if (config.variant == InfoSheetConfig::Variant::kCloseOnly) {
            auto* closeBtn = new Button(QString(), card);
            closeBtn->setVariant(Button::Variant::kGhost);
            closeBtn->setIcon(Icon::kClose);
            closeBtn->setIconOnly(true);
            closeBtn->setTooltipAndName(QStringLiteral("关闭"));
            connect(closeBtn, &QAbstractButton::clicked, this, [this] {
                closeSheet(SheetResult::kClosed);
            });
            topRow->addWidget(closeBtn, 0, Qt::AlignTop);
        }
        body->addLayout(topRow);
    }

    if (content != nullptr) {
        if (config.scrollableBody) {
            auto* scroll = new QScrollArea(card);
            scroll->setWidgetResizable(true);
            scroll->setFrameShape(QFrame::NoFrame);
            scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            scroll->setAttribute(Qt::WA_TranslucentBackground, true);
            scroll->viewport()->setAttribute(Qt::WA_TranslucentBackground, true);
            content->setParent(scroll);
            scroll->setWidget(content);
            body->addWidget(scroll, 1);
        } else {
            content->setParent(card);
            body->addWidget(content, 1);
        }
    }

    if (config.variant == InfoSheetConfig::Variant::kAcknowledge) {
        auto* footer = new QHBoxLayout();
        footer->setContentsMargins(0, theme.scaled(6.0), 0, 0);
        footer->setSpacing(theme.scaled(t.spaceSm));
        footer->addStretch(1);

        auto* dontShowBtn = new Button(config.dontShowText, card);
        dontShowBtn->setVariant(Button::Variant::kGhost);
        dontShowBtn->setCompact(true);
        connect(dontShowBtn, &QAbstractButton::clicked, this, [this] {
            if (!m_config.guideKey.isEmpty()) {
                AppSettings::instance().setGuideDismissed(m_config.guideKey, true);
            }
            closeSheet(SheetResult::kDontShowAgain);
        });
        footer->addWidget(dontShowBtn);

        auto* confirmBtn = new Button(config.confirmText, card);
        confirmBtn->setVariant(Button::Variant::kPrimary);
        confirmBtn->setCompact(true);
        connect(confirmBtn, &QAbstractButton::clicked, this, [this] {
            closeSheet(SheetResult::kAccepted);
        });
        footer->addWidget(confirmBtn);
        body->addLayout(footer);
    }
}

void InfoSheet::handleEscape() {
    // Esc closes without persisting "don't show again".
    closeSheet(SheetResult::kClosed);
}

InfoSheet* InfoSheet::showOnce(QWidget* anyInWindow, const InfoSheetConfig& config,
                               QWidget* content, std::function<void(SheetResult)> onFinished) {
    if (!config.guideKey.isEmpty() && AppSettings::instance().isGuideDismissed(config.guideKey)) {
        if (content != nullptr) content->deleteLater();
        return nullptr;
    }
    return showInfo(anyInWindow, config, content, std::move(onFinished));
}

InfoSheet* InfoSheet::showInfo(QWidget* anyInWindow, const InfoSheetConfig& config,
                               QWidget* content, std::function<void(SheetResult)> onFinished) {
    auto* sheet = new InfoSheet(config, content);
    if (onFinished) {
        connect(sheet, &ModalSheet::finished, sheet,
                [cb = std::move(onFinished)](SheetResult res) mutable { cb(res); },
                Qt::QueuedConnection);
    }
    sheet->showInWindow(anyInWindow);
    return sheet;
}

// ---------------------------------------------------------------------------
// TaskSheet (Category 2)
// ---------------------------------------------------------------------------

TaskSheet::TaskSheet(const TaskSheetConfig& config, QWidget* content, QWidget* parent)
    : ModalSheet(SheetLayer::kTask, config.size, parent), m_config(config) {
    if (!config.title.isEmpty()) {
        setAccessibleName(config.title);
    }

    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* card = new Card(this);
    setCardWidget(card);

    if (config.compactChrome) {
        card->setPadded(false);
        if (content != nullptr) {
            content->setParent(card);
            card->body()->addWidget(content, 1);
        }
        return;
    }

    auto* body = card->body();
    body->setContentsMargins(theme.scaled(28.0), theme.scaled(24.0),
                             theme.scaled(28.0), theme.scaled(20.0));
    body->setSpacing(theme.scaled(t.spaceMd));

    // Header
    if (!config.title.isEmpty() || config.variant == TaskSheetConfig::Variant::kCloseOnly) {
        auto* header = new QHBoxLayout();
        header->setContentsMargins(0, 0, 0, 0);
        header->setSpacing(theme.scaled(t.spaceSm));
        m_titleLabel = new Label(config.title, TextRole::kTitle, card);
        m_titleLabel->setWordWrap(true);
        header->addWidget(m_titleLabel, 1, Qt::AlignVCenter);

        if (config.variant == TaskSheetConfig::Variant::kCloseOnly) {
            m_closeButton = new Button(QString(), card);
            m_closeButton->setVariant(Button::Variant::kGhost);
            m_closeButton->setIcon(Icon::kClose);
            m_closeButton->setIconOnly(true);
            m_closeButton->setTooltipAndName(QStringLiteral("关闭"));
            connect(m_closeButton, &QAbstractButton::clicked, this, [this] {
                if (m_onCancel) {
                    m_onCancel();
                } else {
                    closeSheet(SheetResult::kClosed);
                }
            });
            header->addWidget(m_closeButton, 0, Qt::AlignTop);
        }
        body->addLayout(header);
    }

    // Body
    if (content != nullptr) {
        if (config.useScrollArea) {
            auto* scroll = new QScrollArea(card);
            scroll->setWidgetResizable(true);
            scroll->setFrameShape(QFrame::NoFrame);
            scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            scroll->setAttribute(Qt::WA_TranslucentBackground, true);
            scroll->viewport()->setAttribute(Qt::WA_TranslucentBackground, true);
            content->setParent(scroll);
            scroll->setWidget(content);
            body->addWidget(scroll, 1);
        } else {
            content->setParent(card);
            body->addWidget(content, 1);
        }
    }

    // Footer
    if (config.variant == TaskSheetConfig::Variant::kWizard) {
        body->addWidget(new Divider(card));
        auto* footer = new QHBoxLayout();
        footer->setContentsMargins(0, 0, 0, 0);
        footer->setSpacing(theme.scaled(t.spaceSm));

        m_cancelButton = new Button(config.cancelText, card);
        m_cancelButton->setVariant(Button::Variant::kGhost);
        connect(m_cancelButton, &QAbstractButton::clicked, this, [this] {
            if (m_onCancel) {
                m_onCancel();
            } else {
                closeSheet(SheetResult::kRejected);
            }
        });
        footer->addWidget(m_cancelButton);
        footer->addStretch(1);

        if (config.showStepText) {
            m_stepLabel = new Label(QString(), TextRole::kCaption, card);
            footer->addWidget(m_stepLabel, 0, Qt::AlignVCenter);
            footer->addStretch(1);
        }

        m_backButton = new Button(config.backText, card);
        m_backButton->setVariant(Button::Variant::kSecondary);
        m_backButton->setVisible(false);  // Hidden on step 1 by default
        connect(m_backButton, &QAbstractButton::clicked, this, [this] {
            if (m_onBack) m_onBack();
        });
        footer->addWidget(m_backButton);

        m_nextButton = new Button(config.nextText, card);
        m_nextButton->setVariant(Button::Variant::kPrimary);
        connect(m_nextButton, &QAbstractButton::clicked, this, [this] {
            if (m_onNext) {
                m_onNext();
            } else {
                closeSheet(SheetResult::kAccepted);
            }
        });
        footer->addWidget(m_nextButton);
        body->addLayout(footer);
    } else if (config.variant == TaskSheetConfig::Variant::kApplyOkCancel) {
        body->addWidget(new Divider(card));
        auto* footer = new QHBoxLayout();
        footer->setContentsMargins(0, 0, 0, 0);
        footer->setSpacing(theme.scaled(t.spaceSm));
        footer->addStretch(1);

        m_okButton = new Button(config.okText, card);
        m_okButton->setVariant(Button::Variant::kPrimary);
        connect(m_okButton, &QAbstractButton::clicked, this, [this] {
            if (!m_onOk || m_onOk()) {
                closeSheet(SheetResult::kAccepted);
            }
        });
        footer->addWidget(m_okButton);

        m_cancelButton = new Button(config.cancelText, card);
        m_cancelButton->setVariant(Button::Variant::kSecondary);
        connect(m_cancelButton, &QAbstractButton::clicked, this, [this] {
            if (m_onCancel) {
                m_onCancel();
            } else {
                closeSheet(SheetResult::kRejected);
            }
        });
        footer->addWidget(m_cancelButton);

        m_applyButton = new Button(config.applyText, card);
        m_applyButton->setVariant(Button::Variant::kSecondary);
        m_applyButton->setEnabled(false);
        m_applyButton->setToolTip(QStringLiteral("没有未保存的更改"));
        connect(m_applyButton, &QAbstractButton::clicked, this, [this] {
            if (m_onApply && m_onApply()) {
                setDirty(false);
            }
        });
        footer->addWidget(m_applyButton);
        body->addLayout(footer);
    }
}

void TaskSheet::setHeaderTitle(const QString& title) {
    if (m_titleLabel != nullptr) m_titleLabel->setText(title);
    setAccessibleName(title);
}

void TaskSheet::setCancelText(const QString& text) {
    if (m_cancelButton != nullptr) m_cancelButton->setText(text);
}

void TaskSheet::setCancelVisible(bool visible) {
    if (m_cancelButton != nullptr) m_cancelButton->setVisible(visible);
}

void TaskSheet::setBackVisible(bool visible) {
    if (m_backButton != nullptr) m_backButton->setVisible(visible);
}

void TaskSheet::setBackEnabled(bool enabled) {
    if (m_backButton != nullptr) m_backButton->setEnabled(enabled);
}

void TaskSheet::setNextText(const QString& text) {
    if (m_nextButton != nullptr) m_nextButton->setText(text);
}

void TaskSheet::setNextEnabled(bool enabled) {
    if (m_nextButton != nullptr) m_nextButton->setEnabled(enabled);
}

void TaskSheet::setBusy(bool busy) {
    m_busy = busy;
    if (m_nextButton != nullptr) {
        m_nextButton->setSpinning(busy);
        m_nextButton->setEnabled(!busy);
    }
    if (m_backButton != nullptr) {
        m_backButton->setEnabled(!busy);
    }
    if (m_closeButton != nullptr) {
        m_closeButton->setEnabled(!busy);
    }
}

void TaskSheet::setStepText(const QString& text) {
    if (m_stepLabel != nullptr) m_stepLabel->setText(text);
}

void TaskSheet::setDirty(bool dirty) {
    m_dirty = dirty;
    if (m_applyButton != nullptr) {
        m_applyButton->setEnabled(dirty);
        m_applyButton->setToolTip(dirty ? QString() : QStringLiteral("没有未保存的更改"));
    }
}

void TaskSheet::setOkEnabled(bool enabled) {
    if (m_okButton != nullptr) m_okButton->setEnabled(enabled);
}

void TaskSheet::handleEscape() {
    if (m_busy) return;
    if (m_onCancel) {
        m_onCancel();
    } else {
        closeSheet(SheetResult::kRejected);
    }
}

// ---------------------------------------------------------------------------
// PageTransitionOverlay & animateStackedSwitch
// ---------------------------------------------------------------------------

namespace {

class PageTransitionOverlay final : public QWidget {
public:
    PageTransitionOverlay(const QPixmap& fromSnap, const QPixmap& toSnap,
                          PageTransition transition, QWidget* parent)
        : QWidget(parent), m_from(fromSnap), m_to(toSnap), m_transition(transition) {
        setObjectName(QStringLiteral("stsyncPageTransitionOverlay"));
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setGeometry(parent->rect());
        raise();
        show();

        const int durationMs = (transition == PageTransition::kTabFade) ? 150 : 210;
        m_anim = new QVariantAnimation(this);
        m_anim->setDuration(durationMs);
        m_anim->setStartValue(0.0);
        m_anim->setEndValue(1.0);
        m_anim->setEasingCurve(QEasingCurve::OutCubic);
        connect(m_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
            m_progress = v.toDouble();
            if (parentWidget() != nullptr && geometry() != parentWidget()->rect()) {
                m_anim->stop();
                hide();
                deleteLater();
                return;
            }
            update();
        });
        connect(m_anim, &QVariantAnimation::finished, this, [this] {
            hide();
            deleteLater();
        });
        m_anim->start();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        QPainter painter(this);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.fillRect(rect(), theme.tokens().window);

        const double p = std::clamp(m_progress, 0.0, 1.0);
        if (m_transition == PageTransition::kTabFade) {
            // Lateral peer switch: gentle cross-fade + subtle vertical settle.
            if (!m_from.isNull()) {
                painter.save();
                painter.setOpacity(std::max(0.0, 1.0 - p * 1.25));
                painter.drawPixmap(QPointF(0.0, 0.0), m_from);
                painter.restore();
            }
            if (!m_to.isNull()) {
                painter.save();
                painter.setOpacity(p);
                const double dy = theme.scaled(10.0) * (1.0 - p);
                painter.drawPixmap(QPointF(0.0, dy), m_to);
                painter.restore();
            }
            return;
        }

        // Hierarchical drill-in (push) / back (pop): directional horizontal slide.
        const double dir = (m_transition == PageTransition::kDrillPush) ? 1.0 : -1.0;
        const double outX = -dir * theme.scaled(28.0) * p;
        const double inX = dir * theme.scaled(44.0) * (1.0 - p);

        if (!m_from.isNull()) {
            painter.save();
            painter.setOpacity(std::max(0.0, 1.0 - p * 1.15));
            painter.drawPixmap(QPointF(outX, 0.0), m_from);
            painter.restore();
        }
        if (!m_to.isNull()) {
            painter.save();
            painter.setOpacity(0.25 + 0.75 * p);
            painter.drawPixmap(QPointF(inX, 0.0), m_to);
            painter.restore();
        }
    }

private:
    QPixmap m_from;
    QPixmap m_to;
    PageTransition m_transition;
    QVariantAnimation* m_anim = nullptr;
    double m_progress = 0.0;
};

}  // namespace

void animateStackedSwitch(QStackedWidget* stack, QWidget* target, PageTransition transition) {
    if (stack == nullptr || target == nullptr) return;
    const int idx = stack->indexOf(target);
    if (idx >= 0) {
        animateStackedSwitch(stack, idx, transition);
    }
}

void animateStackedSwitch(QStackedWidget* stack, int targetIndex, PageTransition transition) {
    if (stack == nullptr || targetIndex < 0 || targetIndex >= stack->count()) return;
    if (stack->currentIndex() == targetIndex) return;

    for (QWidget* old : stack->findChildren<QWidget*>(
             QStringLiteral("stsyncPageTransitionOverlay"), Qt::FindDirectChildrenOnly)) {
        old->hide();
        old->deleteLater();
    }

    if (!stack->isVisible() || Theme::instance().reduceMotion() || stack->width() < 80 || stack->height() < 80) {
        stack->setCurrentIndex(targetIndex);
        return;
    }

    const QPixmap fromSnap = stack->grab();
    stack->setCurrentIndex(targetIndex);
    if (QWidget* nextWidget = stack->currentWidget()) {
        if (QLayout* lay = nextWidget->layout()) {
            lay->activate();
        }
    }
    const QPixmap toSnap = stack->grab();
    new PageTransitionOverlay(fromSnap, toSnap, transition, stack);
}

}  // namespace stsync::desktop
