#pragma once

#include <algorithm>

namespace Kit {
    struct MenuLayout {
        static constexpr float c_ReferenceWidth = 1920.f, c_ReferenceHeight = 1080.f;
        static constexpr float c_DefaultWidth = 1000.f, c_DefaultHeight = 680.f;
        static constexpr float c_MinWidth = 720.f, c_MinHeight = 460.f;
        static constexpr float c_Clearance = 20.f;
        static constexpr float c_InitialMarginX = 40.f, c_InitialMarginY = 80.f;
        static constexpr float c_MinScale = 0.5f;
        static constexpr float c_BaseFontPixels = 16.f;

        float scale;
        float fontPixels;
        float initialWidth;
        float initialHeight;
        float minWidth;
        float minHeight;
        float maxWidth;
        float maxHeight;

        MenuLayout(float p_Width, float p_Height, float p_Preference) {
            // Extra width on ultrawide displays should not enlarge the menu.
            const float s_Display = std::max(1.f, std::min(p_Width / c_ReferenceWidth, p_Height / c_ReferenceHeight));
            maxWidth = std::max(0.f, p_Width - c_Clearance);
            maxHeight = std::max(0.f, p_Height - c_Clearance);
            const float s_Fit = std::min(maxWidth / c_MinWidth, maxHeight / c_MinHeight);
            scale = std::max(c_MinScale, std::min(s_Display * p_Preference, s_Fit));
            fontPixels = c_BaseFontPixels * scale;
            minWidth = std::min(c_MinWidth * scale, maxWidth);
            minHeight = std::min(c_MinHeight * scale, maxHeight);
            initialWidth = std::clamp(std::min(c_DefaultWidth * scale, p_Width - c_InitialMarginX), minWidth, maxWidth);
            initialHeight = std::clamp(std::min(c_DefaultHeight * scale, p_Height - c_InitialMarginY), minHeight, maxHeight);
        }
    };

    struct MenuTiles {
        bool sideBySide;
        float width;

        MenuTiles(float p_Available, float p_Gap, float p_HostWidth, float p_JoinWidth) {
            const float s_Half = (p_Available - p_Gap) * 0.5f;
            sideBySide = s_Half >= std::max(p_HostWidth, p_JoinWidth);
            width = sideBySide ? s_Half : p_Available;
        }
    };

    // Own the layout so a temporary is safe for the entire drawing scope.
    class ScopedMenuLayout {
    public:
        explicit ScopedMenuLayout(const MenuLayout& p_Layout) : m_Layout(p_Layout), m_Previous(g_Current) {
            g_Current = &m_Layout;
        }

        ~ScopedMenuLayout() { g_Current = m_Previous; }
        ScopedMenuLayout(const ScopedMenuLayout&) = delete;
        ScopedMenuLayout& operator=(const ScopedMenuLayout&) = delete;
        ScopedMenuLayout(ScopedMenuLayout&&) = delete;
        ScopedMenuLayout& operator=(ScopedMenuLayout&&) = delete;

        static const MenuLayout* Current() { return g_Current; }

    private:
        inline static thread_local const MenuLayout* g_Current = nullptr;
        const MenuLayout m_Layout;
        const MenuLayout* const m_Previous;
    };
}
