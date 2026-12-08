#include "MissionPresence.h"

#include <Windows.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

namespace {

using Getter = bool (*)(const void*);

struct Binding {
    void** slot = nullptr;
    Getter original = nullptr;
};

Binding g_Volume;
Binding g_Value;
std::shared_mutex g_Mutex;
std::unordered_set<const void*> g_PeerTrue;
std::unordered_map<const void*, const void*> g_Outputs;
std::atomic<bool> g_AnyPeer = false;

bool PeerTrue(const void* p_Condition) {
    if (!g_AnyPeer.load(std::memory_order_relaxed))
        return false;
    std::shared_lock s_Lock(g_Mutex);
    return g_PeerTrue.contains(p_Condition);
}

bool Volume(const void* p_Condition) { return PeerTrue(p_Condition) || g_Volume.original(p_Condition); }
bool Value(const void* p_Condition) { return PeerTrue(p_Condition) || g_Value.original(p_Condition); }

bool Exchange(void** p_Slot, void* p_Expected, void* p_Replacement) {
    DWORD s_Old = 0;
    if (!VirtualProtect(p_Slot, sizeof(*p_Slot), PAGE_READWRITE, &s_Old))
        return false;
    const bool s_Replaced = InterlockedCompareExchangePointer(p_Slot, p_Replacement, p_Expected) == p_Expected;
    VirtualProtect(p_Slot, sizeof(*p_Slot), s_Old, &s_Old);
    return s_Replaced;
}

bool StockGetter(const void* p_Address, MissionPresence::Kind p_Kind) {
    MEMORY_BASIC_INFORMATION s_Memory {};
    if (!VirtualQuery(p_Address, &s_Memory, sizeof(s_Memory)) ||
        s_Memory.AllocationBase != GetModuleHandleW(nullptr) || s_Memory.State != MEM_COMMIT ||
        !(s_Memory.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return false;

    const auto* s_Code = static_cast<const uint8_t*>(p_Address);
    const uintptr_t s_End = reinterpret_cast<uintptr_t>(s_Memory.BaseAddress) + s_Memory.RegionSize;
    if (p_Kind == MissionPresence::Kind::Volume) {
        // movzx eax,[rcx+flags]; shr al,1; and al,1; ret
        constexpr uint8_t c_Suffix[] { 0xD0, 0xE8, 0x24, 0x01, 0xC3 };
        return reinterpret_cast<uintptr_t>(s_Code) + 12 <= s_End &&
            s_Code[0] == 0x0F && s_Code[1] == 0xB6 && s_Code[2] == 0x81 &&
            std::memcmp(s_Code + 7, c_Suffix, sizeof(c_Suffix)) == 0;
    }

    return reinterpret_cast<uintptr_t>(s_Code) + 5 <= s_End &&
        s_Code[0] == 0x0F && s_Code[1] == 0xB6 && s_Code[2] == 0x41 && s_Code[4] == 0xC3;
}

}

bool MissionPresence::Register(void* p_Condition, Kind p_Kind) {
    if (!p_Condition)
        return false;

    // IBoolCondition's first method follows the five IComponentInterface methods.
    auto** s_Slot = *static_cast<void***>(p_Condition) + 5;
    auto& s_Binding = p_Kind == Kind::Volume ? g_Volume : g_Value;
    const auto s_Hook = p_Kind == Kind::Volume ? &Volume : &Value;

    if (s_Binding.slot)
        return s_Binding.slot == s_Slot && *s_Slot == reinterpret_cast<void*>(s_Hook);

    void* s_Stock = *s_Slot;
    if (!StockGetter(s_Stock, p_Kind))
        return false;

    s_Binding.original = reinterpret_cast<Getter>(s_Stock);
    if (!Exchange(s_Slot, s_Stock, reinterpret_cast<void*>(s_Hook)))
        return false;
    s_Binding.slot = s_Slot;
    return true;
}

bool MissionPresence::ReadLocal(const void* p_Condition, Kind p_Kind) {
    const auto& s_Binding = p_Kind == Kind::Volume ? g_Volume : g_Value;
    return s_Binding.original && s_Binding.original(p_Condition);
}

void MissionPresence::RegisterOutput(const void* p_Object, const void* p_Condition) {
    std::unique_lock s_Lock(g_Mutex);
    g_Outputs.insert_or_assign(p_Object, p_Condition);
}

bool MissionPresence::SuppressFalse(const void* p_Object) {
    if (!g_AnyPeer.load(std::memory_order_relaxed))
        return false;
    std::shared_lock s_Lock(g_Mutex);
    const auto s_It = g_Outputs.find(p_Object);
    return s_It != g_Outputs.end() && g_PeerTrue.contains(s_It->second);
}

void MissionPresence::SetPeer(const void* p_Condition, bool p_Active) {
    std::unique_lock s_Lock(g_Mutex);
    if (p_Active)
        g_PeerTrue.insert(p_Condition);
    else
        g_PeerTrue.erase(p_Condition);
    g_AnyPeer.store(!g_PeerTrue.empty(), std::memory_order_relaxed);
}

void MissionPresence::ClearPeers() {
    std::unique_lock s_Lock(g_Mutex);
    g_PeerTrue.clear();
    g_AnyPeer.store(false, std::memory_order_relaxed);
}

void MissionPresence::ClearScene() {
    std::unique_lock s_Lock(g_Mutex);
    g_Outputs.clear();
    g_PeerTrue.clear();
    g_AnyPeer.store(false, std::memory_order_relaxed);
}

void MissionPresence::Uninstall() {
    ClearScene();
    if (g_Volume.slot)
        Exchange(g_Volume.slot, reinterpret_cast<void*>(&Volume), reinterpret_cast<void*>(g_Volume.original));
    if (g_Value.slot)
        Exchange(g_Value.slot, reinterpret_cast<void*>(&Value), reinterpret_cast<void*>(g_Value.original));
}
