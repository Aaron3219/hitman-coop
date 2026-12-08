#include "ActorRegistry.h"
#include "TestFramework.h"

#include <array>

TEST(ActorRegistry_ReportsIdsThatOutliveTheirSlots) {
    std::array s_Live { true, true, true, true };
    const std::array s_Enabled { 3, 0, 1 };
    const auto s_Check = [&] {
        return ActorRegistry::Check(s_Enabled, s_Live.size(), [&](size_t p_Id) { return s_Live[p_Id]; });
    };

    CHECK(s_Check().empty == 0);
    s_Live[3] = false;
    s_Live[1] = false;
    CHECK(s_Check().empty == 2);
    CHECK(s_Check().firstEmpty == 3);

    const std::array s_Rebuilt { 2, 0 };
    CHECK(ActorRegistry::Check(s_Rebuilt, s_Live.size(), [&](size_t p_Id) { return s_Live[p_Id]; }).empty == 0);
}

TEST(ActorRegistry_CountsInvalidIdsWithoutReadingTheirSlots) {
    const std::array s_Enabled { -1, 0, 2, 1 };
    size_t s_Lookups = 0;
    const auto s_Result = ActorRegistry::Check(s_Enabled, 2, [&](size_t p_Id) {
        CHECK(p_Id < 2);
        ++s_Lookups;
        return true;
    });

    CHECK(s_Lookups == 2);
    CHECK(s_Result.invalid == 2);
    CHECK(s_Result.empty == 0);
    CHECK(s_Result.firstEmpty == -1);
}
