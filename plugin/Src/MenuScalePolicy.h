#pragma once

#include <algorithm>
#include <cmath>

namespace Kit {
    struct MenuScalePolicy {
        static constexpr int c_MinPercent = 50;
        static constexpr int c_MaxPercent = 200;
        static constexpr int c_Step = 5;
        static constexpr float c_Default = 1.f;
        static constexpr float c_ReadableScale = 0.8f; // 12.8 px body at the 16 px design size.

        float display;
        float fit;
        int minPercent;
        int maxPercent;

        // Keep the stored preference independent of the current monitor and slider steps.
        static float Validate(float p_Zoom) {
            return std::isfinite(p_Zoom) ? std::clamp(p_Zoom, c_MinPercent / 100.f, c_MaxPercent / 100.f) : c_Default;
        }

        MenuScalePolicy(float p_Width, float p_Height, float p_Fit) {
            // Extra width on ultrawide displays should not enlarge the menu.
            display = std::max(1.f, std::min(p_Width / 1920.f, p_Height / 1080.f));
            fit = std::max(0.5f, p_Fit);
            minPercent = std::max(c_MinPercent, c_Step * static_cast<int>(std::ceil(100.f * c_ReadableScale / display / c_Step)));
            maxPercent = std::clamp(c_Step * static_cast<int>(std::floor(100.f * fit / display / c_Step)), minPercent, c_MaxPercent);
        }

        float Effective(float p_Zoom) const {
            return std::min(fit, std::max(c_ReadableScale, display * Validate(p_Zoom)));
        }

        int Snap(int p_Percent) const {
            const int s_Clamped = std::clamp(p_Percent, minPercent, maxPercent);
            return (s_Clamped + c_Step / 2) / c_Step * c_Step;
        }
    };
}
