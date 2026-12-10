#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>

// A call site in ZEntitySceneContext::ClearScene (3.300.0: +0xb205a, Epic +0xb197a), where the
// clear deletes the scene's entities: the actor manager (its destructor takes every actor off its
// lists) and the bricks with the NPCs. The site is
//     movzx edx,sil; mov rcx,rbx; call <step>; test sil,sil
// (the scene context in rbx, a flag in sil). SceneClearHook changes only the call's rel32, to a
// near jump into an ordinary function that makes the same call, then calls back into the mod:
// the game's own call stays, so stack walks and unwinding see a normal frame.
namespace SceneClearCode {
    // The site and what leads to it (3.300.0 +0xb2045); the site starts c_SiteOffset bytes in.
    inline constexpr const char* c_Pattern =
        "41 0F B6 D6 E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 40 0F B6 D6 48 8B CB E8 ?? ?? ?? ?? 40 84 F6 0F 85";
    inline constexpr std::size_t c_SiteOffset = 21;
    inline constexpr std::size_t c_SiteLength = 15;
    inline constexpr std::size_t c_CallOffset = 7; // the call's E8 within the site

    // The step the site calls, if p_Site (at p_SiteAddress) has the site's shape; else 0.
    uint64_t CallTarget(std::span<const uint8_t> p_Site, uint64_t p_SiteAddress);

    // The rel32 that sends the call at p_Call (its E8) to p_Target; none beyond ±2 GB.
    std::optional<int32_t> CallRel32(uint64_t p_Call, uint64_t p_Target);

    // jmp qword ptr [rip+0]; dq p_Target
    inline constexpr std::size_t c_JumpLength = 14;
    std::array<uint8_t, c_JumpLength> BuildJump(uint64_t p_Target);

    // Runs p_After inside the game's clear. An exception can't cross the game's frames (it would
    // end the process), so anything it throws stops here. False if it threw.
    bool RunGuarded(const std::function<void()>& p_After) noexcept;
}
