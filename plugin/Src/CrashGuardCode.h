#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace CrashGuards {
    inline constexpr std::size_t c_NpcCandidatePatchLength = 16;

    // p_Code begins at the matched actor lookup and runs to the end of the executable section.
    std::vector<uint8_t> BuildNpcCandidateGuard(std::span<const uint8_t> p_Code, std::atomic<uint32_t>& p_Skipped);
}
