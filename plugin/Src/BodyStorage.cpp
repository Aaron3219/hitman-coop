#include "BodyStorage.h"

#include "CrashGuards.h"

#include <Windows.h>
#include <cstring>

#include <Glacier/ZActor.h>

namespace {

// The finished dump first puts the actor in the container's two-slot inventory, then
// associates the same container with the actor. Resolve both calls from that path.
constexpr const char* c_FinishDump =
    "48 8B 8B ?? ?? ?? ?? 48 8D 54 24 30 48 89 44 24 38 E8 ?? ?? ?? ?? "
    "48 8B 83 ?? ?? ?? ?? 48 8D 54 24 30 48 8B 4B ?? 48 89 44 24 30 "
    "48 8B 83 ?? ?? ?? ?? 48 89 44 24 38 E8 ?? ?? ?? ??";
constexpr const char* c_Insert =
    "40 53 48 83 EC 30 8B 81 10 01 00 00 48 8B DA 83 F8 02 0F 84 ?? ?? ?? ?? "
    "83 79 7C 04 74 ?? 4C 8D 40 0F 48 8B 02 4D 03 C0 4A 89 04 C1 48 8B 42 08 4A 89 44 C1 08";
constexpr const char* c_Capacity =
    "41 8B 8C 24 84 00 00 00 41 8B 84 24 10 01 00 00 85 C9 74 0A 83 F9 01 75 05 83 F8 02 EB 03 83 F8 01 0F 93 C0";
constexpr uint8_t c_AttachStart[] { 0x40, 0x56, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x89, 0x5C, 0x24, 0x50, 0x48, 0x8B, 0xF2, 0x48, 0x8B, 0xD9 };

struct ContainerRef {
    ZEntityRef entity;
    void* native;
};

using Insert = void (*)(void*, TEntityRef<ZActor>*);
using Attach = void (*)(ZActor*, const ContainerRef*);

Insert g_Insert = nullptr;
Attach g_Attach = nullptr;

uintptr_t CallTarget(uintptr_t p_Opcode) {
    int32_t s_Displacement = 0;
    std::memcpy(&s_Displacement, reinterpret_cast<const void*>(p_Opcode + 1), sizeof(s_Displacement));
    return p_Opcode + 5 + s_Displacement;
}

bool Resolve() {
    const auto s_Dump = CrashGuards::FindAll(c_FinishDump);
    const auto s_Insert = CrashGuards::FindAll(c_Insert);

    if (s_Dump.size() != 1 || s_Insert.size() != 1 || CrashGuards::FindAll(c_Capacity).size() != 1 ||
        CallTarget(s_Dump.front() + 17) != s_Insert.front())
        return false;

    const uintptr_t s_Attach = CallTarget(s_Dump.front() + 55);
    MEMORY_BASIC_INFORMATION s_Memory {};

    if (!VirtualQuery(reinterpret_cast<const void*>(s_Attach), &s_Memory, sizeof(s_Memory)) ||
        s_Memory.AllocationBase != GetModuleHandleW(nullptr) || s_Memory.State != MEM_COMMIT ||
        !(s_Memory.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) ||
        s_Attach + sizeof(c_AttachStart) > reinterpret_cast<uintptr_t>(s_Memory.BaseAddress) + s_Memory.RegionSize ||
        std::memcmp(reinterpret_cast<const void*>(s_Attach), c_AttachStart, sizeof(c_AttachStart)) != 0)
        return false;

    g_Insert = reinterpret_cast<Insert>(s_Insert.front());
    g_Attach = reinterpret_cast<Attach>(s_Attach);
    return true;
}

bool InsertBody(const TEntityRef<ZActor>& p_Body, const ContainerRef& p_Container) noexcept {
    __try {
        auto s_Body = p_Body; // the engine consumes this reference
        g_Insert(p_Container.native, &s_Body);
        g_Attach(p_Body.m_pInterfaceRef, &p_Container);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}

bool BodyStorage::Available() {
    static const bool s_Resolved = Resolve();
    return s_Resolved;
}

bool BodyStorage::Read(const void* p_Container, Contents& p_Out) {
    if (!p_Container || !Available())
        return false;

    const auto* s_Bytes = static_cast<const uint8_t*>(p_Container);
    const auto s_Mode = *reinterpret_cast<const uint32_t*>(s_Bytes + 0x84);
    const auto s_Count = *reinterpret_cast<const uint32_t*>(s_Bytes + 0x110);
    // Chutes pass the body on without keeping it in this inventory.
    if (*reinterpret_cast<const uint32_t*>(s_Bytes + 0x7C) == 4 || s_Mode > 3 || s_Count > p_Out.actors.size())
        return false;

    static_assert(sizeof(p_Out.actors) == 0x20);
    p_Out.capacity = s_Mode == 1 ? 2 : 1;
    p_Out.count = s_Count;
    std::memcpy(p_Out.actors.data(), s_Bytes + 0xF0, s_Count * sizeof(p_Out.actors[0]));
    return true;
}

bool BodyStorage::Store(const TEntityRef<ZActor>& p_Body, const ZEntityRef& p_Ref, void* p_Container, bool& p_BecameFull) {
    Contents s_Before;
    p_BecameFull = false;

    if (!p_Body || !Read(p_Container, s_Before))
        return false;

    for (uint32_t i = 0; i < s_Before.count; ++i)
        if (s_Before.actors[i].m_entityRef == p_Body.m_entityRef)
            return true;

    if (s_Before.count >= s_Before.capacity || !InsertBody(p_Body, { p_Ref, p_Container }))
        return false;

    Contents s_After;
    if (!Read(p_Container, s_After) || s_After.count != s_Before.count + 1 ||
        s_After.actors[s_Before.count].m_entityRef != p_Body.m_entityRef)
        return false;

    p_BecameFull = s_After.count == s_After.capacity;
    return true;
}
