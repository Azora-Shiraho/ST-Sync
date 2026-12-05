// GENERATED FILE - DO NOT EDIT BY HAND.
// Source of truth: design/themes/presets.json
// Regenerate via: python tools/scripts/gen_themes.py --desktop
#pragma once

#include <QColor>
#include <array>
#include <cstddef>

#include "app/tokens.hpp"

namespace stsync::desktop {

enum class ColorPreset {
    kDefault,
    kIndigo,
    kSage,
    kTerracotta,
    kGraphite,
    kClaudeCode,
};

inline constexpr int kColorPresetCount = 6;

struct ColorPresetMeta {
    ColorPreset preset;
    const char* key;
    const char* label;
    QColor swatchBgLight;
    QColor swatchBgDark;
    QColor swatchAccentLight;
    QColor swatchAccentDark;
    const char* trayBgTop;
    const char* trayBgBottom;
    const char* trayFg;
    const char* trayBorder;
};

inline const std::array<ColorPresetMeta, kColorPresetCount>& colorPresetCatalog() {
    static const std::array<ColorPresetMeta, kColorPresetCount> kCatalog = {{
        {ColorPreset::kDefault, "default", "默认方案", QColor(0xF2, 0xF2, 0xF7), QColor(0x0F, 0x13, 0x1C), QColor(0x00, 0x7A, 0xFF), QColor(0x6B, 0x9B, 0xFF), "#248BFF", "#007AFF", "#FFFFFF", ""},
        {ColorPreset::kIndigo, "indigo", "月白靛蓝", QColor(0xF6, 0xF3, 0xEC), QColor(0x10, 0x13, 0x1C), QColor(0x3A, 0x56, 0x99), QColor(0x7E, 0xA0, 0xE8), "#4A69B5", "#3A5699", "#FFFFFF", "#6A87CC"},
        {ColorPreset::kSage, "sage", "青瓷苔绿", QColor(0xF3, 0xF6, 0xF4), QColor(0x0D, 0x14, 0x12), QColor(0x23, 0x6B, 0x58), QColor(0x5A, 0xC8, 0xA8), "#2E856E", "#236B58", "#FFFFFF", "#4BA38B"},
        {ColorPreset::kTerracotta, "terracotta", "陶土琥珀", QColor(0xF7, 0xF2, 0xEC), QColor(0x16, 0x11, 0x10), QColor(0xB8, 0x50, 0x35), QColor(0xEC, 0x8B, 0x6F), "#CC5F42", "#B85035", "#FFF9F5", ""},
        {ColorPreset::kGraphite, "graphite", "极简石墨", QColor(0xF4, 0xF4, 0xF6), QColor(0x11, 0x12, 0x14), QColor(0x22, 0x25, 0x2A), QColor(0xE4, 0xE6, 0xEB), "#1F242D", "#1F242D", "#34D399", "#475569"},
        {ColorPreset::kClaudeCode, "claude-code", "Claude Code", QColor(0xFA, 0xF9, 0xF5), QColor(0x19, 0x19, 0x18), QColor(0xD9, 0x77, 0x57), QColor(0xDE, 0x73, 0x56), "#E28263", "#D97757", "#FAF9F5", ""},
    }};
    return kCatalog;
}

inline const ColorPresetMeta& colorPresetMeta(ColorPreset preset) {
    const auto& catalog = colorPresetCatalog();
    const int idx = static_cast<int>(preset);
    if (idx >= 0 && idx < kColorPresetCount) {
        return catalog[static_cast<std::size_t>(idx)];
    }
    return catalog[0];
}

inline void applyGeneratedPresetColors(ThemeTokens& t, ColorPreset preset, bool dark) {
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
                t.selection = QColor(0x00, 0x7A, 0xFF, 38);
                t.success = QColor(0x24, 0x8A, 0x3D);
                t.successSoft = QColor(0x24, 0x8A, 0x3D, 30);
                t.warning = QColor(0xC9, 0x6A, 0x00);
                t.warningSoft = QColor(0xC9, 0x6A, 0x00, 32);
                t.danger = QColor(0xFF, 0x3B, 0x30);
                t.dangerSoft = QColor(0xFF, 0x3B, 0x30, 30);
                t.info = QColor(0x00, 0x7A, 0xFF);
                t.infoSoft = QColor(0x00, 0x7A, 0xFF, 28);
                t.focus = t.accent;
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
                t.selection = QColor(0x0A, 0x84, 0xFF, 68);
                t.success = QColor(0x30, 0xD1, 0x58);
                t.successSoft = QColor(0x30, 0xD1, 0x58, 38);
                t.warning = QColor(0xFF, 0x9F, 0x0A);
                t.warningSoft = QColor(0xFF, 0x9F, 0x0A, 38);
                t.danger = QColor(0xFF, 0x45, 0x3A);
                t.dangerSoft = QColor(0xFF, 0x45, 0x3A, 40);
                t.info = QColor(0x0A, 0x84, 0xFF);
                t.infoSoft = QColor(0x0A, 0x84, 0xFF, 38);
                t.focus = t.accentHover;
            }
            break;
        case ColorPreset::kIndigo:
            if (!dark) {
                t.window = QColor(0xF6, 0xF3, 0xEC);
                t.sidebar = QColor(0xEF, 0xEC, 0xE4);
                t.textOnAccent = QColor(0xFF, 0xFF, 0xFF);
                t.accent = QColor(0x3A, 0x56, 0x99);
                t.accentHover = QColor(0x2F, 0x47, 0x80);
                t.accentPressed = QColor(0x25, 0x39, 0x68);
                t.accentSoft = QColor(0x3A, 0x56, 0x99, 28);
                t.selection = QColor(0x3A, 0x56, 0x99, 36);
                t.success = QColor(0x1A, 0x7F, 0x5A);
                t.warning = QColor(0xB3, 0x6B, 0x14);
                t.danger = QColor(0xC9, 0x3B, 0x3B);
                t.focus = t.accent;
            } else {
                t.window = QColor(0x10, 0x13, 0x1C);
                t.surface = QColor(0x19, 0x1F, 0x2E);
                t.textOnAccent = QColor(0x0E, 0x15, 0x26);
                t.accent = QColor(0x7E, 0xA0, 0xE8);
                t.accentHover = QColor(0x96, 0xB4, 0xF0);
                t.accentPressed = QColor(0x66, 0x8B, 0xDC);
                t.accentSoft = QColor(0x7E, 0xA0, 0xE8, 44);
                t.success = QColor(0x4C, 0xD1, 0x9E);
                t.warning = QColor(0xEA, 0xB3, 0x4C);
                t.danger = QColor(0xF2, 0x6D, 0x6D);
                t.focus = t.accent;
            }
            break;
        case ColorPreset::kSage:
            if (!dark) {
                t.window = QColor(0xF3, 0xF6, 0xF4);
                t.sidebar = QColor(0xE9, 0xEF, 0xEC);
                t.textOnAccent = QColor(0xFF, 0xFF, 0xFF);
                t.accent = QColor(0x23, 0x6B, 0x58);
                t.accentHover = QColor(0x1B, 0x58, 0x48);
                t.accentPressed = QColor(0x15, 0x46, 0x39);
                t.accentSoft = QColor(0x23, 0x6B, 0x58, 28);
                t.selection = QColor(0x23, 0x6B, 0x58, 36);
                t.success = QColor(0x1E, 0x7A, 0x55);
                t.warning = QColor(0xB6, 0x78, 0x18);
                t.danger = QColor(0xC8, 0x43, 0x37);
                t.focus = t.accent;
            } else {
                t.window = QColor(0x0E, 0x15, 0x13);
                t.sidebar = QColor(0x12, 0x1B, 0x18);
                t.surface = QColor(0x17, 0x22, 0x1F);
                t.textOnAccent = QColor(0x09, 0x1D, 0x17);
                t.accent = QColor(0x5A, 0xC8, 0xA8);
                t.accentHover = QColor(0x74, 0xD5, 0xB9);
                t.accentPressed = QColor(0x44, 0xB3, 0x92);
                t.accentSoft = QColor(0x5A, 0xC8, 0xA8, 44);
                t.success = QColor(0x52, 0xD1, 0x9C);
                t.warning = QColor(0xE9, 0xB9, 0x54);
                t.danger = QColor(0xF2, 0x74, 0x6B);
                t.focus = t.accent;
            }
            break;
        case ColorPreset::kTerracotta:
            if (!dark) {
                t.window = QColor(0xF7, 0xF2, 0xEC);
                t.sidebar = QColor(0xF0, 0xE8, 0xDF);
                t.textOnAccent = QColor(0xFF, 0xFF, 0xFF);
                t.accent = QColor(0xB8, 0x50, 0x35);
                t.accentHover = QColor(0x9E, 0x41, 0x29);
                t.accentPressed = QColor(0x84, 0x35, 0x20);
                t.accentSoft = QColor(0xB8, 0x50, 0x35, 28);
                t.selection = QColor(0xB8, 0x50, 0x35, 36);
                t.success = QColor(0x2D, 0x7A, 0x56);
                t.warning = QColor(0xC0, 0x76, 0x18);
                t.danger = QColor(0xC4, 0x2B, 0x3B);
                t.focus = t.accent;
            } else {
                t.window = QColor(0x16, 0x11, 0x10);
                t.sidebar = QColor(0x1C, 0x16, 0x14);
                t.surface = QColor(0x23, 0x1B, 0x19);
                t.textOnAccent = QColor(0x28, 0x10, 0x09);
                t.accent = QColor(0xEC, 0x8B, 0x6F);
                t.accentHover = QColor(0xF3, 0xA1, 0x89);
                t.accentPressed = QColor(0xDA, 0x75, 0x58);
                t.accentSoft = QColor(0xEC, 0x8B, 0x6F, 44);
                t.success = QColor(0x58, 0xC9, 0x91);
                t.warning = QColor(0xF0, 0xB4, 0x54);
                t.danger = QColor(0xFF, 0x6E, 0x7A);
                t.focus = t.accent;
            }
            break;
        case ColorPreset::kGraphite:
            if (!dark) {
                t.window = QColor(0xF4, 0xF4, 0xF6);
                t.sidebar = QColor(0xEC, 0xEC, 0xEF);
                t.textOnAccent = QColor(0xFF, 0xFF, 0xFF);
                t.accent = QColor(0x22, 0x25, 0x2A);
                t.accentHover = QColor(0x34, 0x38, 0x40);
                t.accentPressed = QColor(0x15, 0x17, 0x1B);
                t.accentSoft = QColor(0x22, 0x25, 0x2A, 22);
                t.selection = QColor(0x22, 0x25, 0x2A, 32);
                t.success = QColor(0x19, 0x80, 0x55);
                t.warning = QColor(0xB6, 0x6D, 0x0E);
                t.danger = QColor(0xD1, 0x38, 0x3D);
                t.focus = t.accent;
            } else {
                t.window = QColor(0x11, 0x12, 0x14);
                t.sidebar = QColor(0x16, 0x18, 0x1B);
                t.surface = QColor(0x1B, 0x1D, 0x21);
                t.textOnAccent = QColor(0x14, 0x16, 0x1A);
                t.accent = QColor(0xE4, 0xE6, 0xEB);
                t.accentHover = QColor(0xF2, 0xF4, 0xF7);
                t.accentPressed = QColor(0xCC, 0xD0, 0xD8);
                t.accentSoft = QColor(0xE4, 0xE6, 0xEB, 36);
                t.success = QColor(0x47, 0xCE, 0x96);
                t.warning = QColor(0xF0, 0xB4, 0x4C);
                t.danger = QColor(0xFF, 0x6D, 0x72);
                t.focus = t.accent;
            }
            break;
        case ColorPreset::kClaudeCode:
            if (!dark) {
                t.window = QColor(0xFA, 0xF9, 0xF5);
                t.sidebar = QColor(0xF2, 0xEF, 0xE9);
                t.toolbar = QColor(0xFA, 0xF9, 0xF5);
                t.surface = QColor(0xFF, 0xFF, 0xFF);
                t.surfaceRaised = QColor(0xFF, 0xFF, 0xFF);
                t.surfaceSunken = QColor(0xEC, 0xE9, 0xE1);
                t.border = QColor(0x14, 0x14, 0x13, 31);
                t.borderStrong = QColor(0x14, 0x14, 0x13, 56);
                t.textPrimary = QColor(0x14, 0x14, 0x13);
                t.textSecondary = QColor(0x5E, 0x5D, 0x59);
                t.textDisabled = QColor(0xA6, 0xA4, 0x9D);
                t.textOnAccent = QColor(0xFF, 0xFF, 0xFF);
                t.accent = QColor(0xD9, 0x77, 0x57);
                t.accentHover = QColor(0xC8, 0x66, 0x46);
                t.accentPressed = QColor(0xB4, 0x55, 0x37);
                t.accentSoft = QColor(0xD9, 0x77, 0x57, 31);
                t.selection = QColor(0xD9, 0x77, 0x57, 41);
                t.success = QColor(0x2F, 0x7D, 0x57);
                t.warning = QColor(0xC4, 0x7B, 0x1B);
                t.danger = QColor(0xC8, 0x43, 0x3A);
                t.info = QColor(0xD9, 0x77, 0x57);
                t.focus = t.accent;
            } else {
                t.window = QColor(0x19, 0x19, 0x18);
                t.sidebar = QColor(0x14, 0x14, 0x13);
                t.toolbar = QColor(0x1E, 0x1E, 0x1C);
                t.surface = QColor(0x24, 0x24, 0x22);
                t.surfaceRaised = QColor(0x2C, 0x2C, 0x29);
                t.surfaceSunken = QColor(0x14, 0x14, 0x13);
                t.border = QColor(0xF0, 0xEF, 0xEA, 31);
                t.borderStrong = QColor(0xF0, 0xEF, 0xEA, 56);
                t.textPrimary = QColor(0xF0, 0xEF, 0xEA);
                t.textSecondary = QColor(0x9E, 0x9C, 0x94);
                t.textDisabled = QColor(0x66, 0x65, 0x5F);
                t.textOnAccent = QColor(0x19, 0x14, 0x12);
                t.accent = QColor(0xDE, 0x73, 0x56);
                t.accentHover = QColor(0xE8, 0x88, 0x6E);
                t.accentPressed = QColor(0xC9, 0x60, 0x44);
                t.accentSoft = QColor(0xDE, 0x73, 0x56, 46);
                t.selection = QColor(0xDE, 0x73, 0x56, 61);
                t.success = QColor(0x62, 0xC4, 0x8C);
                t.warning = QColor(0xE6, 0xAC, 0x4E);
                t.danger = QColor(0xF0, 0x6A, 0x63);
                t.info = QColor(0xDE, 0x73, 0x56);
                t.focus = t.accent;
            }
            break;
    }
}

}  // namespace stsync::desktop
