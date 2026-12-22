#include "SceneHold.h"
#include "SceneHoldCode.h"
#include "ActorMotionCode.h"
#include "CrashGuards.h"

#include <Windows.h>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <algorithm>
#include <cstdio>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

// Up to three more arguments than the object: enough for a condition and its value, whichever
// order the game passes them in. Only whole-number registers are carried on.
using Method = uintptr_t (*)(void*, uintptr_t, uintptr_t, uintptr_t);

std::recursive_mutex g_Mutex;
void** g_Slot = nullptr;
void** g_SceneSlot = nullptr; // the controllers' entry, found at startup: kept across scene changes
size_t g_SlotIndex = 0;       // the hooked entry's index in its table: a listener's table is g_Slot - this
std::atomic<Method> g_Original = nullptr;
// A held listener, with the latest call withheld per condition, oldest change first.
std::unordered_map<const void*, std::vector<SceneHold::Call>> g_Held;
std::atomic<bool> g_AnyHeld = false;
// Holding everything (HoldAll), and the listeners let go since the scene started. Between a scene
// clear and the deletion of its entities nothing is held: what the teardown tells is let through.
std::atomic<bool> g_HoldAll = false;
std::atomic<bool> g_Between = false;
std::unordered_set<const void*> g_Released;
// The latest calls, for probe calls: only kept once the probe hooked a method by hand.
std::atomic<bool> g_Recording = false;
std::deque<SceneHold::Call> g_Calls;
constexpr size_t c_KeptCalls = 64;

bool InGame(const void* p_Address) {
    MEMORY_BASIC_INFORMATION s_Memory {};
    return VirtualQuery(p_Address, &s_Memory, sizeof(s_Memory)) && s_Memory.AllocationBase == GetModuleHandleW(nullptr) &&
        s_Memory.State == MEM_COMMIT && (s_Memory.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
}

bool Exchange(void** p_Slot, void* p_Expected, void* p_Replacement) {
    DWORD s_Old = 0;
    if (!VirtualProtect(p_Slot, sizeof(*p_Slot), PAGE_READWRITE, &s_Old))
        return false;
    const bool s_Replaced = InterlockedCompareExchangePointer(p_Slot, p_Replacement, p_Expected) == p_Expected;
    VirtualProtect(p_Slot, sizeof(*p_Slot), s_Old, &s_Old);
    return s_Replaced;
}

// The first argument may or may not be a readable address.
bool CopyPointed(uintptr_t p_Address, uint64_t* p_Out, size_t p_Bytes) noexcept {
    __try {
        std::memcpy(p_Out, reinterpret_cast<const void*>(p_Address), p_Bytes);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Two withheld calls are about the same condition when the reference they carry is the same
// (its first two words: the entity and the interface), or the bare argument where none was read.
bool SameCondition(const SceneHold::Call& p_A, const SceneHold::Call& p_B) {
    if (p_A.copied != p_B.copied)
        return false;
    return p_A.copied ? p_A.pointed[0] == p_B.pointed[0] && p_A.pointed[1] == p_B.pointed[1] : p_A.a == p_B.a;
}

uintptr_t Hook(void* p_Listener, uintptr_t p_A, uintptr_t p_B, uintptr_t p_C) {
    const bool s_HoldAll = g_HoldAll.load(std::memory_order_relaxed) && !g_Between.load(std::memory_order_relaxed);
    const bool s_MayHold = s_HoldAll || g_AnyHeld.load(std::memory_order_relaxed);
    // Nothing held and nothing recorded: straight on to the game's method, without the lock.
    if (!s_MayHold && !g_Recording.load(std::memory_order_relaxed)) {
        const Method s_Original = g_Original.load(std::memory_order_acquire);
        return s_Original ? s_Original(p_Listener, p_A, p_B, p_C) : 0;
    }
    bool s_Withheld = false;
    Method s_Original = nullptr;
    SceneHold::Call s_Call { p_Listener, p_A, p_B, p_C, false };
    if (s_MayHold)
        s_Call.copied = CopyPointed(p_A, s_Call.pointed, sizeof(s_Call.pointed));
    {
        std::lock_guard s_Lock(g_Mutex);
        s_Original = g_Original.load(std::memory_order_relaxed);
        auto s_Held = g_Held.find(p_Listener);
        if (s_Held == g_Held.end() && s_HoldAll && !g_Released.contains(p_Listener)) {
            s_Held = g_Held.try_emplace(p_Listener).first;
            g_AnyHeld.store(true, std::memory_order_relaxed);
        }
        s_Withheld = s_Held != g_Held.end();
        s_Call.withheld = s_Withheld;
        if (s_Withheld) {
            auto& s_Kept = s_Held->second;
            std::erase_if(s_Kept, [&](const SceneHold::Call& p_Call) { return SameCondition(p_Call, s_Call); });
            s_Kept.push_back(s_Call);
        }
        if (g_Recording.load(std::memory_order_relaxed)) {
            g_Calls.push_back(s_Call);
            if (g_Calls.size() > c_KeptCalls)
                g_Calls.pop_front();
        }
    }
    return s_Withheld || !s_Original ? 0 : s_Original(p_Listener, p_A, p_B, p_C);
}

// Takes the hook out of whatever entry it is in. Under the lock.
void Restore() {
    if (g_Slot)
        Exchange(g_Slot, reinterpret_cast<void*>(&Hook), reinterpret_cast<void*>(g_Original.load()));
    g_Slot = nullptr;
    g_Original = nullptr;
}

// Frees every listener. Under the lock.
void ForgetHeld() {
    g_Held.clear();
    g_Released.clear();
    g_AnyHeld.store(false, std::memory_order_relaxed);
    g_Calls.clear();
}

// Routes one table entry through the hook. One entry at a time: the hook calls g_Original, which
// is that entry's method, so the entry never changes while the controllers' one found at startup
// is in (a call already inside the hook would reach another class's method). Without it, the probe
// may move the hook to another entry; what was held under the old one is let go of, unreplayed.
// Under the lock.
bool InstallSlot(void** p_Slot, size_t p_Index) {
    if (g_Slot == p_Slot)
        return true;
    if (g_SceneSlot && p_Slot != g_SceneSlot)
        return false;
    void* s_Stock = *p_Slot;
    if (!InGame(s_Stock))
        return false;
    if (g_Slot) {
        Restore();
        ForgetHeld();
        g_HoldAll = false;
    }
    g_Original = reinterpret_cast<Method>(s_Stock);
    if (!Exchange(p_Slot, s_Stock, reinterpret_cast<void*>(&Hook))) {
        g_Original = nullptr;
        return false;
    }
    g_Slot = p_Slot;
    g_SlotIndex = p_Index;
    return true;
}

// Whether a kept listener is still an object of the hooked class: its table is the one the hooked
// entry is in. A listener freed with its scene, or its memory taken by another object, is not.
bool StillListener(const void* p_Listener) noexcept {
    __try {
        return g_Slot && *static_cast<void** const*>(p_Listener) == g_Slot - g_SlotIndex;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The game image's read-only data, where its method tables are.
std::span<const uint8_t> ReadOnlyData() {
    const auto* s_Base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
    const auto* s_Dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(s_Base);
    const auto* s_Nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(s_Base + s_Dos->e_lfanew);
    const IMAGE_SECTION_HEADER* s_Section = IMAGE_FIRST_SECTION(s_Nt);
    for (WORD i = 0; i < s_Nt->FileHeader.NumberOfSections; ++i, ++s_Section)
        if (std::memcmp(s_Section->Name, ".rdata", 6) == 0)
            return { s_Base + s_Section->VirtualAddress, s_Section->Misc.VirtualSize };
    return {};
}

}

size_t SceneHold::Table(const void* p_Interface, Slot* p_Out, size_t p_Count) noexcept {
    __try {
        const auto* s_Table = *static_cast<void* const* const*>(p_Interface);
        const auto s_Base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        for (size_t i = 0; i < p_Count; ++i) {
            const void* s_Method = s_Table[i];
            p_Out[i].inGame = InGame(s_Method);
            p_Out[i].offset = reinterpret_cast<uintptr_t>(s_Method) - s_Base;
            if (p_Out[i].inGame)
                std::memcpy(p_Out[i].code, s_Method, sizeof(p_Out[i].code));
        }
        return p_Count;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool SceneHold::Install(void* p_Interface, size_t p_Slot) {
    if (!p_Interface)
        return false;
    void** s_Slot = *static_cast<void***>(p_Interface) + p_Slot;
    std::lock_guard s_Lock(g_Mutex);
    if (!InstallSlot(s_Slot, p_Slot))
        return false;
    g_Recording = true;
    return true;
}

bool SceneHold::InstallScenes(void** p_Slot) {
    std::lock_guard s_Lock(g_Mutex);
    if (!p_Slot || !InstallSlot(p_Slot, SceneHoldCode::c_ListenerSlot))
        return false;
    g_SceneSlot = p_Slot;
    return true;
}

std::string SceneHold::InstallForScenes() {
    const auto s_Found = CrashGuards::FindAll(SceneHoldCode::c_ControllerListenerPattern);
    if (s_Found.size() != 1)
        return "off: the scene controllers' method was found " + std::to_string(s_Found.size()) + " times in this game build";
    const auto s_Data = ReadOnlyData();
    const auto s_Entries = SceneHoldCode::FindPointers(s_Data, s_Found[0]);
    if (s_Entries.size() != 1)
        return "off: " + std::to_string(s_Entries.size()) + " table entries hold the scene controllers' method";
    auto** s_Slot = reinterpret_cast<void**>(const_cast<uint8_t*>(s_Data.data() + s_Entries[0]));
    if (!InstallScenes(s_Slot))
        return "off: its table entry could not be written";
    char s_Text[48];
    std::snprintf(s_Text, sizeof(s_Text), "on (+0x%llx)",
        static_cast<unsigned long long>(s_Found[0] - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))));
    return s_Text;
}

void SceneHold::Uninstall() {
    std::lock_guard s_Lock(g_Mutex);
    Restore();
    ForgetHeld();
    g_SceneSlot = nullptr;
    g_HoldAll = false;
    g_Recording = false;
}

void SceneHold::Hold(const void* p_Interface, bool p_Held) {
    std::lock_guard s_Lock(g_Mutex);
    if (p_Held) {
        g_Held.try_emplace(p_Interface);
        g_Released.erase(p_Interface);
    }
    else {
        // Let go without a replay: it stays free while holding everything is on.
        g_Held.erase(p_Interface);
        g_Released.insert(p_Interface);
    }
    g_AnyHeld.store(!g_Held.empty(), std::memory_order_relaxed);
}

int SceneHold::Replay(void* p_Interface) {
    // It stays held while its kept calls are replayed, so a call the game makes meanwhile is kept
    // too and replayed after them, in order; it is let go once nothing is left to tell it.
    int s_Made = -1;
    for (;;) {
        std::vector<Call> s_Kept;
        Method s_Original = nullptr;
        {
            std::lock_guard s_Lock(g_Mutex);
            const auto s_Held = g_Held.find(p_Interface);
            if (s_Held == g_Held.end())
                return s_Made;
            s_Made = std::max(s_Made, 0);
            s_Original = g_Original.load();
            if (s_Held->second.empty() || !s_Original || !StillListener(p_Interface)) {
                g_Held.erase(s_Held);
                g_Released.insert(p_Interface);
                g_AnyHeld.store(!g_Held.empty(), std::memory_order_relaxed);
                return s_Made;
            }
            s_Kept = std::move(s_Held->second);
            s_Held->second.clear();
        }
        // Outside the lock: the method may start a scene, whose own conditions call back in here.
        for (Call& s_Call : s_Kept)
            s_Original(p_Interface, s_Call.copied ? reinterpret_cast<uintptr_t>(s_Call.pointed) : s_Call.a, s_Call.b, s_Call.c);
        s_Made += static_cast<int>(s_Kept.size());
    }
}

int SceneHold::ReplayAll() {
    std::vector<const void*> s_Listeners;
    {
        std::lock_guard s_Lock(g_Mutex);
        for (const auto& [s_Listener, s_Kept] : g_Held)
            s_Listeners.push_back(s_Listener);
    }
    for (const void* s_Listener : s_Listeners)
        Replay(const_cast<void*>(s_Listener));
    return static_cast<int>(s_Listeners.size());
}

bool SceneHold::Tell(void* p_Interface, const void* p_ConditionEntity, const void* p_ConditionInterface, bool p_Value) {
    const Method s_Original = g_Original.load();
    if (!s_Original || !p_Interface)
        return false;
    // The game's own calls carried (entity, interface, 0x18) there (E16); the third word is kept as seen.
    uint64_t s_Reference[4] = { reinterpret_cast<uint64_t>(p_ConditionEntity), reinterpret_cast<uint64_t>(p_ConditionInterface), 0x18, 0 };
    s_Original(p_Interface, reinterpret_cast<uintptr_t>(s_Reference), p_Value ? 1 : 0, 0);
    return true;
}

size_t SceneHold::Withheld(const void* p_Interface, Call* p_Out, size_t p_Count) {
    std::lock_guard s_Lock(g_Mutex);
    const auto s_Held = g_Held.find(p_Interface);
    if (s_Held == g_Held.end())
        return 0;
    const size_t s_Count = std::min(p_Count, s_Held->second.size());
    std::copy_n(s_Held->second.begin(), s_Count, p_Out);
    return s_Count;
}

void SceneHold::ClearScene() {
    std::lock_guard s_Lock(g_Mutex);
    // A method hooked by hand comes out with the scene: its class may not be met again. The
    // controllers' entry found at startup stays.
    if (g_Slot && g_Slot != g_SceneSlot)
        Restore();
    g_Recording = false;
    ForgetHeld();
    g_Between = true;
}

void SceneHold::SceneDeleted() {
    std::lock_guard s_Lock(g_Mutex);
    ForgetHeld();
    g_Between = false;
}

void SceneHold::HoldAll(bool p_On) {
    // Only for the controllers' entry: holding every call of a method hooked by hand could stop
    // whatever the game needs it for.
    std::lock_guard s_Lock(g_Mutex);
    g_HoldAll = p_On && g_SceneSlot && g_Slot == g_SceneSlot;
}

bool SceneHold::HoldingAll() {
    return g_HoldAll;
}

SceneHold::Totals SceneHold::Counts() {
    std::lock_guard s_Lock(g_Mutex);
    Totals s_Totals;
    s_Totals.held = g_Held.size();
    for (const auto& [s_Listener, s_Kept] : g_Held)
        s_Totals.withheld += s_Kept.size();
    s_Totals.released = g_Released.size();
    return s_Totals;
}

size_t SceneHold::Recent(Call* p_Out, size_t p_Count) {
    std::lock_guard s_Lock(g_Mutex);
    const size_t s_Count = std::min(p_Count, g_Calls.size());
    for (size_t i = 0; i < s_Count; ++i)
        p_Out[i] = g_Calls[g_Calls.size() - s_Count + i];
    return s_Count;
}
