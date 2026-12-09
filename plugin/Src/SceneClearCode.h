#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// Code for a call site in ZEntitySceneContext::ClearScene (3.300.0: +0xb205a), where the clear
// deletes the scene's entities: the actor manager (its destructor takes every actor off its lists)
// and the bricks with the NPCs. The site is
//     movzx edx,sil; mov rcx,rbx; call <step>; test sil,sil
// (the scene context in rbx, a flag in sil). The stub run in its place makes the same call, then
// calls back into the mod, while the game's clear still holds everything it tears down.
namespace SceneClearCode {
    inline constexpr std::size_t c_SiteLength = 15;
    inline constexpr std::size_t c_CallOffset = 7; // the call's E8 within the site

    // The step the site calls, if p_Site (at p_SiteAddress) has the site's shape; else 0.
    uint64_t CallTarget(std::span<const uint8_t> p_Site, uint64_t p_SiteAddress);

    // The same call to p_Step, then p_After(), then test sil,sil and back to p_Resume. Empty if an
    // address is missing.
    std::vector<uint8_t> BuildStepThenAfter(uint64_t p_Step, void (*p_After)(), uint64_t p_Resume);
}
