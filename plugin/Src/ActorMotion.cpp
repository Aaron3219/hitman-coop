#include "ActorMotion.h"

#include "ActorMotionCode.h"
#include "CrashGuards.h"
#include "Log.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include <Glacier/ZActor.h>
#include <Glacier/ZMath.h>
#include <Glacier/ZSpatialEntity.h>

namespace {
    using SetRotationFn = void (*)(void* p_Component, const SMatrix* p_Matrix);

    static_assert(sizeof(SMatrix) == 64, "the setter reads four rows of four floats");

    SetRotationFn g_SetRotation = nullptr;
    uintptr_t g_At = 0;

    // Main thread only.
    uint32_t g_Synced = 0, g_NoComponent = 0, g_NotItsOwner = 0, g_NoSetter = 0;
    bool g_ToldNotItsOwner = false;

    std::string Offset(uintptr_t p_At) {
        char s_Text[32];
        std::snprintf(s_Text, sizeof(s_Text), "+0x%llx",
            static_cast<unsigned long long>(p_At - reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr))));
        return s_Text;
    }
}

std::string ActorMotion::Install() {
    if (g_SetRotation)
        return "on (" + Offset(g_At) + ")";

    const auto s_Found = CrashGuards::FindAll(ActorMotionCode::c_SetRotationPattern);

    if (s_Found.size() != 1)
        return "off: its rotation setter was found " + std::to_string(s_Found.size()) + " times in this game build";

    g_At = s_Found[0];
    g_SetRotation = reinterpret_cast<SetRotationFn>(s_Found[0]);
    return "on (" + Offset(g_At) + ")";
}

bool ActorMotion::Installed() {
    return g_SetRotation != nullptr;
}

namespace {
    void* OwnComponent(ZActor* p_Actor) {
        if (!g_SetRotation || !p_Actor || !p_Actor->m_pAnimatedActor)
            return nullptr;
        auto* s_Component = reinterpret_cast<uint8_t*>(p_Actor->m_pAnimatedActor);
        return *reinterpret_cast<void* const*>(s_Component + ActorMotionCode::c_OwnerOffset) == p_Actor ? s_Component : nullptr;
    }
}

bool ActorMotion::HasOrder(ZActor* p_Actor) {
    // The order layout (+0x68, +0xb0) is confirmed by the order hold's patterns, not the setter's.
    if (!OrderHoldInstalled())
        return false;
    const void* s_Component = OwnComponent(p_Actor);
    return s_Component && ActorMotionCode::HasOrder(s_Component);
}

std::string ActorMotion::DescribeOrders(ZActor* p_Actor) {
    if (!OrderHoldInstalled())
        return "the order layout is not confirmed in this game build";
    const auto* s_Component = static_cast<const uint8_t*>(OwnComponent(p_Actor));
    if (!s_Component)
        return "no motion component of its own";
    const auto Read = [&](size_t p_Offset, auto& p_Out) { std::memcpy(&p_Out, s_Component + p_Offset, sizeof(p_Out)); };
    const void* s_Current = nullptr;
    uint32_t s_Queued = 0, s_State = 0;
    uint8_t s_Pending = 0, s_Result = 0, s_Flags = 0;
    float s_Position[3] = {};
    Read(ActorMotionCode::c_CurrentOrder, s_Current);
    Read(ActorMotionCode::c_QueuedOrders, s_Queued);
    Read(0xb8, s_State);
    Read(ActorMotionCode::c_OrderPending, s_Pending);
    Read(0xd0, s_Result);
    Read(0xd1, s_Flags);
    Read(ActorMotionCode::c_OutputPosition, s_Position);
    uintptr_t s_Type = 0;
    if (s_Current)
        std::memcpy(&s_Type, s_Current, sizeof(s_Type));
    char s_Text[224];
    std::snprintf(s_Text, sizeof(s_Text), "order=%s type=%s queued=%u state=%u pending=%u result=%u flags=%02x puppet=%d at=(%.2f,%.2f,%.2f)",
        s_Current ? "yes" : "none", s_Type ? Offset(s_Type).c_str() : "-", s_Queued, s_State, s_Pending, s_Result, s_Flags,
        CrashGuards::IsPuppet(p_Actor) ? 1 : 0, s_Position[0], s_Position[1], s_Position[2]);
    return s_Text;
}

bool ActorMotion::Positions(ZActor* p_Actor, float p_Out[3][3]) {
    if (!g_SetRotation || !p_Actor || !p_Actor->m_pAnimatedActor)
        return false;
    const auto* s_Component = reinterpret_cast<const uint8_t*>(p_Actor->m_pAnimatedActor);
    if (*reinterpret_cast<void* const*>(s_Component + ActorMotionCode::c_OwnerOffset) != p_Actor)
        return false;
    ActorMotionCode::Positions(s_Component, p_Out);
    return true;
}

namespace {
    using OrdersFn = void (*)(void* p_Component);

    uint8_t* g_UpdateOrder = nullptr; // the game's UpdateCurrentOrder while its entry is detoured
    uint8_t* g_HoldStub = nullptr;    // kept for good: the game may be inside it when the detour comes out
    OrdersFn g_ClearQueuedOrders = nullptr, g_StopCurrentOrder = nullptr;
    std::atomic<bool> g_HoldOn { true }, g_EndAtHandBack { true };
    std::atomic<uint32_t> g_HeldUpdates { 0 }, g_EndedAtHandBack { 0 };
    ActorMotionCode::HeldOrders g_Held; // main thread only, like the motion loop

    // From the game's motion loop, for every character each frame.
    bool SkipOrderUpdate(void* p_Component) {
        if (!p_Component || !g_HoldOn.load(std::memory_order_relaxed))
            return false;
        void* s_Owner = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(p_Component) + ActorMotionCode::c_OwnerOffset);
        if (s_Owner && CrashGuards::IsPuppet(s_Owner)) {
            g_Held.Hold(p_Component, ActorMotionCode::CurrentOrder(p_Component));
            g_HeldUpdates.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        if (g_Held.Empty() || !g_Held.Release(p_Component, ActorMotionCode::CurrentOrder(p_Component)) ||
            !g_EndAtHandBack.load(std::memory_order_relaxed))
            return false;
        // Handed back: resumed, the held order would put the NPC back where it was held (E36).
        // Ended, its AI, thinking again, gives it a new order from where it is (E37).
        ActorMotionCode::EndOrders(p_Component, [&] { g_ClearQueuedOrders(p_Component); }, [&] { g_StopCurrentOrder(p_Component); });
        g_EndedAtHandBack.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    bool WriteCode(uint8_t* p_At, const uint8_t* p_Bytes, size_t p_Count) {
        DWORD s_Old = 0;
        if (!VirtualProtect(p_At, p_Count, PAGE_EXECUTE_READWRITE, &s_Old))
            return false;
        std::memcpy(p_At, p_Bytes, p_Count);
        VirtualProtect(p_At, p_Count, s_Old, &s_Old);
        FlushInstructionCache(GetCurrentProcess(), p_At, p_Count);
        return true;
    }
}

std::string ActorMotion::InstallOrderHold() {
    if (g_UpdateOrder)
        return "on (" + Offset(reinterpret_cast<uintptr_t>(g_UpdateOrder)) + ")";

    const auto s_Found = CrashGuards::FindAll(ActorMotionCode::c_UpdateCurrentOrderPattern);
    if (s_Found.size() != 1)
        return "off: the order update was found " + std::to_string(s_Found.size()) + " times in this game build";
    // Without them a held order would put its NPC back where it was held at every hand-back (E36).
    const auto s_Clear = CrashGuards::FindAll(ActorMotionCode::c_ClearQueuedOrdersPattern);
    const auto s_Stop = CrashGuards::FindAll(ActorMotionCode::c_StopCurrentOrderPattern);
    if (s_Clear.size() != 1 || s_Stop.size() != 1)
        return "off: the functions that end an order were found " + std::to_string(s_Clear.size()) + " and " + std::to_string(s_Stop.size()) +
            " times in this game build";
    g_ClearQueuedOrders = reinterpret_cast<OrdersFn>(s_Clear[0]);
    g_StopCurrentOrder = reinterpret_cast<OrdersFn>(s_Stop[0]);

    auto* s_Entry = reinterpret_cast<uint8_t*>(s_Found[0]);
    const auto& s_Replaced = ActorMotionCode::c_UpdateCurrentOrderEntry;
    if (!g_HoldStub)
        g_HoldStub = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_HoldStub)
        return "off: no memory for the detour";

    const auto s_Stub = ActorMotionCode::OrderHoldStub(reinterpret_cast<uint64_t>(&SkipOrderUpdate),
        reinterpret_cast<uint64_t>(s_Entry + s_Replaced.size()));
    std::memcpy(g_HoldStub, s_Stub.data(), s_Stub.size());
    FlushInstructionCache(GetCurrentProcess(), g_HoldStub, s_Stub.size());

    const auto s_Jump = ActorMotionCode::AbsoluteJump(reinterpret_cast<uint64_t>(g_HoldStub));
    if (!WriteCode(s_Entry, s_Jump.data(), s_Jump.size()))
        return "off: the game's code could not be written";

    g_UpdateOrder = s_Entry;
    return "on (" + Offset(reinterpret_cast<uintptr_t>(s_Entry)) + ")";
}

bool ActorMotion::OrderHoldInstalled() {
    return g_UpdateOrder != nullptr;
}

void ActorMotion::Uninstall() {
    if (!g_UpdateOrder)
        return;
    const auto& s_Replaced = ActorMotionCode::c_UpdateCurrentOrderEntry;
    WriteCode(g_UpdateOrder, s_Replaced.data(), s_Replaced.size());
    g_UpdateOrder = nullptr;
}

void ActorMotion::SetOrderHold(bool p_On) {
    g_HoldOn.store(p_On, std::memory_order_relaxed);
    if (!p_On)
        g_Held.Clear();
}

void ActorMotion::SetEndAtHandBack(bool p_On) {
    g_EndAtHandBack.store(p_On, std::memory_order_relaxed);
}

bool ActorMotion::EndAtHandBack() {
    return g_EndAtHandBack.load(std::memory_order_relaxed);
}

uint32_t ActorMotion::OrdersEndedAtHandBack() {
    return g_EndedAtHandBack.load(std::memory_order_relaxed);
}

void ActorMotion::ForgetHeldOrders() {
    g_Held.Clear();
}

bool ActorMotion::OrderHoldOn() {
    return g_UpdateOrder && g_HoldOn.load(std::memory_order_relaxed);
}

uint32_t ActorMotion::HeldOrderUpdates() {
    return g_HeldUpdates.load(std::memory_order_relaxed);
}

void ActorMotion::Place(ZSpatialEntity* p_Spatial, ZActor* p_Actor, const SMatrix& p_Matrix) {
    if (!p_Spatial)
        return;

    void* s_Component = p_Actor ? static_cast<void*>(p_Actor->m_pAnimatedActor) : nullptr;
    const void* s_Owner =
        s_Component ? *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(s_Component) + ActorMotionCode::c_OwnerOffset) : nullptr;

    const auto s_Result = ActorMotionCode::Place(p_Matrix, p_Actor, s_Component, s_Owner, g_SetRotation != nullptr,
        [&](const SMatrix& p_World) { p_Spatial->SetObjectToWorldMatrixFromEditor(p_World); },
        [&](const SMatrix& p_Rotation) { g_SetRotation(s_Component, &p_Rotation); });

    switch (s_Result) {
    case ActorMotionCode::Rotation::Synced:
        ++g_Synced;
        break;
    case ActorMotionCode::Rotation::NoComponent:
        ++g_NoComponent;
        break;
    case ActorMotionCode::Rotation::NoSetter:
        ++g_NoSetter;
        break;
    case ActorMotionCode::Rotation::NotItsOwner:
        ++g_NotItsOwner;
        if (!g_ToldNotItsOwner) {
            g_ToldNotItsOwner = true;
            CoopLog::Fmt(coop::LogLevel::Warn, "motion",
                "a character's motion component (%p) points at %p, not at its actor %p: its rotation is left to the game", s_Component, s_Owner,
                static_cast<void*>(p_Actor));
        }
        break;
    }
}

std::string ActorMotion::TakeReport() {
    const uint32_t s_Without = g_NoSetter + g_NoComponent + g_NotItsOwner;

    if (!g_Synced && !s_Without)
        return {};

    char s_Text[200];
    std::snprintf(s_Text, sizeof(s_Text), "characters placed: %u with their motion component in step, %u without (%u setter not found, %u no component, %u not its own)",
        g_Synced, s_Without, g_NoSetter, g_NoComponent, g_NotItsOwner);
    g_Synced = g_NoComponent = g_NotItsOwner = g_NoSetter = 0;
    return s_Text;
}
