#include "SceneClearHook.h"

#include "CrashGuards.h"
#include "ProbeCode.h"
#include "SceneClearCode.h"

#include <Windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
    // In ZEntitySceneContext::ClearScene (3.300.0 +0xb2045): the call site is 21 bytes in.
    constexpr const char* c_Pattern =
        "41 0F B6 D6 E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 40 0F B6 D6 48 8B CB E8 ?? ?? ?? ?? 40 84 F6 0F 85";
    constexpr std::size_t c_SiteOffset = 21;

    uintptr_t g_Site = 0;
    uint8_t g_Original[SceneClearCode::c_SiteLength] {};
    uint8_t* g_Stub = nullptr;           // never freed: a thread could still be returning through it
    std::function<void()> g_After;       // game thread only

    void AfterSceneDeleted() {
        if (g_After)
            g_After();
    }

    bool WriteCode(uintptr_t p_At, const uint8_t* p_Bytes, std::size_t p_Size) {
        DWORD s_Old = 0;

        if (!VirtualProtect(reinterpret_cast<void*>(p_At), p_Size, PAGE_EXECUTE_READWRITE, &s_Old))
            return false;

        std::memcpy(reinterpret_cast<void*>(p_At), p_Bytes, p_Size);
        VirtualProtect(reinterpret_cast<void*>(p_At), p_Size, s_Old, &s_Old);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(p_At), p_Size);
        return true;
    }

    std::string Offset(uintptr_t p_At) {
        char s_Text[32];
        std::snprintf(s_Text, sizeof(s_Text), "+0x%llx",
            static_cast<unsigned long long>(p_At - reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr))));
        return s_Text;
    }
}

std::string SceneClearHook::Install() {
    if (g_Site)
        return "on (" + Offset(g_Site) + ")";

    const auto s_Found = CrashGuards::FindAll(c_Pattern);

    if (s_Found.size() != 1)
        return "off: its call site was found " + std::to_string(s_Found.size()) + " times in this game build";

    const uintptr_t s_Site = s_Found[0] + c_SiteOffset;
    const auto* s_Bytes = reinterpret_cast<const uint8_t*>(s_Site);
    const uint64_t s_Step = SceneClearCode::CallTarget({ s_Bytes, SceneClearCode::c_SiteLength }, s_Site);

    if (!s_Step)
        return "off: the call site doesn't have the expected shape";

    if (!g_Stub)
        g_Stub = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));

    if (!g_Stub)
        return "off: no memory for its code";

    const auto s_Stub = SceneClearCode::BuildStepThenAfter(s_Step, &AfterSceneDeleted, s_Site + SceneClearCode::c_SiteLength);
    const auto s_Jump = ProbeCode::BuildSiteJump(reinterpret_cast<uint64_t>(g_Stub), SceneClearCode::c_SiteLength);

    if (s_Stub.empty() || s_Stub.size() > 4096 || s_Jump.size() != SceneClearCode::c_SiteLength)
        return "off: its code could not be built";

    std::ranges::copy(s_Stub, g_Stub);
    FlushInstructionCache(GetCurrentProcess(), g_Stub, s_Stub.size());
    std::memcpy(g_Original, s_Bytes, sizeof(g_Original));

    if (!WriteCode(s_Site, s_Jump.data(), s_Jump.size()))
        return "off: its call site could not be written";

    g_Site = s_Site;
    return "on (" + Offset(g_Site) + ")";
}

void SceneClearHook::Uninstall() {
    if (!g_Site)
        return;

    WriteCode(g_Site, g_Original, sizeof(g_Original));
    g_Site = 0;
}

bool SceneClearHook::Installed() { return g_Site != 0; }

void SceneClearHook::SetAfterSceneDeleted(std::function<void()> p_After) { g_After = std::move(p_After); }
