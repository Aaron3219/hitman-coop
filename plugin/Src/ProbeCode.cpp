#include "ProbeCode.h"

#include <initializer_list>

namespace {
    void Emit(std::vector<uint8_t>& p_Out, std::initializer_list<uint8_t> p_Bytes) { p_Out.insert(p_Out.end(), p_Bytes); }

    void Emit32(std::vector<uint8_t>& p_Out, uint32_t p_Value) {
        for (int i = 0; i < 4; ++i)
            p_Out.push_back(static_cast<uint8_t>(p_Value >> (i * 8)));
    }

    void Emit64(std::vector<uint8_t>& p_Out, uint64_t p_Value) {
        for (int i = 0; i < 8; ++i)
            p_Out.push_back(static_cast<uint8_t>(p_Value >> (i * 8)));
    }

    // jmp qword ptr [rip+0] followed by the address: reaches anywhere.
    void EmitJump(std::vector<uint8_t>& p_Out, uint64_t p_To) {
        Emit(p_Out, { 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 });
        Emit64(p_Out, p_To);
    }

    // The frame below the seven pushes: 0x20 home space, the fifth argument at 0x20, xmm0-xmm5
    // from 0x30. At the function's entry rsp is 8 past a 16-byte boundary; seven pushes and this
    // keep the call aligned.
    constexpr uint32_t c_Frame = 0x90;
    constexpr uint32_t c_XmmAt = 0x30;
    constexpr uint32_t c_ReturnAt = c_Frame + 7 * 8; // the return address the function was called with

    // movdqu [rsp+at],xmmN (p_Store) or movdqu xmmN,[rsp+at].
    void EmitXmm(std::vector<uint8_t>& p_Out, bool p_Store, uint8_t p_Register, uint32_t p_At) {
        Emit(p_Out, { 0xF3, 0x0F, static_cast<uint8_t>(p_Store ? 0x7F : 0x6F) });

        if (p_At < 0x80) {
            Emit(p_Out, { static_cast<uint8_t>(0x44 | (p_Register << 3)), 0x24, static_cast<uint8_t>(p_At) });
        }
        else {
            Emit(p_Out, { static_cast<uint8_t>(0x84 | (p_Register << 3)), 0x24 });
            Emit32(p_Out, p_At);
        }
    }
}

std::vector<uint8_t> ProbeCode::BuildEntryProbe(uint32_t p_Site, Recorder p_Recorder, std::span<const uint8_t> p_Displaced, uint64_t p_Resume) {
    if (p_Displaced.size() < c_JumpLength || !p_Recorder)
        return {};

    std::vector<uint8_t> s_Code;
    Emit(s_Code, { 0x50, 0x51, 0x52 });                       // push rax; push rcx; push rdx
    Emit(s_Code, { 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53 }); // push r8; push r9; push r10; push r11
    Emit(s_Code, { 0x48, 0x81, 0xEC });                       // sub rsp,c_Frame
    Emit32(s_Code, c_Frame);

    for (uint8_t i = 0; i < 6; ++i)
        EmitXmm(s_Code, true, i, c_XmmAt + i * 16);

    // The recorder's arguments: (site, rcx, rdx, r8, return address). The argument registers
    // still hold the function's own values, so they shift up by one.
    Emit(s_Code, { 0x4D, 0x8B, 0xC8 }); // mov r9,r8
    Emit(s_Code, { 0x4C, 0x8B, 0xC2 }); // mov r8,rdx
    Emit(s_Code, { 0x48, 0x8B, 0xD1 }); // mov rdx,rcx
    Emit(s_Code, { 0xB9 });             // mov ecx,site
    Emit32(s_Code, p_Site);
    Emit(s_Code, { 0x48, 0x8B, 0x84, 0x24 }); // mov rax,[rsp+c_ReturnAt]
    Emit32(s_Code, c_ReturnAt);
    Emit(s_Code, { 0x48, 0x89, 0x44, 0x24, 0x20 }); // mov [rsp+20h],rax
    Emit(s_Code, { 0x48, 0xB8 });                   // mov rax,recorder
    Emit64(s_Code, reinterpret_cast<uint64_t>(p_Recorder));
    Emit(s_Code, { 0xFF, 0xD0 }); // call rax

    for (uint8_t i = 0; i < 6; ++i)
        EmitXmm(s_Code, false, i, c_XmmAt + i * 16);

    Emit(s_Code, { 0x48, 0x81, 0xC4 }); // add rsp,c_Frame
    Emit32(s_Code, c_Frame);
    Emit(s_Code, { 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58 }); // pop r11; pop r10; pop r9; pop r8
    Emit(s_Code, { 0x5A, 0x59, 0x58 });                               // pop rdx; pop rcx; pop rax

    // What the jump at the site replaced, then back to the function.
    s_Code.insert(s_Code.end(), p_Displaced.begin(), p_Displaced.end());
    EmitJump(s_Code, p_Resume);
    return s_Code;
}

std::vector<uint8_t> ProbeCode::BuildSiteJump(uint64_t p_Stub, std::size_t p_Length) {
    if (p_Length < c_JumpLength)
        return {};

    std::vector<uint8_t> s_Code;
    EmitJump(s_Code, p_Stub);
    s_Code.resize(p_Length, 0x90);
    return s_Code;
}
