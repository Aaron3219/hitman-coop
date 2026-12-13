#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

namespace Kit {
    struct MenuScalePolicy {
        static constexpr int c_MinPercent = 50;
        static constexpr int c_MaxPercent = 200;
        static constexpr int c_Step = 5;
        static constexpr float c_Default = 1.f;
        struct Preset {
            const char* label;
            int percent;
        };
        static constexpr Preset c_Presets[] = {
            { "Compact", 50 }, { "Balanced", 70 }, { "Default", 100 }, { "Large", 125 }
        };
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

    // Keep an unfinished drag out of SaveSettings, including unrelated saves.
    class MenuZoomEdit {
    public:
        void Preview(int p_Percent) { m_Draft = p_Percent; }
        void Cancel() { m_Draft.reset(); }
        bool Pending() const { return m_Draft.has_value(); }

        int Percent(const MenuScalePolicy& p_Zoom, float p_Saved) const {
            if (m_Draft)
                return p_Zoom.Snap(*m_Draft);
            return std::clamp(static_cast<int>(std::round(p_Saved * 100.f)), p_Zoom.minPercent, p_Zoom.maxPercent);
        }

        bool Commit(const MenuScalePolicy& p_Zoom, float& p_Saved) {
            if (!m_Draft)
                return false;
            const float s_Value = Percent(p_Zoom, p_Saved) / 100.f;
            Cancel();
            if (s_Value == p_Saved)
                return false;
            p_Saved = s_Value;
            return true;
        }

    private:
        std::optional<int> m_Draft;
    };
}
