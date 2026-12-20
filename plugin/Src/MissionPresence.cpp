#include "MissionPresence.h"

#include <Windows.h>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using Getter = bool (*)(const void*);

struct Binding {
    void** slot = nullptr;
    Getter original = nullptr;
};

using Kind = MissionPresence::Kind;
std::array<Binding, static_cast<size_t>(Kind::Count)> g_Bindings;
std::shared_mutex g_Mutex;
std::unordered_set<const void*> g_PeerTrue;
std::unordered_map<const void*, const void*> g_Outputs;
struct OccupancyWire { const void* value; unsigned edges; };
std::unordered_map<const void*, std::vector<OccupancyWire>> g_OccupancySources;
std::unordered_map<const void*, std::optional<bool>> g_Occupancy;
std::atomic<bool> g_AnyPeer = false;
std::unordered_map<const void*, bool> g_Forced;
std::atomic<bool> g_AnyForced = false;

bool PeerTrue(const void* p_Condition) {
    if (!g_AnyPeer.load(std::memory_order_relaxed))
        return false;
    std::shared_lock s_Lock(g_Mutex);
    return g_PeerTrue.contains(p_Condition);
}

template<Kind K>
bool Observe(const void* p_Condition) {
    if (g_AnyForced.load(std::memory_order_relaxed)) {
        std::shared_lock s_Lock(g_Mutex);
        if (const auto s_It = g_Forced.find(p_Condition); s_It != g_Forced.end())
            return s_It->second;
    }
    return PeerTrue(p_Condition) || g_Bindings[static_cast<size_t>(K)].original(p_Condition);
}

constexpr std::array<Getter, g_Bindings.size()> c_Hooks {
    &Observe<Kind::Volume>, &Observe<Kind::HeroKeyword>, &Observe<Kind::DelayedVolume>, &Observe<Kind::StoryGate>,
    &Observe<Kind::Probe>
};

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
    auto& s_Binding = g_Bindings[static_cast<size_t>(p_Kind)];
    const auto s_Hook = c_Hooks[static_cast<size_t>(p_Kind)];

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

// A condition's answer, asked the way the game asks (the same method the hooks replace). For the
// test channel's probe.
bool MissionPresence::Evaluate(void* p_Condition) noexcept {
    if (!p_Condition)
        return false;
    __try {
        const auto s_Get = reinterpret_cast<Getter>((*static_cast<void***>(p_Condition))[5]);
        return s_Get && s_Get(p_Condition);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool MissionPresence::ReadLocal(const void* p_Condition, Kind p_Kind) {
    const auto& s_Binding = g_Bindings[static_cast<size_t>(p_Kind)];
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

void MissionPresence::RegisterOccupancy(const void* p_Source, const void* p_Value, unsigned p_Edges) {
    std::unique_lock s_Lock(g_Mutex);
    g_OccupancySources[p_Source].push_back({ p_Value, p_Edges });
    g_Occupancy.try_emplace(p_Value);
}

void MissionPresence::NoteOccupancy(const void* p_Source, unsigned p_Edge) {
    std::unique_lock s_Lock(g_Mutex);
    if (const auto it = g_OccupancySources.find(p_Source); it != g_OccupancySources.end())
        for (const auto& wire : it->second)
            if (wire.edges & p_Edge)
                g_Occupancy.at(wire.value) = (p_Edge & 5) != 0;
}

bool MissionPresence::LocalWrite(const void* p_Value, bool p_Active) {
    if (!g_AnyPeer.load(std::memory_order_relaxed))
        return false;
    std::unique_lock s_Lock(g_Mutex);
    const auto it = g_Occupancy.find(p_Value);
    if (it == g_Occupancy.end())
        return false;
    it->second = p_Active;
    return !p_Active && g_PeerTrue.contains(p_Value);
}

std::optional<bool> MissionPresence::TakeOccupancy(const void* p_Value) {
    std::unique_lock s_Lock(g_Mutex);
    auto& edge = g_Occupancy.at(p_Value);
    const auto result = edge;
    edge.reset();
    return result;
}

void MissionPresence::SetPeer(const void* p_Condition, bool p_Active) {
    std::unique_lock s_Lock(g_Mutex);
    if (p_Active)
        g_PeerTrue.insert(p_Condition);
    else
        g_PeerTrue.erase(p_Condition);
    g_AnyPeer.store(!g_PeerTrue.empty(), std::memory_order_relaxed);
}

void MissionPresence::Force(const void* p_Condition, int p_Value) {
    std::unique_lock s_Lock(g_Mutex);
    if (p_Value < 0)
        g_Forced.erase(p_Condition);
    else
        g_Forced.insert_or_assign(p_Condition, p_Value != 0);
    g_AnyForced.store(!g_Forced.empty(), std::memory_order_relaxed);
}

bool MissionPresence::Hooked(const void* p_Condition) {
    if (!p_Condition)
        return false;
    const void* s_Getter = (*static_cast<void* const* const*>(p_Condition))[5];
    for (const auto s_Hook : c_Hooks)
        if (s_Getter == reinterpret_cast<const void*>(s_Hook))
            return true;
    return false;
}

void MissionPresence::Release(Kind p_Kind) {
    auto& s_Binding = g_Bindings[static_cast<size_t>(p_Kind)];
    if (!s_Binding.slot)
        return;
    Exchange(s_Binding.slot, reinterpret_cast<void*>(c_Hooks[static_cast<size_t>(p_Kind)]), reinterpret_cast<void*>(s_Binding.original));
    // original stays: a call already past the table may still be on its way to it.
    s_Binding.slot = nullptr;
}

size_t MissionPresence::GetterCode(const void* p_Condition, uint8_t* p_Out, size_t p_Size) noexcept {
    __try {
        const auto* s_Code = static_cast<const uint8_t*>((*static_cast<void* const* const*>(p_Condition))[5]);
        for (size_t i = 0; i < p_Size; ++i)
            p_Out[i] = s_Code[i];
        return p_Size;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void MissionPresence::ClearPeers() {
    std::unique_lock s_Lock(g_Mutex);
    g_PeerTrue.clear();
    g_AnyPeer.store(false, std::memory_order_relaxed);
}

void MissionPresence::ClearScene() {
    std::unique_lock s_Lock(g_Mutex);
    g_Occupancy.clear();
    g_OccupancySources.clear();
    g_Outputs.clear();
    g_PeerTrue.clear();
    g_AnyPeer.store(false, std::memory_order_relaxed);
    g_Forced.clear();
    g_AnyForced.store(false, std::memory_order_relaxed);
    s_Lock.unlock();
    // The probe's class with it, so the mod's own hooks can take that class in a later mission.
    Release(Kind::Probe);
}

void MissionPresence::Uninstall() {
    ClearScene();
    for (size_t i = 0; i < g_Bindings.size(); ++i)
        if (const auto& s_Binding = g_Bindings[i]; s_Binding.slot)
            Exchange(s_Binding.slot, reinterpret_cast<void*>(c_Hooks[i]), reinterpret_cast<void*>(s_Binding.original));
}
