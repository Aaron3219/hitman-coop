#include "BodyStorage.h"

#include "CrashGuards.h"

#include <Windows.h>
#include <algorithm>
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

using PlayerBody = TEntityRef<ZActor>* (*)(ZHitman5*, TEntityRef<ZActor>*);
using ActorIcon = void (*)(ZActor*, EActorAIDot, float, float, const float4*);
using SetBodyHidden = void (*)(ZActor*, bool);

struct VictimMovement {
    uint32_t playerOffset = 0;
    EBaseMovementType type;
    uint32_t victimOffset = 0;
};

VictimMovement FindVictimMovement(const char* p_Pattern, size_t p_Offset, EBaseMovementType p_Type, uint32_t p_VictimOffset = 0x50) {
    const auto s_Sites = CrashGuards::FindAll(p_Pattern);
    uint32_t s_Field = 0;
    if (s_Sites.size() == 1)
        std::memcpy(&s_Field, reinterpret_cast<const void*>(s_Sites.front() + p_Offset), sizeof(s_Field));

    return { s_Field, p_Type, p_VictimOffset };
}

bool ReadVictim(ZHitman5* p_Player, const VictimMovement& p_Movement, ZActor*& p_Body) noexcept {
    if (!p_Movement.playerOffset || p_Movement.playerOffset >= 0x1238 || p_Movement.playerOffset % alignof(void*) != 0)
        return false;

    __try {
        const auto* s_Move = *reinterpret_cast<const uint8_t* const*>(reinterpret_cast<const uint8_t*>(p_Player) + p_Movement.playerOffset);
        if (!s_Move || *reinterpret_cast<const ZHitman5* const*>(s_Move + 0x38) != p_Player ||
            *reinterpret_cast<const EBaseMovementType*>(s_Move + 0x28) != p_Movement.type)
            return false;

        p_Body = *reinterpret_cast<ZActor* const*>(s_Move + p_Movement.victimOffset);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadPlayerBody(PlayerBody p_Read, ZHitman5* p_Player, ZActor*& p_Body) noexcept {
    __try {
        TEntityRef<ZActor> s_Target;
        p_Read(p_Player, &s_Target);
        p_Body = s_Target.m_pInterfaceRef;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void RemoveIcon(ActorIcon p_SetIcon, ZActor* p_Actor) noexcept {
    __try {
        // The native dump completion sets these arguments and lets the actor notify the HUD.
        p_SetIcon(p_Actor, EActorAIDot::eAAID_None, -1.f, -1.f, nullptr);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool Hide(SetBodyHidden p_Hide, ZActor* p_Actor) noexcept {
    __try {
        p_Hide(p_Actor, true);
        return p_Actor->m_bBodyHidden;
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

bool BodyStorage::GetPlayerBody(ZHitman5* p_Player, uint64_t p_ActiveMovements, ZActor*& p_Body, bool& p_Dumping) {
    p_Body = nullptr;
    p_Dumping = false;
    if (!p_Player)
        return false;

    // The dump acquires the drag target once, then stores it in the victim movement.
    // The drag target can already have been cleared while the dump animation is playing.
    using Move = EBaseMovementType;
    static const std::array s_Dumps {
        FindVictimMovement("48 89 0F 4C 89 BF C8 06 00 00 81 67 20 F0 EB FF FF 4C 89 BF D0 06 00 00 "
            "EB ?? 49 8B FF 48 89 BB ?? ?? ?? ??", 32, Move::eMovementDumpBody),
        FindVictimMovement("48 89 07 4C 89 BF C0 06 00 00 4C 89 BF C8 06 00 00 EB ?? 49 8B FF "
            "48 89 BB ?? ?? ?? ?? 66 44 89 7D ?? E8 ?? ?? ?? ?? 45 33 C9 4C 8D 45 ?? BA E0 0A 00 00", 25,
            Move::eMovementThrowBodyOverRail),
        FindVictimMovement("48 89 07 4C 89 BF C0 06 00 00 4C 89 BF C8 06 00 00 EB ?? 49 8B FF "
            "48 89 BB ?? ?? ?? ?? 66 44 89 7D ?? E8 ?? ?? ?? ?? 45 33 C9 4C 8D 45 ?? BA 00 04 00 00", 25,
            Move::eMovementDumpBodyOverLedge),
    };
    for (const auto& s_Dump : s_Dumps)
        if ((p_ActiveMovements & (uint64_t { 1 } << static_cast<unsigned>(s_Dump.type))) != 0) {
            p_Dumping = ReadVictim(p_Player, s_Dump, p_Body);
            return p_Dumping;
        }

    static const auto s_Read = []() -> PlayerBody {
        const auto s_Sites = CrashGuards::FindAll(
            "48 8B 4B 38 48 8D 54 24 20 E8 ?? ?? ?? ?? 48 8B 08 48 89 4B 48 "
            "48 8B 40 08 48 83 F8 00 48 89 43 50 0F 95 C0");
        const auto s_Entries = CrashGuards::FindAll(
            "80 3D ?? ?? ?? ?? 00 74 ?? 80 3D ?? ?? ?? ?? 00 75 ?? 8B 05 ?? ?? ?? ?? "
            "83 F8 02 75 ?? 39 05 ?? ?? ?? ?? 41 0F 94 C0");
        if (s_Sites.size() == 1) {
            const auto s_Target = CallTarget(s_Sites.front() + 9);
            if (std::ranges::find(s_Entries, s_Target) != s_Entries.end())
                return reinterpret_cast<PlayerBody>(s_Target);
        }
        return nullptr;
    }();
    return s_Read && ReadPlayerBody(s_Read, p_Player, p_Body) && (p_ActiveMovements || p_Body);
}

ZActor* BodyStorage::GetPairedVictim(ZHitman5* p_Player, uint64_t p_ActiveMovements) {
    if (!p_Player || !p_ActiveMovements)
        return nullptr;

    // Identify the hero's movement objects by their construction sites. VictimBaseMovement
    // stores the actor at +0x50. Silent takedown and snap neck have their own actor ref at +0x60.
    using Move = EBaseMovementType;
    static const std::array s_Movements {
        FindVictimMovement("0F 11 87 C0 00 00 00 0F 11 87 D0 00 00 00 0F 11 87 E0 00 00 00 81 67 20 F9 EB FF FF "
            "4C 89 BF F0 00 00 00 48 89 BB ?? ?? ?? ??", 38, Move::eMovementSnapNeck, 0x60),
        FindVictimMovement("44 88 BF 50 03 00 00 4C 89 BF F4 03 00 00 44 88 BF FC 03 00 00 C7 87 00 04 00 00 00 FF 00 FF "
            "81 67 20 F9 EB FF FF EB ?? 49 8B FF 48 89 BB ?? ?? ?? ??", 46, Move::eMovementSilentTakedown, 0x60),
        FindVictimMovement("4C 89 BF 34 04 00 00 44 88 BF 3C 04 00 00 C7 87 40 04 00 00 00 FF 00 FF 81 67 20 F9 EB FF FF "
            "EB ?? 49 8B FF 48 89 BB ?? ?? ?? ??", 39, Move::eMovementFiberWireKill),
        FindVictimMovement("4C 89 BF 28 07 00 00 44 89 BF 30 07 00 00 81 67 20 D1 EE FF FF EB ?? 49 8B FF "
            "48 89 BB ?? ?? ?? ??", 29, Move::eMovementPullVictimFromWindow),
        FindVictimMovement("44 89 BF 10 07 00 00 81 67 20 DF EF FF FF 44 88 BF 54 07 00 00 EB ?? 49 8B FF "
            "48 89 BB ?? ?? ?? ??", 29, Move::eMovementGrabVictim),
        FindVictimMovement("4C 89 BF E0 06 00 00 81 67 20 DF EF FF FF 44 88 BF C0 06 00 00 EB ?? 49 8B FF "
            "48 89 BB ?? ?? ?? ??", 29, Move::eMovementPushVictimThroughWindowAndRail),
        FindVictimMovement("44 88 7F 70 C6 87 6B 02 00 00 01 44 89 BF C1 06 00 00 EB ?? 49 8B FF "
            "48 89 BB ?? ?? ?? ??", 26, Move::eMovementContextKill),
        FindVictimMovement("4C 89 BF C8 06 00 00 4C 89 BF D0 06 00 00 81 67 20 DF EF FF FF 44 88 7F 70 EB ?? 49 8B FF "
            "48 89 BB ?? ?? ?? ??", 33, Move::eMovementKickVictimOverLedge),
    };
    for (const auto& s_Move : s_Movements) {
        ZActor* s_Victim = nullptr;
        if ((p_ActiveMovements & (uint64_t { 1 } << static_cast<unsigned>(s_Move.type))) &&
            ReadVictim(p_Player, s_Move, s_Victim) && s_Victim)
            return s_Victim;
    }
    return nullptr;
}

void BodyStorage::MarkHidden(ZActor* p_Body) {
    if (!p_Body)
        return;

    // Dump completion also updates the actor manager and the HUD's unconscious-body marker.
    static const auto s_Hide = []() -> SetBodyHidden {
        const auto s_Sites = CrashGuards::FindAll(
            "49 8B 4D 08 48 81 C1 58 03 00 00 48 8B 01 FF 50 48 84 C0 0F 85 ?? ?? ?? ?? "
            "49 8B 4D 08 B2 01 E8 ?? ?? ?? ?? 48 8D 1D ?? ?? ?? ?? BA 19 00 00 00");
        const auto s_Entries = CrashGuards::FindAll(
            "40 53 48 83 EC 40 48 89 74 24 38 0F B6 DA 48 89 7C 24 30 48 8B F9 48 81 C1 E8 02 00 00 "
            "48 8B 01 FF 50 60 33 F6 84 C0 0F 84 ?? ?? ?? ?? F6 87 7C 11 00 00 20");
        if (s_Sites.size() == 1 && s_Entries.size() == 1 && CallTarget(s_Sites.front() + 31) == s_Entries.front())
            return reinterpret_cast<SetBodyHidden>(s_Entries.front());
        return nullptr;
    }();
    if (!s_Hide || !Hide(s_Hide, p_Body))
        p_Body->m_bBodyHidden = true;
    ClearActorIcon(p_Body);
}

void BodyStorage::ClearActorIcon(ZActor* p_Body) {
    if (!p_Body || (!p_Body->m_bEnabled && !p_Body->m_bHasAIIcon))
        return;

    static const auto s_SetIcon = []() -> ActorIcon {
        const auto s_Sites = CrashGuards::FindAll(
            "48 8B 4B 50 F6 81 79 11 00 00 01 74 ?? F3 0F 10 15 ?? ?? ?? ?? "
            "33 D2 0F 28 DA 48 C7 44 24 20 00 00 00 00 E8 ?? ?? ?? ??");
        const auto s_Entries = CrashGuards::FindAll(
            "48 89 5C 24 18 48 89 74 24 20 57 41 54 41 55 41 56 41 57 48 83 EC ?? "
            "48 63 81 9C 11 00 00 4C 8D B9 80 12 00 00 45 8B 37");
        if (s_Sites.size() == 1 && s_Entries.size() == 1 && CallTarget(s_Sites.front() + 35) == s_Entries.front())
            return reinterpret_cast<ActorIcon>(s_Entries.front());
        return nullptr;
    }();
    if (s_SetIcon)
        RemoveIcon(s_SetIcon, p_Body);
    else
        p_Body->m_bHasAIIcon = false;
}
