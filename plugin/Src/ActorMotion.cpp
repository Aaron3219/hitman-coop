#include "ActorMotion.h"

#include "ActorMotionCode.h"
#include "CrashGuards.h"
#include "Log.h"

#include <Windows.h>

#include <cstdint>
#include <cstdio>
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

bool ActorMotion::PendingMove(ZActor* p_Actor, const SMatrix& p_Target) {
    return PendingRows(p_Actor, p_Target) != 0;
}

unsigned ActorMotion::PendingRows(ZActor* p_Actor, const SMatrix& p_Target, ActorMotionCode::Heights* p_Heights) {
    if (!g_SetRotation || !p_Actor || !p_Actor->m_pAnimatedActor)
        return false;
    const auto* s_Component = reinterpret_cast<const uint8_t*>(p_Actor->m_pAnimatedActor);
    return *reinterpret_cast<void* const*>(s_Component + ActorMotionCode::c_OwnerOffset) == p_Actor ?
        ActorMotionCode::PendingRows(s_Component, p_Target, p_Heights) : 0;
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
