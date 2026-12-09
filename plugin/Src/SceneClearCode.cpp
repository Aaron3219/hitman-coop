#include "SceneClearCode.h"

#include <cstring>

namespace {
    // movzx edx,sil; mov rcx,rbx; call rel32; test sil,sil
    constexpr uint8_t c_Before[] = { 0x40, 0x0F, 0xB6, 0xD6, 0x48, 0x8B, 0xCB, 0xE8 };
    constexpr uint8_t c_After[] = { 0x40, 0x84, 0xF6 };

    void Emit(std::vector<uint8_t>& p_Out, std::initializer_list<uint8_t> p_Bytes) { p_Out.insert(p_Out.end(), p_Bytes); }

    void Emit64(std::vector<uint8_t>& p_Out, uint64_t p_Value) {
        uint8_t s_Bytes[8];
        std::memcpy(s_Bytes, &p_Value, sizeof(s_Bytes));
        p_Out.insert(p_Out.end(), std::begin(s_Bytes), std::end(s_Bytes));
    }
}

uint64_t SceneClearCode::CallTarget(std::span<const uint8_t> p_Site, uint64_t p_SiteAddress) {
    if (p_Site.size() < c_SiteLength || std::memcmp(p_Site.data(), c_Before, sizeof(c_Before)) != 0 ||
        std::memcmp(p_Site.data() + c_CallOffset + 5, c_After, sizeof(c_After)) != 0)
        return 0;

    int32_t s_Rel = 0;
    std::memcpy(&s_Rel, p_Site.data() + c_CallOffset + 1, sizeof(s_Rel));
    return p_SiteAddress + c_CallOffset + 5 + static_cast<int64_t>(s_Rel);
}

std::vector<uint8_t> SceneClearCode::BuildStepThenAfter(uint64_t p_Step, void (*p_After)(), uint64_t p_Resume) {
    if (!p_Step || !p_After || !p_Resume)
        return {};

    // Called from the site's own stack position, so the frame's shadow space and alignment are the
    // ones the game's call had. rbx and sil are kept by both callees (non-volatile).
    std::vector<uint8_t> s_Code;
    Emit(s_Code, { 0x40, 0x0F, 0xB6, 0xD6 }); // movzx edx,sil
    Emit(s_Code, { 0x48, 0x8B, 0xCB });       // mov rcx,rbx
    Emit(s_Code, { 0x48, 0xB8 });             // mov rax,p_Step
    Emit64(s_Code, p_Step);
    Emit(s_Code, { 0xFF, 0xD0 }); // call rax
    Emit(s_Code, { 0x48, 0xB8 }); // mov rax,p_After
    Emit64(s_Code, reinterpret_cast<uint64_t>(p_After));
    Emit(s_Code, { 0xFF, 0xD0 });             // call rax
    Emit(s_Code, { 0x40, 0x84, 0xF6 });       // test sil,sil
    Emit(s_Code, { 0xFF, 0x25, 0, 0, 0, 0 }); // jmp [rip]
    Emit64(s_Code, p_Resume);
    return s_Code;
}
