#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// Machine code for an observe-only probe at a native function's entry. The probe saves every
// volatile register (rax, rcx, rdx, r8-r11, xmm0-xmm5), calls
//     p_Recorder(p_Site, rcx, rdx, r8, return address)
// restores them, runs the instructions it displaced and jumps back. It never changes what the
// function does. Diagnostics only (ActorLifecycle).
namespace ProbeCode {
    using Recorder = void (*)(uint32_t p_Site, uint64_t p_Rcx, uint64_t p_Rdx, uint64_t p_R8, uint64_t p_Return);

    // The site's patch: jmp qword ptr [rip+0] and the address, padded with nops.
    inline constexpr std::size_t c_JumpLength = 14;

    // p_Displaced: the function's first whole instructions, at least c_JumpLength bytes, none of
    // them rip-relative or a branch (the caller's pattern guarantees that). p_Resume: the address
    // right after them. Empty when p_Displaced is too short.
    std::vector<uint8_t> BuildEntryProbe(uint32_t p_Site, Recorder p_Recorder, std::span<const uint8_t> p_Displaced, uint64_t p_Resume);

    // What goes at the site: the jump to p_Stub, padded to p_Length with nops. Empty when
    // p_Length is shorter than the jump.
    std::vector<uint8_t> BuildSiteJump(uint64_t p_Stub, std::size_t p_Length);
}
