#include "SceneClearHook.h"

#include "Log.h"
#include "CrashGuards.h"
#include "SceneClearCode.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <utility>

namespace {
    bool WriteCode(uintptr_t, const void*, std::size_t);
    struct CallPatch {
        uintptr_t site = 0;
        int32_t originalRel = 0;
        std::atomic<uint64_t> target { 0 };
        uint8_t* trampoline = nullptr; // retained while threads may still be returning
        std::string Install(uintptr_t s_Call, uint64_t s_Step, uint64_t p_Wrapper);
        void Restore() {
            if (site && WriteCode(site + 1, &originalRel, sizeof(originalRel)))
                site = 0;
        }
    };
    CallPatch g_Clear;

    std::mutex g_AfterMutex;
    const void* g_Scene = nullptr;
    std::function<void()> g_After;

    // In place of the game's step: an ordinary function, so stack walks (the crash report, the
    // lifecycle trace, a minidump) go through it to the game's ClearScene, and nothing the mod
    // throws reaches the game's frames. The step's return value is passed on unchanged.
    uint64_t StepThenAfter(void* p_Scene, uint32_t p_Flag) {
        std::function<void()> s_After;
        {
            std::lock_guard s_Lock(g_AfterMutex);
            if (g_Scene == p_Scene) {
                g_Scene = nullptr;
                s_After = std::move(g_After);
            }
        }
        const uint64_t s_Result = reinterpret_cast<uint64_t (*)(void*, uint32_t)>(g_Clear.target.load())(p_Scene, p_Flag);

        if (!SceneClearCode::RunGuarded(s_After))
            CoopLog::Fmt(coop::LogLevel::Error, "lifetime", "the mod's step inside the scene clear failed; the clear goes on");

        return s_Result;
    }

    bool WriteCode(uintptr_t p_At, const void* p_Bytes, std::size_t p_Size) {
        DWORD s_Old = 0;

        if (!VirtualProtect(reinterpret_cast<void*>(p_At), p_Size, PAGE_EXECUTE_READWRITE, &s_Old))
            return false;

        std::memcpy(reinterpret_cast<void*>(p_At), p_Bytes, p_Size);
        VirtualProtect(reinterpret_cast<void*>(p_At), p_Size, s_Old, &s_Old);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(p_At), p_Size);
        return true;
    }

    // A page a rel32 at p_Near can reach (within 1.5 GB, either side).
    uint8_t* AllocateNear(uintptr_t p_Near) {
        constexpr uintptr_t c_Step = 0x10000;
        constexpr uintptr_t c_Reach = 0x60000000;
        const uintptr_t s_Base = p_Near & ~(c_Step - 1);

        for (uintptr_t s_Offset = c_Step; s_Offset < c_Reach; s_Offset += c_Step) {
            for (const uintptr_t s_At : { s_Base - s_Offset, s_Base + s_Offset }) {
                if (void* s_Page = VirtualAlloc(reinterpret_cast<void*>(s_At), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
                    return static_cast<uint8_t*>(s_Page);
            }
        }

        return nullptr;
    }

    std::string Offset(uintptr_t p_At) {
        char s_Text[32];
        std::snprintf(s_Text, sizeof(s_Text), "+0x%llx",
            static_cast<unsigned long long>(p_At - reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr))));
        return s_Text;
    }
}

std::string SceneClearHook::Install() {
    if (g_Clear.site)
        return "on (" + Offset(g_Clear.site) + ")";

    const auto s_Found = CrashGuards::FindAll(SceneClearCode::c_Pattern);

    if (s_Found.size() != 1)
        return "off: its call site was found " + std::to_string(s_Found.size()) + " times in this game build";

    const uintptr_t s_Site = s_Found[0] + SceneClearCode::c_SiteOffset;
    const uint64_t s_Step =
        SceneClearCode::CallTarget({ reinterpret_cast<const uint8_t*>(s_Site), SceneClearCode::c_SiteLength }, s_Site);

    if (!s_Step)
        return "off: the call site doesn't have the expected shape";

    const uintptr_t s_Call = s_Site + SceneClearCode::c_CallOffset;

    return g_Clear.Install(s_Call, s_Step, reinterpret_cast<uint64_t>(&StepThenAfter));
}

std::string CallPatch::Install(uintptr_t s_Call, uint64_t s_Step, uint64_t p_Wrapper) {
    if (!trampoline) {
        uint8_t* s_Page = AllocateNear(s_Call);

        if (!s_Page)
            return "off: no memory within reach of its call site";

        const auto s_Jump = SceneClearCode::BuildJump(p_Wrapper);
        std::ranges::copy(s_Jump, s_Page);
        DWORD s_Old = 0;
        if (!VirtualProtect(s_Page, 4096, PAGE_EXECUTE_READ, &s_Old)) {
            VirtualFree(s_Page, 0, MEM_RELEASE);
            return "off: its trampoline could not be made executable";
        }
        FlushInstructionCache(GetCurrentProcess(), s_Page, s_Jump.size());
        trampoline = s_Page;
    }

    const auto s_Rel = SceneClearCode::CallRel32(s_Call, reinterpret_cast<uint64_t>(trampoline));

    if (!s_Rel)
        return "off: its code is out of the call's reach";

    std::memcpy(&originalRel, reinterpret_cast<const void*>(s_Call + 1), sizeof(originalRel));
    target = s_Step;

    if (!WriteCode(s_Call + 1, &*s_Rel, sizeof(*s_Rel)))
        return "off: its call site could not be written";

    site = s_Call;
    return "on (" + Offset(site) + ")";
}

void SceneClearHook::Uninstall() {
    SetAfterSceneDeleted(nullptr, {});
    g_Clear.Restore();
}

bool SceneClearHook::Installed() { return g_Clear.site != 0; }

void SceneClearHook::SetAfterSceneDeleted(const void* p_Scene, std::function<void()> p_After) {
    std::lock_guard s_Lock(g_AfterMutex);
    g_Scene = p_Scene;
    g_After = std::move(p_After);
}
