#pragma once

#include "MenuLayout.h"

#include <optional>

namespace Kit {
    struct MenuRect {
        float x, y, width, height;
        bool operator==(const MenuRect&) const = default;
    };

    // Let ImGui restore its saved window on first open. Thereafter keep the user's
    // logical size and relative center across temporary viewport and zoom limits.
    class MenuWindowState {
    public:
        void ResetSize() { m_Reset = true; }

        std::optional<MenuRect> Next(const MenuRect& p_View, const MenuLayout& p_Layout) const {
            if (!m_Last || (!m_Reset && !Changed(p_View, p_Layout)))
                return std::nullopt;

            const float s_W = m_Reset ? p_Layout.initialWidth :
                std::clamp(m_Width * p_Layout.scale, p_Layout.minWidth, p_Layout.maxWidth);
            const float s_H = m_Reset ? p_Layout.initialHeight :
                std::clamp(m_Height * p_Layout.scale, p_Layout.minHeight, p_Layout.maxHeight);
            const float s_X = std::clamp(m_CenterX * p_View.width - s_W / 2, 0.f, p_View.width - s_W);
            const float s_Y = std::clamp(m_CenterY * p_View.height - s_H / 2, 0.f, p_View.height - s_H);
            return MenuRect{ p_View.x + std::round(s_X), p_View.y + std::round(s_Y), std::round(s_W), std::round(s_H) };
        }

        void Observe(const MenuRect& p_View, const MenuLayout& p_Layout, const MenuRect& p_Window) {
            // Only manual changes replace the baseline. Reusing rounded transition
            // results would lose pixels on each round trip.
            if (m_Reset || !m_Last || (!Changed(p_View, p_Layout) && p_Window != *m_Last)) {
                if (m_Reset || !m_Last || p_Window.width != m_Last->width)
                    m_Width = p_Window.width / p_Layout.scale;
                if (m_Reset || !m_Last || p_Window.height != m_Last->height)
                    m_Height = p_Window.height / p_Layout.scale;
                m_CenterX = (p_Window.x - p_View.x + p_Window.width / 2) / p_View.width;
                m_CenterY = (p_Window.y - p_View.y + p_Window.height / 2) / p_View.height;
            }
            m_Reset = false;
            m_Last = p_Window;
            m_View = p_View;
            m_Scale = p_Layout.scale;
        }

    private:
        bool Changed(const MenuRect& p_View, const MenuLayout& p_Layout) const {
            return m_View != p_View || m_Scale != p_Layout.scale;
        }

        std::optional<MenuRect> m_Last;
        MenuRect m_View{};
        float m_Scale = 1.f;
        float m_Width = 0.f, m_Height = 0.f;
        float m_CenterX = 0.5f, m_CenterY = 0.5f;
        bool m_Reset = false;
    };
}
