#include "MenuLayout.h"
#include "TestFramework.h"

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
    CHECK(Kit::MenuLayout(2560, 1440, 1.5f).scale == 2.f);
    CHECK(Kit::MenuLayout(3840, 2160, 1.25f).fontPixels == 40.f);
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
