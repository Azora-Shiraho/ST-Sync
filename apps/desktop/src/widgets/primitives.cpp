#include "widgets/primitives.hpp"

#include <QEnterEvent>
#include <QFontMetricsF>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/theme.hpp"

namespace stsync::desktop {
namespace {

QColor buttonBackground(const ThemeTokens& t, Button::Variant variant, double hover, double press) {
    switch (variant) {
        case Button::Variant::kPrimary: {
            QColor color = blend(t.accent, t.accentHover, hover);
            return blend(color, t.accentPressed, press);
        }
        case Button::Variant::kDanger: {
            QColor color = blend(t.danger, t.hover, hover * 0.6);
            return blend(color, t.pressed, press * 0.8);
        }
        case Button::Variant::kSubtle: {
            QColor color = blend(t.surface, t.neutralSoft, 1.0);
            color = blend(color, t.hover, hover);
            return blend(color, t.pressed, press);
        }
        case Button::Variant::kGhost: {
            QColor color = blend(t.surface, t.hover, hover);
            return blend(color, t.pressed, press);
        }
        case Button::Variant::kSecondary:
        default: {
            QColor color = blend(t.surface, t.hover, hover);
            return blend(color, t.pressed, press);
        }
    }
}

bool variantHasBorder(Button::Variant variant) {
    return variant == Button::Variant::kSecondary || variant == Button::Variant::kSubtle;
}

void drawFocusRing(QPainter& painter, const QRectF& rect, const ThemeTokens& t) {
    const double width = t.focusRingWidth;
    QPen pen(t.focus);
    pen.setWidthF(width);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    const double inset = width / 2.0 + 0.5;
    painter.drawRoundedRect(rect.adjusted(inset, inset, -inset, -inset), t.radiusControl,
                            t.radiusControl);
}

// Small decorative badge used by the empty state; no signals, so no Q_OBJECT.
class IconBadge : public QWidget {
public:
    IconBadge(Icon icon, QWidget* parent) : QWidget(parent), m_icon(icon) {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        connect(&Theme::instance(), &Theme::changed, this, [this] {
            updateGeometry();
            update();
        });
    }

    QSize sizeHint() const override {
        const Theme& theme = Theme::instance();
        const int side = theme.scaled(52);
        return QSize(side, side);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const ThemeTokens& t = Theme::instance().tokens();
        const int side = qMin(width(), height());
        const QRectF outer((width() - side) / 2.0, (height() - side) / 2.0, side, side);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(Qt::NoPen);
        painter.setBrush(t.neutralSoft);
        painter.drawEllipse(outer);
        const int iconSize = Theme::instance().scaled(22);
        const QPixmap pixmap = iconPixmap(m_icon, iconSize, t.textSecondary, devicePixelRatioF());
        const double drawW = pixmap.width() / pixmap.devicePixelRatio();
        const double drawH = pixmap.height() / pixmap.devicePixelRatio();
        painter.drawPixmap(QRectF(outer.center().x() - drawW / 2.0, outer.center().y() - drawH / 2.0,
                                  drawW, drawH),
                           pixmap, QRectF(0, 0, pixmap.width(), pixmap.height()));
    }

private:
    Icon m_icon;
};

}  // namespace

void paintIconText(QPainter& painter, const QRectF& rect, const QPixmap& icon, bool hasIcon,
                   const QString& text, const QFont& font, const QColor& color,
                   Qt::Alignment alignment, int gap, bool elide) {
    painter.setFont(font);
    const QFontMetricsF metrics(font);
    double iconW = 0.0;
    double iconH = 0.0;
    if (hasIcon && !icon.isNull()) {
        iconW = icon.width() / icon.devicePixelRatio();
        iconH = icon.height() / icon.devicePixelRatio();
    }
    const bool hasText = !text.isEmpty();
    const double gapW = (hasIcon && hasText) ? gap : 0.0;
    double textW = hasText ? metrics.horizontalAdvance(text) : 0.0;
    const double available = rect.width() - iconW - gapW;
    QString shown = text;
    if (hasText && elide && textW > available) {
        shown = metrics.elidedText(text, Qt::ElideRight, qMax(0.0, available));
        textW = metrics.horizontalAdvance(shown);
    }
    const double contentW = iconW + gapW + textW;
    double x = rect.left();
    if (alignment & Qt::AlignHCenter) {
        x = rect.center().x() - contentW / 2.0;
    } else if (alignment & Qt::AlignRight) {
        x = rect.right() - contentW;
    }
    if (hasIcon && !icon.isNull()) {
        const double y = rect.center().y() - iconH / 2.0;
        painter.drawPixmap(QRectF(x, y, iconW, iconH), icon,
                           QRectF(0, 0, icon.width(), icon.height()));
    }
    if (hasText) {
        painter.setPen(color);
        const QRectF textRect(x + iconW + gapW, rect.top(), textW + 1.0, rect.height());
        painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, shown);
    }
}

// ---------------------------------------------------------------------------
// Label
// ---------------------------------------------------------------------------

Label::Label(const QString& text, TextRole role, QWidget* parent) : QLabel(text, parent), m_role(role) {
    setAttribute(Qt::WA_TranslucentBackground, true);
    refresh();
    connect(&Theme::instance(), &Theme::changed, this, [this] { refresh(); });
}

void Label::setRole(TextRole role) {
    m_role = role;
    refresh();
}

void Label::setSelectable(bool selectable) {
    setTextInteractionFlags(selectable ? (Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard)
                                       : Qt::NoTextInteraction);
    if (selectable) {
        setCursor(Qt::IBeamCursor);
        setFocusPolicy(Qt::ClickFocus);
    }
}

void Label::setColorOverride(const QColor& color) {
    m_override = color;
    refresh();
}

void Label::changeEvent(QEvent* event) {
    QLabel::changeEvent(event);
    if (event->type() == QEvent::EnabledChange) {
        refresh();
    }
}

void Label::refresh() {
    Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    QFont font = theme.fontBody();
    QColor color = t.textPrimary;
    switch (m_role) {
        case TextRole::kTitle:
            font = theme.fontTitle();
            break;
        case TextRole::kSection:
            font = theme.fontSection();
            break;
        case TextRole::kSecondary:
            color = t.textSecondary;
            break;
        case TextRole::kCaption:
            font = theme.fontCaption();
            color = t.textSecondary;
            break;
        case TextRole::kMono:
            font = theme.fontMono();
            break;
        case TextRole::kPath:
            font = theme.fontMono();
            color = t.textSecondary;
            break;
        case TextRole::kDanger:
            color = t.danger;
            break;
        case TextRole::kSuccess:
            color = t.success;
            break;
        case TextRole::kWarning:
            color = t.warning;
            break;
        case TextRole::kBody:
        default:
            break;
    }
    if (m_override.isValid()) {
        color = m_override;
    }
    if (!isEnabled()) {
        color = t.textDisabled;
    }
    setFont(font);
    QPalette palette = this->palette();
    palette.setColor(QPalette::WindowText, color);
    palette.setColor(QPalette::Text, color);
    setPalette(palette);
    updateGeometry();
    update();
}

// ---------------------------------------------------------------------------
// Button
// ---------------------------------------------------------------------------

Button::Button(const QString& text, QWidget* parent) : QAbstractButton(parent) {
    setText(text);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover, true);
    setAttribute(Qt::WA_AlwaysShowToolTips, true);
    setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);

    m_hover.setCatchUp(true);
    m_hover.setResponse(Theme::instance().tokens().motionHover);
    m_press.setResponse(Theme::instance().tokens().motionPressRelease);
    m_iconMorph.setResponse(0.24);
    m_iconMorph.setDampingRatio(0.76);
    m_iconMorph.jumpTo(1.0);
    connect(&m_hover, &SpringAnimator::valueChanged, this, [this](double value) {
        m_hoverAmount = value;
        update();
    });
    connect(&m_press, &SpringAnimator::valueChanged, this, [this](double value) {
        m_pressAmount = value;
        update();
    });
    connect(&m_iconMorph, &SpringAnimator::valueChanged, this, [this](double value) {
        m_morphProgress = value;
        if (m_morphProgress >= 0.998 && !m_iconMorph.isAnimating()) {
            m_morphing = false;
        }
        update();
    });
    connect(&Theme::instance(), &Theme::changed, this, [this] { refreshTheme(); });
    refreshTheme();
}

void Button::setVariant(Variant variant) {
    m_variant = variant;
    update();
}

void Button::setIcon(Icon icon) {
    const bool shouldMorph = m_hasIcon && canMorphIcons(m_icon, icon);
    if (shouldMorph) {
        m_morphFrom = m_icon;
        m_morphing = true;
        m_morphProgress = 0.0;
        m_iconMorph.setImmediate(Theme::instance().reduceMotion());
        m_iconMorph.jumpTo(0.0);
        m_iconMorph.animateTo(1.0);
    } else {
        m_morphing = false;
        m_morphProgress = 1.0;
        m_iconMorph.jumpTo(1.0);
    }
    m_icon = icon;
    m_hasIcon = true;
    updateGeometry();
    update();
}

void Button::clearIcon() {
    m_hasIcon = false;
    updateGeometry();
    update();
}

void Button::setIconOnly(bool iconOnly) {
    m_iconOnly = iconOnly;
    setSizePolicy(iconOnly ? QSizePolicy::Fixed : QSizePolicy::Minimum, QSizePolicy::Fixed);
    updateGeometry();
    update();
}

void Button::setCompact(bool compact) {
    m_compact = compact;
    updateGeometry();
    update();
}

void Button::setSpinning(bool spinning) {
    if (spinning && (m_feedbackActive || m_feedbackBlend > 0.001)) {
        m_feedbackActive = false;
        m_feedbackHolding = false;
        m_feedbackBlend = 0.0;
        m_feedbackElapsed = 0.0;
        if (m_feedbackTimer != nullptr) m_feedbackTimer->stop();
        if (m_feedbackHoldTimer != nullptr) m_feedbackHoldTimer->stop();
    }
    if (m_spinning == spinning) {
        return;
    }
    m_spinning = spinning;
    m_spinCoasting = false;
    if (Theme::instance().reduceMotion()) {
        m_spinAngle = 0.0;
        m_spinBlend = m_spinning ? 1.0 : 0.0;
        if (m_spinTimer != nullptr) m_spinTimer->stop();
        update();
        return;
    }
    if (m_spinTimer == nullptr) {
        m_spinTimer = new QTimer(this);
        m_spinTimer->setInterval(16);
        connect(m_spinTimer, &QTimer::timeout, this, [this] {
            // Advance elapsed time for the spinning arc and smoothly blend 0 <-> 1 over ~220ms.
            m_spinAngle += 0.016;
            if (m_spinAngle > 3600.0) {
                m_spinAngle = std::fmod(m_spinAngle, 1.35);
            }
            const double blendStep = 16.0 / 220.0;
            if (m_spinning) {
                m_spinBlend = std::min(1.0, m_spinBlend + blendStep);
            } else {
                m_spinBlend = std::max(0.0, m_spinBlend - blendStep);
                if (m_spinBlend <= 0.001) {
                    m_spinBlend = 0.0;
                    m_spinAngle = 0.0;
                    m_spinTimer->stop();
                }
            }
            update();
        });
    }
    if (m_spinning && m_spinBlend <= 0.001) {
        m_spinAngle = 0.0;
    }
    if (!m_spinTimer->isActive()) {
        m_spinTimer->start();
    }
    update();
}

void Button::flashFeedback(Icon icon, FeedbackTone tone, int holdMs) {
    m_feedbackIcon = icon;
    m_feedbackTone = tone;
    m_feedbackActive = true;
    m_feedbackHolding = true;
    m_feedbackElapsed = 0.0;

    if (m_feedbackHoldTimer == nullptr) {
        m_feedbackHoldTimer = new QTimer(this);
        m_feedbackHoldTimer->setSingleShot(true);
        connect(m_feedbackHoldTimer, &QTimer::timeout, this, [this] {
            m_feedbackHolding = false;
            if (Theme::instance().reduceMotion()) {
                m_feedbackActive = false;
                m_feedbackBlend = 0.0;
                update();
            } else if (m_feedbackTimer != nullptr && !m_feedbackTimer->isActive()) {
                m_feedbackTimer->start();
            }
        });
    }
    m_feedbackHoldTimer->start(std::max(300, holdMs));

    if (Theme::instance().reduceMotion()) {
        m_feedbackBlend = 1.0;
        if (m_feedbackTimer != nullptr) m_feedbackTimer->stop();
        update();
        return;
    }

    if (m_feedbackTimer == nullptr) {
        m_feedbackTimer = new QTimer(this);
        m_feedbackTimer->setInterval(16);
        connect(m_feedbackTimer, &QTimer::timeout, this, [this] {
            m_feedbackElapsed += 0.016;
            const double blendStep = 16.0 / 200.0;
            if (m_feedbackHolding) {
                m_feedbackBlend = std::min(1.0, m_feedbackBlend + blendStep);
                // Keep ticking during the 450ms entrance micro-motion, then rest until hold ends.
                if (m_feedbackBlend >= 0.999 && m_feedbackElapsed >= 0.48) {
                    m_feedbackBlend = 1.0;
                    m_feedbackTimer->stop();
                }
            } else {
                m_feedbackBlend = std::max(0.0, m_feedbackBlend - blendStep);
                if (m_feedbackBlend <= 0.001) {
                    m_feedbackBlend = 0.0;
                    m_feedbackActive = false;
                    m_feedbackElapsed = 0.0;
                    m_feedbackTimer->stop();
                }
            }
            update();
        });
    }
    if (!m_feedbackTimer->isActive()) {
        m_feedbackTimer->start();
    }
    update();
}

void Button::setTooltipAndName(const QString& text) {
    setToolTip(text);
    setAccessibleName(text);
}

void Button::refreshTheme() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    m_hover.setResponse(t.motionHover);
    m_press.setResponse(t.motionPressRelease);
    m_hover.setImmediate(theme.reduceMotion());
    m_press.setImmediate(false);  // the release feedback stays visible even when reduced
    updateGeometry();
    update();
}

void Button::setPressVisual(bool pressed) {
    if (m_pressVisual == pressed) {
        return;
    }
    m_pressVisual = pressed;
    if (pressed) {
        // Feedback is immediate on press: no animation, the state changes now.
        m_press.jumpTo(1.0);
    } else {
        // Release and cancel both fade out over 80-120 ms.
        m_press.animateTo(0.0);
    }
}

QSize Button::sizeHint() const {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const QFontMetricsF metrics(theme.fontBody());
    const int iconSize = m_compact ? t.iconSm : t.iconMd;
    const bool hasText = !text().isEmpty();
    const int gap = theme.scaled(6);

    int width = 0;
    if (m_iconOnly) {
        width = iconSize + theme.scaled(2 * t.spaceSm);
    } else {
        const int pad = m_compact ? theme.scaled(t.spaceMd) : theme.scaled(t.spaceLg);
        width = 2 * pad + (m_hasIcon ? iconSize + gap : 0);
        if (hasText) {
            width += qRound(metrics.horizontalAdvance(text()));
        }
    }
    const int height = qMax(m_compact ? theme.scaled(t.controlHeightCompact)
                                           : theme.scaled(t.controlHeight),
                           static_cast<int>(std::ceil(metrics.height())) + theme.scaled(12));
    return QSize(width, height);
}

QSize Button::minimumSizeHint() const {
    return sizeHint();
}

void Button::paintEvent(QPaintEvent*) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const bool enabled = isEnabled();
    const double hover = enabled ? m_hoverAmount : 0.0;
    const double press = enabled ? m_pressAmount : 0.0;
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const double radius = t.radiusControl;

    const bool isDangerGhost =
        m_hasIcon && m_icon == Icon::kTrash && m_variant == Variant::kGhost && enabled;
    QColor foreground = (m_variant == Variant::kPrimary || m_variant == Variant::kDanger)
                            ? t.textOnAccent
                            : t.textPrimary;
    if (isDangerGhost) {
        foreground = blend(t.textSecondary, t.danger, std::max(hover, press));
    }
    if (!enabled) {
        foreground = m_spinning ? t.accent : t.textDisabled;
    }

    const bool transparent = m_variant == Variant::kGhost && hover < 0.01 && press < 0.01;
    if (!transparent) {
        QColor background = isDangerGhost
                                ? withAlpha(t.danger, 0.10 * hover + 0.08 * press)
                                : buttonBackground(t, m_variant, hover, press);
        if (!enabled) {
            background = blend(t.surface, t.neutralSoft, 0.8);
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(background);
        painter.drawRoundedRect(r, radius, radius);
    }

    if (variantHasBorder(m_variant) && enabled) {
        QPen pen(blend(t.border, t.borderStrong, std::max(hover, press)));
        pen.setWidthF(1.0);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(r, radius, radius);
    }

    // Pressing also darkens the edge, so the feedback is not color alone.
    if (press > 0.01 && enabled && !variantHasBorder(m_variant)) {
        QPen pen(withAlpha(t.textOnAccent, 0.35 * press));
        pen.setWidthF(1.0);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(r, radius, radius);
    }

    if (hasFocus() && enabled) {
        drawFocusRing(painter, r, t);
    }

    painter.save();
    const QPointF center = QRectF(rect()).center();
    const double scale = 1.0 - 0.03 * press;
    painter.translate(center);
    painter.scale(scale, scale);
    painter.translate(-center);

    if (m_hasIcon && !(m_morphing && m_morphProgress < 0.995)) {
        const double iconSize = m_compact ? t.iconSm : t.iconMd;
        const QString label = m_iconOnly ? QString() : text();
        const QFont font = theme.fontBody();
        const QFontMetricsF fm(font);
        const double gap = theme.scaled(6);
        const double textW = label.isEmpty() ? 0.0 : fm.horizontalAdvance(label);
        const double totalW = label.isEmpty() ? iconSize : (iconSize + gap + textW);
        const double startX = center.x() - totalW / 2.0;
        const QPointF iconCenter(startX + iconSize / 2.0, center.y());

        const double p = std::clamp(m_spinBlend, 0.0, 1.0);
        const double eased = p < 0.5 ? 4.0 * p * p * p : 1.0 - std::pow(-2.0 * p + 2.0, 3.0) / 2.0;
        const double fbP = std::clamp(m_feedbackBlend, 0.0, 1.0);
        const double easedFb = fbP < 0.5 ? 4.0 * fbP * fbP * fbP : 1.0 - std::pow(-2.0 * fbP + 2.0, 3.0) / 2.0;

        // Smooth cross-scale + twist + fade between any animated vector icon, busy spinner, and transient feedback.
        const double baseAlpha = (1.0 - eased) * (1.0 - easedFb);
        if (baseAlpha > 0.005) {
            painter.save();
            painter.setOpacity(painter.opacity() * baseAlpha);
            const double hiddenFactor = 1.0 - baseAlpha;
            const double iconScale = 1.0 - 0.28 * hiddenFactor;
            if (eased > 0.005) {
                painter.translate(iconCenter);
                painter.rotate(m_spinning ? (60.0 * eased) : (-45.0 * eased));
                painter.translate(-iconCenter);
            }
            paintAnimatedIcon(painter, m_icon, iconCenter, iconSize * iconScale, foreground,
                              hover, press, theme.reduceMotion(), m_burstProgress);
            painter.restore();
        }
        if (eased > 0.005) {
            painter.save();
            painter.setOpacity(painter.opacity() * eased);
            const double spinScale = 0.72 + 0.28 * eased;
            const QColor spinColor = (m_variant == Variant::kPrimary || m_variant == Variant::kDanger)
                                         ? foreground
                                         : t.accent;
            paintVectorSpinner(painter, iconCenter, iconSize * spinScale, m_spinAngle, spinColor);
            painter.restore();
        }
        if (easedFb > 0.005) {
            painter.save();
            painter.setOpacity(painter.opacity() * easedFb * (1.0 - eased * 0.65));
            QColor fbColor = foreground;
            if (m_variant != Variant::kPrimary && m_variant != Variant::kDanger) {
                switch (m_feedbackTone) {
                    case FeedbackTone::kSuccess:
                        fbColor = t.success;
                        break;
                    case FeedbackTone::kWarning:
                        fbColor = t.warning;
                        break;
                    case FeedbackTone::kDanger:
                        fbColor = t.danger;
                        break;
                }
            }
            double fbScale = 0.76 + 0.24 * easedFb;
            double fbDx = 0.0;
            if (!theme.reduceMotion() && m_feedbackHolding) {
                const double sec = m_feedbackElapsed;
                if (m_feedbackTone == FeedbackTone::kWarning || m_feedbackTone == FeedbackTone::kDanger) {
                    // Crisp damped horizontal shake for failure / warning attention.
                    fbDx = std::sin(sec * 28.0) * std::exp(-sec * 7.5) * theme.scaled(3.0);
                } else {
                    // Gentle spring pop for success confirmation.
                    fbScale += 0.14 * std::sin(std::min(sec, 0.32) * 9.817) * std::exp(-sec * 5.0);
                }
            }
            const QPointF fbCenter(iconCenter.x() + fbDx, iconCenter.y());
            paintAnimatedIcon(painter, m_feedbackIcon, fbCenter, iconSize * fbScale, fbColor,
                              0.0, 0.0, true, 0.0);
            painter.restore();
        }
        if (!label.isEmpty()) {
            painter.setFont(font);
            painter.setPen(foreground);
            const QRectF textRect(startX + iconSize + gap, rect().top(),
                                  std::max(0.0, rect().right() - (startX + iconSize + gap)),
                                  rect().height());
            painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, label);
        }
        painter.restore();
        return;
    }

    QPixmap icon;
    if (m_hasIcon) {
        const int iconSize = m_compact ? t.iconSm : t.iconMd;
        if (m_morphing && m_morphProgress < 0.995) {
            icon = morphIconPixmap(m_morphFrom, m_icon, m_morphProgress, iconSize, foreground, devicePixelRatioF());
        } else {
            icon = iconPixmap(m_icon, iconSize, foreground, devicePixelRatioF());
        }
    }
    paintIconText(painter, QRectF(rect()), icon, m_hasIcon, m_iconOnly ? QString() : text(), theme.fontBody(), foreground,
                  Qt::AlignCenter, theme.scaled(6), true);
    painter.restore();
}

void Button::enterEvent(QEnterEvent* event) {
    QAbstractButton::enterEvent(event);
    if (isEnabled()) {
        m_hover.animateTo(1.0);
    }
}

void Button::leaveEvent(QEvent* event) {
    QAbstractButton::leaveEvent(event);
    m_hover.animateTo(0.0);
    // Moving out while held cancels the press feedback without releasing.
    if (m_pressVisual) {
        setPressVisual(false);
    }
}

void Button::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        setPressVisual(true);
    }
    QAbstractButton::mousePressEvent(event);
}

void Button::mouseMoveEvent(QMouseEvent* event) {
    if (m_pressVisual) {
        // Dragging back inside restores the pressed look, which keeps the
        // cancel-by-dragging-away gesture reversible.
        const bool inside = rect().contains(event->position().toPoint());
        if (!inside) {
            setPressVisual(false);
        } else if (isDown()) {
            setPressVisual(true);
        }
    }
    QAbstractButton::mouseMoveEvent(event);
}

void Button::mouseReleaseEvent(QMouseEvent* event) {
    const bool triggerTrashBurst = m_hasIcon && m_icon == Icon::kTrash && isEnabled() &&
                                   !Theme::instance().reduceMotion() &&
                                   event->button() == Qt::LeftButton &&
                                   rect().contains(event->position().toPoint());
    if (triggerTrashBurst) {
        if (m_burstTimer == nullptr) {
            m_burstTimer = new QTimer(this);
            m_burstTimer->setInterval(16);
            connect(m_burstTimer, &QTimer::timeout, this, [this] {
                m_burstProgress += 16.0 / 420.0;
                if (m_burstProgress >= 1.0) {
                    m_burstProgress = 0.0;
                    m_burstTimer->stop();
                }
                update();
            });
        }
        m_burstProgress = 0.01;
        m_burstTimer->start();
        update();
    }
    QAbstractButton::mouseReleaseEvent(event);
    setPressVisual(false);
}

void Button::keyPressEvent(QKeyEvent* event) {
    if ((event->key() == Qt::Key_Space || event->key() == Qt::Key_Return ||
         event->key() == Qt::Key_Enter) &&
        !event->isAutoRepeat()) {
        setPressVisual(true);
    }
    QAbstractButton::keyPressEvent(event);
}

void Button::keyReleaseEvent(QKeyEvent* event) {
    QAbstractButton::keyReleaseEvent(event);
    if (event->key() == Qt::Key_Space || event->key() == Qt::Key_Return ||
        event->key() == Qt::Key_Enter) {
        setPressVisual(false);
    }
}

void Button::focusInEvent(QFocusEvent* event) {
    QAbstractButton::focusInEvent(event);
    update();  // focus marking is immediate
}

void Button::focusOutEvent(QFocusEvent* event) {
    QAbstractButton::focusOutEvent(event);
    update();
}

void Button::changeEvent(QEvent* event) {
    QAbstractButton::changeEvent(event);
    if (event->type() == QEvent::EnabledChange) {
        m_hover.jumpTo(0.0);
        setPressVisual(false);
        update();
    }
}

// ---------------------------------------------------------------------------
// Card
// ---------------------------------------------------------------------------

Card::Card(QWidget* parent) : QWidget(parent) {
    const Theme& theme = Theme::instance();
    const int hPad = theme.scaled(18.0);
    const int vPad = theme.scaled(14.0);
    m_body = new QVBoxLayout(this);
    m_body->setContentsMargins(hPad, vPad, hPad, vPad + 2);
    m_body->setSpacing(theme.scaled(theme.tokens().spaceMd));
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        const Theme& current = Theme::instance();
        const int h = m_padded ? current.scaled(18.0) : 0;
        const int v = m_padded ? current.scaled(14.0) : 0;
        m_body->setContentsMargins(h, v, h, v + (m_padded ? 2 : 0));
        m_body->setSpacing(current.scaled(current.tokens().spaceMd));
        update();
    });
}

void Card::setPadded(bool padded) {
    m_padded = padded;
    const Theme& theme = Theme::instance();
    const int h = padded ? theme.scaled(18.0) : 0;
    const int v = padded ? theme.scaled(14.0) : 0;
    m_body->setContentsMargins(h, v, h, v + (padded ? 2 : 0));
    update();
}

void Card::setElevated(bool elevated) {
    m_elevated = elevated;
    update();
}

void Card::paintEvent(QPaintEvent*) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const double radius = 10.0;
    // Leave 2px at the bottom for a subtle contact shadow in light mode.
    const QRectF cardRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -2.5);

    if (!theme.isDark()) {
        // Subtle two-layer ambient + contact shadow (Fluent / macOS paper feel)
        painter.setPen(Qt::NoPen);
        QColor ambient(0x18, 0x1E, 0x2C, m_elevated ? 12 : 7);
        painter.setBrush(ambient);
        painter.drawRoundedRect(cardRect.translated(0.0, 2.0), radius, radius);

        QColor contact(0x18, 0x1E, 0x2C, m_elevated ? 16 : 10);
        painter.setBrush(contact);
        painter.drawRoundedRect(cardRect.translated(0.0, 1.0), radius, radius);
    }

    painter.setBrush(withAlpha(m_elevated ? t.surfaceRaised : t.surface, t.materialAlpha));
    QColor hairline = t.border;
    if (!theme.highContrast()) {
        hairline.setAlpha(theme.isDark() ? 32 : 16);
    }
    QPen pen(hairline);
    pen.setWidthF(1.0);
    painter.setPen(pen);
    painter.drawRoundedRect(cardRect, radius, radius);

    if (theme.isDark() && !theme.highContrast()) {
        // Subtle top specular highlight on dark surfaces
        QColor highlight(0xFF, 0xFF, 0xFF, m_elevated ? 20 : 12);
        painter.setPen(QPen(highlight, 1.0));
        painter.drawLine(QPointF(cardRect.left() + radius, cardRect.top() + 0.5),
                         QPointF(cardRect.right() - radius, cardRect.top() + 0.5));
    }
}

// ---------------------------------------------------------------------------
// SectionHeader
// ---------------------------------------------------------------------------

SectionHeader::SectionHeader(const QString& title, const QString& hint, QWidget* trailing,
                             QWidget* parent)
    : QWidget(parent), m_trailing(trailing) {
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(Theme::instance().tokens().spaceMd);

    auto* textColumn = new QVBoxLayout();
    textColumn->setContentsMargins(0, 0, 0, 0);
    textColumn->setSpacing(Theme::instance().tokens().spaceXs);
    m_title = new Label(title, TextRole::kSection, this);
    textColumn->addWidget(m_title);
    m_hint = new Label(hint, TextRole::kCaption, this);
    m_hint->setWordWrap(true);
    m_hint->setVisible(!hint.isEmpty());
    textColumn->addWidget(m_hint);
    layout->addLayout(textColumn, 1);

    if (trailing != nullptr) {
        trailing->setParent(this);
        layout->addWidget(trailing, 0, Qt::AlignRight | Qt::AlignVCenter);
    }
}

void SectionHeader::setTitle(const QString& title) {
    m_title->setText(title);
}

// ---------------------------------------------------------------------------
// StatusPill
// ---------------------------------------------------------------------------

StatusPill::StatusPill(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        updateGeometry();
        update();
    });
}

void StatusPill::setStatus(Icon icon, const QString& text, Tone tone) {
    m_icon = icon;
    m_text = text;
    m_tone = tone;
    setAccessibleName(text);
    updateGeometry();
    update();
}

QSize StatusPill::sizeHint() const {
    const Theme& theme = Theme::instance();
    QFont font = theme.fontCaption();
    font.setWeight(QFont::Medium);
    const QFontMetricsF metrics(font);
    const int height = theme.scaled(24.0);
    const int padX = theme.scaled(10.0);
    const int textWidth = m_text.isEmpty()
                              ? 0
                              : static_cast<int>(std::ceil(metrics.horizontalAdvance(m_text))) + 2;
    const int width = 2 * padX + textWidth;
    return QSize(width, height);
}

QSize StatusPill::minimumSizeHint() const {
    return sizeHint();
}

void StatusPill::paintEvent(QPaintEvent*) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    QColor tone = t.textSecondary;
    QColor soft = t.neutralSoft;
    switch (m_tone) {
        case Tone::kSuccess:
            tone = t.success;
            soft = t.successSoft;
            break;
        case Tone::kWarning:
            tone = t.warning;
            soft = t.warningSoft;
            break;
        case Tone::kDanger:
            tone = t.danger;
            soft = t.dangerSoft;
            break;
        case Tone::kInfo:
            tone = t.info;
            soft = t.infoSoft;
            break;
        case Tone::kNeutral:
        default:
            break;
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const double radius = theme.scaled(8.0);

    painter.setPen(Qt::NoPen);
    painter.setBrush(soft);
    painter.drawRoundedRect(r, radius, radius);

    QFont font = theme.fontCaption();
    font.setWeight(QFont::Medium);
    painter.setFont(font);
    painter.setPen(tone);
    painter.drawText(r, Qt::AlignCenter, m_text);
}

// ---------------------------------------------------------------------------
// SegmentedControl
// ---------------------------------------------------------------------------

SegmentedControl::SegmentedControl(QWidget* parent) : QWidget(parent) {
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover, true);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_indicatorSpring.setResponse(Theme::instance().tokens().motionNavIndicator);
    m_indicatorSpring.setDampingRatio(Theme::instance().tokens().dampingDefault);
    connect(&m_indicatorSpring, &SpringAnimator::valueChanged, this, [this](double value) {
        m_indicator = value;
        update();
    });
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        const Theme& theme = Theme::instance();
        m_indicatorSpring.setImmediate(theme.reduceMotion());
        updateGeometry();
        update();
    });
}

void SegmentedControl::addSegment(const QString& label) {
    m_segments.append({label, QRectF()});
    if (m_segments.size() == 1) {
        m_indicator = 0.0;
    }
    updateGeometry();
    relayout();
    update();
}

void SegmentedControl::clearSegments() {
    m_segments.clear();
    m_current = 0;
    m_hover = -1;
    m_indicator = 0.0;
    m_indicatorSpring.jumpTo(0.0);
    updateGeometry();
    update();
}

void SegmentedControl::setCurrentIndex(int index) {
    if (m_segments.isEmpty()) {
        return;
    }
    // Qt 6 sizes are qsizetype, so the bound is narrowed before clamping.
    const int clamped = std::clamp(index, 0, static_cast<int>(m_segments.size()) - 1);
    if (clamped == m_current) {
        return;
    }
    m_current = clamped;
    // The indicator is a spring: retargeting mid-flight continues from the
    // position currently on screen instead of restarting a fixed tween.
    m_indicatorSpring.setImmediate(Theme::instance().reduceMotion());
    m_indicatorSpring.animateTo(static_cast<double>(m_current));
    update();
    emit currentChanged(m_current);
}

QSize SegmentedControl::sizeHint() const {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const QFontMetricsF metrics(theme.fontBody());
    int width = theme.scaled(2 * t.spaceXs);
    for (const Segment& segment : m_segments) {
        width += qRound(metrics.horizontalAdvance(segment.label)) + theme.scaled(2 * t.spaceMd);
    }
    return QSize(width, theme.scaled(t.controlHeight));
}

void SegmentedControl::relayout() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const int inset = theme.scaled(theme.tokens().spaceXs);
    const QRectF area = QRectF(rect()).adjusted(inset, inset, -inset, -inset);
    const int count = static_cast<int>(m_segments.size());
    if (count == 0 || area.width() <= 0.0) {
        return;
    }
    // Segments take space in proportion to their labels, so a long label is
    // never squeezed into a sliver; every label is still elided inside its own
    // rect when it does not fit.
    const QFontMetricsF metrics(theme.fontBody());
    QVector<double> weights;
    weights.reserve(count);
    double total = 0.0;
    for (const Segment& segment : m_segments) {
        const double weight =
            metrics.horizontalAdvance(segment.label) + theme.scaled(2 * t.spaceMd);
        weights.append(std::max(weight, 1.0));
        total += weights.last();
    }
    double x = area.left();
    for (int i = 0; i < count; ++i) {
        const double width = area.width() * weights.at(i) / total;
        const double right = (i == count - 1) ? area.right() : x + width;
        m_segments[i].rect = QRectF(x, area.top(), std::max(0.0, right - x), area.height());
        x = right;
    }
}

QSize SegmentedControl::minimumSizeHint() const {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const int count = static_cast<int>(m_segments.size());
    // Enough room for a legible elided label per segment.
    const int perSegment = theme.scaled(30.0);
    return QSize(theme.scaled(2 * t.spaceXs) + count * perSegment,
                 theme.scaled(t.controlHeight));
}

void SegmentedControl::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    relayout();
}

int SegmentedControl::indexAt(const QPointF& position) const {
    for (int i = 0; i < m_segments.size(); ++i) {
        if (m_segments[i].rect.contains(position)) {
            return i;
        }
    }
    return -1;
}

void SegmentedControl::paintEvent(QPaintEvent*) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(Qt::NoPen);
    painter.setBrush(t.surfaceSunken);
    painter.drawRoundedRect(r, t.radiusControl, t.radiusControl);

    const int count = static_cast<int>(m_segments.size());
    if (count > 0) {
        // The indicator travels between segment rects, whose widths differ
        // because they follow their labels.
        const int index = std::clamp(static_cast<int>(m_indicator), 0, count - 1);
        const int next = std::min(index + 1, count - 1);
        const double fraction = std::clamp(m_indicator - index, 0.0, 1.0);
        const QRectF from = m_segments.at(index).rect;
        const QRectF to = m_segments.at(next).rect;
        const QRectF indicator(from.left() + (to.left() - from.left()) * fraction, from.top(),
                                from.width() + (to.width() - from.width()) * fraction,
                                from.height());
        painter.setBrush(t.surface);
        QPen pen(t.border);
        pen.setWidthF(1.0);
        painter.setPen(pen);
        painter.drawRoundedRect(indicator.adjusted(0.5, 0.5, -0.5, -0.5), t.radiusControl - 1.0,
                                t.radiusControl - 1.0);
    }

    const QFontMetricsF metrics(theme.fontBody());
    for (int i = 0; i < count; ++i) {
        QColor color = (i == m_current) ? t.textPrimary : t.textSecondary;
        if (i == m_hover && i != m_current) {
            color = t.textPrimary;
        }
        // A label is drawn only inside its own segment and elided there, so a
        // narrow control can never stack two labels on top of each other.
        const QRectF cell = m_segments.at(i).rect;
        const double available = cell.width() - theme.scaled(2 * t.spaceXs);
        const QString shown =
            available > 6.0 ? metrics.elidedText(m_segments.at(i).label, Qt::ElideRight, available)
                            : QString();
        if (!shown.isEmpty()) {
            paintIconText(painter, cell, QPixmap(), false, shown, theme.fontBody(), color,
                          Qt::AlignCenter, 0, false);
        }
    }

    if (hasFocus()) {
        drawFocusRing(painter, r, t);
    }
}

void SegmentedControl::mousePressEvent(QMouseEvent* event) {
    const int index = indexAt(event->position());
    if (index >= 0) {
        setCurrentIndex(index);
        setFocus(Qt::MouseFocusReason);
    }
}

void SegmentedControl::mouseMoveEvent(QMouseEvent* event) {
    const int index = indexAt(event->position());
    if (index != m_hover) {
        m_hover = index;
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void SegmentedControl::leaveEvent(QEvent* event) {
    if (m_hover != -1) {
        m_hover = -1;
        update();
    }
    QWidget::leaveEvent(event);
}

void SegmentedControl::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Left) {
        setCurrentIndex(m_current - 1);
        return;
    }
    if (event->key() == Qt::Key_Right) {
        setCurrentIndex(m_current + 1);
        return;
    }
    QWidget::keyPressEvent(event);
}

void SegmentedControl::focusInEvent(QFocusEvent* event) {
    QWidget::focusInEvent(event);
    update();
}

void SegmentedControl::focusOutEvent(QFocusEvent* event) {
    QWidget::focusOutEvent(event);
    update();
}

// ---------------------------------------------------------------------------
// Switch
// ---------------------------------------------------------------------------

Switch::Switch(QWidget* parent) : QAbstractButton(parent) {
    setCheckable(true);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_knob.setResponse(0.25);
    // A toggle carries a small amount of momentum, so a slight bounce is right
    // here and nowhere else in the settings surface.
    m_knob.setDampingRatio(0.9);
    m_hover.setCatchUp(true);
    m_hover.setResponse(Theme::instance().tokens().motionHover);
    m_knob.jumpTo(isChecked() ? 1.0 : 0.0);
    connect(&m_knob, &SpringAnimator::valueChanged, this, [this](double) { update(); });
    connect(&m_hover, &SpringAnimator::valueChanged, this, [this](double value) {
        m_hoverAmount = value;
        update();
    });
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        const Theme& theme = Theme::instance();
        m_knob.setImmediate(theme.reduceMotion());
        m_hover.setResponse(theme.tokens().motionHover);
        m_hover.setImmediate(theme.reduceMotion());
        updateGeometry();
        update();
    });
    connect(this, &QAbstractButton::toggled, this, [this](bool checked) {
        m_knob.setImmediate(Theme::instance().reduceMotion());
        m_knob.animateTo(checked ? 1.0 : 0.0);
    });
}

QSize Switch::sizeHint() const {
    const Theme& theme = Theme::instance();
    return QSize(theme.scaled(40.0), theme.scaled(24.0));
}

void Switch::paintEvent(QPaintEvent*) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const double progress = std::clamp(m_knob.value(), 0.0, 1.0);
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const double radius = r.height() / 2.0;

    QColor track = blend(t.surfaceSunken, t.accent, progress);
    if (!isEnabled()) {
        track = t.surfaceSunken;
    } else if (m_hoverAmount > 0.01 && progress < 0.5) {
        track = blend(track, t.hover, m_hoverAmount);
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(track);
    painter.drawRoundedRect(r, radius, radius);

    const double knobSize = r.height() - theme.scaled(6.0);
    const double travel = r.width() - knobSize - theme.scaled(6.0);
    const double x = r.left() + theme.scaled(3.0) + travel * progress;
    const double y = r.center().y() - knobSize / 2.0;
    const QRectF knob(x, y, knobSize, knobSize);
    QColor knobColor = isEnabled() ? QColor(0xFF, 0xFF, 0xFF) : t.surface;
    painter.setBrush(knobColor);
    painter.setPen(Qt::NoPen);
    if (m_pressed) {
        painter.setBrush(blend(knobColor, QColor(0, 0, 0), 0.08));
    }
    painter.drawEllipse(knob);

    if (hasFocus() && isEnabled()) {
        drawFocusRing(painter, r, t);
    }
}

void Switch::nextCheckState() {
    setChecked(!isChecked());
}

void Switch::enterEvent(QEnterEvent* event) {
    QAbstractButton::enterEvent(event);
    if (isEnabled()) {
        m_hover.animateTo(1.0);
    }
}

void Switch::leaveEvent(QEvent* event) {
    QAbstractButton::leaveEvent(event);
    m_hover.animateTo(0.0);
    m_pressed = false;
    update();
}

void Switch::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        m_pressed = true;  // immediate feedback on press
        update();
    }
    QAbstractButton::mousePressEvent(event);
}

void Switch::mouseReleaseEvent(QMouseEvent* event) {
    QAbstractButton::mouseReleaseEvent(event);
    m_pressed = false;
    update();
}

void Switch::focusInEvent(QFocusEvent* event) {
    QAbstractButton::focusInEvent(event);
    update();
}

void Switch::focusOutEvent(QFocusEvent* event) {
    QAbstractButton::focusOutEvent(event);
    update();
}

void Switch::changeEvent(QEvent* event) {
    QAbstractButton::changeEvent(event);
    if (event->type() == QEvent::EnabledChange) {
        m_hover.jumpTo(0.0);
        update();
    }
}

// ---------------------------------------------------------------------------
// FormField
// ---------------------------------------------------------------------------

FormField::FormField(const QString& labelText, QWidget* control, QWidget* parent)
    : QWidget(parent), m_control(control) {
    const Theme& theme = Theme::instance();
    const int spacing = theme.scaled(theme.tokens().spaceXs);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(spacing);

    m_label = new Label(labelText, TextRole::kCaption, this);
    layout->addWidget(m_label);

    control->setParent(this);
    layout->addWidget(control);

    m_hint = new Label(QString(), TextRole::kCaption, this);
    m_hint->setWordWrap(true);
    m_hint->setVisible(false);
    layout->addWidget(m_hint);

    m_error = new Label(QString(), TextRole::kDanger, this);
    m_error->setWordWrap(true);
    m_error->setSelectable(true);
    m_error->setVisible(false);
    layout->addWidget(m_error);
}

void FormField::setError(const QString& message) {
    m_error->setText(message);
    m_error->setVisible(!message.isEmpty());
    const QColor danger = Theme::instance().tokens().danger;
    QWidget* target = m_errorTarget != nullptr ? m_errorTarget : m_control;
    if (message.isEmpty()) {
        target->setStyleSheet(QString());
    } else {
        // Inline validation: the message sits next to the field and the field
        // itself carries a matching boundary.
        target->setStyleSheet(
            QStringLiteral("border: 1px solid %1;").arg(danger.name(QColor::HexRgb)));
    }
}

void FormField::setErrorTarget(QWidget* target) {
    m_errorTarget = target;
}

void FormField::clearError() {
    setError(QString());
}

void FormField::setHint(const QString& message) {
    m_hint->setText(message);
    m_hint->setVisible(!message.isEmpty());
}

void FormField::setLabelVisible(bool visible) {
    m_label->setVisible(visible);
}

// ---------------------------------------------------------------------------
// EmptyState
// ---------------------------------------------------------------------------

EmptyState::EmptyState(Icon icon, const QString& title, const QString& description,
                       QWidget* action, QWidget* parent)
    : QWidget(parent) {
    const Theme& theme = Theme::instance();
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(theme.scaled(theme.tokens().spaceXl), theme.scaled(theme.tokens().spaceXl),
                               theme.scaled(theme.tokens().spaceXl), theme.scaled(theme.tokens().spaceXl));
    layout->setSpacing(theme.scaled(theme.tokens().spaceSm));
    layout->setAlignment(Qt::AlignCenter);

    auto* badgeRow = new QHBoxLayout();
    badgeRow->addStretch(1);
    badgeRow->addWidget(new IconBadge(icon, this));
    badgeRow->addStretch(1);
    layout->addLayout(badgeRow);

    auto* titleLabel = new Label(title, TextRole::kSection, this);
    titleLabel->setAlignment(Qt::AlignCenter);
    layout->addWidget(titleLabel);

    auto* descriptionLabel = new Label(description, TextRole::kSecondary, this);
    descriptionLabel->setAlignment(Qt::AlignCenter);
    descriptionLabel->setWordWrap(true);
    layout->addWidget(descriptionLabel);

    if (action != nullptr) {
        action->setParent(this);
        auto* actionRow = new QHBoxLayout();
        actionRow->addStretch(1);
        actionRow->addWidget(action);
        actionRow->addStretch(1);
        layout->addSpacing(theme.scaled(theme.tokens().spaceSm));
        layout->addLayout(actionRow);
    }
}

QSize EmptyState::sizeHint() const {
    return QSize(Theme::instance().scaled(360.0), Theme::instance().scaled(260.0));
}

// ---------------------------------------------------------------------------
// SelectableText
// ---------------------------------------------------------------------------

SelectableText::SelectableText(QWidget* parent) : QPlainTextEdit(parent) {
    setReadOnly(true);
    setFrameShape(QFrame::NoFrame);
    setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    setFocusPolicy(Qt::StrongFocus);
    setLineWrapMode(QPlainTextEdit::NoWrap);
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        setFont(Theme::instance().fontMono());
        updateGeometry();
        update();
    });
    setFont(Theme::instance().fontMono());
}

void SelectableText::setContent(const QString& text) {
    setPlainText(text);
}

void SelectableText::appendLine(const QString& line, bool keepScrollPosition) {
    QScrollBar* bar = verticalScrollBar();
    const bool pinnedToBottom = bar->value() >= bar->maximum() - 2;
    appendPlainText(line);
    if (keepScrollPosition && !pinnedToBottom) {
        bar->setValue(bar->value());
    } else {
        bar->setValue(bar->maximum());
    }
}

void SelectableText::setWrapEnabled(bool enabled) {
    setLineWrapMode(enabled ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
}

namespace {

// Upper bound of the menu reveal window from the motion table (120-180 ms).
constexpr qint64 kRevealBudgetMs = 180;

}  // namespace

// ---------------------------------------------------------------------------
// Spring menu
// ---------------------------------------------------------------------------

SpringMenu::SpringMenu(QWidget* parent) : QMenu(parent) {
    connect(&m_reveal, &SpringAnimator::valueChanged, this, &SpringMenu::applyReveal);
}

void SpringMenu::showEvent(QShowEvent* event) {
    QMenu::showEvent(event);
    const Theme& theme = Theme::instance();
    if (theme.reduceMotion()) {
        setWindowOpacity(1.0);
        return;
    }
    m_reveal.setResponse(theme.tokens().motionMenu);
    m_reveal.setDampingRatio(theme.tokens().dampingDefault);
    m_reveal.setImmediate(false);
    m_shownAt.start();
    m_reveal.jumpTo(0.0);
    m_reveal.animateTo(1.0);
}

void SpringMenu::hideEvent(QHideEvent* event) {
    // The next open starts from the same spring state, so the window is restored
    // to fully opaque while it is hidden.
    m_reveal.stop();
    setWindowOpacity(1.0);
    QMenu::hideEvent(event);
}

void SpringMenu::applyReveal(double value) {
    setWindowOpacity(std::clamp(value, 0.0, 1.0));
    // A popup can block the presentation clock while it is being created. If the
    // reveal cannot finish inside its 120-180 ms budget, the menu is shown in
    // full instead of fading in late: a cosmetic transition never delays the
    // content it reveals.
    if (m_reveal.isAnimating() && m_shownAt.isValid() && m_shownAt.elapsed() > kRevealBudgetMs) {
        m_reveal.jumpTo(1.0);
    }
}

// ---------------------------------------------------------------------------
// Divider and rows
// ---------------------------------------------------------------------------

Divider::Divider(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    connect(&Theme::instance(), &Theme::changed, this, [this] { update(); });
}

QSize Divider::sizeHint() const {
    return QSize(0, Theme::instance().tokens().hairline);
}

void Divider::paintEvent(QPaintEvent*) {
    const ThemeTokens& t = Theme::instance().tokens();
    QPainter painter(this);
    painter.fillRect(rect(), t.border);
}

QWidget* makeRow(const QVector<QWidget*>& widgets, int spacing, QWidget* parent) {
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(Theme::instance().scaled(spacing));
    for (QWidget* widget : widgets) {
        if (widget == nullptr) {
            continue;
        }
        widget->setParent(row);
        layout->addWidget(widget);
    }
    return row;
}

}  // namespace stsync::desktop
