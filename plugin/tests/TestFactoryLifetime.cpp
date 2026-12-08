#include "FactoryLifetime.h"
#include "TestFramework.h"

TEST(FactoryLifetime_KeepsFactoriesThroughAnInPlaceRestart) {
    CHECK(!FactoryLifetime::CanRelease(11, 11, false));
    CHECK(!FactoryLifetime::CanRelease(11, 11, true));
}

TEST(FactoryLifetime_ReleasesWhenTheReplacementSceneHasBeenAllocated) {
    CHECK(!FactoryLifetime::CanRelease(11, 12, false));
    CHECK(FactoryLifetime::CanRelease(11, 12, true));
}

TEST(FactoryLifetime_IgnoresAnUnloadedOrUnknownNativeScene) {
    CHECK(!FactoryLifetime::CanRelease(11, 0, true));
    CHECK(!FactoryLifetime::CanRelease(11, UINT64_MAX, true));
    CHECK(!FactoryLifetime::CanRelease(0, 12, true));
}
