// GENERATED FILE - DO NOT EDIT BY HAND.
// Source of truth: design/icons/icons.json
// Regenerate via: python tools/scripts/gen_icons.py --desktop
#pragma once

#include "app/icons.hpp"

namespace stsync::desktop {

struct GeneratedIconPart {
    const char* svgMarkup;
    float pivotX;
    float pivotY;
    float hoverDx;
    float hoverDy;
    float hoverRotate;
    float hoverScale;
    float pressDx;
    float pressDy;
    float pressRotate;
    float pressScale;
};

inline const char* generatedIconSvgMarkup(Icon icon) {
    switch (icon) {
        case Icon::kTavern:
            return "<path d=\"M5.8 4.2h3.2a1.6 1.6 0 0 1 1.6 1.6v3.2a1.6 1.6 0 0 1-1.6 1.6H5.8a1.6 1.6 0 0 1-1.6-1.6V5.8a1.6 1.6 0 0 1 1.6-1.6z\"/><path d=\"M15 4.2h3.2a1.6 1.6 0 0 1 1.6 1.6v3.2a1.6 1.6 0 0 1-1.6 1.6H15a1.6 1.6 0 0 1-1.6-1.6V5.8a1.6 1.6 0 0 1 1.6-1.6z\"/><path d=\"M5.8 13.4h3.2a1.6 1.6 0 0 1 1.6 1.6v3.2a1.6 1.6 0 0 1-1.6 1.6H5.8a1.6 1.6 0 0 1-1.6-1.6V15a1.6 1.6 0 0 1 1.6-1.6z\"/><path d=\"M15 13.4h3.2a1.6 1.6 0 0 1 1.6 1.6v3.2a1.6 1.6 0 0 1-1.6 1.6H15a1.6 1.6 0 0 1-1.6-1.6V15a1.6 1.6 0 0 1 1.6-1.6z\"/>";
        case Icon::kInstall:
            return "<path d=\"M5.4 4.3h13.2a2.2 2.2 0 0 1 2.2 2.2v11a2.2 2.2 0 0 1-2.2 2.2H5.4a2.2 2.2 0 0 1-2.2-2.2v-11a2.2 2.2 0 0 1 2.2-2.2z\"/><path d=\"M7.4 9.2 10.6 12 7.4 14.8\"/><path d=\"M12 14.8h4.4\"/>";
        case Icon::kLanRadar:
            return "<path d=\"M4 9V7a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2h-4\"/><path d=\"M4.4 18.6h.01\"/><path d=\"M4 16.2a2.8 2.8 0 0 1 2.8 2.8\"/><path d=\"M4 13a6 6 0 0 1 6 6\"/>";
        case Icon::kDownload:
            return "<path d=\"M5 16.4v1.4A2.2 2.2 0 0 0 7.2 20h9.6a2.2 2.2 0 0 0 2.2-2.2v-1.4\"/><path d=\"M12 4v9\"/><path d=\"M8.4 9.6 12 13.2l3.6-3.6\"/>";
        case Icon::kSync:
            return "<path d=\"M4.6 12a7.4 7.4 0 0 1 12.4-5.4\"/><path d=\"M17.6 4.4v3.4h-3.4\"/><path d=\"M19.4 12a7.4 7.4 0 0 1-12.4 5.4\"/><path d=\"M6.4 19.6v-3.4h3.4\"/>";
        case Icon::kRefresh:
            return "<path d=\"M4.6 12a7.4 7.4 0 0 1 12.4-5.4\"/><path d=\"M17.6 4.4v3.4h-3.4\"/><path d=\"M19.4 12a7.4 7.4 0 0 1-12.4 5.4\"/><path d=\"M6.4 19.6v-3.4h3.4\"/>";
        case Icon::kNavigationSettings:
            return "<path d=\"M10 3.5h4l.5 2.4 1.3.8 2.3-.8 2 3.4-1.8 1.6v1.6l1.8 1.6-2 3.4-2.3-.8-1.3.8-.5 2.4h-4l-.5-2.4-1.3-.8-2.3.8-2-3.4 1.8-1.6v-1.6L3.9 9.3l2-3.4 2.3.8 1.3-.8z\"/><path d=\"M15 11.5a3 3 0 1 1-6 0a3 3 0 1 1 6 0\"/>";
        case Icon::kDevice:
            return "<path d=\"M4.9 5h8.6a1.5 1.5 0 0 1 1.5 1.5v5.6a1.5 1.5 0 0 1-1.5 1.5H4.9a1.5 1.5 0 0 1-1.5-1.5V6.5A1.5 1.5 0 0 1 4.9 5z\"/><path d=\"M7.6 18h3.4\"/><path d=\"M9.2 13.6V18\"/><path d=\"M18 9.4h1.6a1.2 1.2 0 0 1 1.2 1.2v7.2a1.2 1.2 0 0 1-1.2 1.2H18a1.2 1.2 0 0 1-1.2-1.2v-7.2a1.2 1.2 0 0 1 1.2-1.2z\"/>";
        case Icon::kFolder:
            return "<path d=\"M4 7.6A1.6 1.6 0 0 1 5.6 6h3.1l1.8 2h7.9A1.6 1.6 0 0 1 20 9.6v6.8A1.6 1.6 0 0 1 18.4 18H5.6A1.6 1.6 0 0 1 4 16.4z\"/>";
        case Icon::kExternal:
            return "<path d=\"M18 14.2v3.2A1.6 1.6 0 0 1 16.4 19H6.6A1.6 1.6 0 0 1 5 17.4V7.6A1.6 1.6 0 0 1 6.6 6h3.2\"/><path d=\"M14 5h5v5\"/><path d=\"M19 5l-8 8\"/>";
        case Icon::kPlay:
            return "<path d=\"M8.4 5.4 18 12l-9.6 6.6z\"/>";
        case Icon::kStop:
            return "<path d=\"M8.6 7h6.8A1.6 1.6 0 0 1 17 8.6v6.8a1.6 1.6 0 0 1-1.6 1.6H8.6A1.6 1.6 0 0 1 7 15.4V8.6A1.6 1.6 0 0 1 8.6 7z\"/>";
        case Icon::kCopy:
            return "<path d=\"M15 6.6A2.6 2.6 0 0 0 12.4 4H6.6A2.6 2.6 0 0 0 4 6.6v6.8A2.6 2.6 0 0 0 6.6 16\"/><path d=\"M11 9h6a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2h-6a2 2 0 0 1-2-2v-7a2 2 0 0 1 2-2z\"/>";
        case Icon::kCheck:
            return "<path d=\"M5.4 12.6 10 17.2 18.6 8\"/>";
        case Icon::kClock:
            return "<path d=\"M19.6 12a7.6 7.6 0 1 1-15.2 0a7.6 7.6 0 1 1 15.2 0\"/><path d=\"M12 7.8v4.6l3 1.8\"/>";
        case Icon::kChevronDown:
            return "<path d=\"M7 10.4 12 15l5-4.6\"/>";
        case Icon::kChevronUp:
            return "<path d=\"M7 13.6 12 9l5 4.6\"/>";
        case Icon::kChevronRight:
            return "<path d=\"M10 7l5 5-5 5\"/>";
        case Icon::kChevronLeft:
            return "<path d=\"M14 7l-5 5 5 5\"/>";
        case Icon::kArrowRight:
            return "<path d=\"M5 12h13\"/><path d=\"M13 7l5 5-5 5\"/>";
        case Icon::kClose:
            return "<path d=\"M6.6 6.6 17.4 17.4\"/><path d=\"M17.4 6.6 6.6 17.4\"/>";
        case Icon::kPlus:
            return "<path d=\"M12 6v12\"/><path d=\"M6 12h12\"/>";
        case Icon::kTrash:
            return "<path d=\"M5.6 7.6h12.8\"/><path d=\"M9.6 7.6V5.9h4.8v1.7\"/><path d=\"M7.2 7.6 8.2 19h7.6l1-11.4\"/><path d=\"M10.3 10.8l.3 5.2\"/><path d=\"M13.7 10.8l-.3 5.2\"/>";
        case Icon::kLink:
            return "<path d=\"M10.2 13.8a3.4 3.4 0 0 0 4.8 0l2.9-3a3.4 3.4 0 0 0-4.8-4.8l-1 1\"/><path d=\"M13.8 10.2a3.4 3.4 0 0 0-4.8 0l-2.9 3a3.4 3.4 0 0 0 4.8 4.8l1-1\"/>";
        case Icon::kLogs:
            return "<path d=\"M5 7h14\"/><path d=\"M5 12h14\"/><path d=\"M5 17h9\"/>";
        case Icon::kSearch:
            return "<path d=\"M16.6 11a5.6 5.6 0 1 1-11.2 0a5.6 5.6 0 1 1 11.2 0\"/><path d=\"M15.3 15.3 20 20\"/>";
        case Icon::kFilter:
            return "<path d=\"M5 7h14l-5.6 6.4V19l-2.8-1.6v-4z\"/>";
        case Icon::kPhone:
            return "<path d=\"M9.4 3h5.2a2 2 0 0 1 2 2v14a2 2 0 0 1-2 2H9.4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2z\"/><path d=\"M11 18.4h2\"/>";
        case Icon::kTask:
            return "<path d=\"M4.6 7.4 6.6 9.4 9.6 6\"/><path d=\"M4.6 17.4 6.6 19.4 9.6 16\"/><path d=\"M12.4 8h7\"/><path d=\"M12.4 18h7\"/>";
        case Icon::kAlert:
            return "<path d=\"M12 4.4 20.2 19H3.8z\"/><path d=\"M12 9.6v4.2\"/><path d=\"M12 16.4v.2\"/>";
        case Icon::kInfo:
            return "<path d=\"M19.6 12a7.6 7.6 0 1 1-15.2 0a7.6 7.6 0 1 1 15.2 0\"/><path d=\"M12 11.2v5\"/><path d=\"M12 8.2v.2\"/>";
        case Icon::kShield:
            return "<path d=\"M12 4 18.4 6.4v4.9c0 4-2.5 7.1-6.4 8.4-3.9-1.3-6.4-4.4-6.4-8.4V6.4z\"/><path d=\"M9.4 12.2 11.4 14.2 14.8 10\"/>";
        case Icon::kSettings:
            return "<path d=\"M15.1 12a3.1 3.1 0 1 1-6.2 0a3.1 3.1 0 1 1 6.2 0\"/><path d=\"M12 3.4v2.4\"/><path d=\"M12 18.2v2.4\"/><path d=\"M4.7 7.7l2 1.2\"/><path d=\"M17.3 15.1l2 1.2\"/><path d=\"M4.7 16.3l2-1.2\"/><path d=\"M17.3 8.9l2-1.2\"/>";
        case Icon::kSliders:
            return "<path d=\"M4 6.5h16\"/><path d=\"M4 12h16\"/><path d=\"M4 17.5h16\"/><path d=\"M9.5 4.5v4\"/><path d=\"M15.5 10v4\"/><path d=\"M8.5 15.5v4\"/>";
        case Icon::kPalette:
            return "<path d=\"M12 3.5a8.5 8.5 0 0 0 0 17h1.4a2.1 2.1 0 0 0 1.6-3.4 1.9 1.9 0 0 1 1.4-3.1h1.6a2.5 2.5 0 0 0 2.5-2.5C20.5 7 16.7 3.5 12 3.5z\"/><path d=\"M8.5 9.5h.01\"/><path d=\"M11.8 7.5h.01\"/><path d=\"M15.5 9.2h.01\"/><path d=\"M7.8 13.5h.01\"/>";
        case Icon::kPause:
            return "<path d=\"M9.6 6.4v11.2\"/><path d=\"M14.4 6.4v11.2\"/>";
        case Icon::kGithub:
            return "<path d=\"M9.2 19.4c-3.8 1-3.8-1.9-5.2-2.3\"/><path d=\"M15 21.2v-3.3c0-1 .3-1.6-.4-2.3 2.7-.3 4.9-1.5 4.9-5.8a4.5 4.5 0 0 0-1.2-3.1 4.2 4.2 0 0 0-.1-3.1s-1.3-.4-4 1.6a10.2 10.2 0 0 0-5.1 0c-2.7-2-4-1.6-4-1.6a4.2 4.2 0 0 0-.1 3.1A4.5 4.5 0 0 0 3.7 9.8c0 4.3 2.2 5.5 4.9 5.8-.5.6-.6 1.2-.4 2.3v3.3\"/>";
        case Icon::kMore:
            return "<path d=\"M7.3 12a1.3 1.3 0 1 1-2.6 0a1.3 1.3 0 1 1 2.6 0\"/><path d=\"M13.3 12a1.3 1.3 0 1 1-2.6 0a1.3 1.3 0 1 1 2.6 0\"/><path d=\"M19.3 12a1.3 1.3 0 1 1-2.6 0a1.3 1.3 0 1 1 2.6 0\"/>";
        case Icon::kPackage:
            return "<path d=\"M12 3.2 4.5 7.4v9.2L12 20.8l7.5-4.2V7.4L12 3.2z\"/><path d=\"M4.5 7.4 12 11.6l7.5-4.2\"/><path d=\"M12 11.6v9.2\"/><path d=\"M8.3 5.3 15.8 9.5\"/>";
    }
    return "";
}

inline const GeneratedIconPart* generatedIconParts(Icon icon, int* countOut) {
    if (countOut == nullptr) return nullptr;
    static constexpr GeneratedIconPart kParts_LanRadar[] = {
        {"<path d=\"M4 9V7a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2h-4\"/><path d=\"M4.4 18.6h.01\"/>", 12.0f, 12.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M4 16.2a2.8 2.8 0 0 1 2.8 2.8\"/>", 4.4f, 18.6f, 0.0f, 0.0f, 0.0f, 1.14f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M4 13a6 6 0 0 1 6 6\"/>", 4.4f, 18.6f, 0.4f, -0.4f, 0.0f, 1.12f, 0.0f, 0.0f, 0.0f, 1.0f}
    };
    static constexpr GeneratedIconPart kParts_Download[] = {
        {"<path d=\"M5 16.4v1.4A2.2 2.2 0 0 0 7.2 20h9.6a2.2 2.2 0 0 0 2.2-2.2v-1.4\"/>", 12.0f, 12.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M12 4v9\"/><path d=\"M8.4 9.6 12 13.2l3.6-3.6\"/>", 12.0f, 9.0f, 0.0f, 2.2f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f}
    };
    static constexpr GeneratedIconPart kParts_External[] = {
        {"<path d=\"M18 14.2v3.2A1.6 1.6 0 0 1 16.4 19H6.6A1.6 1.6 0 0 1 5 17.4V7.6A1.6 1.6 0 0 1 6.6 6h3.2\"/>", 12.0f, 12.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M14 5h5v5\"/><path d=\"M19 5l-8 8\"/>", 15.0f, 9.0f, 2.0f, -2.0f, 0.0f, 1.05f, 0.0f, 0.0f, 0.0f, 1.0f}
    };
    static constexpr GeneratedIconPart kParts_Copy[] = {
        {"<path d=\"M15 6.6A2.6 2.6 0 0 0 12.4 4H6.6A2.6 2.6 0 0 0 4 6.6v6.8A2.6 2.6 0 0 0 6.6 16\"/>", 12.0f, 12.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M11 9h6a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2h-6a2 2 0 0 1-2-2v-7a2 2 0 0 1 2-2z\"/>", 14.0f, 14.5f, 1.4f, -1.4f, -5.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f}
    };
    static constexpr GeneratedIconPart kParts_Logs[] = {
        {"<path d=\"M5 7h14\"/>", 12.0f, 7.0f, 0.9f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M5 12h14\"/>", 12.0f, 12.0f, 1.6f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M5 17h9\"/>", 9.5f, 17.0f, 2.4f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f}
    };
    static constexpr GeneratedIconPart kParts_Shield[] = {
        {"<path d=\"M12 4 18.4 6.4v4.9c0 4-2.5 7.1-6.4 8.4-3.9-1.3-6.4-4.4-6.4-8.4V6.4z\"/>", 12.0f, 12.0f, 0.0f, 0.0f, 0.0f, 1.03f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M9.4 12.2 11.4 14.2 14.8 10\"/>", 12.0f, 12.1f, 0.0f, -0.6f, 0.0f, 1.16f, 0.0f, 0.0f, 0.0f, 1.0f}
    };
    static constexpr GeneratedIconPart kParts_Sliders[] = {
        {"<path d=\"M4 6.5h16\"/><path d=\"M4 12h16\"/><path d=\"M4 17.5h16\"/>", 12.0f, 12.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M9.5 4.5v4\"/>", 9.5f, 6.5f, 4.4f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M15.5 10v4\"/>", 15.5f, 12.0f, -4.8f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M8.5 15.5v4\"/>", 8.5f, 17.5f, 4.2f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f}
    };
    static constexpr GeneratedIconPart kParts_Palette[] = {
        {"<path d=\"M12 3.5a8.5 8.5 0 0 0 0 17h1.4a2.1 2.1 0 0 0 1.6-3.4 1.9 1.9 0 0 1 1.4-3.1h1.6a2.5 2.5 0 0 0 2.5-2.5C20.5 7 16.7 3.5 12 3.5z\"/>", 12.0f, 12.0f, 0.0f, 0.0f, -8.0f, 1.04f, 0.0f, 0.0f, 0.0f, 1.0f},
        {"<path d=\"M8.5 9.5h.01\"/><path d=\"M11.8 7.5h.01\"/><path d=\"M15.5 9.2h.01\"/><path d=\"M7.8 13.5h.01\"/>", 12.0f, 12.0f, 0.0f, 0.0f, 10.0f, 1.12f, 0.0f, 0.0f, 0.0f, 1.0f}
    };
    switch (icon) {
        case Icon::kLanRadar:
            *countOut = 3;
            return kParts_LanRadar;
        case Icon::kDownload:
            *countOut = 2;
            return kParts_Download;
        case Icon::kExternal:
            *countOut = 2;
            return kParts_External;
        case Icon::kCopy:
            *countOut = 2;
            return kParts_Copy;
        case Icon::kLogs:
            *countOut = 3;
            return kParts_Logs;
        case Icon::kShield:
            *countOut = 2;
            return kParts_Shield;
        case Icon::kSliders:
            *countOut = 4;
            return kParts_Sliders;
        case Icon::kPalette:
            *countOut = 2;
            return kParts_Palette;
        default:
            *countOut = 0;
            return nullptr;
    }
}

}  // namespace stsync::desktop
