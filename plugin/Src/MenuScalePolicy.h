#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

namespace Kit {
    // INI values are multipliers of the original design. Only the UI uses percentages
    // relative to the new defaults. Never snap an existing value until the user edits it.
    struct ScaleRange {
        static constexpr int c_Step = 5;
        int referencePercent;
        int minPercent;
        int maxPercent;

        constexpr float Value(int p_Percent) const {
            return referencePercent * p_Percent / 10000.f;
        }

        float Validate(float p_Value) const {
            return std::isfinite(p_Value) ? std::clamp(p_Value, Value(minPercent), Value(maxPercent)) : Value(100);
        }

        int Percent(float p_Value) const {
            return static_cast<int>(std::round(Validate(p_Value) * 10000.f / referencePercent));
        }

        int Snap(int p_Percent) const {
            const int s_Clamped = std::clamp(p_Percent, minPercent, maxPercent);
            return (s_Clamped + c_Step / 2) / c_Step * c_Step;
        }

        bool Select(int p_Percent, float& p_Saved) const {
            const float s_Value = Value(Snap(p_Percent));
            if (s_Value == p_Saved)
                return false;
            p_Saved = s_Value;
            return true;
        }
    };

    struct MenuScalePolicy {
        static constexpr ScaleRange c_Menu{ 70, 70, 180 };
        static constexpr ScaleRange c_Text{ 125, 65, 120 };
        static constexpr float c_ReadablePixels = 12.f;

        struct Preset {
            const char* label;
            int percent;
        };
        static constexpr Preset c_Presets[] = {
            { "Compact", 75 }, { "Default", 100 }, { "Large", 125 }, { "Extra large", 150 }
        };

        static float Display(float p_Width, float p_Height) {
            return std::max(0.f, std::min(p_Width / 1920.f, p_Height / 1080.f));
        }
    };

    // Keep an unfinished drag out of SaveSettings, including unrelated saves.
    class MenuScaleEdit {
    public:
        void Preview(int p_Percent) { m_Draft = p_Percent; }
        void Cancel() { m_Draft.reset(); }

        int Percent(const ScaleRange& p_Range, float p_Saved) const {
            return m_Draft ? p_Range.Snap(*m_Draft) : p_Range.Percent(p_Saved);
        }

        float Value(const ScaleRange& p_Range, float p_Saved) const {
            return m_Draft ? p_Range.Value(p_Range.Snap(*m_Draft)) : p_Saved;
        }

        bool Commit(const ScaleRange& p_Range, float& p_Saved) {
            if (!m_Draft)
                return false;
            const bool s_Changed = p_Range.Select(*m_Draft, p_Saved);
            Cancel();
            return s_Changed;
        }

    private:
        std::optional<int> m_Draft;
    };
}
