#include "SceneClearCode.h"

#include <cstring>
#include <limits>

namespace {
    // movzx edx,sil; mov rcx,rbx; call rel32; test sil,sil
    constexpr uint8_t c_Before[] = { 0x40, 0x0F, 0xB6, 0xD6, 0x48, 0x8B, 0xCB, 0xE8 };
    constexpr uint8_t c_After[] = { 0x40, 0x84, 0xF6 };
}

uint64_t SceneClearCode::CallTarget(std::span<const uint8_t> p_Site, uint64_t p_SiteAddress) {
    if (p_Site.size() < c_SiteLength || std::memcmp(p_Site.data(), c_Before, sizeof(c_Before)) != 0 ||
        std::memcmp(p_Site.data() + c_CallOffset + 5, c_After, sizeof(c_After)) != 0)
        return 0;

    int32_t s_Rel = 0;
    std::memcpy(&s_Rel, p_Site.data() + c_CallOffset + 1, sizeof(s_Rel));
    return p_SiteAddress + c_CallOffset + 5 + static_cast<int64_t>(s_Rel);
}

std::optional<int32_t> SceneClearCode::CallRel32(uint64_t p_Call, uint64_t p_Target) {
    const int64_t s_Rel = static_cast<int64_t>(p_Target - (p_Call + 5));

    if (s_Rel < std::numeric_limits<int32_t>::min() || s_Rel > std::numeric_limits<int32_t>::max())
        return std::nullopt;

    return static_cast<int32_t>(s_Rel);
}

std::array<uint8_t, SceneClearCode::c_JumpLength> SceneClearCode::BuildJump(uint64_t p_Target) {
    std::array<uint8_t, c_JumpLength> s_Code { 0xFF, 0x25, 0, 0, 0, 0 };
    std::memcpy(s_Code.data() + 6, &p_Target, sizeof(p_Target));
    return s_Code;
}

bool SceneClearCode::RunGuarded(const std::function<void()>& p_After) noexcept {
    try {
        if (p_After)
            p_After();

        return true;
    }
    catch (...) {
        return false;
    }
}
