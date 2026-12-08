#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace CrashGuards {
    inline constexpr std::size_t c_NpcCandidateLookupOffset = 10;
    inline constexpr std::size_t c_NpcCandidatePatchLength = 16;

    // p_Code starts at the candidate loop head and ends at the executable section boundary.
    std::vector<uint8_t> BuildNpcCandidateGuard(std::span<const uint8_t> p_Code, std::atomic<uint32_t>& p_Skipped);
}
