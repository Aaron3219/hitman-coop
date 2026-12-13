#include "ActorMotionCode.h"

#include <cstdlib>

namespace {
    // Calls p_Byte for each of p_Pattern's bytes, -1 for "??".
    template <class F>
    void ForEachByte(const char* p_Pattern, F&& p_Byte) {
        for (const char* c = p_Pattern; *c;) {
            if (*c == ' ') {
                ++c;
                continue;
            }

            if (!c[1])
                break; // a stray last character: not a byte

            if (c[0] == '?') {
                p_Byte(-1);
            }
            else {
                const char s_Hex[3] = { c[0], c[1], 0 };
                p_Byte(static_cast<int>(std::strtoul(s_Hex, nullptr, 16)));
            }

            c += 2; // as CrashGuards reads its patterns
        }
    }
}

std::size_t ActorMotionCode::PatternLength(const char* p_Pattern) {
    std::size_t s_Length = 0;
    ForEachByte(p_Pattern, [&](int) { ++s_Length; });
    return s_Length;
}

bool ActorMotionCode::MatchesAt(std::span<const uint8_t> p_Code, const char* p_Pattern) {
    std::size_t i = 0;
    bool s_Matches = true;

    ForEachByte(p_Pattern, [&](int p_Byte) {
        if (i >= p_Code.size() || (p_Byte >= 0 && p_Code[i] != p_Byte))
            s_Matches = false;
        ++i;
    });

    return s_Matches && i > 0;
}
