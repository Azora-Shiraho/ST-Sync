#pragma once

#include <QColor>
#include <QFont>
#include <QObject>
#include <QPalette>
#include <QString>

#include "app/tokens.hpp"

namespace stsync::desktop {

// Theme choice stored by the user.
enum class ThemeMode { kSystem, kLight, kDark };
enum class ColorPreset { kDefault, kIndigo, kSage, kTerracotta, kGraphite };

// Overrides that normally follow the operating system.
enum class MotionOverride { kSystem, kOn, kOff };
enum class TransparencyOverride { kSystem, kOn, kOff };
enum class HighContrastMode { kSystem, kOn, kOff };

// Text scale steps offered by the settings page.
inline constexpr double kTextScaleSteps[] = {0.85, 1.0, 1.2, 1.5};
inline constexpr int kTextScaleStepCount = 4;

// Single source of truth for colors, metrics, fonts and effective
// accessibility flags. Widgets repaint on changed(); the application palette
// and stylesheet are regenerated in the same call so standard Qt controls
// follow the tokens as well.
class Theme : public QObject {
    Q_OBJECT

public:
    static Theme& instance();

    const ThemeTokens& tokens() const { return m_tokens; }

    double textScale() const { return m_textScale; }
    int scaled(double base) const;
    // Structural widths grow more slowly than text: a 150% text size must not
    // hand the navigation a third of the window and squeeze the content.
    int layoutWidth(double base) const;
    int sidebarWidth() const { return layoutWidth(m_tokens.sidebarWidth); }
    int sidebarMinWidth() const { return layoutWidth(m_tokens.sidebarMin); }

    // Typography scale: body 13-14 px, title 22-24 px, caption 11-12 px.
    QFont fontBody() const;
    QFont fontTitle() const;
    QFont fontSection() const;
    QFont fontCaption() const;
    QFont fontMono() const;

    ThemeMode mode() const { return m_mode; }
    ColorPreset colorPreset() const { return m_colorPreset; }
    void setColorPreset(ColorPreset preset);
    MotionOverride motionOverride() const { return m_motion; }
    TransparencyOverride transparencyOverride() const { return m_transparency; }

    bool isDark() const { return m_dark; }
    // Effective flags after combining the user override with the platform.
    bool reduceMotion() const { return m_reduceMotion; }
    bool reduceTransparency() const { return m_reduceTransparency; }
    bool highContrast() const { return m_highContrast; }
    // This preference changes the app palette only, not Windows settings.
    void setHighContrastMode(HighContrastMode mode);
    bool highContrastOverride() const { return m_highContrastMode == HighContrastMode::kOn; }
    void setHighContrastOverride(bool enabled);
    // True when structural surfaces may be painted translucent. Real backdrop
    // blur stays a later enhancement; the stable solid surface is the default.
    bool translucentMaterials() const;
    bool experimentalMaterials() const { return m_experimentalMaterials; }
    void setExperimentalMaterials(bool enabled);

    // Platform facts read from the operating system, exposed for the settings
    // page so the effective value can be explained to the user.
    bool systemAnimationsEnabled() const { return m_systemAnimations; }
    bool systemTransparencyEnabled() const { return m_systemTransparency; }

    // Applies the requested configuration and republishes palette, stylesheet,
    // application font and metrics. Safe to call repeatedly.
    void apply(ThemeMode mode, MotionOverride motion, TransparencyOverride transparency,
               double textScale);

    // Re-reads the platform signals (color scheme, animations, transparency,
    // high contrast) and re-applies the current configuration.
    void refreshFromSystem();

    // Stylesheet generated from the current tokens for standard Qt controls.
    QString styleSheet() const;

signals:
    void changed();

private:
    Theme();

    void recompute();
    void publish();

    ThemeTokens m_tokens;
    ThemeMode m_mode = ThemeMode::kSystem;
    ColorPreset m_colorPreset = ColorPreset::kDefault;
    MotionOverride m_motion = MotionOverride::kSystem;
    TransparencyOverride m_transparency = TransparencyOverride::kSystem;
    double m_textScale = 1.0;
    bool m_dark = false;
    bool m_reduceMotion = false;
    bool m_reduceTransparency = false;
    bool m_highContrast = false;
    HighContrastMode m_highContrastMode = HighContrastMode::kSystem;
    bool m_systemAnimations = true;
    bool m_systemTransparency = true;
    bool m_experimentalMaterials = false;
};

// Blends toward `overlay` by `amount` (0..1) and returns the result.
QColor blend(const QColor& base, const QColor& overlay, double amount);

// Same color with an explicit floating-point alpha factor applied.
QColor withAlpha(const QColor& color, double alpha);

}  // namespace stsync::desktop