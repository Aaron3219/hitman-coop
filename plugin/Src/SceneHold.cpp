#include "SceneHold.h"

#include <Windows.h>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <algorithm>
#include <unordered_map>
#include <vector>

namespace {

// Up to three more arguments than the object: enough for a condition and its value, whichever
// order the game passes them in. Only whole-number registers are carried on.
using Method = uintptr_t (*)(void*, uintptr_t, uintptr_t, uintptr_t);

std::mutex g_Mutex;
void** g_Slot = nullptr;
Method g_Original = nullptr;
// A held listener, with the latest call withheld per condition, oldest change first.
std::unordered_map<const void*, std::vector<SceneHold::Call>> g_Held;
std::atomic<bool> g_AnyHeld = false;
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
    bool s_Withheld = false;
    Method s_Original = nullptr;
    SceneHold::Call s_Call { p_Listener, p_A, p_B, p_C, false };
    if (g_AnyHeld.load(std::memory_order_relaxed))
        s_Call.copied = CopyPointed(p_A, s_Call.pointed, sizeof(s_Call.pointed));
    {
        std::lock_guard s_Lock(g_Mutex);
        s_Original = g_Original;
        const auto s_Held = g_AnyHeld.load(std::memory_order_relaxed) ? g_Held.find(p_Listener) : g_Held.end();
        s_Withheld = s_Held != g_Held.end();
        s_Call.withheld = s_Withheld;
        if (s_Withheld) {
            auto& s_Kept = s_Held->second;
            std::erase_if(s_Kept, [&](const SceneHold::Call& p_Call) { return SameCondition(p_Call, s_Call); });
            s_Kept.push_back(s_Call);
        }
        g_Calls.push_back(s_Call);
        if (g_Calls.size() > c_KeptCalls)
            g_Calls.pop_front();
    }
    return s_Withheld || !s_Original ? 0 : s_Original(p_Listener, p_A, p_B, p_C);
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
    if (g_Slot == s_Slot)
        return true;
    if (g_Slot) {
        // What was held was held by the other method: it is let go of, unreplayed.
        Exchange(g_Slot, reinterpret_cast<void*>(&Hook), reinterpret_cast<void*>(g_Original));
        g_Slot = nullptr;
        g_Original = nullptr;
        g_Held.clear();
        g_AnyHeld.store(false, std::memory_order_relaxed);
        g_Calls.clear();
    }
    void* s_Stock = *s_Slot;
    if (!InGame(s_Stock))
        return false;
    g_Original = reinterpret_cast<Method>(s_Stock);
    if (!Exchange(s_Slot, s_Stock, reinterpret_cast<void*>(&Hook))) {
        g_Original = nullptr;
        return false;
    }
    g_Slot = s_Slot;
    return true;
}

void SceneHold::Uninstall() {
    std::lock_guard s_Lock(g_Mutex);
    if (g_Slot)
        Exchange(g_Slot, reinterpret_cast<void*>(&Hook), reinterpret_cast<void*>(g_Original));
    g_Slot = nullptr;
    g_Original = nullptr;
    g_Held.clear();
    g_AnyHeld.store(false, std::memory_order_relaxed);
}

void SceneHold::Hold(const void* p_Interface, bool p_Held) {
    std::lock_guard s_Lock(g_Mutex);
    if (p_Held)
        g_Held.try_emplace(p_Interface);
    else
        g_Held.erase(p_Interface);
    g_AnyHeld.store(!g_Held.empty(), std::memory_order_relaxed);
}

int SceneHold::Replay(void* p_Interface) {
    std::vector<Call> s_Kept;
    Method s_Original = nullptr;
    {
        std::lock_guard s_Lock(g_Mutex);
        const auto s_Held = g_Held.find(p_Interface);
        if (s_Held == g_Held.end())
            return -1;
        s_Kept = std::move(s_Held->second);
        g_Held.erase(s_Held);
        g_AnyHeld.store(!g_Held.empty(), std::memory_order_relaxed);
        s_Original = g_Original;
    }
    if (!s_Original)
        return 0;
    // Outside the lock: the method may start a scene, whose own conditions call back in here.
    for (Call& s_Call : s_Kept)
        s_Original(p_Interface, s_Call.copied ? reinterpret_cast<uintptr_t>(s_Call.pointed) : s_Call.a, s_Call.b, s_Call.c);
    return static_cast<int>(s_Kept.size());
}

bool SceneHold::Tell(void* p_Interface, const void* p_ConditionEntity, const void* p_ConditionInterface, bool p_Value) {
    Method s_Original = nullptr;
    {
        std::lock_guard s_Lock(g_Mutex);
        s_Original = g_Original;
    }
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
    // The detour comes out with the scene: the class it was put on may not be met again.
    Uninstall();
    std::lock_guard s_Lock(g_Mutex);
    g_Calls.clear();
}

size_t SceneHold::Recent(Call* p_Out, size_t p_Count) {
    std::lock_guard s_Lock(g_Mutex);
    const size_t s_Count = std::min(p_Count, g_Calls.size());
    for (size_t i = 0; i < s_Count; ++i)
        p_Out[i] = g_Calls[g_Calls.size() - s_Count + i];
    return s_Count;
}
