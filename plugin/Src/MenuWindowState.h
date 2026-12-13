#pragma once

#include "MenuLayout.h"

#include <optional>

namespace Kit {
    struct MenuRect {
        float x, y, width, height;
        bool operator==(const MenuRect&) const = default;
    };

    // Center as viewport fractions, dimensions in design units.
    struct MenuGeometry {
        float centerX, centerY, width, height;
        bool operator==(const MenuGeometry&) const = default;
    };

    class MenuWindowState {
    public:
        void ResetSize() { m_Reset = true; }
        MenuGeometry Geometry() const { return m_Geometry; }
        bool NeedsSave() const { return m_Dirty; }
        void Saved() { m_Dirty = false; }

        void Restore(const MenuGeometry& p_Geometry) {
            if (!(p_Geometry.centerX >= 0.f && p_Geometry.centerX <= 1.f && p_Geometry.centerY >= 0.f && p_Geometry.centerY <= 1.f &&
                    p_Geometry.width > 0.f && p_Geometry.height > 0.f && std::isfinite(p_Geometry.width) && std::isfinite(p_Geometry.height)))
                return;
            m_Geometry = p_Geometry;
            m_Restoring = true;
        }

        std::optional<MenuRect> Next(const MenuRect& p_View, const MenuLayout& p_Layout) const {
            if (!m_Restoring && (!m_Last || (!m_Reset && !Changed(p_View, p_Layout))))
                return std::nullopt;

            const float s_W = m_Reset ? p_Layout.initialWidth :
                std::clamp(m_Geometry.width * p_Layout.scale, p_Layout.minWidth, p_Layout.maxWidth);
            const float s_H = m_Reset ? p_Layout.initialHeight :
                std::clamp(m_Geometry.height * p_Layout.scale, p_Layout.minHeight, p_Layout.maxHeight);
            const float s_X = std::clamp(m_Geometry.centerX * p_View.width - s_W / 2, 0.f, p_View.width - s_W);
            const float s_Y = std::clamp(m_Geometry.centerY * p_View.height - s_H / 2, 0.f, p_View.height - s_H);
            return MenuRect{ p_View.x + std::round(s_X), p_View.y + std::round(s_Y), std::round(s_W), std::round(s_H) };
        }

        void Observe(const MenuRect& p_View, const MenuLayout& p_Layout, const MenuRect& p_Window) {
            // Only manual changes replace the baseline. Reusing rounded transition
            // results would lose pixels on each round trip.
            if (!m_Restoring && (m_Reset || !m_Last || (!Changed(p_View, p_Layout) && p_Window != *m_Last))) {
                m_Dirty = true;
                // ImGui truncates first-use dimensions. Preserve exact design units
                // when importing its initial window or resetting the size.
                if (m_Reset || (!m_Last && std::abs(p_Window.width - p_Layout.initialWidth) < 1.f))
                    m_Geometry.width = MenuLayout::c_DefaultWidth;
                else if (!m_Last || p_Window.width != m_Last->width)
                    m_Geometry.width = p_Window.width / p_Layout.scale;
                if (m_Reset || (!m_Last && std::abs(p_Window.height - p_Layout.initialHeight) < 1.f))
                    m_Geometry.height = MenuLayout::c_DefaultHeight;
                else if (!m_Last || p_Window.height != m_Last->height)
                    m_Geometry.height = p_Window.height / p_Layout.scale;
                m_Geometry.centerX = (p_Window.x - p_View.x + p_Window.width / 2) / p_View.width;
                m_Geometry.centerY = (p_Window.y - p_View.y + p_Window.height / 2) / p_View.height;
            }
            m_Restoring = false;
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
        MenuGeometry m_Geometry{ 0.5f, 0.5f, MenuLayout::c_DefaultWidth, MenuLayout::c_DefaultHeight };
        bool m_Reset = false;
        bool m_Restoring = false;
        bool m_Dirty = false;
    };
}
