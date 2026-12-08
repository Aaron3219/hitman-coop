#pragma once

#include <algorithm>
#include <string_view>

namespace StandInItems {

inline std::string_view VisualRepositoryId(std::string_view p_RepositoryId) {
    // Destroying the stand-in's camera left an engine interaction pointing at the removed item
    // (3.300.0, HITMAN3+0x251399). Omit this visual copy until the interaction can be retired safely.
    constexpr std::string_view c_Camera = "f3f8ac31-195d-4701-9e7c-775d621a405a";
    if (std::ranges::equal(p_RepositoryId, c_Camera, [](char p_Actual, char p_Expected) {
            if (p_Actual >= 'A' && p_Actual <= 'F')
                p_Actual += 'a' - 'A';

            return p_Actual == p_Expected;
        }))
        return {};

    return p_RepositoryId;
}

} // namespace StandInItems
