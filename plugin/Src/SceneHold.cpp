#include "SceneHold.h"

#include <Windows.h>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_set>

namespace {

// Up to three more arguments than the object: enough for a condition and its value, whichever
// order the game passes them in. Only whole-number registers are carried on.
using Method = uintptr_t (*)(void*, uintptr_t, uintptr_t, uintptr_t);

std::mutex g_Mutex;
void** g_Slot = nullptr;
Method g_Original = nullptr;
std::unordered_set<const void*> g_Held;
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

uintptr_t Hook(void* p_Listener, uintptr_t p_A, uintptr_t p_B, uintptr_t p_C) {
    bool s_Withheld = false;
    Method s_Original = nullptr;
    {
        std::lock_guard s_Lock(g_Mutex);
        s_Original = g_Original;
        s_Withheld = g_AnyHeld.load(std::memory_order_relaxed) && g_Held.contains(p_Listener);
        g_Calls.push_back({ p_Listener, p_A, p_B, p_C, s_Withheld });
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
        Exchange(g_Slot, reinterpret_cast<void*>(&Hook), reinterpret_cast<void*>(g_Original));
        g_Slot = nullptr;
        g_Original = nullptr;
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
        g_Held.insert(p_Interface);
    else
        g_Held.erase(p_Interface);
    g_AnyHeld.store(!g_Held.empty(), std::memory_order_relaxed);
}

void SceneHold::ClearScene() {
    std::lock_guard s_Lock(g_Mutex);
    g_Held.clear();
    g_AnyHeld.store(false, std::memory_order_relaxed);
    g_Calls.clear();
}

size_t SceneHold::Recent(Call* p_Out, size_t p_Count) {
    std::lock_guard s_Lock(g_Mutex);
    const size_t s_Count = std::min(p_Count, g_Calls.size());
    for (size_t i = 0; i < s_Count; ++i)
        p_Out[i] = g_Calls[g_Calls.size() - s_Count + i];
    return s_Count;
}
