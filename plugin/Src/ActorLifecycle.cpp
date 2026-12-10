#include "ActorLifecycle.h"
#include "ActorLists.h"

#if !COOP_LEGACY_SDK

#include "CrashGuards.h"
#include "LifecycleTrace.h"
#include "ProbeCode.h"

#include <Windows.h>

#include <Globals.h>
#include <Glacier/ZActor.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <map>
#include <vector>

namespace {
    using LifecycleTrace::Event;
    using LifecycleTrace::Kind;

    enum Site : uint32_t { c_State, c_Enabled, c_Alive, c_AllocId, c_ReleaseId, c_Drain, c_RenderRelease };

    // Entries of the game's functions, 3.300.0 Steam RVAs in the comments. Each pattern starts
    // with `length` bytes of whole instructions that are neither rip-relative nor branches: they
    // are run from the probe as they are.
    struct Probe {
        const char* name;
        const char* pattern;
        std::size_t length;
        Site site;
        uintptr_t at = 0;
        std::vector<uint8_t> original;
        bool applied = false;
    };

    Probe g_Probes[] = {
        // ZActor's state change (actor, state), called by Deactivate with state 4 (+0x14e300)
        { "actor state", "44 88 4C 24 20 44 89 44 24 18 55 53 56 57 41 54 41 55 41 56 41 57 48 8B EC 48 83 EC ?? 33 F6 0F 29 74 24 ?? F6 81 ?? ?? 00 00 02",
          14, c_State },
        // set enabled (actor, on): the actor manager's enabled list or its outgoing queue (+0x14efc0)
        { "set enabled", "48 89 5C 24 08 57 48 83 EC 20 44 0F B6 81 ?? ?? 00 00 0F B6 FA 41 0F B6 C0 48 8B D9 D0 E8 24 01 3A D0", 18, c_Enabled },
        // set alive (actor, alive): the alive lists (+0x14f040)
        { "set alive", "48 89 5C 24 18 55 48 8B EC 48 81 EC 80 00 00 00 48 8B D9 0F B6 89 ?? ?? 00 00 0F B6 C1 C0 E8 02 24 01 3A D0", 16, c_Alive },
        // the actor manager hands out a runtime id (manager, &TEntityRef<ZActor>), from Activate (+0x16ab00)
        { "allocate id", "48 89 5C 24 08 57 48 83 EC 20 4C 8B 81 ?? ?? 00 00 48 8B DA 49 8B C0 48 8B D1 48 C1 E8 3E A8 01", 17, c_AllocId },
        // and takes it back (manager, id), from Deactivate; it also clears the id's actor slot (+0x16abd0)
        { "release id", "48 89 5C 24 08 48 89 6C 24 18 48 89 74 24 20 89 54 24 10 57 41 54 41 55 41 56 41 57 48 83 EC 40", 15, c_ReleaseId },
        // the pass over the outgoing enabled actors (manager), from the clear and the update (+0x16b4c0)
        { "outgoing pass", "40 55 41 57 48 81 EC 88 00 00 00 48 89 9C 24 B0 00 00 00 4C 8D B9 ?? ?? 00 00 C6 81 ?? ?? 00 00 01", 19, c_Drain },
        // a render node released the normal way (context, renderable) (+0x12398c0)
        { "render node release", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 81 ?? ?? 00 00 48 8B F2 48 63 BA ?? ?? 00 00 48 8B D9 48 85 C0",
          15, c_RenderRelease },
    };

    // ZActor::Deactivate (+0x14d830): the vtable's slot 7 is checked against it.
    constexpr const char* c_DeactivatePattern = "48 8B C4 53 56 48 83 EC 58 F6 81 ?? ?? 00 00 01 8B DA 48 8B F1 0F 84";

    std::atomic<bool> g_Installed = false;
    LifecycleTrace::Ring* g_Ring = nullptr; // never freed: a probe may still be running when it is uninstalled
    LARGE_INTEGER g_Start {}, g_Frequency {};
    uint32_t g_FlagsOffset = 0;       // ZActor's state bits (+0x1178), from set enabled's pattern
    uint32_t g_OutgoingOffset = 0;    // ZActorManager::m_aOutgoingEnabledActors, from the pass's pattern
    uint32_t g_RenderIndexOffset = 0; // the renderable's render node index (+0xC8), from the release's pattern
    uintptr_t g_ModuleBase = 0, g_ModuleSize = 0;

    using ActivateFn = void(__fastcall*)(void*, int32_t);
    using DestroyFn = void*(__fastcall*)(void*, uint32_t);
    void** g_Vtable = nullptr;
    ActivateFn g_Activate = nullptr, g_Deactivate = nullptr;
    DestroyFn g_Destroy = nullptr;
    bool g_VtableDone = false; // installed, or found not to fit

    std::mutex g_TextMutex;
    // Text and Stack events' text, by id. Ids rise with each event, so one older than the event just
    // read (less some slack for another thread's) belongs to an event the ring overwrote.
    std::map<uint64_t, std::string> g_Texts;
    uint64_t g_NextText = 1;

    std::mutex g_ReportMutex;
    std::unique_ptr<LifecycleTrace::Report> g_Report;
    std::string g_Path;
    uint64_t g_ReadNext = 0;
    std::thread g_Writer;
    std::atomic<bool> g_Stop = false;

    // Followed line by line, and placed in the actor manager at each snapshot. Written by the game
    // thread; the destructor hook (any thread) only marks an entry destroyed.
    struct Watched {
        std::atomic<void*> actor { nullptr };
        std::atomic<bool> destroyed { false };
        std::string label;
    };
    constexpr std::size_t c_MaxWatched = 12;
    Watched g_Watched[c_MaxWatched];
    std::size_t g_WatchedNext = 0;

    bool g_LastInMission = false;
    int g_LastLevel = -2;
    bool g_AfterClear = false;

    using ActorLists::ArrayAt;
    using ActorLists::Entries;
    using ActorLists::ReadOr;

    uint32_t U32(uintptr_t p_At) {
        uint32_t s_Value;
        std::memcpy(&s_Value, reinterpret_cast<const void*>(p_At), sizeof(s_Value));
        return s_Value;
    }

    uint64_t Micros() {
        LARGE_INTEGER s_Now;
        QueryPerformanceCounter(&s_Now);
        return static_cast<uint64_t>((s_Now.QuadPart - g_Start.QuadPart) * 1000000 / g_Frequency.QuadPart);
    }

    void Record(Kind p_Kind, const void* p_Subject, int64_t p_Value, uint64_t p_Caller, uint64_t p_Caller2) {
        if (!g_Installed.load(std::memory_order_relaxed))
            return;

        Event s_Event;
        s_Event.micros = Micros();
        s_Event.kind = p_Kind;
        s_Event.thread = GetCurrentThreadId();
        s_Event.subject = p_Subject;
        s_Event.value = p_Value;
        s_Event.caller = p_Caller;
        s_Event.caller2 = p_Caller2;
        g_Ring->Record(s_Event);
    }

    // From the probes' stubs, on whatever thread runs the game's function.
    void OnProbe(uint32_t p_Site, uint64_t p_Rcx, uint64_t p_Rdx, uint64_t, uint64_t p_Return) {
        switch (p_Site) {
            case c_State:
                Record(Kind::State, reinterpret_cast<void*>(p_Rcx), static_cast<int32_t>(p_Rdx), p_Return, 0);
                break;
            case c_Enabled:
                Record(Kind::Enabled, reinterpret_cast<void*>(p_Rcx), static_cast<uint8_t>(p_Rdx), p_Return, 0);
                break;
            case c_Alive:
                Record(Kind::Alive, reinterpret_cast<void*>(p_Rcx), static_cast<uint8_t>(p_Rdx), p_Return, 0);
                break;
            case c_AllocId:
                // p_Rdx: the actor's TEntityRef<ZActor> (its entity, then the ZActor)
                Record(Kind::AllocId, reinterpret_cast<void*>(p_Rdx ? ReadOr<uint64_t>(p_Rdx + 8, 0) : 0), 0, p_Return, 0);
                break;
            case c_ReleaseId: {
                // The id's actor slot still holds it here: this function clears it.
                const auto s_Id = static_cast<int32_t>(p_Rdx);
                uint64_t s_Actor = 0;

                if (p_Rcx && s_Id >= 0 && s_Id < 500)
                    s_Actor = ReadOr<uint64_t>(p_Rcx + offsetof(ZActorManager, m_aActors) + static_cast<uint64_t>(s_Id) * 16 + 8, 0);

                Record(Kind::ReleaseId, reinterpret_cast<void*>(s_Actor), s_Id, p_Return, 0);
                break;
            }
            case c_Drain: {
                const Entries s_Queue = g_OutgoingOffset ? ArrayAt(p_Rcx + g_OutgoingOffset) : Entries {};
                Record(Kind::Drain, reinterpret_cast<void*>(p_Rcx), static_cast<int64_t>(s_Queue.count), p_Return, 0);

                for (uint64_t i = 0; i < s_Queue.count && i < 64; ++i)
                    Record(Kind::Drained, reinterpret_cast<void*>(ReadOr<uint64_t>(s_Queue.begin + i * 16 + 8, 0)), static_cast<int64_t>(i), p_Return, 0);

                break;
            }
            case c_RenderRelease:
                Record(Kind::RenderRelease, reinterpret_cast<void*>(p_Rdx),
                    p_Rdx && g_RenderIndexOffset ? ReadOr<int32_t>(p_Rdx + g_RenderIndexOffset, -1) : -1, p_Return, 0);
                break;
            default:
                break;
        }
    }

    int32_t RuntimeId(void* p_Actor) { return CrashGuards::RuntimeIdOf(p_Actor); }

    uint64_t AddText(std::string p_Text);

    // For a watched actor, the whole stack above the hook: where in the game's scene clear it is
    // deactivated and destroyed. Game thread, a few actors: cheap enough.
    // Not inlined: the frames skipped are this function and the hook.
    __declspec(noinline) void RecordStack(void* p_Actor) {
        bool s_Watched = false;

        for (const auto& s_Entry : g_Watched)
            s_Watched = s_Watched || s_Entry.actor.load() == p_Actor;

        if (!s_Watched)
            return;

        void* s_Frames[40] {};
        const USHORT s_Count = RtlCaptureStackBackTrace(2, 40, s_Frames, nullptr);
        std::string s_Text;

        for (USHORT i = 0; i < s_Count; ++i) {
            char s_Hex[24];
            std::snprintf(s_Hex, sizeof(s_Hex), "%s%llx", i ? " " : "", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(s_Frames[i])));
            s_Text += s_Hex;
        }

        Record(Kind::Stack, p_Actor, static_cast<int64_t>(AddText(std::move(s_Text))), 0, 0);
    }

    // ZActor's vtable slots 6 (Activate), 7 (Deactivate) and 0 (the deleting destructor). The two
    // frames above the hook are the game's callers.
    __declspec(noinline) void __fastcall OnActivate(void* p_Actor, int32_t p_Arg) {
        void* s_Frames[2] {};
        RtlCaptureStackBackTrace(1, 2, s_Frames, nullptr);
        const auto c1 = reinterpret_cast<uint64_t>(s_Frames[0]), c2 = reinterpret_cast<uint64_t>(s_Frames[1]);
        Record(Kind::Activate, p_Actor, RuntimeId(p_Actor), c1, c2);
        g_Activate(p_Actor, p_Arg);
        Record(Kind::Activated, p_Actor, RuntimeId(p_Actor), c1, c2);
    }

    __declspec(noinline) void __fastcall OnDeactivate(void* p_Actor, int32_t p_Arg) {
        void* s_Frames[2] {};
        RtlCaptureStackBackTrace(1, 2, s_Frames, nullptr);
        const auto c1 = reinterpret_cast<uint64_t>(s_Frames[0]), c2 = reinterpret_cast<uint64_t>(s_Frames[1]);
        RecordStack(p_Actor);
        Record(Kind::Deactivate, p_Actor, RuntimeId(p_Actor), c1, c2);
        g_Deactivate(p_Actor, p_Arg);
        Record(Kind::Deactivated, p_Actor, RuntimeId(p_Actor), c1, c2);
    }

    __declspec(noinline) void* __fastcall OnDestroy(void* p_Actor, uint32_t p_Flags) {
        void* s_Frames[2] {};
        RtlCaptureStackBackTrace(1, 2, s_Frames, nullptr);
        RecordStack(p_Actor);
        Record(Kind::Destroy, p_Actor, p_Flags, reinterpret_cast<uint64_t>(s_Frames[0]), reinterpret_cast<uint64_t>(s_Frames[1]));

        for (auto& s_Entry : g_Watched)
            if (s_Entry.actor.load() == p_Actor)
                s_Entry.destroyed = true;

        return g_Destroy(p_Actor, p_Flags);
    }

    bool PatchSlot(void** p_Slot, void* p_Value) {
        DWORD s_Old = 0;

        if (!VirtualProtect(p_Slot, sizeof(void*), PAGE_READWRITE, &s_Old))
            return false;

        InterlockedExchangePointer(p_Slot, p_Value);
        VirtualProtect(p_Slot, sizeof(void*), s_Old, &s_Old);
        return true;
    }

    bool WriteCode(uintptr_t p_At, const std::vector<uint8_t>& p_Bytes) {
        DWORD s_Old = 0;

        if (!VirtualProtect(reinterpret_cast<void*>(p_At), p_Bytes.size(), PAGE_EXECUTE_READWRITE, &s_Old))
            return false;

        std::memcpy(reinterpret_cast<void*>(p_At), p_Bytes.data(), p_Bytes.size());
        VirtualProtect(reinterpret_cast<void*>(p_At), p_Bytes.size(), s_Old, &s_Old);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(p_At), p_Bytes.size());
        return true;
    }

    bool InModule(const void* p_At) {
        const auto s_At = reinterpret_cast<uintptr_t>(p_At);
        return s_At >= g_ModuleBase && s_At < g_ModuleBase + g_ModuleSize;
    }

    uint64_t AddText(std::string p_Text) {
        std::lock_guard s_Lock(g_TextMutex);
        const uint64_t s_Id = g_NextText++;
        g_Texts.emplace(s_Id, std::move(p_Text));
        return s_Id;
    }

    std::string TakeText(uint64_t p_Id) {
        std::lock_guard s_Lock(g_TextMutex);
        const auto s_It = g_Texts.find(p_Id);

        if (s_It == g_Texts.end())
            return "(text missing)";

        std::string s_Text = std::move(s_It->second);
        g_Texts.erase(s_It);

        if (p_Id > 256)
            g_Texts.erase(g_Texts.begin(), g_Texts.lower_bound(p_Id - 256));

        return s_Text;
    }

    // The writer thread, and Uninstall once it has stopped. The file is written outside the lock,
    // so Watch on the game thread never waits for the disk.
    void Flush() {
        std::string s_Out;

        {
            std::lock_guard s_Lock(g_ReportMutex);

            if (!g_Report || !g_Ring)
                return;

            std::vector<Event> s_Events;

            for (;;) {
                s_Events.clear();
                g_Report->Lost(g_Ring->Read(g_ReadNext, s_Events, 4096));

                for (const auto& s_Event : s_Events)
                    g_Report->Add(s_Event, s_Event.kind == Kind::Text || s_Event.kind == Kind::Stack ? TakeText(static_cast<uint64_t>(s_Event.value)) : std::string());

                if (s_Events.size() < 4096)
                    break;
            }

            s_Out = g_Report->Take();
        }

        if (s_Out.empty())
            return;

        if (std::ofstream s_File(g_Path, std::ios::app | std::ios::binary); s_File)
            s_File << s_Out;
    }

    void Write() {
        while (!g_Stop.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            Flush();
        }
    }

    std::string NameOf(const ZActor* p_Actor) {
        const ZString& s_Name = p_Actor->m_sActorName;
        return std::string(s_Name.c_str(), s_Name.size());
    }

    char Hex(int p_Digit) { return "0123456789ABCDEF"[p_Digit & 15]; }

    std::string Pointer(const void* p_At) {
        char s_Text[24];
        std::snprintf(s_Text, sizeof(s_Text), "%p", p_At);
        return s_Text;
    }

    std::string Snapshot() {
        const ZActorManager* s_Manager = Globals::ActorManager;

        if (!s_Manager)
            return "\n   (no actor manager)";

        const auto s_Count = [](const auto& p_List) { return ReadOr<uint32_t>(reinterpret_cast<uint64_t>(&p_List.m_nSize), 0); };
        char s_Line[256];
        std::snprintf(s_Line, sizeof(s_Line), "\n   actor manager: activated %u, enabled %u, disabled %u, outgoing %llu, alive %u, spawned %llu",
            s_Count(s_Manager->m_activatedActors), s_Count(s_Manager->m_enabledActors), s_Count(s_Manager->m_disabledActors),
            static_cast<unsigned long long>(ArrayAt(reinterpret_cast<uint64_t>(&s_Manager->m_aOutgoingEnabledActors)).count),
            s_Count(s_Manager->m_aliveActors),
            static_cast<unsigned long long>(ArrayAt(reinterpret_cast<uint64_t>(&s_Manager->m_SpawnedActors)).count));
        std::string s_Text = s_Line;

        for (const auto& s_Entry : g_Watched) {
            void* s_Actor = s_Entry.actor.load();

            if (!s_Actor)
                continue;

            std::string s_State;

            if (s_Entry.destroyed.load()) {
                s_State = "destroyed";
            }
            else {
                const auto* s_Bytes = static_cast<const uint8_t*>(s_Actor);
                const int s_Flags = g_FlagsOffset ? ReadOr<uint8_t>(reinterpret_cast<uint64_t>(s_Bytes + g_FlagsOffset), 0) : -1;
                std::snprintf(s_Line, sizeof(s_Line), "id %d, state bits %c%c", RuntimeId(s_Actor), s_Flags < 0 ? '?' : Hex(s_Flags >> 4),
                    s_Flags < 0 ? '?' : Hex(s_Flags));
                s_State = s_Line;
            }

            const ActorLists::Check s_Lists = ActorLists::Holding(*s_Manager, s_Actor);
            s_Text += "\n   " + s_Entry.label + ": " + s_State + "; " +
                (s_Lists.held == ActorLists::Held::Yes ? "in " + s_Lists.detail
                        : s_Lists.held == ActorLists::Held::No ? "in no list" + (s_Lists.detail.empty() ? std::string() : " " + s_Lists.detail)
                                                               : s_Lists.detail);
        }

        return s_Text;
    }

    void PickWitnesses() {
        const ZActorManager* s_Manager = Globals::ActorManager;

        if (!s_Manager || s_Manager->m_activatedActors.size() < 2)
            return;

        const std::size_t s_Count = s_Manager->m_activatedActors.size();
        int s_Picked = 0;

        for (const std::size_t s_Index : { std::size_t { 0 }, s_Count / 2, s_Count - 1 }) {
            ZActor* s_Actor = s_Manager->m_activatedActors[s_Index].m_pInterfaceRef;
            bool s_Known = !s_Actor;

            for (const auto& s_Entry : g_Watched)
                s_Known = s_Known || (s_Entry.actor.load() == s_Actor && !s_Entry.destroyed.load());

            if (s_Known || s_Picked == 2)
                continue;

            ActorLifecycle::Watch(s_Actor, "npc " + NameOf(s_Actor) + " " + Pointer(s_Actor));
            ++s_Picked;
        }
    }

    // ZActor's vtable, from an actor the manager has: slot 7 must be Deactivate as its pattern finds it.
    void HookVtable() {
        if (g_VtableDone)
            return;

        const ZActorManager* s_Manager = Globals::ActorManager;

        if (!s_Manager || s_Manager->m_activatedActors.size() == 0)
            return;

        ZActor* s_Actor = s_Manager->m_activatedActors[0].m_pInterfaceRef;

        if (!s_Actor)
            return;

        g_VtableDone = true;
        void** s_Table = *reinterpret_cast<void***>(s_Actor);
        const auto s_Deactivate = CrashGuards::FindAll(c_DeactivatePattern);
        MEMORY_BASIC_INFORMATION s_Info {};

        if (!InModule(s_Table) || !VirtualQuery(s_Table, &s_Info, sizeof(s_Info)) || s_Info.State != MEM_COMMIT ||
            reinterpret_cast<uintptr_t>(s_Table + 8) > reinterpret_cast<uintptr_t>(s_Info.BaseAddress) + s_Info.RegionSize ||
            s_Deactivate.size() != 1 || s_Table[7] != reinterpret_cast<void*>(s_Deactivate.front()) || !InModule(s_Table[0]) || !InModule(s_Table[6])) {
            ActorLifecycle::Mark("ZActor hooks: not installed (its vtable doesn't look as expected in this build)", false);
            return;
        }

        g_Activate = reinterpret_cast<ActivateFn>(s_Table[6]);
        g_Deactivate = reinterpret_cast<ActivateFn>(s_Table[7]);
        g_Destroy = reinterpret_cast<DestroyFn>(s_Table[0]);
        const bool s_Ok = PatchSlot(&s_Table[6], reinterpret_cast<void*>(&OnActivate)) && PatchSlot(&s_Table[7], reinterpret_cast<void*>(&OnDeactivate)) &&
            PatchSlot(&s_Table[0], reinterpret_cast<void*>(&OnDestroy));
        g_Vtable = s_Table;
        ActorLifecycle::Mark(std::string("ZActor hooks (Activate, Deactivate, destructor): ") + (s_Ok ? "on" : "could not be written") + ", vtable HITMAN3+0x" +
                [&] {
                    char s_Rva[24];
                    std::snprintf(s_Rva, sizeof(s_Rva), "%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(s_Table) - g_ModuleBase));
                    return std::string(s_Rva);
                }(),
            false);
    }
}

std::string ActorLifecycle::Install(const std::string& p_Path, const std::string& p_Header) {
    if (g_Installed)
        return "already on";

    const auto s_Module = GetModuleHandleW(nullptr);
    const auto* s_Dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(s_Module);
    const auto* s_Nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(s_Module) + s_Dos->e_lfanew);
    g_ModuleBase = reinterpret_cast<uintptr_t>(s_Module);
    g_ModuleSize = s_Nt->OptionalHeader.SizeOfImage;
    QueryPerformanceFrequency(&g_Frequency);
    QueryPerformanceCounter(&g_Start);

    if (!g_Ring)
        g_Ring = new LifecycleTrace::Ring(std::size_t { 1 } << 16);

    g_Report = std::make_unique<LifecycleTrace::Report>(LifecycleTrace::Module { g_ModuleBase, g_ModuleSize, "HITMAN3" });
    g_Path = p_Path;

    // The last session's file is kept beside the new one.
    std::error_code s_Error;
    const std::filesystem::path s_Path(p_Path);
    std::filesystem::rename(s_Path, s_Path.parent_path() / (s_Path.stem().string() + "-previous" + s_Path.extension().string()), s_Error);

    constexpr std::size_t c_StubPageSize = 4096;
    auto* const s_Stubs = static_cast<uint8_t*>(VirtualAlloc(nullptr, c_StubPageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!s_Stubs)
        return "off (no memory for the probes)";

    std::array<std::vector<uint8_t>, std::size(g_Probes)> s_EntryPatches;
    std::string s_On;
    std::size_t s_Offset = 0;

    for (std::size_t i = 0; i < std::size(g_Probes); ++i) {
        auto& s_Probe = g_Probes[i];
        const auto s_Sites = CrashGuards::FindAll(s_Probe.pattern);

        if (s_Sites.size() != 1) {
            s_On += std::string(s_On.empty() ? "" : ", ") + s_Probe.name + " not found";
            continue;
        }

        const uintptr_t s_At = s_Sites.front();

        if (s_Probe.site == c_Enabled)
            g_FlagsOffset = U32(s_At + 14);
        else if (s_Probe.site == c_Drain)
            g_OutgoingOffset = U32(s_At + 22);
        else if (s_Probe.site == c_RenderRelease)
            g_RenderIndexOffset = U32(s_At + 28);

        const std::span<const uint8_t> s_Displaced(reinterpret_cast<const uint8_t*>(s_At), s_Probe.length);
        const auto s_Stub = ProbeCode::BuildEntryProbe(s_Probe.site, &OnProbe, s_Displaced, s_At + s_Probe.length);
        if (s_Stub.empty() || s_Offset + s_Stub.size() > c_StubPageSize) {
            s_On += std::string(s_On.empty() ? "" : ", ") + s_Probe.name + " not built";
            continue;
        }

        std::memcpy(s_Stubs + s_Offset, s_Stub.data(), s_Stub.size());
        s_EntryPatches[i] = ProbeCode::BuildSiteJump(reinterpret_cast<uint64_t>(s_Stubs + s_Offset), s_Probe.length);
        s_Probe.at = s_At;
        s_Probe.original.assign(s_Displaced.begin(), s_Displaced.end());
        s_Offset += (s_Stub.size() + 15) & ~std::size_t { 15 };
    }

    // The render thread can reach a patched function immediately. Publish entry jumps only
    // after their destinations are executable, and never rewrite a previously published page.
    DWORD s_StubProtection = 0;
    if (!VirtualProtect(s_Stubs, c_StubPageSize, PAGE_EXECUTE_READ, &s_StubProtection)) {
        VirtualFree(s_Stubs, 0, MEM_RELEASE);
        return "off (the probe code could not be made executable)";
    }
    FlushInstructionCache(GetCurrentProcess(), s_Stubs, c_StubPageSize);

    g_Installed = true;
    for (std::size_t i = 0; i < std::size(g_Probes); ++i) {
        auto& s_Probe = g_Probes[i];
        if (s_EntryPatches[i].empty())
            continue;
        s_Probe.applied = WriteCode(s_Probe.at, s_EntryPatches[i]);
        char s_Rva[64];
        std::snprintf(s_Rva, sizeof(s_Rva), " %s (+0x%llx)", s_Probe.applied ? "on" : "not written", static_cast<unsigned long long>(s_Probe.at - g_ModuleBase));
        s_On += std::string(s_On.empty() ? "" : ", ") + s_Probe.name + s_Rva;
    }

    s_On += "; ZActor hooks once an actor exists";

    if (std::ofstream s_File(g_Path, std::ios::trunc | std::ios::binary); s_File)
        s_File << "HITMAN Co-op actor lifecycle trace. " << p_Header << "\nprobes: " << s_On << "\n";

    g_Stop = false;
    g_Writer = std::thread(Write);
    return s_On;
}

void ActorLifecycle::Uninstall() {
    if (!g_Installed)
        return;

    for (auto& s_Probe : g_Probes)
        if (s_Probe.applied && WriteCode(s_Probe.at, s_Probe.original))
            s_Probe.applied = false;

    if (g_Vtable) {
        PatchSlot(&g_Vtable[6], reinterpret_cast<void*>(g_Activate));
        PatchSlot(&g_Vtable[7], reinterpret_cast<void*>(g_Deactivate));
        PatchSlot(&g_Vtable[0], reinterpret_cast<void*>(g_Destroy));
        g_Vtable = nullptr;
    }

    Mark("trace stopped", false);
    g_Stop = true;

    if (g_Writer.joinable())
        g_Writer.join();

    Flush();
    g_Installed = false;
    // The stubs and the ring stay: another thread may still be running through a probe.
}

bool ActorLifecycle::Installed() {
    return g_Installed;
}

void ActorLifecycle::Watch(void* p_Actor, const std::string& p_Label) {
    if (!g_Installed || !p_Actor)
        return;

    Watched& s_Entry = g_Watched[g_WatchedNext++ % c_MaxWatched];
    s_Entry.actor = nullptr;
    s_Entry.label = p_Label;
    s_Entry.destroyed = false;
    s_Entry.actor = p_Actor;

    {
        std::lock_guard s_Lock(g_ReportMutex);
        g_Report->Watch(p_Actor, p_Label);
    }

    Mark("watching " + p_Label + " (runtime id " + std::to_string(RuntimeId(p_Actor)) + ")", false);
}

void ActorLifecycle::Mark(const std::string& p_Text, bool p_Snapshot) {
    if (!g_Installed)
        return;

    Record(Kind::Text, nullptr, static_cast<int64_t>(AddText(p_Snapshot ? p_Text + Snapshot() : p_Text)), 0, 0);
}

void ActorLifecycle::OnDelete(void* p_Actor, const void* p_Entity) {
    if (g_Installed)
        Record(Kind::Delete, p_Actor ? p_Actor : p_Entity, 0, 0, 0);
}

void ActorLifecycle::Poll(bool p_InMission, int p_LevelState) {
    if (!g_Installed)
        return;

    HookVtable();

    if (g_AfterClear) {
        g_AfterClear = false;
        Mark("first frame after the clear", true);
    }

    if (p_LevelState != g_LastLevel) {
        g_LastLevel = p_LevelState;
        Mark("level state " + std::to_string(p_LevelState), true);
    }

    if (p_InMission && !g_LastInMission) {
        PickWitnesses();
        Mark("in the mission", true);
    }

    g_LastInMission = p_InMission;
}

void ActorLifecycle::NoteClear() {
    g_AfterClear = true;
}

#else // the 3.240 SDK: not available

std::string ActorLifecycle::Install(const std::string&, const std::string&) { return "not in this build"; }
void ActorLifecycle::Uninstall() {}
bool ActorLifecycle::Installed() { return false; }
void ActorLifecycle::Watch(void*, const std::string&) {}
void ActorLifecycle::Mark(const std::string&, bool) {}
void ActorLifecycle::OnDelete(void*, const void*) {}
void ActorLifecycle::Poll(bool, int) {}
void ActorLifecycle::NoteClear() {}

#endif
