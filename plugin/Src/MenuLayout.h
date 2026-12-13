#pragma once

#include <algorithm>

namespace Kit {
    struct MenuLayout {
        float scale;
        float fontPixels;
        float minWidth;
        float minHeight;

        MenuLayout(float p_Width, float p_Height, float p_Preference) {
            // Extra width on ultrawide displays should not enlarge the menu.
            const float s_Display = std::max(1.f, std::min(p_Width / 1920.f, p_Height / 1080.f));
            const float s_Fit = std::min((p_Width - 20.f) / 720.f, (p_Height - 20.f) / 460.f);
            scale = std::max(0.5f, std::min(s_Display * p_Preference, s_Fit));
            fontPixels = 16.f * scale;
            minWidth = std::min(720.f * scale, p_Width - 20.f);
            minHeight = std::min(460.f * scale, p_Height - 20.f);
        }
    };
}
