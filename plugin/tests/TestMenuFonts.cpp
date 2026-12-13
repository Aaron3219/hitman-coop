#include "MenuWindowState.h"
#include "TestFramework.h"
#include "UiKit.h"

#include <cmath>
#include <string>

// Exercise the real font stack and draw lists without a game or graphics device.
ImFont* Kit::Font(Weight p_Weight) {
    return ImGui::GetIO().Fonts->Fonts[p_Weight == Weight::Bold ? 1 : 0];
}

namespace {
    // Measure the actual glyph quad. A correct requested font size alone wouldn't
    // catch a glyph that keeps drawing at the first size loaded into the atlas.
    float GlyphHeight(bool p_Custom) {
        ImDrawList* list = ImGui::GetWindowDrawList();
        const int start = list->VtxBuffer.Size;
        if (p_Custom)
            list->AddText(Kit::Font(Kit::Weight::Regular), Kit::FontPixels(), ImGui::GetCursorScreenPos(), IM_COL32_WHITE, "M");
        else
            ImGui::TextUnformatted("M");
        if (list->VtxBuffer.Size != start + 4)
            return 0.f;
        return list->VtxBuffer[start + 2].pos.y - list->VtxBuffer[start].pos.y;
    }

    std::string DrawSession(const std::string& p_Settings, bool p_LegacyScale) {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.DisplaySize = { 1920, 1080 };
        io.Fonts->AddFontDefault();
        io.Fonts->AddFontDefault();
        if (!p_Settings.empty())
            ImGui::LoadIniSettingsFromMemory(p_Settings.c_str());

        ImGui::GetStyle().FontScaleMain = 1.25f;
        ImGui::GetStyle().FontScaleDpi = 1.5f;
#ifndef IMGUI_DISABLE_OBSOLETE_FUNCTIONS
        if (p_LegacyScale) {
            io.FontGlobalScale = 0.75f;
            Kit::Font(Kit::Weight::Bold)->Scale = 1.5f;
        }
#endif
        Kit::MenuWindowState window;
        const Kit::MenuRect view{ 0, 0, io.DisplaySize.x, io.DisplaySize.y };
        float normalHeight = 0.f;
        struct Step { float zoom, text; };
        const Step steps[] = {
            { 1.f, 1.f }, { 1.25f, 1.f }, { 0.8f, 1.f }, { 1.f, 1.f }, { 1.f, 1.25f }, { 1.f, 1.5f }, { 1.f, 0.8125f },
            { 0.7f, 1.25f }, { 0.49f, 0.8125f }, { 1.26f, 1.5f }, { 1.f, 1.f }
        };
        for (const auto& step : steps) {
            ImGui::NewFrame();
            const float previous = ImGui::GetFontSize();
            const Kit::MenuLayout layout(view.width, view.height, step.zoom, step.text);
            {
                const Kit::ScopedMenuLayout scope(layout);
                Kit::PushTheme();
                Kit::PushFont(Kit::Weight::Regular);
                if (const auto next = window.Next(view, layout))
                    ImGui::SetNextWindowSize({ next->width, next->height });
                else
                    ImGui::SetNextWindowSize({ layout.initialWidth, layout.initialHeight }, ImGuiCond_FirstUseEver);
                ImGui::Begin("Co-op###HitmanCoopWindow");
                const ImVec2 pos = ImGui::GetWindowPos();
                const ImVec2 size = ImGui::GetWindowSize();
                window.Observe(view, layout, { pos.x, pos.y, size.x, size.y });
                CHECK(size.x == layout.initialWidth);
                CHECK(std::abs(ImGui::GetFontSize() - layout.fontPixels) <= 0.51f);
                ImGui::BeginChild("page");
                const float custom = GlyphHeight(true);
                const float widget = GlyphHeight(false);
                CHECK(widget > 0.f && std::abs(custom - widget) <= 1.f);
                if (layout.fontPixels == 16.f)
                    normalHeight = widget;
                else
                    CHECK(layout.fontPixels > 16.f ? widget > normalHeight : widget < normalHeight);
                Kit::PushFont(Kit::Weight::Bold, 1.25f);
                CHECK(std::abs(ImGui::GetFontSize() - layout.fontPixels * 1.25f) <= 0.51f);
                ImGui::TextUnformatted("Menu");
                Kit::PopFont();
                ImGui::EndChild();
                ImGui::End();
                Kit::PopFont();
                Kit::PopTheme();
            }
            CHECK(ImGui::GetFontSize() == previous);
            ImGui::Render();
            for (auto* texture : *ImGui::GetDrawData()->Textures) {
                texture->SetTexID(1);
                texture->SetStatus(ImTextureStatus_OK);
            }
        }
        std::string settings = ImGui::SaveIniSettingsToMemory();
        ImGui::DestroyContext();
        return settings;
    }
}

TEST(MenuFonts_ScaleOnFirstLaunchAndAfterRestart) {
    const auto settings = DrawSession({}, false);
    CHECK(settings.find("HitmanCoopWindow") != std::string::npos);
    DrawSession(settings, false);
}

TEST(MenuFonts_AccountForLegacyGlobalAndPerFontScales) {
    DrawSession({}, true);
}

TEST(MenuSliders_KeyboardActivationPreservesCustomScale) {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.DisplaySize = { 1920, 1080 };
    io.Fonts->AddFontDefault();
    io.Fonts->Build();
    const auto range = Kit::MenuScalePolicy::c_Menu;
    Kit::MenuScaleEdit edit;
    float saved = 1.f; // 143% on the new scale, between steps.
    bool active = false;
    const auto frame = [&](bool focus = false) {
        ImGui::NewFrame();
        ImGui::SetNextWindowSize({ 600, 300 });
        ImGui::Begin("Settings");
        if (focus)
            ImGui::SetKeyboardFocusHere();
        const bool changed = Kit::ScaleSlider("Scale", range, edit, saved);
        CHECK(!changed);
        active = ImGui::IsItemActive();
        ImGui::End();
        ImGui::Render();
    };
    frame(true);
    frame();
    // Enter keyboard navigation, then toggle editing twice without moving the slider.
    io.AddKeyEvent(ImGuiKey_DownArrow, true);
    frame();
    io.AddKeyEvent(ImGuiKey_DownArrow, false);
    frame();
    for (int i = 0; i < 2; ++i) {
        io.AddKeyEvent(ImGuiKey_Space, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Space, false);
        frame();
        CHECK(active == (i == 0));
        CHECK(edit.Value(range, saved) == 1.f);
    }
    CHECK(saved == 1.f);
    ImGui::DestroyContext();
}

TEST(MenuSliders_CommitOnReleaseAndCancelWithEscape) {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = { 1920, 1080 };
    io.Fonts->AddFontDefault();
    io.Fonts->Build();
    for (const auto range : { Kit::MenuScalePolicy::c_Menu, Kit::MenuScalePolicy::c_Text }) {
        Kit::MenuScaleEdit edit;
        float saved = 1.f;
        ImVec2 origin;
        int saves = 0;
        const auto frame = [&]() {
            ImGui::NewFrame();
            ImGui::SetNextWindowSize({ 600, 300 });
            ImGui::Begin("Settings");
            origin = ImGui::GetCursorScreenPos();
            if (Kit::ScaleSlider("Scale", range, edit, saved))
                ++saves;
            ImGui::End();
            ImGui::Render();
        };
        frame();
        frame();
        CHECK(saved == 1.f && saves == 0);
        io.AddMousePosEvent(origin.x + 3.f, origin.y + 6.f);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        CHECK(edit.Percent(range, saved) == range.minPercent);
        CHECK(saved == 1.f && saves == 0);
        io.AddMouseButtonEvent(0, false);
        frame();
        CHECK(saved == range.Value(range.minPercent) && saves == 1);
        io.AddMousePosEvent(origin.x + 237.f, origin.y + 6.f);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        CHECK(edit.Percent(range, saved) == range.maxPercent);
        io.AddKeyEvent(ImGuiKey_Escape, true);
        frame();
        io.AddKeyEvent(ImGuiKey_Escape, false);
        io.AddMouseButtonEvent(0, false);
        frame();
        frame();
        CHECK(saved == range.Value(range.minPercent) && saves == 1);
        const auto clickStep = [&](int percent) {
            const float fraction = static_cast<float>(percent - range.minPercent) / (range.maxPercent - range.minPercent);
            io.AddMousePosEvent(origin.x + 8.f + 224.f * fraction, origin.y + 6.f);
            frame();
            io.AddMouseButtonEvent(0, true);
            frame();
            io.AddMouseButtonEvent(0, false);
            frame();
        };
        // A deliberate click on the 100% step still confirms an exact default.
        saved = range.Value(100) * 0.999f;
        clickStep(100);
        CHECK(saved == range.Value(100) && saves == 2);
        // The thumb already sits on the nearest step for an off-step preference.
        const int nearest = range.maxPercent == 180 ? 145 : 95;
        saved = range.Value(nearest - 2);
        clickStep(nearest);
        CHECK(saved == range.Value(nearest) && saves == 3);
    }
    ImGui::DestroyContext();
}
