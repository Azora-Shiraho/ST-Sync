#pragma once

#include <QColor>

namespace stsync::desktop {

// Design tokens shared by every widget: colors, spacing, radii, icon sizes and
// the motion parameters taken from apps/desktop/docs/电脑端技术设计.md §4 and §5.
// Values are stored at a text scale of 1.0; layout code scales spacing through
// Theme::scaled() so a larger text size also grows the surrounding layout.
struct ThemeTokens {
    // Surfaces and hierarchy. Material weight: the sidebar is the heaviest
    // structural tone, the content surface is the lightest.
    QColor window;
    QColor sidebar;
    QColor toolbar;
    QColor surface;
    QColor surfaceRaised;
    QColor surfaceSunken;
    QColor scrim;

    // Lines and text.
    QColor border;
    QColor borderStrong;
    QColor textPrimary;
    QColor textSecondary;
    QColor textDisabled;
    QColor textOnAccent;

    // Accent and interaction states.
    QColor accent;
    QColor accentHover;
    QColor accentPressed;
    QColor accentSoft;
    QColor hover;
    QColor pressed;
    QColor focus;
    QColor selection;
    QColor selectionText;

    // Status colors.
    QColor success;
    QColor successSoft;
    QColor warning;
    QColor warningSoft;
    QColor danger;
    QColor dangerSoft;
    QColor info;
    QColor infoSoft;
    QColor neutralSoft;
    QColor scrollThumb;

    // Spacing scale: 4, 8, 12, 20, 24, 32 logical pixels.
    int spaceXs = 4;
    int spaceSm = 8;
    int spaceMd = 12;
    int spaceLg = 20;
    int spaceXl = 24;
    int spaceXxl = 32;

    // Layout metrics.
    int contentMargin = 32;
    int sidebarWidth = 228;
    int sidebarMin = 188;
    int sidebarMax = 300;
    int toolbarHeight = 64;
    int rowHeight = 38;
    int navItemHeight = 46;
    int detailWidth = 380;
    int taskCollapsedHeight = 44;
    int taskExpandedHeight = 236;
    int controlHeight = 38;
    int controlHeightCompact = 32;

    double radiusControl = 12.0;
    double radiusLayer = 20.0;
    double radiusPill = 999.0;

    // Icon optical sizes: 14 / 16 / 20 logical pixels.
    int iconSm = 14;
    int iconMd = 16;
    int iconLg = 20;

    // Motion. Every animated value runs through a spring with damping ratio 1.0
    // unless a gesture supplies momentum, so a critically damped spring with
    // response r settles in roughly 1.05 * r seconds.
    double dampingDefault = 1.0;   // critically damped, no overshoot
    double dampingMomentum = 0.82; // only for releases that carried velocity
    double motionPressRelease = 0.06;  // crisp tactile press
    double motionHover = 0.07;         // snappy hover
    double motionPageFade = 0.09;      // quick title cross-fade
    double motionMenu = 0.10;          // snappy menu
    double motionDetail = 0.18;        // responsive drawer / detail sheet
    double motionNavIndicator = 0.16;  // crisp indicator glide

    // Reduced motion: cross-fade only, never a positional spring.
    double motionReducedFade = 0.12;

    // 1.0 when materials are solid. Below 1.0 the structural surfaces are
    // painted with alpha; real backdrop blur stays a later enhancement.
    double materialAlpha = 1.0;

    // Focus and border weights.
    int focusRingWidth = 2;
    int hairline = 1;
};

}  // namespace stsync::desktop