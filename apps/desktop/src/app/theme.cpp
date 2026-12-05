#include "app/theme.hpp"
#include "app/icons.hpp"

#include <QAbstractButton>
#include <QAbstractNativeEventFilter>
#include <QApplication>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QLabel>
#include <QLayout>
#include <QLinearGradient>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointer>
#include <QProgressBar>
#include <QSettings>
#include <QStyle>
#include <QStyleHints>
#include <QTimer>
#include <QWidget>
#include <QtGlobal>

#include <cmath>
#include <algorithm>
#include <utility>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace stsync::desktop {
namespace {

QString hex(const QColor& color) {
    return color.name(QColor::HexArgb);
}

// Windows exposes the client-area animation flag, the high-contrast flag and
// the transparency preference separately; the settings page explains which one
// is currently in effect.
bool platformAnimationsEnabled() {
#ifdef Q_OS_WIN
    BOOL enabled = TRUE;
    if (::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        return enabled != FALSE;
    }
#endif
    return true;
}

bool platformTransparencyEnabled() {
#ifdef Q_OS_WIN
    QSettings personalize(QStringLiteral(
                              "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"),
                          QSettings::NativeFormat);
    const QVariant value = personalize.value(QStringLiteral("EnableTransparency"));
    if (value.isValid()) {
        return value.toInt() != 0;
    }
#endif
    return true;
}

bool platformHighContrast() {
#ifdef Q_OS_WIN
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof(contrast);
    if (::SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0)) {
        return (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
#endif
    return false;
}

// Watches WM_SETTINGCHANGE so an operating-system switch to reduced motion,
// high contrast or the transparency preference is picked up immediately.
class PlatformSettingsFilter final : public QAbstractNativeEventFilter {
public:
    explicit PlatformSettingsFilter(Theme* theme) : m_theme(theme) {}

    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override {
        Q_UNUSED(result);
#ifdef Q_OS_WIN
        if (eventType == "windows_generic_MSG" && message != nullptr) {
            const MSG* msg = static_cast<const MSG*>(message);
            if (msg->message == WM_SETTINGCHANGE || msg->message == WM_THEMECHANGED ||
                msg->message == WM_SYSCOLORCHANGE) {
                m_theme->refreshFromSystem();
            }
        }
#else
        Q_UNUSED(eventType);
        Q_UNUSED(message);
#endif
        return false;
    }

private:
    Theme* m_theme;
};

struct PaletteSet {
    ThemeTokens tokens;
};

PaletteSet lightSet() {
    PaletteSet set;
    ThemeTokens& t = set.tokens;
    t.window = QColor(0xF6, 0xF3, 0xEC);
    t.sidebar = QColor(0xEF, 0xEC, 0xE4);
    t.toolbar = QColor(0xFA, 0xF8, 0xF4);
    t.surface = QColor(0xFF, 0xFF, 0xFF);
    t.surfaceRaised = QColor(0xFF, 0xFF, 0xFF);
    t.surfaceSunken = QColor(0xF2, 0xEF, 0xE8);
    t.scrim = QColor(0x18, 0x1E, 0x2C, 72);
    t.border = QColor(0x1C, 0x24, 0x38, 28);
    t.borderStrong = QColor(0x1C, 0x24, 0x38, 56);
    t.textPrimary = QColor(0x18, 0x1E, 0x2C);
    t.textSecondary = QColor(0x59, 0x62, 0x75);
    t.textDisabled = QColor(0x97, 0x9F, 0xAE);
    t.textOnAccent = QColor(0xFF, 0xFF, 0xFF);
    t.accent = QColor(0x2B, 0x5C, 0xE6);
    t.accentHover = QColor(0x22, 0x4C, 0xC8);
    t.accentPressed = QColor(0x1B, 0x3E, 0xA8);
    t.accentSoft = QColor(0x2B, 0x5C, 0xE6, 28);
    t.hover = QColor(0x18, 0x1E, 0x2C, 13);
    t.pressed = QColor(0x18, 0x1E, 0x2C, 26);
    t.focus = QColor(0x2B, 0x5C, 0xE6);
    t.selection = QColor(0x2B, 0x5C, 0xE6, 36);
    t.selectionText = QColor(0x18, 0x1E, 0x2C);
    t.success = QColor(0x12, 0x80, 0x5C);
    t.successSoft = QColor(0x12, 0x80, 0x5C, 30);
    t.warning = QColor(0xB8, 0x6B, 0x00);
    t.warningSoft = QColor(0xB8, 0x6B, 0x00, 32);
    t.danger = QColor(0xD1, 0x34, 0x38);
    t.dangerSoft = QColor(0xD1, 0x34, 0x38, 30);
    t.info = QColor(0x1E, 0x6F, 0xD9);
    t.infoSoft = QColor(0x1E, 0x6F, 0xD9, 30);
    t.neutralSoft = QColor(0x18, 0x1E, 0x2C, 15);
    t.scrollThumb = QColor(0x18, 0x1E, 0x2C, 54);
    return set;
}

PaletteSet darkSet() {
    PaletteSet set;
    ThemeTokens& t = set.tokens;
    t.window = QColor(0x0F, 0x13, 0x1C);
    t.sidebar = QColor(0x14, 0x19, 0x25);
    t.toolbar = QColor(0x16, 0x1C, 0x29);
    t.surface = QColor(0x1B, 0x22, 0x31);
    t.surfaceRaised = QColor(0x21, 0x29, 0x3B);
    t.surfaceSunken = QColor(0x12, 0x17, 0x22);
    t.scrim = QColor(0, 0, 0, 136);
    t.border = QColor(0xFF, 0xFF, 0xFF, 28);
    t.borderStrong = QColor(0xFF, 0xFF, 0xFF, 56);
    t.textPrimary = QColor(0xF1, 0xF4, 0xFA);
    t.textSecondary = QColor(0xA2, 0xAD, 0xC2);
    t.textDisabled = QColor(0x68, 0x73, 0x89);
    t.textOnAccent = QColor(0x0A, 0x12, 0x24);
    t.accent = QColor(0x6B, 0x9B, 0xFF);
    t.accentHover = QColor(0x85, 0xAD, 0xFF);
    t.accentPressed = QColor(0x54, 0x87, 0xF2);
    t.accentSoft = QColor(0x6B, 0x9B, 0xFF, 46);
    t.hover = QColor(0xFF, 0xFF, 0xFF, 15);
    t.pressed = QColor(0xFF, 0xFF, 0xFF, 28);
    t.focus = QColor(0x85, 0xAD, 0xFF);
    t.selection = QColor(0x6B, 0x9B, 0xFF, 68);
    t.selectionText = QColor(0xFF, 0xFF, 0xFF);
    t.success = QColor(0x3D, 0xD6, 0x9E);
    t.successSoft = QColor(0x3D, 0xD6, 0x9E, 40);
    t.warning = QColor(0xF5, 0xB8, 0x41);
    t.warningSoft = QColor(0xF5, 0xB8, 0x41, 40);
    t.danger = QColor(0xFF, 0x6B, 0x6B);
    t.dangerSoft = QColor(0xFF, 0x6B, 0x6B, 42);
    t.info = QColor(0x66, 0xB2, 0xFF);
    t.infoSoft = QColor(0x66, 0xB2, 0xFF, 40);
    t.neutralSoft = QColor(0xFF, 0xFF, 0xFF, 20);
    t.scrollThumb = QColor(0xFF, 0xFF, 0xFF, 66);
    return set;
}

// Ensures every QMenu (tray menu, context menus, SpringMenu) and QComboBox popup
// uses a translucent frameless popup window on Windows so rounded QSS corners never
// sit inside an ugly opaque square window frame.
class PopupSurfaceFilter final : public QObject {
public:
    explicit PopupSurfaceFilter(QObject* parent = nullptr) : QObject(parent) {
        m_clock.start();
        m_progressTimer.setInterval(16);
        connect(&m_progressTimer, &QTimer::timeout, this, [this] {
            bool anyActive = false;
            for (int i = m_animatedBars.size() - 1; i >= 0; --i) {
                QProgressBar* bar = m_animatedBars[i].data();
                if (bar == nullptr) {
                    m_animatedBars.removeAt(i);
                    continue;
                }
                const bool indeterminate = bar->minimum() == 0 && bar->maximum() == 0;
                const bool partial = bar->maximum() > bar->minimum() &&
                                     bar->value() > bar->minimum() &&
                                     bar->value() < bar->maximum();
                if (bar->isVisible() && (indeterminate || partial) && !Theme::instance().reduceMotion()) {
                    bar->update();
                    anyActive = true;
                } else if (!bar->isVisible()) {
                    m_animatedBars.removeAt(i);
                }
            }
            if (!anyActive) {
                m_progressTimer.stop();
            }
        });
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Paint) {
            if (auto* bar = qobject_cast<QProgressBar*>(watched)) {
                paintSleekProgressBar(bar);
                return true;
            }
        }
        if (event->type() == QEvent::Polish || event->type() == QEvent::Show) {
            if (auto* bar = qobject_cast<QProgressBar*>(watched)) {
                trackProgressBar(bar);
            }
            if (auto* widget = qobject_cast<QWidget*>(watched)) {
                const bool isMenu = qobject_cast<QMenu*>(widget) != nullptr;
                const bool isComboPopup =
                    widget->metaObject()->className() == QByteArray("QComboBoxPrivateContainer");
                if ((isMenu || isComboPopup) && !widget->testAttribute(Qt::WA_TranslucentBackground)) {
                    widget->setWindowFlags(widget->windowFlags() | Qt::FramelessWindowHint |
                                           Qt::NoDropShadowWindowHint);
                    widget->setAttribute(Qt::WA_TranslucentBackground, true);
                    if (isComboPopup) {
                        widget->setStyleSheet(QStringLiteral(
                            "QComboBoxPrivateContainer { background: transparent; border: none; }"));
                    }
                }
                if (event->type() == QEvent::Show) {
                    if (auto* box = qobject_cast<QMessageBox*>(widget)) {
                        const Theme& theme = Theme::instance();
                        const ThemeTokens& t = theme.tokens();
                        const auto iconKind = box->icon();
                        const bool warningIcon = iconKind == QMessageBox::Warning ||
                                                 iconKind == QMessageBox::Critical;

                        // Replace legacy Windows system pixmap with a clean vector rounded badge.
                        if (!box->property("stsyncStyled").toBool()) {
                            box->setProperty("stsyncStyled", true);
                            if (iconKind != QMessageBox::NoIcon) {
                                const double dpr = std::max(1.0, box->devicePixelRatioF());
                                const int logical = theme.scaled(40.0);
                                QPixmap pm(qRound(logical * dpr), qRound(logical * dpr));
                                pm.setDevicePixelRatio(dpr);
                                pm.fill(Qt::transparent);
                                QPainter painter(&pm);
                                painter.setRenderHint(QPainter::Antialiasing, true);
                                QColor fg = t.accent;
                                Icon glyph = Icon::kInfo;
                                if (iconKind == QMessageBox::Critical) {
                                    fg = t.danger;
                                    glyph = Icon::kAlert;
                                } else if (iconKind == QMessageBox::Warning) {
                                    fg = t.warning;
                                    glyph = Icon::kAlert;
                                }
                                QColor bg = fg;
                                bg.setAlphaF(theme.isDark() ? 0.18f : 0.11f);
                                painter.setPen(Qt::NoPen);
                                painter.setBrush(bg);
                                const QRectF rect(0.0, 0.0, logical, logical);
                                painter.drawRoundedRect(rect, theme.scaled(11.0), theme.scaled(11.0));
                                paintAnimatedIcon(painter, glyph, rect.center(), theme.scaled(20.0),
                                                  fg, 0.0, 0.0, true, 0.0);
                                painter.end();
                                box->setIconPixmap(pm);
                            }
                            if (QLayout* lay = box->layout()) {
                                const int padH = theme.scaled(22.0);
                                const int padTop = theme.scaled(20.0);
                                const int padBot = theme.scaled(18.0);
                                lay->setContentsMargins(padH, padTop, padH, padBot);
                                lay->setSpacing(theme.scaled(14.0));
                            }
                            if (auto* mainLabel = box->findChild<QLabel*>(QStringLiteral("qt_msgbox_label"))) {
                                mainLabel->setWordWrap(true);
                                mainLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
                            }
                            if (auto* infoLabel = box->findChild<QLabel*>(QStringLiteral("qt_msgbox_informativelabel"))) {
                                infoLabel->setWordWrap(true);
                                infoLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
                            }
                            box->setMinimumWidth(theme.scaled(380.0));
                            if (QLayout* lay = box->layout()) {
                                lay->invalidate();
                                lay->activate();
                            }
                            box->adjustSize();
                        }

                        for (QAbstractButton* btn : box->buttons()) {
                            const auto role = box->buttonRole(btn);
                            const auto stdBtn = box->standardButton(btn);
                            // Localize default English Qt standard buttons cleanly.
                            const QString rawText = btn->text().remove(QLatin1Char('&')).trimmed();
                            if (stdBtn == QMessageBox::Ok && (rawText == QLatin1String("OK") || rawText == QLatin1String("Ok"))) {
                                btn->setText(QStringLiteral("确定"));
                            } else if (stdBtn == QMessageBox::Cancel && rawText == QLatin1String("Cancel")) {
                                btn->setText(QStringLiteral("取消"));
                            } else if (stdBtn == QMessageBox::Yes && rawText == QLatin1String("Yes")) {
                                btn->setText(QStringLiteral("确定"));
                            } else if (stdBtn == QMessageBox::No && rawText == QLatin1String("No")) {
                                btn->setText(QStringLiteral("取消"));
                            } else if (stdBtn == QMessageBox::Close && rawText == QLatin1String("Close")) {
                                btn->setText(QStringLiteral("关闭"));
                            }

                            btn->setCursor(Qt::PointingHandCursor);
                            btn->setFocusPolicy(Qt::ClickFocus);
                            const bool isPrimary =
                                role == QMessageBox::AcceptRole || role == QMessageBox::YesRole ||
                                stdBtn == QMessageBox::Ok || stdBtn == QMessageBox::Yes;
                            const QString text = btn->text();
                            const bool isDanger =
                                isPrimary &&
                                (warningIcon || text.contains(QStringLiteral("移除")) ||
                                 text.contains(QStringLiteral("删除")) ||
                                 text.contains(QStringLiteral("覆盖")) ||
                                 text.contains(QStringLiteral("清除")) ||
                                 text.contains(QStringLiteral("退出")));
                            const char* roleName =
                                isDanger ? "danger" : (isPrimary ? "primary" : "secondary");
                            if (btn->property("stsyncRole").toString() != QLatin1String(roleName)) {
                                btn->setProperty("stsyncRole", QString::fromLatin1(roleName));
                                if (btn->style() != nullptr) {
                                    btn->style()->unpolish(btn);
                                    btn->style()->polish(btn);
                                }
                            }
                        }
                    }
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void trackProgressBar(QProgressBar* bar) {
        if (bar == nullptr) return;
        for (const auto& existing : m_animatedBars) {
            if (existing.data() == bar) {
                if (!Theme::instance().reduceMotion() && !m_progressTimer.isActive()) {
                    m_progressTimer.start();
                }
                return;
            }
        }
        m_animatedBars.append(bar);
        if (!Theme::instance().reduceMotion() && !m_progressTimer.isActive()) {
            m_progressTimer.start();
        }
    }

    void paintSleekProgressBar(QProgressBar* bar) {
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        const bool indeterminate = bar->minimum() == 0 && bar->maximum() == 0;
        const bool partial = bar->maximum() > bar->minimum() &&
                             bar->value() > bar->minimum() &&
                             bar->value() < bar->maximum();
        if ((indeterminate || partial) && bar->isVisible() && !theme.reduceMotion()) {
            trackProgressBar(bar);
        }

        QPainter painter(bar);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QRectF bounds = QRectF(bar->rect());
        if (bounds.width() <= 1.0 || bounds.height() <= 1.0) return;
        const double h = bounds.height();
        const double r = h / 2.0;

        QPainterPath trackClip;
        trackClip.addRoundedRect(bounds, r, r);
        painter.setClipPath(trackClip);

        // Soft translucent pill track.
        QColor trackColor = t.accent;
        trackColor.setAlphaF(theme.isDark() ? 0.16f : 0.12f);
        painter.setPen(Qt::NoPen);
        painter.setBrush(trackColor);
        painter.drawRoundedRect(bounds, r, r);

        const double sec = static_cast<double>(m_clock.elapsed()) / 1000.0;
        const QColor accentHead = theme.isDark() ? t.accent.lighter(124) : t.accent.lighter(116);

        auto drawCapsule = [&](double startFrac, double endFrac) {
            const double x0 = bounds.left() + bounds.width() * std::clamp(startFrac, 0.0, 1.0);
            const double x1 = bounds.left() + bounds.width() * std::clamp(endFrac, 0.0, 1.0);
            const double w = x1 - x0;
            if (w <= 1.0) return;
            const QRectF seg(x0, bounds.top(), w, h);
            QLinearGradient grad(seg.left(), seg.top(), seg.right(), seg.top());
            QColor tailColor = t.accent;
            tailColor.setAlphaF(0.72f);
            grad.setColorAt(0.0, tailColor);
            grad.setColorAt(0.65, t.accent);
            grad.setColorAt(1.0, accentHead);
            painter.setBrush(grad);
            painter.drawRoundedRect(seg, r, r);
        };

        if (indeterminate) {
            if (theme.reduceMotion()) {
                drawCapsule(0.31, 0.69);
                return;
            }
            // Dual-wave non-linear Material 3 / Linear indeterminate sweep (1.85s cycle).
            const double u = std::fmod(sec, 1.85) / 1.85;
            const double head1 = std::pow(std::clamp(u / 0.62, 0.0, 1.0), 0.72);
            const double tail1 = std::pow(std::clamp((u - 0.20) / 0.66, 0.0, 1.0), 1.85);
            if (head1 > tail1 + 0.005) {
                drawCapsule(tail1, head1);
            }
            const double head2 = std::pow(std::clamp((u - 0.50) / 0.44, 0.0, 1.0), 0.78);
            const double tail2 = std::pow(std::clamp((u - 0.66) / 0.34, 0.0, 1.0), 1.55);
            if (head2 > tail2 + 0.005) {
                drawCapsule(tail2, head2);
            }
        } else if (bar->maximum() > bar->minimum()) {
            const double span = static_cast<double>(bar->maximum() - bar->minimum());
            const double frac = std::clamp(static_cast<double>(bar->value() - bar->minimum()) / span, 0.0, 1.0);
            if (frac > 0.001) {
                const QRectF fill(bounds.left(), bounds.top(), std::max(h, bounds.width() * frac), h);
                QLinearGradient grad(fill.left(), fill.top(), fill.right(), fill.top());
                grad.setColorAt(0.0, t.accent);
                grad.setColorAt(1.0, accentHead);
                painter.setBrush(grad);
                painter.drawRoundedRect(fill, r, r);

                // Subtle moving sheen across active determinate fill.
                if (frac < 0.999 && !theme.reduceMotion()) {
                    const double s = std::fmod(sec, 2.2) / 2.2;
                    const double sheenW = std::max(24.0, bounds.width() * 0.22);
                    const double cx = fill.left() - sheenW + (fill.width() + sheenW * 2.0) * s;
                    QLinearGradient sheen(cx - sheenW / 2.0, fill.top(), cx + sheenW / 2.0, fill.top());
                    sheen.setColorAt(0.0, QColor(255, 255, 255, 0));
                    sheen.setColorAt(0.5, QColor(255, 255, 255, theme.isDark() ? 55 : 70));
                    sheen.setColorAt(1.0, QColor(255, 255, 255, 0));
                    painter.save();
                    QPainterPath fillClip;
                    fillClip.addRoundedRect(fill, r, r);
                    painter.setClipPath(fillClip, Qt::IntersectClip);
                    painter.setBrush(sheen);
                    painter.drawRect(QRectF(cx - sheenW / 2.0, fill.top(), sheenW, h));
                    painter.restore();
                }
            }
        }
    }

    QElapsedTimer m_clock;
    QTimer m_progressTimer;
    QVector<QPointer<QProgressBar>> m_animatedBars;
};

}  // namespace

QColor blend(const QColor& base, const QColor& overlay, double amount) {
    const double a = std::clamp(amount, 0.0, 1.0);
    const double alpha = a * overlay.alphaF();
    const double keep = 1.0 - alpha;
    return QColor::fromRgbF(base.redF() * keep + overlay.redF() * alpha,
                            base.greenF() * keep + overlay.greenF() * alpha,
                            base.blueF() * keep + overlay.blueF() * alpha,
                            base.alphaF());
}

QColor withAlpha(const QColor& color, double alpha) {
    QColor result = color;
    result.setAlphaF(std::clamp(alpha, 0.0, 1.0) * color.alphaF());
    return result;
}

Theme& Theme::instance() {
    static Theme theme;
    return theme;
}

Theme::Theme() {
    refreshFromSystem();

    if (QGuiApplication::styleHints() != nullptr) {
        connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this,
                [this](Qt::ColorScheme) { refreshFromSystem(); });
    }
    if (qApp != nullptr) {
        // Intentionally never removed: the singleton outlives the QApplication
        // destructor, so the filter is released by the process instead.
        qApp->installNativeEventFilter(new PlatformSettingsFilter(this));
        qApp->installEventFilter(new PopupSurfaceFilter(qApp));
    }
    recompute();
}

int Theme::scaled(double base) const {
    const int value = qRound(base * m_textScale);
    return qMax(1, value);
}

int Theme::layoutWidth(double base) const {
    // Widths follow the text scale at roughly one third of the rate: enough to
    // keep labels readable, without letting structural chrome take over.
    const double widened = base * m_textScale;
    return qMax(1, qRound(base + (widened - base) * 0.35));
}

QFont Theme::fontBody() const {
    QFont font = QApplication::font();
    font.setPixelSize(scaled(13.5));
    font.setWeight(QFont::Normal);
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.0);
    return font;
}

QFont Theme::fontTitle() const {
    QFont font = QApplication::font();
    font.setPixelSize(scaled(23.0));
    font.setWeight(QFont::DemiBold);
    // Larger text reads too loose at default tracking, so it tightens slightly.
    font.setLetterSpacing(QFont::AbsoluteSpacing, -0.3);
    return font;
}

QFont Theme::fontSection() const {
    QFont font = QApplication::font();
    font.setPixelSize(scaled(15.0));
    font.setWeight(QFont::Medium);
    font.setLetterSpacing(QFont::AbsoluteSpacing, -0.1);
    return font;
}

QFont Theme::fontCaption() const {
    QFont font = QApplication::font();
    font.setPixelSize(scaled(11.5));
    font.setWeight(QFont::Normal);
    // Small text gains legibility from a little extra tracking.
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.15);
    return font;
}

QFont Theme::fontMono() const {
    QFont font = QApplication::font();
    font.setFamilies({QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas"),
                      QStringLiteral("Menlo"), QStringLiteral("DejaVu Sans Mono")});
    font.setStyleHint(QFont::Monospace);
    font.setPixelSize(scaled(12.5));
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.0);
    return font;
}

bool Theme::translucentMaterials() const {
    return m_experimentalMaterials && !m_reduceTransparency && !m_highContrast;
}

void Theme::setExperimentalMaterials(bool enabled) {
    if (m_experimentalMaterials == enabled) {
        return;
    }
    m_experimentalMaterials = enabled;
    recompute();
    publish();
    emit changed();
}

void Theme::setHighContrastMode(HighContrastMode mode) {
    if (m_highContrastMode == mode) {
        return;
    }
    m_highContrastMode = mode;
    refreshFromSystem();
}

void Theme::setHighContrastOverride(bool enabled) {
    setHighContrastMode(enabled ? HighContrastMode::kOn : HighContrastMode::kSystem);
}

void Theme::apply(ThemeMode mode, MotionOverride motion, TransparencyOverride transparency,
                  double textScale) {
    m_mode = mode;
    m_motion = motion;
    m_transparency = transparency;
    m_textScale = std::clamp(textScale, 0.5, 3.0);
    refreshFromSystem();
}

void Theme::refreshFromSystem() {
    m_systemAnimations = platformAnimationsEnabled();
    m_systemTransparency = platformTransparencyEnabled();
    m_highContrast = m_highContrastMode == HighContrastMode::kOn ||
                     (m_highContrastMode == HighContrastMode::kSystem && platformHighContrast());

    Qt::ColorScheme scheme = Qt::ColorScheme::Unknown;
    if (QGuiApplication::styleHints() != nullptr) {
        scheme = QGuiApplication::styleHints()->colorScheme();
    }
    const bool systemDark = scheme == Qt::ColorScheme::Dark;

    switch (m_mode) {
        case ThemeMode::kLight:
            m_dark = false;
            break;
        case ThemeMode::kDark:
            m_dark = true;
            break;
        case ThemeMode::kSystem:
            m_dark = systemDark;
            break;
    }

    if (m_motion == MotionOverride::kOn) {
        m_reduceMotion = true;
    } else if (m_motion == MotionOverride::kOff) {
        m_reduceMotion = false;
    } else {
        m_reduceMotion = !m_systemAnimations;
    }

    if (m_transparency == TransparencyOverride::kOn) {
        m_reduceTransparency = true;
    } else if (m_transparency == TransparencyOverride::kOff) {
        m_reduceTransparency = false;
    } else {
        m_reduceTransparency = !m_systemTransparency || m_highContrast;
    }

    recompute();
    publish();
    emit changed();
}

void applyPresetColors(ThemeTokens& t, ColorPreset preset, bool dark) {
    switch (preset) {
        case ColorPreset::kDefault:
            if (!dark) {
                t.window = QColor(0xF2, 0xF2, 0xF7);
                t.sidebar = QColor(0xEB, 0xEB, 0xF0);
                t.toolbar = QColor(0xF8, 0xF8, 0xFA);
                t.surface = QColor(0xFF, 0xFF, 0xFF);
                t.surfaceRaised = QColor(0xFF, 0xFF, 0xFF);
                t.surfaceSunken = QColor(0xE9, 0xE9, 0xEE);
                t.border = QColor(0x3C, 0x3C, 0x43, 36);
                t.borderStrong = QColor(0x3C, 0x3C, 0x43, 64);
                t.textPrimary = QColor(0x1C, 0x1C, 0x1E);
                t.textSecondary = QColor(0x6E, 0x6E, 0x73);
                t.textDisabled = QColor(0xAE, 0xAE, 0xB2);
                t.textOnAccent = QColor(0xFF, 0xFF, 0xFF);
                t.accent = QColor(0x00, 0x7A, 0xFF);
                t.accentHover = QColor(0x00, 0x66, 0xD6);
                t.accentPressed = QColor(0x00, 0x55, 0xB3);
                t.accentSoft = QColor(0x00, 0x7A, 0xFF, 28);
                t.focus = t.accent;
                t.selection = QColor(0x00, 0x7A, 0xFF, 38);
                t.success = QColor(0x24, 0x8A, 0x3D);
                t.successSoft = QColor(0x24, 0x8A, 0x3D, 30);
                t.warning = QColor(0xC9, 0x6A, 0x00);
                t.warningSoft = QColor(0xC9, 0x6A, 0x00, 32);
                t.danger = QColor(0xFF, 0x3B, 0x30);
                t.dangerSoft = QColor(0xFF, 0x3B, 0x30, 30);
                t.info = QColor(0x00, 0x7A, 0xFF);
                t.infoSoft = QColor(0x00, 0x7A, 0xFF, 28);
            } else {
                t.window = QColor(0x00, 0x00, 0x00);
                t.sidebar = QColor(0x12, 0x12, 0x14);
                t.toolbar = QColor(0x15, 0x15, 0x17);
                t.surface = QColor(0x1C, 0x1C, 0x1E);
                t.surfaceRaised = QColor(0x24, 0x24, 0x26);
                t.surfaceSunken = QColor(0x14, 0x14, 0x16);
                t.border = QColor(0xFF, 0xFF, 0xFF, 30);
                t.borderStrong = QColor(0xFF, 0xFF, 0xFF, 58);
                t.textPrimary = QColor(0xFF, 0xFF, 0xFF);
                t.textSecondary = QColor(0x98, 0x98, 0x9D);
                t.textDisabled = QColor(0x63, 0x63, 0x66);
                t.textOnAccent = QColor(0xFF, 0xFF, 0xFF);
                t.accent = QColor(0x0A, 0x84, 0xFF);
                t.accentHover = QColor(0x36, 0x9C, 0xFF);
                t.accentPressed = QColor(0x00, 0x6F, 0xE0);
                t.accentSoft = QColor(0x0A, 0x84, 0xFF, 44);
                t.focus = t.accentHover;
                t.selection = QColor(0x0A, 0x84, 0xFF, 68);
                t.success = QColor(0x30, 0xD1, 0x58);
                t.successSoft = QColor(0x30, 0xD1, 0x58, 38);
                t.warning = QColor(0xFF, 0x9F, 0x0A);
                t.warningSoft = QColor(0xFF, 0x9F, 0x0A, 38);
                t.danger = QColor(0xFF, 0x45, 0x3A);
                t.dangerSoft = QColor(0xFF, 0x45, 0x3A, 40);
                t.info = QColor(0x0A, 0x84, 0xFF);
                t.infoSoft = QColor(0x0A, 0x84, 0xFF, 38);
            }
            break;
        case ColorPreset::kIndigo:
            if (!dark) {
                t.window = QColor(0xF6, 0xF3, 0xEC);
                t.sidebar = QColor(0xEF, 0xEC, 0xE4);
                t.accent = QColor(0x3A, 0x56, 0x99);
                t.accentHover = QColor(0x2F, 0x47, 0x80);
                t.accentPressed = QColor(0x25, 0x39, 0x68);
                t.accentSoft = QColor(0x3A, 0x56, 0x99, 28);
                t.focus = t.accent;
                t.selection = QColor(0x3A, 0x56, 0x99, 36);
                t.success = QColor(0x1A, 0x7F, 0x5A);
                t.warning = QColor(0xB3, 0x6B, 0x14);
                t.danger = QColor(0xC9, 0x3B, 0x3B);
            } else {
                t.window = QColor(0x10, 0x13, 0x1C);
                t.surface = QColor(0x19, 0x1F, 0x2E);
                t.accent = QColor(0x7E, 0xA0, 0xE8);
                t.accentHover = QColor(0x96, 0xB4, 0xF0);
                t.accentPressed = QColor(0x66, 0x8B, 0xDC);
                t.textOnAccent = QColor(0x0E, 0x15, 0x26);
                t.accentSoft = QColor(0x7E, 0xA0, 0xE8, 44);
                t.focus = t.accent;
                t.success = QColor(0x4C, 0xD1, 0x9E);
                t.warning = QColor(0xEA, 0xB3, 0x4C);
                t.danger = QColor(0xF2, 0x6D, 0x6D);
            }
            break;
        case ColorPreset::kSage:
            if (!dark) {
                t.window = QColor(0xF3, 0xF6, 0xF4);
                t.sidebar = QColor(0xE9, 0xEF, 0xEC);
                t.accent = QColor(0x23, 0x6B, 0x58);
                t.accentHover = QColor(0x1B, 0x58, 0x48);
                t.accentPressed = QColor(0x15, 0x46, 0x39);
                t.accentSoft = QColor(0x23, 0x6B, 0x58, 28);
                t.focus = t.accent;
                t.selection = QColor(0x23, 0x6B, 0x58, 36);
                t.success = QColor(0x1E, 0x7A, 0x55);
                t.warning = QColor(0xB6, 0x78, 0x18);
                t.danger = QColor(0xC8, 0x43, 0x37);
            } else {
                t.window = QColor(0x0E, 0x15, 0x13);
                t.sidebar = QColor(0x12, 0x1B, 0x18);
                t.surface = QColor(0x17, 0x22, 0x1F);
                t.accent = QColor(0x5A, 0xC8, 0xA8);
                t.accentHover = QColor(0x74, 0xD5, 0xB9);
                t.accentPressed = QColor(0x44, 0xB3, 0x92);
                t.textOnAccent = QColor(0x09, 0x1D, 0x17);
                t.accentSoft = QColor(0x5A, 0xC8, 0xA8, 44);
                t.focus = t.accent;
                t.success = QColor(0x52, 0xD1, 0x9C);
                t.warning = QColor(0xE9, 0xB9, 0x54);
                t.danger = QColor(0xF2, 0x74, 0x6B);
            }
            break;
        case ColorPreset::kTerracotta:
            if (!dark) {
                t.window = QColor(0xF7, 0xF2, 0xEC);
                t.sidebar = QColor(0xF0, 0xE8, 0xDF);
                t.accent = QColor(0xB8, 0x50, 0x35);
                t.accentHover = QColor(0x9E, 0x41, 0x29);
                t.accentPressed = QColor(0x84, 0x35, 0x20);
                t.accentSoft = QColor(0xB8, 0x50, 0x35, 28);
                t.focus = t.accent;
                t.selection = QColor(0xB8, 0x50, 0x35, 36);
                t.success = QColor(0x2D, 0x7A, 0x56);
                t.warning = QColor(0xC0, 0x76, 0x18);
                t.danger = QColor(0xC4, 0x2B, 0x3B);
            } else {
                t.window = QColor(0x16, 0x11, 0x10);
                t.sidebar = QColor(0x1C, 0x16, 0x14);
                t.surface = QColor(0x23, 0x1B, 0x19);
                t.accent = QColor(0xEC, 0x8B, 0x6F);
                t.accentHover = QColor(0xF3, 0xA1, 0x89);
                t.accentPressed = QColor(0xDA, 0x75, 0x58);
                t.textOnAccent = QColor(0x28, 0x10, 0x09);
                t.accentSoft = QColor(0xEC, 0x8B, 0x6F, 44);
                t.focus = t.accent;
                t.success = QColor(0x58, 0xC9, 0x91);
                t.warning = QColor(0xF0, 0xB4, 0x54);
                t.danger = QColor(0xFF, 0x6E, 0x7A);
            }
            break;
        case ColorPreset::kGraphite:
            if (!dark) {
                t.window = QColor(0xF4, 0xF4, 0xF6);
                t.sidebar = QColor(0xEC, 0xEC, 0xEF);
                t.accent = QColor(0x22, 0x25, 0x2A);
                t.accentHover = QColor(0x34, 0x38, 0x40);
                t.accentPressed = QColor(0x15, 0x17, 0x1B);
                t.accentSoft = QColor(0x22, 0x25, 0x2A, 22);
                t.focus = t.accent;
                t.selection = QColor(0x22, 0x25, 0x2A, 32);
                t.success = QColor(0x19, 0x80, 0x55);
                t.warning = QColor(0xB6, 0x6D, 0x0E);
                t.danger = QColor(0xD1, 0x38, 0x3D);
            } else {
                t.window = QColor(0x11, 0x12, 0x14);
                t.sidebar = QColor(0x16, 0x18, 0x1B);
                t.surface = QColor(0x1B, 0x1D, 0x21);
                t.accent = QColor(0xE4, 0xE6, 0xEB);
                t.accentHover = QColor(0xF2, 0xF4, 0xF7);
                t.accentPressed = QColor(0xCC, 0xD0, 0xD8);
                t.textOnAccent = QColor(0x14, 0x16, 0x1A);
                t.accentSoft = QColor(0xE4, 0xE6, 0xEB, 36);
                t.focus = t.accent;
                t.success = QColor(0x47, 0xCE, 0x96);
                t.warning = QColor(0xF0, 0xB4, 0x4C);
                t.danger = QColor(0xFF, 0x6D, 0x72);
            }
            break;
    }
}

void Theme::setColorPreset(ColorPreset preset) {
    if (m_colorPreset == preset) return;
    m_colorPreset = preset;
    recompute();
    publish();
}

void Theme::recompute() {
    m_tokens = m_dark ? darkSet().tokens : lightSet().tokens;
    applyPresetColors(m_tokens, m_colorPreset, m_dark);

    if (translucentMaterials()) {
        // Translucent materials are the opt-in enhancement; solid surfaces are
        // the platform base implementation.
        m_tokens.materialAlpha = 0.92;
    } else {
        m_tokens.materialAlpha = 1.0;
    }

    if (m_highContrast) {
        // High contrast keeps surfaces solid and every boundary explicit.
        m_tokens.materialAlpha = 1.0;
        m_tokens.border = m_tokens.borderStrong;
        m_tokens.textSecondary = m_tokens.textPrimary;
        m_tokens.hover = withAlpha(m_dark ? QColor(0xFF, 0xFF, 0xFF, 24) : QColor(0, 0, 0, 22), 1.0);
        m_tokens.pressed = withAlpha(m_dark ? QColor(0xFF, 0xFF, 0xFF, 46) : QColor(0, 0, 0, 40), 1.0);
        m_tokens.scrollThumb = m_tokens.borderStrong;
        m_tokens.focusRingWidth = 3;
    }
}

QString Theme::styleSheet() const {
    const ThemeTokens& t = m_tokens;
    const QString radius = QString::number(t.radiusControl, 'f', 0) + QStringLiteral("px");
    const QString layer = QString::number(t.radiusLayer, 'f', 0) + QStringLiteral("px");

    QString sheet;
    sheet += QStringLiteral("QMainWindow, QDialog { background: %1; }\n").arg(hex(t.window));
    sheet += QStringLiteral("QToolTip { background: %1; color: %2; border: 1px solid %3;"
                            " padding: 3px 7px; border-radius: 0px; font-size: %4px; }\n")
                 .arg(hex(t.surfaceRaised), hex(t.textPrimary), hex(t.borderStrong))
                 .arg(scaled(12.0));

    // Text inputs and pickers.
    const QStringList inputTypes = {
        QStringLiteral("QLineEdit"),   QStringLiteral("QPlainTextEdit"),
        QStringLiteral("QTextEdit"),   QStringLiteral("QSpinBox"),
        QStringLiteral("QDoubleSpinBox"), QStringLiteral("QComboBox"),
    };
    const QString inputSelector = inputTypes.join(QStringLiteral(", "));
    QStringList focusSelectors;
    QStringList disabledSelectors;
    for (const QString& type : inputTypes) {
        focusSelectors.append(type + QStringLiteral(":focus"));
        disabledSelectors.append(type + QStringLiteral(":disabled"));
    }
    sheet += QStringLiteral("%1 { background: %2; color: %3; border: 1px solid %4;"
                            " border-radius: %5; padding: 5px 8px;"
                            " selection-background-color: %6; selection-color: %7; }\n")
                 .arg(inputSelector, hex(t.surface), hex(t.textPrimary), hex(t.border), radius,
                      hex(t.selection), hex(t.selectionText));
    sheet += QStringLiteral("%1 { border: 1px solid %2; }\n")
                 .arg(focusSelectors.join(QStringLiteral(", ")), hex(t.focus));
    sheet += QStringLiteral("%1 { color: %2; background: %3; border: 1px solid %4; }\n")
                 .arg(disabledSelectors.join(QStringLiteral(", ")), hex(t.textDisabled),
                      hex(t.surfaceSunken), hex(t.border));
    sheet += QStringLiteral("QComboBox::drop-down { border: none; width: 20px; }\n");
    sheet += QStringLiteral("QComboBox QAbstractItemView { background: %1; color: %2;"
                            " border: 1px solid %3; border-radius: 10px; padding: 4px;"
                            " selection-background-color: %4; selection-color: %5; outline: none; }\n")
                 .arg(hex(t.surfaceRaised), hex(t.textPrimary), hex(t.borderStrong),
                      hex(t.accentSoft), hex(t.textPrimary));

    // Plain buttons are used by dialogs and the file picker.
    sheet += QStringLiteral("QPushButton { background: %1; color: %2; border: 1px solid %3;"
                            " border-radius: %4; padding: 6px 14px; }\n")
                 .arg(hex(t.surface), hex(t.textPrimary), hex(t.border), radius);
    sheet += QStringLiteral("QPushButton:hover { background: %1; }\n")
                 .arg(hex(blend(t.surface, t.hover, 1.0)));
    sheet += QStringLiteral("QPushButton:pressed { background: %1; }\n")
                 .arg(hex(blend(t.surface, t.pressed, 1.0)));
    sheet += QStringLiteral("QPushButton:focus { border: 1px solid %1; }\n").arg(hex(t.focus));
    sheet += QStringLiteral("QPushButton:disabled { color: %1; }\n").arg(hex(t.textDisabled));

    sheet += QStringLiteral("QCheckBox, QRadioButton { color: %1; spacing: 8px; }\n")
                 .arg(hex(t.textPrimary));
    sheet += QStringLiteral("QCheckBox::indicator, QRadioButton::indicator { width: 16px;"
                            " height: 16px; border: 1px solid %1; border-radius: 4px;"
                            " background: %2; }\n")
                 .arg(hex(t.borderStrong), hex(t.surface));
    sheet += QStringLiteral("QCheckBox::indicator:checked, QRadioButton::indicator:checked"
                            " { background: %1; border-color: %1; }\n")
                 .arg(hex(t.accent));
    sheet += QStringLiteral("QCheckBox::indicator:focus, QRadioButton::indicator:focus"
                            " { border: 2px solid %1; }\n")
                 .arg(hex(t.focus));

    // Tables and headers.
    sheet += QStringLiteral("QTableView, QTreeView { background: %1; alternate-background-color: %2;"
                            " color: %3; border: none; gridline-color: %4;"
                            " selection-background-color: %5; selection-color: %6;"
                            " outline: none; }\n")
                 .arg(hex(t.surface), hex(t.surfaceSunken), hex(t.textPrimary), hex(t.border),
                      hex(t.selection), hex(t.selectionText));
    sheet += QStringLiteral("QTableView::item:focus { outline: none; }\n");
    sheet += QStringLiteral("QHeaderView { background: %1; }\n").arg(hex(t.surfaceSunken));
    sheet += QStringLiteral("QHeaderView::section { background: %1; color: %2; border: none;"
                            " border-bottom: 1px solid %3; border-right: 1px solid %3;"
                            " padding: 6px 8px; }\n")
                 .arg(hex(t.surfaceSunken), hex(t.textSecondary), hex(t.border));
    sheet += QStringLiteral("QHeaderView::section:hover { color: %1; }\n").arg(hex(t.textPrimary));
    sheet += QStringLiteral("QTableCornerButton::section { background: %1; border: none; }\n")
                 .arg(hex(t.surfaceSunken));

    // Scrollbars stay quiet until used.
    sheet += QStringLiteral("QScrollBar:vertical { background: transparent; width: 12px;"
                            " margin: 0px; }\n");
    sheet += QStringLiteral("QScrollBar:horizontal { background: transparent; height: 12px;"
                            " margin: 0px; }\n");
    sheet += QStringLiteral("QScrollBar::handle { background: %1; border-radius: 5px;"
                            " min-height: 28px; min-width: 28px; margin: 2px; }\n")
                 .arg(hex(t.scrollThumb));
    sheet += QStringLiteral("QScrollBar::handle:hover { background: %1; }\n")
                 .arg(hex(t.borderStrong));
    sheet += QStringLiteral("QScrollBar::add-line, QScrollBar::sub-line { width: 0px;"
                            " height: 0px; background: transparent; }\n");
    sheet += QStringLiteral("QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }\n");

    sheet += QStringLiteral("QProgressBar { background: %1; border: none; border-radius: 4px;"
                            " color: transparent; }\n")
                 .arg(hex(t.surfaceSunken));
    sheet += QStringLiteral("QProgressBar::chunk { background: %1; border-radius: 4px; }\n")
                 .arg(hex(t.accent));
    sheet += QStringLiteral("QSplitter::handle { background: transparent; }\n");
    sheet += QStringLiteral("QSplitter::handle:hover { background: %1; }\n").arg(hex(t.accentSoft));

    sheet += QStringLiteral("QMenu { background: %1; color: %2; border: 1px solid %3;"
                            " border-radius: 12px; padding: 6px; }\n")
                 .arg(hex(t.surfaceRaised), hex(t.textPrimary), hex(t.borderStrong));
    sheet += QStringLiteral("QMenu::item { padding: 6px 26px 6px 12px; border-radius: 6px; }\n");
    sheet += QStringLiteral("QMenu::item:selected { background: %1; }\n").arg(hex(t.accentSoft));
    sheet += QStringLiteral("QMenu::item:disabled { color: %1; }\n").arg(hex(t.textDisabled));
    sheet += QStringLiteral("QMenu::separator { height: 1px; background: %1; margin: 5px 8px; }\n")
                 .arg(hex(t.border));
    sheet += QStringLiteral("QMenuBar { background: %1; color: %2; }\n")
                 .arg(hex(t.toolbar), hex(t.textPrimary));
    sheet += QStringLiteral("QMenuBar::item:selected { background: %1; }\n").arg(hex(t.accentSoft));

    sheet += QStringLiteral("QSlider::groove:horizontal { height: 4px; background: %1;"
                            " border-radius: 2px; }\n")
                 .arg(hex(t.surfaceSunken));
    sheet += QStringLiteral("QSlider::handle:horizontal { width: 14px; height: 14px;"
                            " margin: -6px 0px; background: %1; border-radius: 7px; }\n")
                 .arg(hex(t.accent));
    sheet += QStringLiteral("QSlider::handle:horizontal:focus { border: 2px solid %1; }\n")
                 .arg(hex(t.focus));

    sheet += QStringLiteral("QGroupBox { border: 1px solid %1; border-radius: %2;"
                            " margin-top: 14px; padding: 12px; color: %3; }\n")
                 .arg(hex(t.border), layer, hex(t.textSecondary));
    sheet += QStringLiteral("QGroupBox::title { subcontrol-origin: margin; left: 10px;"
                            " padding: 0px 4px; }\n");
    sheet += QStringLiteral("QLabel { background: transparent; }\n");
    sheet += QStringLiteral("QMessageBox { background: %1; }\n").arg(hex(t.surface));
    sheet += QStringLiteral("QMessageBox QLabel#qt_msgbox_label { color: %1; font-size: %2px;"
                            " font-weight: 500; }\n")
                 .arg(hex(t.textPrimary))
                 .arg(scaled(14.0));
    sheet += QStringLiteral("QMessageBox QLabel#qt_msgbox_informativelabel { color: %1;"
                            " font-size: %2px; font-weight: 400; }\n")
                 .arg(hex(t.textSecondary))
                 .arg(scaled(13.0));
    sheet += QStringLiteral("QMessageBox QPushButton { background: %1; color: %2;"
                            " border: 1px solid %3; border-radius: 10px;"
                            " padding: 7px 18px; min-width: 76px; font-size: %4px; font-weight: 500;"
                            " outline: none; }\n")
                 .arg(hex(t.surface), hex(t.textPrimary), hex(t.border))
                 .arg(scaled(13.0));
    sheet += QStringLiteral("QMessageBox QPushButton:hover { background: %1; border-color: %2; }\n")
                 .arg(hex(t.hover), hex(t.borderStrong));
    sheet += QStringLiteral("QMessageBox QPushButton:default, QMessageBox QPushButton:focus {"
                            " border: 1px solid %1; outline: none; }\n")
                 .arg(hex(t.border));
    sheet += QStringLiteral("QMessageBox QPushButton[stsyncRole=\"primary\"],"
                            " QMessageBox QPushButton[stsyncRole=\"primary\"]:default,"
                            " QMessageBox QPushButton[stsyncRole=\"primary\"]:focus { background: %1;"
                            " color: %2; border: none; font-weight: 600; outline: none; }\n")
                 .arg(hex(t.accent), hex(t.textOnAccent));
    sheet += QStringLiteral("QMessageBox QPushButton[stsyncRole=\"primary\"]:hover {"
                            " background: %1; }\n")
                 .arg(hex(t.accentHover));
    sheet += QStringLiteral("QMessageBox QPushButton[stsyncRole=\"danger\"],"
                            " QMessageBox QPushButton[stsyncRole=\"danger\"]:default,"
                            " QMessageBox QPushButton[stsyncRole=\"danger\"]:focus { background: %1;"
                            " color: #ffffff; border: none; font-weight: 600; outline: none; }\n")
                 .arg(hex(t.danger));
    sheet += QStringLiteral("QMessageBox QPushButton[stsyncRole=\"danger\"]:hover {"
                            " background: %1; }\n")
                 .arg(hex(t.danger.darker(110)));
    sheet += QStringLiteral("QStatusBar { background: %1; color: %2; }\n")
                 .arg(hex(t.toolbar), hex(t.textSecondary));
    return sheet;
}

void Theme::publish() {
    auto* app = qobject_cast<QApplication*>(QCoreApplication::instance());
    if (app == nullptr) {
        return;
    }

    const ThemeTokens& t = m_tokens;
    QPalette palette;
    palette.setColor(QPalette::Window, t.window);
    palette.setColor(QPalette::WindowText, t.textPrimary);
    palette.setColor(QPalette::Base, t.surface);
    palette.setColor(QPalette::AlternateBase, t.surfaceSunken);
    palette.setColor(QPalette::Text, t.textPrimary);
    palette.setColor(QPalette::PlaceholderText, t.textDisabled);
    palette.setColor(QPalette::Button, t.surface);
    palette.setColor(QPalette::ButtonText, t.textPrimary);
    palette.setColor(QPalette::BrightText, t.danger);
    palette.setColor(QPalette::Highlight, t.selection);
    palette.setColor(QPalette::HighlightedText, t.textPrimary);
    palette.setColor(QPalette::ToolTipBase, t.surfaceRaised);
    palette.setColor(QPalette::ToolTipText, t.textPrimary);
    palette.setColor(QPalette::Link, t.accent);
    palette.setColor(QPalette::Mid, t.border);
    palette.setColor(QPalette::Dark, t.borderStrong);
    palette.setColor(QPalette::Light, t.surfaceRaised);
    palette.setColor(QPalette::Disabled, QPalette::Text, t.textDisabled);
    palette.setColor(QPalette::Disabled, QPalette::WindowText, t.textDisabled);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, t.textDisabled);
    palette.setColor(QPalette::Disabled, QPalette::Highlight, t.neutralSoft);
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, t.textDisabled);

    app->setPalette(palette);
    app->setFont(fontBody());
    app->setStyleSheet(styleSheet());
}

}  // namespace stsync::desktop