#include "StandInItems.h"
#include "TestFramework.h"

TEST(StandInItems_CameraIsOmittedFromTheStandIn) {
    CHECK(StandInItems::VisualRepositoryId("f3f8ac31-195d-4701-9e7c-775d621a405a").empty());
    CHECK(StandInItems::VisualRepositoryId("F3F8AC31-195D-4701-9E7C-775D621A405A").empty());
    CHECK(StandInItems::VisualRepositoryId("F3f8ac31-195D-4701-9e7c-775D621a405A").empty());
}

TEST(StandInItems_OrdinaryItemsStillUseTheirRepositoryIds) {
    constexpr std::string_view c_FiberWire = "1A11A060-358C-4054-98EC-D3491AF1D7C6";
    constexpr std::string_view c_OtherItem = "f3f8ac31-195d-4701-9e7c-775d621a405b";
    CHECK(StandInItems::VisualRepositoryId(c_FiberWire) == c_FiberWire);
    CHECK(StandInItems::VisualRepositoryId(c_OtherItem) == c_OtherItem);
    CHECK(StandInItems::VisualRepositoryId({}).empty());
}
