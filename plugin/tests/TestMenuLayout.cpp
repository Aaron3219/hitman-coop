#include <iterator>
#include <limits>

#include "MenuLayout.h"
#include "MenuWindowState.h"
#include "TestFramework.h"

TEST(MenuLayout_SameProportionsFrom720pTo4K) {
    for (float height : { 720.f, 1080.f, 1440.f, 2160.f }) {
        const float ratio = height / 1080.f;
        const Kit::MenuLayout layout(1920.f * ratio, height, 0.7f, 1.25f);
        CHECK(std::abs(layout.initialWidth - 700.f * ratio) < 0.001f);
        CHECK(std::abs(layout.initialHeight - 476.f * ratio) < 0.001f);
        CHECK(std::abs(layout.fontPixels - 14.f * ratio) < 0.001f);
    }
}

TEST(MenuText_ChangesOnlyFontSize) {
    const Kit::MenuLayout normal(1920, 1080, 1.f, 1.f);
    const Kit::MenuLayout larger(1920, 1080, 1.f, 1.25f);
    CHECK(larger.scale == normal.scale);
    CHECK(larger.fontPixels == 20.f);
    CHECK(larger.initialWidth == normal.initialWidth && larger.initialHeight == normal.initialHeight);
    CHECK(larger.minWidth == normal.minWidth && larger.minHeight == normal.minHeight);
    CHECK(Kit::MenuLayout(3840, 2160, 0.7f, 1.25f).fontPixels == 28.f);
    Kit::MenuWindowState window;
    const Kit::MenuRect screen{ 0, 0, 1920, 1080 };
    window.Observe(screen, normal, { 300, 100, 1200, 800 });
    CHECK(!window.Next(screen, larger));
}

TEST(MenuText_SelectingAPresetReplacesNearbyCustomValues) {
    float saved = 1.249f;
    const auto text = Kit::MenuScalePolicy::c_Text;
    CHECK(text.Select(100, saved));
    CHECK(saved == 1.25f);
    CHECK(!text.Select(100, saved));
    saved = 1.438f;
    CHECK(text.Select(115, saved));
    CHECK(saved == 1.4375f);
}

TEST(MenuText_ValidatesSavedScale) {
    const auto text = Kit::MenuScalePolicy::c_Text;
    CHECK(text.Validate(std::numeric_limits<float>::quiet_NaN()) == 1.25f);
    CHECK(text.Validate(-1.f) == 0.8125f);
    CHECK(text.Validate(2.f) == 1.5f);
    CHECK(Kit::MenuLayout(1920, 1080, 1.f, 1.5f).fontPixels == 24.f);
    CHECK(Kit::MenuLayout(3840, 2160, 0.7f, 1.5f).fontPixels == 33.6f);
}

TEST(MenuText_SliderUsesFivePercentSteps) {
    float saved = 1.f;
    const auto text = Kit::MenuScalePolicy::c_Text;
    for (int percent = 65; percent <= 120; percent += 5) {
        CHECK(text.Select(percent, saved));
        CHECK(saved == percent / 80.f);
        CHECK(!text.Select(percent + 2, saved));
        CHECK(text.Percent(saved) == percent);
    }
}

TEST(MenuZoom_PresetsMatch4KWindowAndBodySizes) {
    const float widths[] = { 1050, 1400, 1750, 2100 };
    const float fonts[] = { 21.f, 28.f, 35.f, 42.f };
    static_assert(std::size(widths) == std::size(Kit::MenuScalePolicy::c_Presets));
    static_assert(std::size(fonts) == std::size(widths));
    size_t i = 0;
    for (const auto& preset : Kit::MenuScalePolicy::c_Presets) {
        const Kit::MenuLayout layout(3840, 2160, Kit::MenuScalePolicy::c_Menu.Value(preset.percent));
        CHECK(layout.zoom.Snap(preset.percent) == preset.percent);
        CHECK(layout.initialWidth == widths[i]);
        CHECK(std::abs(layout.fontPixels - fonts[i]) < 0.0001f);
        ++i;
    }
}

TEST(MenuZoom_MovingBetweenDisplaysKeepsRequestedZoom) {
    float saved = 0.7f;
    Kit::MenuScaleEdit edit;
    for (const auto width : { 3840.f, 1920.f, 3840.f }) {
        const Kit::MenuLayout layout(width, width * 9.f / 16.f, saved);
        CHECK(layout.scale == (width == 3840.f ? 1.4f : 0.7f));
        CHECK(!edit.Commit(layout.zoom, saved));
    }
    CHECK(saved == 0.7f);
}

TEST(MenuZoom_OnlyCommitsCompletedEdits) {
    Kit::MenuScaleEdit edit;
    const auto zoom = Kit::MenuLayout(3840, 2160, 1.f).zoom;
    float saved = 0.7f;
    edit.Preview(69);
    CHECK(edit.Percent(zoom, saved) == 70);
    CHECK(saved == 0.7f);
    edit.Cancel();
    CHECK(edit.Percent(zoom, saved) == 100);
    CHECK(!edit.Commit(zoom, saved));
    edit.Preview(71);
    CHECK(edit.Commit(zoom, saved));
    CHECK(saved == 0.49f);
    CHECK(!edit.Commit(zoom, saved));
}

TEST(MenuZoom_ViewingConstrainedSettingPreservesSavedPreference) {
    Kit::MenuScaleEdit edit;
    const auto zoom = Kit::MenuLayout(1920, 1080, 1.f).zoom;
    float saved = 1.f;
    CHECK(edit.Percent(zoom, saved) == 143);
    CHECK(!edit.Commit(zoom, saved));
    CHECK(saved == 1.f);
}

TEST(MenuScale_DefaultsAndEverySliderPairStayProportional) {
    CHECK(Kit::MenuLayout(3840, 2160).fontPixels == 28.f);
    CHECK(Kit::MenuLayout(1920, 1080).initialWidth == 700.f);
    for (int zoom = 70; zoom <= 180; zoom += 5) {
        for (int text = 65; text <= 120; text += 5) {
            for (float width : { 2560.f, 3440.f, 5120.f }) {
                const Kit::MenuLayout layout(width, 1440, Kit::MenuScalePolicy::c_Menu.Value(zoom), Kit::MenuScalePolicy::c_Text.Value(text));
                CHECK(std::abs(layout.initialWidth - 700.f * zoom / 100.f * 4.f / 3.f) < 0.001f);
                CHECK(std::abs(layout.fontPixels - 14.f * zoom * text / 10000.f * 4.f / 3.f) < 0.001f);
            }
        }
    }
}

TEST(MenuWindow_DefaultSizeDoesNotAccumulateInitialPixelRounding) {
    Kit::MenuWindowState window;
    const Kit::MenuRect screen{ 0, 0, 3840, 2160 };
    const Kit::MenuLayout compact(3840, 2160, 0.49f);
    window.Observe(screen, compact, { 1430, 747, 980, 666 });
    CHECK(window.NeedsSave());
    window.Saved();
    const Kit::MenuLayout large(3840, 2160, 1.26f);
    const auto resized = window.Next(screen, large).value();
    CHECK(resized.height == std::round(large.initialHeight));
    window.Observe(screen, large, resized);
    CHECK(!window.NeedsSave());
    window.Observe(screen, large, { resized.x, resized.y, resized.width, resized.height + 5 });
    CHECK(window.NeedsSave());
    CHECK(window.Geometry().height > Kit::MenuLayout::c_DefaultHeight);
}

TEST(MenuWindow_RestoresRelativeGeometryAcrossRestarts) {
    Kit::MenuWindowState window;
    window.Observe({ 0, 0, 3840, 2160 }, Kit::MenuLayout(3840, 2160), { 400, 200, 1600, 1000 });
    Kit::MenuWindowState restarted;
    restarted.Restore(window.Geometry());
    const Kit::MenuRect hd{ 0, 0, 1920, 1080 };
    const Kit::MenuLayout layout(1920, 1080);
    const auto restored = restarted.Next(hd, layout).value();
    const Kit::MenuRect expected{ 200, 100, 800, 500 };
    CHECK(restored == expected);
    restarted.Observe(hd, layout, restored);
    CHECK(restarted.Geometry() == window.Geometry());
    CHECK(!restarted.Next(hd, layout));
    Kit::MenuWindowState invalid;
    invalid.Restore({ -1, 0, 0, 0 });
    CHECK(!invalid.Next(hd, layout));
}

TEST(MenuWindow_RestoresManualSizeAfterZoomAndViewportClamping) {
    Kit::MenuWindowState window;
    const Kit::MenuRect screen{ 100, 50, 3840, 2160 };
    const Kit::MenuLayout full(3840, 2160, 1.f);
    const Kit::MenuLayout balanced(3840, 2160, 0.7f);
    CHECK(!window.Next(screen, full));
    const Kit::MenuRect saved{ 300, 150, 2208, 1625 };
    window.Observe(screen, full, saved);
    CHECK(!window.Next(screen, full));

    for (int i = 0; i < 10; ++i) {
        const auto smaller = window.Next(screen, balanced).value();
        CHECK(smaller.width == 1546 && smaller.height == 1138);
        CHECK(smaller.x == 631);
        window.Observe(screen, balanced, smaller);
        const Kit::MenuRect laptop{ -1280, 0, 1280, 720 };
        const Kit::MenuLayout limited(1280, 720, 1.f);
        const auto fitted = window.Next(laptop, limited).value();
        CHECK(fitted.x >= -1280 && fitted.x + fitted.width <= 0);
        CHECK(fitted.y >= 0 && fitted.y + fitted.height <= 720);
        window.Observe(laptop, limited, fitted);
        const auto restored = window.Next(screen, full).value();
        CHECK(restored == saved);
        window.Observe(screen, full, restored);
    }
}

TEST(MenuWindow_TracksManualChangesAndResetsOnce) {
    Kit::MenuWindowState window;
    const Kit::MenuRect screen{ 0, 0, 3840, 2160 };
    const Kit::MenuLayout full(3840, 2160, 1.f);
    const Kit::MenuLayout compact(3840, 2160, 0.5f);
    window.Observe(screen, full, { 200, 200, 2000, 1360 });
    window.Observe(screen, full, { 400, 300, 2400, 1400 });
    const auto resized = window.Next(screen, compact).value();
    CHECK(resized.width == 1200 && resized.height == 700);
    CHECK(resized.x == 1000 && resized.y == 650);
    window.Observe(screen, compact, resized);
    window.ResetSize();
    const auto reset = window.Next(screen, compact).value();
    CHECK(reset.width == 1000 && reset.height == 680);
    CHECK(reset.x == 1100 && reset.y == 660);
    window.Observe(screen, compact, reset);
    CHECK(!window.Next(screen, compact));
}

TEST(MenuZoom_OffersOnlyUsableSteps) {
    CHECK(Kit::MenuLayout(3840, 2160, 1.f).zoom.minPercent == 70);
    CHECK(Kit::MenuLayout(3440, 1440, 1.f).zoom.minPercent == 70);
    CHECK(Kit::MenuLayout(1920, 1080, 1.f).zoom.minPercent == 70);
    const Kit::MenuLayout small(1024, 720, 1.f);
    CHECK(small.zoom.maxPercent == 180);
    CHECK(small.zoom.Snap(73) == 75);
    CHECK(small.zoom.Snap(103) == 105);
    CHECK(small.zoom.Snap(200) == 180);
    CHECK(small.zoom.Validate(std::numeric_limits<float>::quiet_NaN()) == 0.7f);
}

TEST(MenuZoom_CompactOn4KStaysProportionalOnSmallerDisplays) {
    const Kit::MenuLayout compact(3840, 2160, 0.5f);
    CHECK(compact.initialWidth == 1000 && compact.initialHeight == 680);
    CHECK(compact.fontPixels == 20.f);
    CHECK(Kit::MenuLayout(1920, 1080, 0.5f).scale == 0.5f);
    CHECK(Kit::MenuLayout(2560, 1440, 0.5f).scale == 2.f / 3.f);
    CHECK(Kit::MenuLayout(3840, 2160, 0.7f).initialWidth == 1400);
}

TEST(MenuZoom_RejectsInvalidPreferences) {
    CHECK(Kit::MenuLayout(3840, 2160, -1.f).scale == 0.98f);
    CHECK(Kit::MenuLayout(1920, 1080, 10.f).scale == 1.26f);
    CHECK(Kit::MenuLayout(1920, 1080, 1.17f).scale == 1.17f);
}

TEST(MenuLayout_UsesReferenceScaleAt1080p) {
    CHECK(Kit::MenuLayout(1920, 1080, 1.f).scale == 1.f);
}

TEST(MenuLayout_DoublesScaleAt4K) {
    CHECK(Kit::MenuLayout(3840, 2160, 1.f).scale == 2.f);
}

TEST(MenuLayout_IgnoresExtraUltrawideWidth) {
    CHECK(Kit::MenuLayout(3840, 1080, 1.f).scale == 1.f);
}

TEST(MenuLayout_AppliesUserPreferenceOnce) {
    CHECK(Kit::MenuLayout(2560, 1440, 1.125f).scale == 1.5f);
    CHECK(Kit::MenuLayout(3840, 2160, 1.25f).fontPixels == 50.f);
}

TEST(MenuLayout_ConstrainsScaleToViewport) {
    const Kit::MenuLayout small(1024, 720, 1.6f);
    CHECK(small.minWidth <= 1004 && small.minHeight <= 700);
}

TEST(MenuLayout_ScalesMinimumWindowDimensions) {
    const Kit::MenuLayout hd(1920, 1080, 1.f);
    const Kit::MenuLayout uhd(3840, 2160, 1.f);
    CHECK(uhd.minWidth == 2 * hd.minWidth && uhd.minHeight == 2 * hd.minHeight);
}

TEST(MenuLayout_KeepsWindowWithinBounds) {
    for (const auto width : { 0.f, 16.f, 320.f, 1024.f, 1920.f, 3840.f }) {
        for (const auto height : { 0.f, 16.f, 240.f, 720.f, 1080.f, 2160.f }) {
            for (const auto preference : { 0.5f, 0.7f, 0.8f, 1.f, 1.25f, 1.6f, 2.f }) {
                const Kit::MenuLayout layout(width, height, preference);
                CHECK(0 <= layout.minWidth && layout.minWidth <= layout.initialWidth);
                CHECK(0 <= layout.minHeight && layout.minHeight <= layout.initialHeight);
                CHECK(layout.initialWidth <= layout.maxWidth && layout.maxWidth <= width);
                CHECK(layout.initialHeight <= layout.maxHeight && layout.maxHeight <= height);
            }
        }
    }
}

TEST(MenuLayout_PreservesFirstUseSizeAndMargins) {
    const Kit::MenuLayout hd(1920, 1080, 1.f);
    CHECK(hd.initialWidth == 1000 && hd.initialHeight == 680);
    CHECK(hd.maxWidth == 1900 && hd.maxHeight == 1060);
    const Kit::MenuLayout small(1024, 720, 1.f);
    CHECK(std::abs(small.initialWidth - 1000.f * 1024 / 1920) < 0.001f);
    CHECK(std::abs(small.initialHeight - 680.f * 1024 / 1920) < 0.001f);
}

TEST(MenuLayoutScope_RestoresAfterEarlyReturn) {
    CHECK(Kit::ScopedMenuLayout::Current() == nullptr);
    const auto draw = [](bool visible) {
        const Kit::ScopedMenuLayout scope(Kit::MenuLayout(3840, 2160, 1.f));
        if (!visible)
            return Kit::ScopedMenuLayout::Current()->fontPixels;
        return 0.f;
    };
    CHECK(draw(false) == 40.f);
    CHECK(Kit::ScopedMenuLayout::Current() == nullptr);
}

TEST(MenuLayoutScope_RestoresNestedLayout) {
    const Kit::ScopedMenuLayout outer(Kit::MenuLayout(1920, 1080, 1.f));
    const auto* previous = Kit::ScopedMenuLayout::Current();
    {
        const Kit::ScopedMenuLayout inner(Kit::MenuLayout(3840, 2160, 1.f));
        CHECK(Kit::ScopedMenuLayout::Current()->scale == 2.f);
    }
    CHECK(Kit::ScopedMenuLayout::Current() == previous);
    CHECK(previous->scale == 1.f);
}

TEST(MenuTiles_ReserveSpaceForBothDescriptionsAndGap) {
    const Kit::MenuTiles wide(700.f, 10.f, 310.f, 345.f);
    CHECK(wide.sideBySide && wide.width == 345.f);
    const Kit::MenuTiles narrow(699.f, 10.f, 345.f, 310.f);
    CHECK(!narrow.sideBySide && narrow.width == 699.f);
}

TEST(MenuTiles_UseAvailableWidthWhenStacked) {
    const Kit::MenuTiles tiles(454.f, 10.f, 300.f, 320.f);
    CHECK(!tiles.sideBySide && tiles.width == 454.f);
}
