#include "BodyStorage.h"

#include "BlackBox.h"
#include "Globals.h"
#include "PoseHook.h"
#include "HeroMovement.h"
#include "Log.h"
#include "WoundedFlag.h"

#include "CrashGuards.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#include <Glacier/ZActor.h>
#include <Glacier/ZLinkedEntity.h>
#include <Glacier/ZPhysics.h>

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
using StartUpdate = void (*)(void*);
using ActivateTrack = bool (*)(void*, bool);
using QueueCommand = void (*)(void*, const uint32_t*);
using ApplyCommands = void (*)(void*);

Insert g_Insert = nullptr;
Attach g_Attach = nullptr;
Insert g_Complete = nullptr;
StartUpdate g_StartUpdate = nullptr;
ActivateTrack g_ActivateTrack = nullptr;
QueueCommand g_QueueCommand = nullptr;
ApplyCommands g_ApplyCommands = nullptr;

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
    const auto s_Notify = CrashGuards::FindAll(
        "48 8B 43 48 48 8D 54 24 30 48 8B 8B ?? ?? ?? ?? 48 89 44 24 30 48 8B 43 50 48 89 44 24 38 E8 ?? ?? ?? ?? "
        "48 8B 4B 50 F6 81 79 11 00 00 01");
    const auto s_Target = CrashGuards::FindAll(
        "48 89 5C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 81 EC D0 00 00 00 80 3D ?? ?? ?? ?? 00 4C 8B EA");
    if (s_Notify.size() == 1 && s_Target.size() == 1 && CallTarget(s_Notify.front() + 30) == s_Target.front())
        g_Complete = reinterpret_cast<Insert>(s_Target.front());

    // Resolve the complete opening sequence together. Registering the controller alone
    // leaves it advancing from time zero every tick because its track is inactive.
    const auto s_Open = CrashGuards::FindAll(
        "F7 43 18 FB FF FF FF 0F 85 ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? 48 8B 73 48 C7 43 18 03 00 00 00 "
        "0F B6 86 50 01 00 00 D0 E8 A8 01 75 0E 33 D2 48 8B CE E8 ?? ?? ?? ?? 48 8B 73 48 48 8D 8E 58 01 00 00 "
        "C7 84 24 ?? ?? ?? ?? 05 00 00 00 48 8D 94 24 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B CE E8 ?? ?? ?? ??");
    const auto s_Register = CrashGuards::FindAll(
        "48 8B C4 48 89 58 08 48 89 70 10 57 48 83 EC 40 33 FF C6 81 1D 01 00 00 01 48 8B D9");
    const auto s_Activate = CrashGuards::FindAll(
        "40 55 57 41 56 48 8B EC 48 83 EC 60 48 83 B9 A0 00 00 00 00 44 0F B6 F2 48 8B F9");
    // The per-frame update must use the same timeline functions as the opening sequence.
    const auto s_Advance = CrashGuards::FindAll(
        "48 89 83 98 00 00 00 E8 ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? 48 8B 47 48 F3 41 0F 5E F0 F3 0F 11 B7 18 01 00 00 "
        "80 B8 3C 01 00 00 00 74 ?? 0F 57 FF");
    if (s_Open.size() == 1 && s_Register.size() == 1 && s_Activate.size() == 1 && s_Advance.size() == 1 &&
        CallTarget(s_Open.front() + 16) == s_Register.front() && CallTarget(s_Open.front() + 50) == s_Activate.front() &&
        CallTarget(s_Open.front() + 85) == CallTarget(s_Advance.front() + 7) &&
        CallTarget(s_Open.front() + 93) == CallTarget(s_Advance.front() + 15)) {
        g_StartUpdate = reinterpret_cast<StartUpdate>(s_Register.front());
        g_ActivateTrack = reinterpret_cast<ActivateTrack>(s_Activate.front());
        g_QueueCommand = reinterpret_cast<QueueCommand>(CallTarget(s_Open.front() + 85));
        g_ApplyCommands = reinterpret_cast<ApplyCommands>(CallTarget(s_Open.front() + 93));
    }
    return true;
}

bool CompleteBody(const TEntityRef<ZActor>& p_Body, void* p_Container) noexcept {
    __try {
        auto s_Body = p_Body;
        g_Complete(p_Container, &s_Body);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Never switch to BC_OPENING without an active timeline. Otherwise the prop stays
// busy indefinitely, even when the local player tries to use it afterwards.
bool StartContainerTrack(uint8_t* p_Container) noexcept {
    __try {
        auto* s_Track = *reinterpret_cast<uint8_t**>(p_Container + 0x48);
        if (!s_Track)
            return false;
        if (!(s_Track[0x150] & 2)) {
            g_ActivateTrack(s_Track, false);
            s_Track = *reinterpret_cast<uint8_t**>(p_Container + 0x48);
            if (!s_Track || !(s_Track[0x150] & 2))
                return false;
        }
        constexpr uint32_t c_ManualTime = 5;
        g_QueueCommand(s_Track + 0x158, &c_ManualTime);
        g_ApplyCommands(s_Track);
        g_StartUpdate(p_Container);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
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

VictimMovement FindVictimMovement(const char* p_Pattern, size_t p_Offset, EBaseMovementType p_Type, uint32_t p_VictimOffset = HeroMovement::c_VictimAt) {
    const auto s_Sites = CrashGuards::FindAll(p_Pattern);
    uint32_t s_Field = 0;
    if (s_Sites.size() == 1)
        std::memcpy(&s_Field, reinterpret_cast<const void*>(s_Sites.front() + p_Offset), sizeof(s_Field));

    return { s_Field, p_Type, p_VictimOffset };
}

const VictimMovement& PushVictimMovement() {
    static const auto s_Move = FindVictimMovement("4C 89 BF E0 06 00 00 81 67 20 DF EF FF FF 44 88 BF C0 06 00 00 EB ?? 49 8B FF "
        "48 89 BB ?? ?? ?? ??", 29, EBaseMovementType::eMovementPushVictimThroughWindowAndRail);
    return s_Move;
}

const VictimMovement& PullVictimMovement() {
    static const auto s_Move = FindVictimMovement("4C 89 BF 28 07 00 00 44 89 BF 30 07 00 00 81 67 20 D1 EE FF FF EB ?? 49 8B FF "
        "48 89 BB ?? ?? ?? ??", 29, EBaseMovementType::eMovementPullVictimFromWindow);
    return s_Move;
}

const VictimMovement& KickVictimMovement() {
    static const auto s_Move = FindVictimMovement("4C 89 BF C8 06 00 00 4C 89 BF D0 06 00 00 81 67 20 DF EF FF FF 44 88 7F 70 EB ?? 49 8B FF "
        "48 89 BB ?? ?? ?? ??", 33, EBaseMovementType::eMovementKickVictimOverLedge);
    return s_Move;
}

bool ReadGuarded(const void* p_From, void* p_To, size_t p_Size) noexcept {
    __try {
        std::memcpy(p_To, p_From, p_Size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The movement object 47 is in now: every kind exists all mission long and keeps its last victim,
// so one that isn't current names an NPC taken down long ago.
bool IsCurrentMovement(const ZHitman5* p_Player, const void* p_Move) noexcept {
    return HeroMovement::IsCurrent(p_Player, BodyStorage::CurrentMovementSlot(), p_Move, ReadGuarded);
}

const uint8_t* OwnedMovement(const ZHitman5* p_Player, const VictimMovement& p_Movement) noexcept {
    if (!p_Player || !p_Movement.playerOffset || p_Movement.playerOffset >= 0x1238 || p_Movement.playerOffset % alignof(void*) != 0)
        return nullptr;

    __try {
        const auto* s_Move = *reinterpret_cast<const uint8_t* const*>(reinterpret_cast<const uint8_t*>(p_Player) + p_Movement.playerOffset);
        if (!s_Move || *reinterpret_cast<const ZHitman5* const*>(s_Move + HeroMovement::c_OwnerAt) != p_Player ||
            *reinterpret_cast<const EBaseMovementType*>(s_Move + HeroMovement::c_TypeAt) != p_Movement.type)
            return nullptr;
        return s_Move;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool ReadVictim(ZHitman5* p_Player, const VictimMovement& p_Movement, ZActor*& p_Body, void** p_Container = nullptr) noexcept {
    __try {
        const auto* s_Move = OwnedMovement(p_Player, p_Movement);
        if (!s_Move || !IsCurrentMovement(p_Player, s_Move))
            return false;

        p_Body = *reinterpret_cast<ZActor* const*>(s_Move + p_Movement.victimOffset);
        if (p_Container && p_Movement.type == EBaseMovementType::eMovementDumpBody)
            *p_Container = *reinterpret_cast<void* const*>(s_Move + 0x6D0);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Slot 13 evaluates the prompt and input before any of these movements becomes current.
// Push can pick again in slot 5 when an input is pending. Filter both selections.
using HeroMovement::LedgeAction;
using LedgeCheck = void (*)(uint8_t*);
struct LedgeHook {
    void** slot = nullptr;
    LedgeCheck original = nullptr;
    LedgeCheck replacement = nullptr;
};
std::array<LedgeHook, 4> g_LedgeHooks {};
std::atomic<const ZActor*> g_LedgePartner = nullptr;

template <size_t Index, LedgeAction Action>
void EvaluateLedge(uint8_t* p_Move) {
    g_LedgeHooks[Index].original(p_Move);
    HeroMovement::SuppressPartnerAction(p_Move, g_LedgePartner.load(), Action);
}

bool ReplaceCheck(void** p_Slot, LedgeCheck p_Expected, LedgeCheck p_New) {
    DWORD s_Old = 0;
    if (!VirtualProtect(p_Slot, sizeof(void*), PAGE_READWRITE, &s_Old))
        return false;
    auto* s_Expected = reinterpret_cast<void*>(p_Expected);
    const auto s_Previous = InterlockedCompareExchangePointer(p_Slot, reinterpret_cast<void*>(p_New), s_Expected);
    VirtualProtect(p_Slot, sizeof(void*), s_Old, &s_Old);
    return s_Previous == s_Expected;
}

template <size_t Index, LedgeAction Action, size_t N>
bool HookLedgeCheck(const ZHitman5* p_Player, const VictimMovement& p_Movement, size_t p_Index, const uint8_t (&p_Start)[N]) {
    auto& s_Hook = g_LedgeHooks[Index];
    if (s_Hook.slot)
        return true;

    // Check the concrete movement, its owner and the method before touching a shared
    // table. Leave an unknown build or another mod's replacement alone.
    const auto* s_Move = OwnedMovement(p_Player, p_Movement);
    void** s_Table = nullptr;
    LedgeCheck s_Original = nullptr;
    uint8_t s_Start[N];
    if (!s_Move || p_Movement.victimOffset != HeroMovement::c_VictimAt ||
        !ReadGuarded(s_Move, &s_Table, sizeof(s_Table)) || !s_Table ||
        !ReadGuarded(s_Table + p_Index, &s_Original, sizeof(s_Original)) || !s_Original ||
        !ReadGuarded(reinterpret_cast<const void*>(s_Original), s_Start, N) || std::memcmp(s_Start, p_Start, N) != 0)
        return false;

    s_Hook.original = s_Original;
    s_Hook.replacement = EvaluateLedge<Index, Action>;
    if (!ReplaceCheck(s_Table + p_Index, s_Original, s_Hook.replacement))
        return false;
    s_Hook.slot = s_Table + p_Index;
    return true;
}

VictimMovement ResolveTakeDown() {
    const auto s_Constructor = CrashGuards::FindAll(
        "C7 41 24 01 00 00 00 C7 41 28 0F 00 00 00 48 8B 02 48 89 41 30 48 8B 42 08 "
        "48 8D 15 ?? ?? ?? ?? 48 89 41 38 48 8D 05 ?? ?? ?? ?? 48 89 01");
    auto s_Sites = CrashGuards::FindAll(
        "48 8D 55 ?? 48 89 45 ?? 48 8B CF E8 ?? ?? ?? ?? EB 03 49 8B C7 48 89 83 ?? ?? ?? ?? "
        "66 44 89 7D ?? E8 ?? ?? ?? ?? 45 33 C9 4C 8D 45 ?? BA ?? ?? ?? ??");
    // Both branches that set up the takedown store a TEntityRef<ZActor> here.
    const auto s_Target = CrashGuards::FindAll("48 89 8B 80 06 00 00 48 8B CA 48 89 93 88 06 00 00 48 85 D2");
    VictimMovement s_Move { 0, EBaseMovementType::eMovementTakeDown, 0x688 };
    if (s_Constructor.size() != 1 || s_Target.size() != 1)
        return s_Move;
    // The setup site points into the constructor. Match its entry from the same call site.
    std::erase_if(s_Sites, [&](uintptr_t p_Site) { return CallTarget(p_Site + 11) + 0x36 != s_Constructor.front(); });
    if (s_Sites.size() == 1)
        std::memcpy(&s_Move.playerOffset, reinterpret_cast<const void*>(s_Sites.front() + 24), sizeof(uint32_t));
    return s_Move;
}

struct SubdueTarget {
    uint32_t selector = 0;
    uint32_t actorRef = 0;
};

ZActor* ReadSubdueTarget(const ZHitman5* p_Player, const SubdueTarget& p_Fields) noexcept {
    __try {
        const auto* s_Selector = *reinterpret_cast<const uint8_t* const*>(reinterpret_cast<const uint8_t*>(p_Player) + p_Fields.selector);
        const auto* s_Ref = s_Selector ? reinterpret_cast<const TEntityRef<ZActor>*>(s_Selector + p_Fields.actorRef) : nullptr;
        return s_Ref && s_Ref->m_entityRef ? s_Ref->m_pInterfaceRef : nullptr;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

using CloseCombatOpponent = const TEntityRef<ZActor>* (*)(const void*);

struct CloseCombat {
    uint32_t movementOffset = 0;
    uint8_t targetsOffset = 0;
    CloseCombatOpponent opponent = nullptr;
};

CloseCombat ResolveCloseCombat() {
    auto s_Construction = CrashGuards::FindAll(
        "48 8D 55 ?? 48 89 45 ?? 48 8B CF E8 ?? ?? ?? ?? EB 03 49 8B C7 48 89 83 ?? ?? ?? ?? "
        "66 44 89 7D ?? E8 ?? ?? ?? ?? 45 33 C9 4C 8D 45 ?? BA ?? ?? ?? ??");
    const auto s_Constructor = CrashGuards::FindAll(
        "45 33 C0 C7 41 20 FF FF FF FF 4C 89 41 30 48 8D 05 ?? ?? ?? ?? 48 89 01 4C 89 41 10 4C 89 41 18 "
        "C7 41 08 FF FF FF FF 66 C7 41 0C 00 00 C7 41 24 01 00 00 00 C7 41 28 10 00 00 00");
    const auto s_Selection = CrashGuards::FindAll(
        "48 8B 4F ?? 44 88 BF ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 4F 38 48 8B D8 48 8B 91 ?? ?? ?? ?? "
        "48 8B 8A ?? ?? ?? ?? 48 8B 82 ?? ?? ?? ?? 48 89 4C 24 30 48 89 44 24 38 48 85 DB");
    const auto s_Selector = CrashGuards::FindAll(
        "48 8B D1 33 C9 44 8B C1 4C 8B 4A 38 4D 85 C9 74 ?? 38 4A 78 75 ?? 38 4A 79 48 8D 42 30");
    if (s_Constructor.size() != 1 || s_Selection.size() != 1 || s_Selector.size() != 1 ||
        CallTarget(s_Selection.front() + 11) != s_Selector.front())
        return {};
    std::erase_if(s_Construction, [&](uintptr_t p_Site) { return CallTarget(p_Site + 11) != s_Constructor.front(); });
    if (s_Construction.size() != 1)
        return {};

    CloseCombat s_Lookup;
    std::memcpy(&s_Lookup.movementOffset, reinterpret_cast<const void*>(s_Construction.front() + 24), sizeof(uint32_t));
    s_Lookup.targetsOffset = *reinterpret_cast<const uint8_t*>(s_Selection.front() + 3);
    if (!s_Lookup.movementOffset || s_Lookup.movementOffset >= 0x1238 || s_Lookup.movementOffset % alignof(void*) ||
        s_Lookup.targetsOffset < 0x48 || s_Lookup.targetsOffset >= 0x80 || s_Lookup.targetsOffset % alignof(void*))
        return {};

    s_Lookup.opponent = reinterpret_cast<CloseCombatOpponent>(s_Selector.front());
    return s_Lookup;
}

ZActor* ReadCloseCombatOpponent(ZHitman5* p_Player, const CloseCombat& p_Combat) noexcept {
    if (!p_Combat.opponent)
        return nullptr;
    __try {
        const auto* s_Move = *reinterpret_cast<const uint8_t* const*>(reinterpret_cast<const uint8_t*>(p_Player) + p_Combat.movementOffset);
        if (!s_Move || *reinterpret_cast<const ZHitman5* const*>(s_Move + 0x38) != p_Player ||
            *reinterpret_cast<const EBaseMovementType*>(s_Move + 0x28) != EBaseMovementType::eMovementCloseCombat ||
            !IsCurrentMovement(p_Player, s_Move))
            return nullptr;
        const auto* s_Targets = *reinterpret_cast<const void* const*>(s_Move + p_Combat.targetsOffset);
        const auto* s_Target = s_Targets ? p_Combat.opponent(s_Targets) : nullptr;
        return s_Target && s_Target->m_entityRef ? s_Target->m_pInterfaceRef : nullptr;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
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

uint32_t ConstraintOffset() {
    static const uint32_t s_Offset = [] {
        // The drag handler stores its constraint, physics part index and named bone ID.
        const auto s_Sites = CrashGuards::FindAll(
            "48 89 83 ?? ?? ?? ?? 48 85 C0 74 ?? 89 BB ?? ?? ?? ?? 44 89 BB ?? ?? ?? ?? "
            "48 8B 05 ?? ?? ?? ?? 48 89 83 ?? ?? ?? ?? 83 FE 02");
        if (s_Sites.size() != 1)
            return uint32_t { 0 };

        const auto* s_Code = reinterpret_cast<const uint8_t*>(s_Sites.front());
        uint32_t s_Constraint = 0, s_PartIndex = 0, s_BoneId = 0;
        std::memcpy(&s_Constraint, s_Code + 3, sizeof(s_Constraint));
        std::memcpy(&s_PartIndex, s_Code + 14, sizeof(s_PartIndex));
        std::memcpy(&s_BoneId, s_Code + 21, sizeof(s_BoneId));
        return s_Constraint >= 0x20 && s_Constraint < 0x180 && s_Constraint % alignof(void*) == 0 &&
            s_PartIndex == s_Constraint + 8 && s_BoneId == s_Constraint + 12 ? s_Constraint : 0;
    }();
    return s_Offset;
}

using BoneId = BoneId_Enum;
constexpr BoneId c_GripBones[] { BoneId::GROUND, BoneId::LEFT_HAND, BoneId::RIGHT_HAND,
    BoneId::LEFT_FOOT, BoneId::RIGHT_FOOT, BoneId::HEAD };
static_assert(std::size(c_GripBones) == static_cast<size_t>(coop::DragLimb::Count));

int32_t ReadDragGrip(const ZActor* p_Body, uint32_t p_Offset, coop::DragLimb* p_Limb = nullptr) noexcept {
    __try {
        const auto* s_Constraint = reinterpret_cast<const uint8_t*>(p_Body->m_pRagdollHandler);
        if (!s_Constraint || !*reinterpret_cast<void* const*>(s_Constraint + p_Offset))
            return -1;
        const auto s_Bone = *reinterpret_cast<const BoneId*>(s_Constraint + p_Offset + 12);
        for (size_t i = 1; i < std::size(c_GripBones); ++i) {
            if (s_Bone != c_GripBones[i])
                continue;
            if (p_Limb)
                *p_Limb = static_cast<coop::DragLimb>(i);
            return *reinterpret_cast<const int32_t*>(s_Constraint + p_Offset + 8);
        }
        return -1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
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
        return BodyStorage::IsHidden(p_Actor);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct RagdollPlacement {
    uintptr_t aspect = 0;
    uintptr_t getPosition = 0;
    uintptr_t setPosition = 0;
};

RagdollPlacement ResolveRagdollPlacement() {
    // ApplyImpulseOnRagdoll resolves its live physics system and indexes the array
    // of rigid bodies used by the ragdoll. Validate that path and the SDK slots.
    const auto s_System = CrashGuards::FindAll(
        "49 8B 82 A8 00 00 00 0F 29 44 24 30 48 85 C0 0F 84 ?? ?? ?? ?? 80 78 30 00 "
        "0F 84 ?? ?? ?? ?? 48 89 5C 24 70 48 8B 58 68 48 8B 43 68");
    const auto s_Parts = CrashGuards::FindAll(
        "48 8B 53 18 48 8D 4B 08 48 8B 5C 24 70 4C 8B C2 49 C1 E8 3E 41 80 E0 01");
    const auto s_Aspect = CrashGuards::FindAll(
        "40 53 48 83 EC 20 48 83 79 68 00 48 8B D9 74 ?? E8 ?? ?? ?? ?? F6 83 B8 00 00 00 01 74 ?? B2 01");
    const auto s_Get = CrashGuards::FindAll("0F 10 81 90 00 00 00 48 8B C2 0F 29 02 C3");
    const auto s_Set = CrashGuards::FindAll(
        "48 89 74 24 10 57 48 83 EC 40 48 83 79 30 00 48 8B F2 0F 28 02 48 8B F9 0F 11 81 90 00 00 00 0F 28 02 0F 11 41 70");
    if (s_System.size() != 1 || s_Parts.size() != 1 || s_Parts.front() <= s_System.front() ||
        s_Parts.front() - s_System.front() >= 0xc0 || s_Aspect.size() != 1 || s_Get.size() != 1 || s_Set.size() != 1)
        return {};
    return { s_Aspect.front(), s_Get.front(), s_Set.front() };
}

bool TranslateParts(const ZRagdollHandler* p_Handler, const RagdollPlacement& p_Layout,
    const float4& p_From, const float4& p_Delta) noexcept {
    __try {
        const auto* s_Aspect = *reinterpret_cast<const uint8_t* const*>(reinterpret_cast<const uint8_t*>(p_Handler) + 0xa8);
        if (!s_Aspect || (*reinterpret_cast<const uintptr_t* const*>(s_Aspect))[20] != p_Layout.aspect || !s_Aspect[0x30])
            return false;
        const auto* s_System = *reinterpret_cast<const uint8_t* const*>(s_Aspect + 0x68);
        if (!s_System)
            return false;

        const auto& s_Parts = *reinterpret_cast<const TArray<IPhysicsObject*>*>(s_System + 0x8);
        const size_t s_Count = s_Parts.size();
        if (s_Count < 2 || s_Count > 64 || (s_Parts.hasInlineFlag() && s_Count > 2) || !s_Parts.begin())
            return false;

        // Validate every member and capture all destinations before moving any of them.
        float4 s_Destinations[64];
        for (size_t i = 0; i < s_Count; ++i) {
            const auto* s_Part = s_Parts[i];
            if (!s_Part)
                return false;
            const auto* s_Table = *reinterpret_cast<const uintptr_t* const*>(s_Part);
            if (s_Table[11] != p_Layout.getPosition || s_Table[13] != p_Layout.setPosition)
                return false;
            const auto s_Pos = s_Part->GetPosition();
            const auto s_Rel = s_Pos - p_From;
            if (!(std::fabs(s_Rel.x) <= 5.f && std::fabs(s_Rel.y) <= 5.f && std::fabs(s_Rel.z) <= 5.f))
                return false;
            s_Destinations[i] = s_Pos + p_Delta;
        }
        for (size_t i = 0; i < s_Count; ++i)
            s_Parts[i]->SetPosition(s_Destinations[i]);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}

// Immediately before HUD projection, the engine has filled the icon anchor from
// its AI head cache. That cache doesn't follow the pose applied by PoseHook.
// Only replace XYZ of the display point. Leave distance, visibility and AI alone.
void BodyStorage::AlignBodyIcons(float p_Height) {
    if (!Globals::ActorManager)
        return;
    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        auto* s_Actor = s_Entry.m_pInterfaceRef;
        if (!s_Actor || !s_Actor->m_bEnabled)
            continue;
        auto* s_Record = reinterpret_cast<uint8_t*>(s_Actor) + 0x1280;
        if (!s_Record[0x55] || *reinterpret_cast<const EActorAIDot*>(s_Record) != EActorAIDot::eAAID_Unconscious ||
            !PoseHook::PlayingBody(s_Actor))
            continue;

        coop::BodyJoints s_Joints {};
        if (WorldJoints(s_Actor, s_Joints)) {
            const float s_Point[] { s_Joints.head.x, s_Joints.head.y, s_Joints.head.z + p_Height };
            std::memcpy(s_Record + 0x40, s_Point, sizeof(s_Point));
        }
    }
}

namespace {
bool WorldBone(const ZHM5BaseCharacter* p_Actor, BoneId p_Id, SMatrix43& p_Out, int32_t* p_Index = nullptr) noexcept {
    // Same ID lookup and world matrix query as ZGetHeroBonePositionEntity.
    // Verify both calls (ID to rig index, index to matrix) before invoking it.
    constexpr uint8_t c_Lookup[] { 0xFF, 0x93, 0xE8, 0x02, 0, 0, 0x48, 0x8B, 0xD6, 0x48, 0x8B, 0xCF,
        0x44, 0x8B, 0xC0, 0xFF, 0x93, 0xF0, 0x03, 0, 0 };
    using Query = SMatrix43* (*)(const ZLinkedEntity*, SMatrix43*, BoneId_Enum);
    __try {
        const auto* s_Mesh = p_Actor ? p_Actor->m_pGeomLinkedEntityInterface.m_pInterfaceRef : nullptr;
        if (!s_Mesh)
            return false;
        const auto* s_Table = *reinterpret_cast<const uint8_t* const* const*>(s_Mesh);
        const auto* s_Method = s_Table[96];
        if (!s_Method || std::memcmp(s_Method + 27, c_Lookup, sizeof(c_Lookup)) != 0)
            return false;
        if (p_Index) {
            // ApplyImpulseOnRagdoll takes this rig's mapped index, not BoneId.
            // Use the same ID lookup as the verified world matrix method.
            using Lookup = int32_t (*)(const ZLinkedEntity*, BoneId);
            *p_Index = reinterpret_cast<Lookup>(s_Table[0x2e8 / sizeof(void*)])(s_Mesh, p_Id);
            if (*p_Index <= 0 || *p_Index >= static_cast<int32_t>(coop::kMaxPoseBones))
                return false;
        }
        const auto s_Query = reinterpret_cast<Query>(s_Method);
        return s_Query(s_Mesh, &p_Out, p_Id) == &p_Out;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WorldPoint(const ZHM5BaseCharacter* p_Actor, BoneId p_Id, coop::Vec3& p_Out, int32_t* p_Index = nullptr) noexcept {
    alignas(16) SMatrix43 s_World;
    if (!WorldBone(p_Actor, p_Id, s_World, p_Index))
        return false;
    p_Out = { s_World.Trans.x, s_World.Trans.y, s_World.Trans.z };
    return true;
}
}

bool BodyStorage::WorldJoints(const ZActor* p_Actor, coop::BodyJoints& p_Out, TorsoRig* p_Rig) noexcept {
    __try {
        if (!WorldPoint(p_Actor, BoneId::PELVIS, p_Out.hip, p_Rig ? &p_Rig->hip : nullptr) ||
            !WorldPoint(p_Actor, BoneId::SPINE_2, p_Out.chest, p_Rig ? &p_Rig->chest : nullptr) ||
            !WorldPoint(p_Actor, BoneId::HEAD, p_Out.head))
            return false;
        const auto s_At = p_Actor->m_pGeomLinkedEntityInterface.m_pInterfaceRef->GetObjectToWorldMatrix().Trans;
        return p_Out.Valid({ s_At.x, s_At.y, s_At.z });
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

namespace {
bool JointFrame(const ZHM5BaseCharacter* p_Actor, BoneId p_Id, coop::Transform& p_Out) {
    alignas(16) SMatrix43 s_World;
    if (!WorldBone(p_Actor, p_Id, s_World))
        return false;
    DirectX::XMVECTOR s_Scale, s_Rotation, s_Pos;
    if (!DirectX::XMMatrixDecompose(&s_Scale, &s_Rotation, &s_Pos, SMatrix(s_World).DX()))
        return false;
    DirectX::XMFLOAT4 s_Q;
    DirectX::XMStoreFloat4(&s_Q, s_Rotation);
    p_Out = { { s_World.Trans.x, s_World.Trans.y, s_World.Trans.z },
        coop::Normalize({ s_Q.x, s_Q.y, s_Q.z, s_Q.w }) };
    return std::isfinite(coop::Dot(p_Out.rot, p_Out.rot)) && std::isfinite(coop::Length(p_Out.pos));
}
}

bool BodyStorage::HandFrame(const ZHM5BaseCharacter* p_Actor, coop::Transform& p_Out) {
    coop::Vec3 s_Left;
    if (!WorldPoint(p_Actor, BoneId::LEFT_HAND, s_Left) ||
        !JointFrame(p_Actor, BoneId::RIGHT_HAND, p_Out) || !(coop::Distance(s_Left, p_Out.pos) < 1.25f))
        return false;
    p_Out.pos = (p_Out.pos + s_Left) * 0.5f;
    return true;
}

bool BodyStorage::ReadArmRig(const ZActor* p_Actor, bool p_Left, ArmRig& p_Rig, coop::Vec3& p_Pinch) {
    coop::Vec3 unused, thumb, middle;
    if (!WorldPoint(p_Actor, p_Left ? BoneId::LEFT_UPPER_ARM : BoneId::RIGHT_UPPER_ARM, unused, &p_Rig.shoulder) ||
        !WorldPoint(p_Actor, p_Left ? BoneId::LEFT_FOREARM : BoneId::RIGHT_FOREARM, unused, &p_Rig.elbow) ||
        !WorldPoint(p_Actor, p_Left ? BoneId::LEFT_HAND : BoneId::RIGHT_HAND, unused, &p_Rig.wrist) ||
        !WorldPoint(p_Actor, p_Left ? BoneId::LEFT_FINGER_02 : BoneId::RIGHT_FINGER_02, thumb, &p_Rig.thumb) ||
        !WorldPoint(p_Actor, p_Left ? BoneId::LEFT_FINGER_21 : BoneId::RIGHT_FINGER_21, middle, &p_Rig.middle) ||
        !WorldPoint(p_Actor, p_Left ? BoneId::LEFT_FINGER_1 : BoneId::RIGHT_FINGER_1, unused, &p_Rig.index) ||
        !WorldPoint(p_Actor, p_Left ? BoneId::LEFT_FINGER_4 : BoneId::RIGHT_FINGER_4, unused, &p_Rig.little))
        return false;
    p_Pinch = (thumb + middle) * .5f; // previous displayed pose, diagnostics only
    return true;
}

std::optional<coop::Vec3> BodyStorage::LimbAxis(const ZActor* p_Body, coop::DragLimb p_Limb,
    const coop::Pose& p_Pose, coop::Quat p_EndRotation) {
    if (!p_Body || p_Limb <= coop::DragLimb::None || p_Limb >= coop::DragLimb::Head)
        return {};
    int32_t index;
    coop::Vec3 unused;
    if (!WorldPoint(p_Body, c_GripBones[static_cast<size_t>(p_Limb)], unused, &index))
        return {};
    const auto count = p_Pose.rotations.size();
    PoseHook::Bone bones[coop::kMaxPoseBones];
    const auto* mesh = p_Body->m_pGeomLinkedEntityInterface.m_pInterfaceRef;
    if (count > coop::kMaxPoseBones || static_cast<size_t>(index) >= count ||
        PoseHook::LinkedBodyPose(mesh, count, bones, index + 1) != static_cast<size_t>(index + 1))
        return {};
    // Only the length and local offset come from the rig. Undo the received
    // wrist/ankle rotation to get the forearm/shin direction in this sample.
    const auto& v = bones[index].pos;
    return coop::Rotate(coop::Normalize(coop::Multiply(p_EndRotation, p_Pose.rotations[index])), { -v[0], -v[1], -v[2] });
}

bool BodyStorage::WorldGrip(const ZActor* p_Body, coop::DragLimb p_Limb, coop::Transform& p_Out) {
    return p_Limb > coop::DragLimb::None && p_Limb < coop::DragLimb::Count &&
        JointFrame(p_Body, c_GripBones[static_cast<size_t>(p_Limb)], p_Out);
}

coop::DragGrip BodyStorage::DragContact(const ZActor* p_Body) {
    const auto s_Offset = ConstraintOffset();
    coop::DragGrip s_Grip;
    coop::Transform s_Contact;
    if (!s_Offset || !p_Body || ReadDragGrip(p_Body, s_Offset, &s_Grip.limb) < 0 ||
        !WorldGrip(p_Body, s_Grip.limb, s_Contact))
        return {};
    s_Grip.rotation = s_Contact.rot;
    coop::BodyJoints s_Joints;
    if (WorldJoints(p_Body, s_Joints))
        s_Grip.joints = s_Joints;
    return s_Grip;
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

    // Completion notifies the actor manager and the container's listeners, including ContainerFull.
    const bool s_Notified = g_Complete && CompleteBody(p_Body, p_Container);
    p_BecameFull = !s_Notified && s_After.count == s_After.capacity;
    return true;
}

bool BodyStorage::Closing(const void* p_Container) {
    const auto* s_Bytes = static_cast<const uint8_t*>(p_Container);
    return s_Bytes && *reinterpret_cast<const ZHM5BodyContainer_EBCState*>(s_Bytes + 0x18) == ZHM5BodyContainer_EBCState::BC_CLOSING;
}

void BodyStorage::AnimateContainer(void* p_Container, bool p_Start) {
    using State = ZHM5BodyContainer_EBCState;
    Contents s_Contents;
    if (!g_StartUpdate || !Read(p_Container, s_Contents) || s_Contents.count >= s_Contents.capacity)
        return;
    auto* s_Bytes = static_cast<uint8_t*>(p_Container);
    if (*reinterpret_cast<ZHM5BodyContainer_eBCCloseMode*>(s_Bytes + 0x78) != ZHM5BodyContainer_eBCCloseMode::BC_AUTOCLOSE)
        return;

    auto& s_State = *reinterpret_cast<State*>(s_Bytes + 0x18);
    if (p_Start && (s_State == State::BC_CLOSED || s_State == State::BC_CLOSING) && StartContainerTrack(s_Bytes))
        s_State = State::BC_OPENING;
    // The native timer only knows about the local player. Keep it alive while the
    // peer is still animating. It counts down on its own if packets stop.
    if (s_State == State::BC_OPEN)
        *reinterpret_cast<float*>(s_Bytes + 0x114) = 0.04f;
}

bool BodyStorage::GetPlayerBody(ZHitman5* p_Player, uint64_t p_ActiveMovements, ZActor*& p_Body, Action& p_Action, void** p_Container) {
    p_Body = nullptr;
    if (p_Container)
        *p_Container = nullptr;
    p_Action = Action::Drag;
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
        KickVictimMovement(),
    };
    for (const auto& s_Dump : s_Dumps)
        if ((p_ActiveMovements & (uint64_t { 1 } << static_cast<unsigned>(s_Dump.type))) != 0) {
            p_Action = s_Dump.type == Move::eMovementDumpBody ? Action::Container : Action::OverEdge;
            return ReadVictim(p_Player, s_Dump, p_Body, p_Container) && p_Body;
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

bool BodyStorage::TranslateRagdoll(const ZActor* p_Body, const float4& p_From, const float4& p_To) {
    const auto s_Delta = p_To - p_From;
    if (!p_Body || !p_Body->m_pRagdollHandler ||
        !(std::fabs(s_Delta.x) <= 500.f && std::fabs(s_Delta.y) <= 500.f && std::fabs(s_Delta.z) <= 500.f))
        return false;
    static const auto s_Layout = ResolveRagdollPlacement();
    return s_Layout.aspect && TranslateParts(p_Body->m_pRagdollHandler, s_Layout, p_From, s_Delta);
}

namespace {
// The drag movement hands the ragdoll a rotation followed by a world point.
// Only use the physics calls, never start a second local hero movement.
struct alignas(16) DragFrame {
    float4 rotation;
    float4 position;
};
static_assert(sizeof(DragFrame) == 32);

struct DragApi {
    bool (*begin)(ZRagdollHandler*, BoneId, int) = nullptr;
    void (*move)(ZRagdollHandler*, const DragFrame*) = nullptr;
    void (*end)(ZRagdollHandler*, bool) = nullptr;
};

template<size_t N>
bool DragEntryMatches(uintptr_t p_Entry, const uint8_t (&p_Bytes)[N]) noexcept {
    uint8_t s_Actual[N];
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(p_Entry), s_Actual, N, nullptr) &&
        std::memcmp(s_Actual, p_Bytes, N) == 0;
}

const DragApi& NativeDragApi() {
    static const auto s_Api = []() -> DragApi {
        // Check both the hero movement call sites and the handler entries. The
        // constraint slot and rigid part index must match the sender's reader.
        if (ConstraintOffset() != 0x80)
            return {};
        const auto s_Begin = CrashGuards::FindAll(
            "48 8B 49 70 45 33 C0 83 FA 07 41 0F 94 C0 48 8B 49 68 E8 ?? ?? ?? ?? 84 C0 74 ?? 48 8B 4B 70");
        const auto s_Move = CrashGuards::FindAll(
            "48 8B 4F 70 48 8D 54 24 50 0F 28 8C 24 B0 01 00 00 66 0F 7F 4C 24 60 0F 10 00 "
            "48 8B 49 68 0F 29 44 24 50 E8 ?? ?? ?? ?? 80 BF 31 01 00 00 00");
        const auto s_End = CrashGuards::FindAll(
            "48 8B 4B 70 B2 01 48 8B 49 68 E8 ?? ?? ?? ?? 48 8B 4B 70 E8 ?? ?? ?? ?? 0F 57 C0 48 8D 54 24 20");
        if (s_Begin.size() != 1 || s_Move.size() != 1 || s_End.size() != 1)
            return {};
        const auto s_Start = CallTarget(s_Begin.front() + 18);
        const auto s_Update = CallTarget(s_Move.front() + 35);
        const auto s_Stop = CallTarget(s_End.front() + 10);
        constexpr uint8_t c_Start[] { 0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x6C, 0x24, 0x20, 0x56, 0x57,
            0x41, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x83, 0xB9, 0xA8, 0, 0, 0, 0 };
        constexpr uint8_t c_Update[] { 0x40, 0x53, 0x48, 0x81, 0xEC, 0xA0, 0, 0, 0, 0x48, 0x83, 0xB9, 0x80, 0, 0, 0, 0 };
        constexpr uint8_t c_Stop[] { 0x40, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xF1, 0x48, 0x89, 0x6C,
            0x24, 0x38, 0x8B, 0x89, 0x88, 0, 0, 0 };
        if (!DragEntryMatches(s_Start, c_Start) || !DragEntryMatches(s_Update, c_Update) || !DragEntryMatches(s_Stop, c_Stop))
            return {};
        return { reinterpret_cast<decltype(DragApi::begin)>(s_Start), reinterpret_cast<decltype(DragApi::move)>(s_Update),
            reinterpret_cast<decltype(DragApi::end)>(s_Stop) };
    }();
    return s_Api;
}

void* DragConstraint(const ZRagdollHandler* p_Handler) {
    return *reinterpret_cast<void* const*>(reinterpret_cast<const uint8_t*>(p_Handler) + 0x80);
}

bool OwnsGrip(const BodyStorage::NativeDrag& p_Drag, const ZActor* p_Actor) {
    coop::DragLimb s_Limb {};
    return p_Actor && p_Drag.constraint && p_Actor->m_pRagdollHandler == p_Drag.handler &&
        DragConstraint(p_Drag.handler) == p_Drag.constraint && ReadDragGrip(p_Actor, 0x80, &s_Limb) >= 0 &&
        s_Limb == p_Drag.limb;
}
}

void BodyStorage::NativeDrag::Release(ZActor* p_Actor) {
    if (!constraint)
        return;
    const auto s_Owned = *this;
    *this = {};
    __try {
        if (OwnsGrip(s_Owned, p_Actor))
            NativeDragApi().end(s_Owned.handler, true);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool BodyStorage::NativeDrag::Drive(ZActor* p_Actor, coop::DragLimb p_Limb, const coop::Transform& p_Target) {
    const auto& s_Api = NativeDragApi();
    if (!s_Api.begin || !p_Actor || p_Limb == coop::DragLimb::None || p_Limb >= coop::DragLimb::Count)
        return false;
    if (constraint && limb != p_Limb)
        Release(p_Actor);
    __try {
        auto* s_Handler = p_Actor->m_pRagdollHandler;
        if (!s_Handler || p_Actor->m_bIsBeingDragged || p_Actor->m_bIsBeingDumped)
            return false;
        if (!constraint) {
            const auto s_Bone = c_GripBones[static_cast<size_t>(p_Limb)];
            alignas(16) SMatrix43 s_World;
            if (DragConstraint(s_Handler) || !WorldBone(p_Actor, s_Bone, s_World) ||
                !s_Api.begin(s_Handler, s_Bone, s_Bone == BoneId::HEAD ? 1 : 0))
                return false;
            constraint = DragConstraint(s_Handler);
            handler = s_Handler;
            limb = p_Limb;
        }
        if (!OwnsGrip(*this, p_Actor))
            return false;
        const auto& q = p_Target.rot;
        const auto& v = p_Target.pos;
        const DragFrame s_Frame { { q.x, q.y, q.z, q.w }, { v.x, v.y, v.z, 1.f } };
        s_Api.move(handler, &s_Frame);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uint32_t BodyStorage::CurrentMovementSlot() {
    static const uint32_t s_Slot = [] {
        const auto s_Sites = CrashGuards::FindAll(HeroMovement::c_SlotPattern);
        const uint32_t s_Found = s_Sites.size() == 1 ? HeroMovement::SlotFromCode(reinterpret_cast<const uint8_t*>(s_Sites.front()), sizeof(ZHitman5)) : 0;
        BlackBox::Note("victim", "hero's current movement: %s (%zu matches, slot 0x%x)", s_Found ? "found" : "not found", s_Sites.size(), s_Found);
        return s_Found;
    }();
    return s_Slot;
}

uint64_t BodyStorage::CurrentMovementMask(const ZHitman5* p_Player) {
    return HeroMovement::Mask(p_Player, CurrentMovementSlot(), ReadGuarded);
}

bool BodyStorage::Wounded(const ZActor* p_Actor) {
    static const auto s_Fields = [] {
        const auto s_Sites = CrashGuards::FindAll(WoundedFlag::c_Pattern);
        const auto s_Found = s_Sites.size() == 1 ? WoundedFlag::FromCode(reinterpret_cast<const uint8_t*>(s_Sites.front())) : WoundedFlag::Fields {};
        BlackBox::Note("victim", "wounded flag: %s (%zu matches)", s_Found ? "found" : "not found", s_Sites.size());
        return s_Found;
    }();
    return WoundedFlag::IsSet(p_Actor, s_Fields, ReadGuarded);
}

int32_t BodyStorage::CurrentMovementType(const ZHitman5* p_Player) {
    return HeroMovement::Type(p_Player, CurrentMovementSlot(), ReadGuarded);
}

void BodyStorage::SetLedgePartner(ZHitman5* p_Player, ZActor* p_Partner) {
    if (!p_Partner) {
        g_LedgePartner = nullptr;
        return;
    }
    if (!p_Player || g_LedgePartner.load() == p_Partner)
        return;

    constexpr uint8_t c_Push[] { 0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20, 0x57,
        0x48, 0x81, 0xEC, 0xB0, 0, 0, 0, 0xC6, 0x41, 0x70, 0 };
    constexpr uint8_t c_Refresh[] { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x80, 0xB9, 0xC0, 0x06, 0, 0, 0, 0x48, 0x8B, 0xD9 };
    constexpr uint8_t c_Pull[] { 0x48, 0x89, 0x5C, 0x24, 0x18, 0x56, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x70,
        0xC6, 0x41, 0x0D, 0, 0x48, 0x8D, 0xB1, 0xE0, 0x06, 0, 0 };
    constexpr uint8_t c_Kick[] { 0x48, 0x89, 0x5C, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x30, 0xC6, 0x41, 0x70, 0,
        0x48, 0x8B, 0xD9, 0xC6, 0x41, 0x0D, 0 };
    const bool s_Push = HookLedgeCheck<0, LedgeAction::Push>(p_Player, PushVictimMovement(), 13, c_Push);
    const bool s_Refresh = HookLedgeCheck<1, LedgeAction::Push>(p_Player, PushVictimMovement(), 5, c_Refresh);
    const bool s_Pull = HookLedgeCheck<2, LedgeAction::Pull>(p_Player, PullVictimMovement(), 13, c_Pull);
    const bool s_Kick = HookLedgeCheck<3, LedgeAction::Kick>(p_Player, KickVictimMovement(), 13, c_Kick);
    g_LedgePartner = p_Partner;
    CoopLog::Fmt(s_Push && s_Refresh && s_Pull && s_Kick ? coop::LogLevel::Info : coop::LogLevel::Warn, "partner",
        "window and ledge restrictions: push %d, refresh %d, pull %d, kick %d", s_Push, s_Refresh, s_Pull, s_Kick);
}

void BodyStorage::UninstallLedgeHooks() {
    g_LedgePartner = nullptr;
    for (auto& s_Hook : g_LedgeHooks) {
        if (s_Hook.slot && ReplaceCheck(s_Hook.slot, s_Hook.replacement, s_Hook.original))
            s_Hook.slot = nullptr;
    }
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
        ResolveTakeDown(),
        FindVictimMovement("4C 89 BF 34 04 00 00 44 88 BF 3C 04 00 00 C7 87 40 04 00 00 00 FF 00 FF 81 67 20 F9 EB FF FF "
            "EB ?? 49 8B FF 48 89 BB ?? ?? ?? ??", 39, Move::eMovementFiberWireKill),
        PullVictimMovement(),
        FindVictimMovement("44 89 BF 10 07 00 00 81 67 20 DF EF FF FF 44 88 BF 54 07 00 00 EB ?? 49 8B FF "
            "48 89 BB ?? ?? ?? ??", 29, Move::eMovementGrabVictim),
        PushVictimMovement(),
        FindVictimMovement("44 88 7F 70 C6 87 6B 02 00 00 01 44 89 BF C1 06 00 00 EB ?? 49 8B FF "
            "48 89 BB ?? ?? ?? ??", 26, Move::eMovementContextKill),
        KickVictimMovement(),
        // The finisher on a dazed or recovering NPC (ZHM5UnconsciousFinisher, a victim movement
        // with its actor at +0x50, as the game's own victim condition counts it): read from the
        // current-movement slot, since ReadVictim takes only the current movement anyway.
        VictimMovement { BodyStorage::CurrentMovementSlot(), Move::eMovementRecoveryFinisher },
        // The coup de grace (ZHM5MovementCoupDeGrace) keeps its victim as a TEntityRef at +0x60,
        // the actor at +0x68, from when it starts until it ends; its victim getter returns none.
        VictimMovement { BodyStorage::CurrentMovementSlot(), Move::eMovementCoupDeGrace, 0x68 },
    };
    for (const auto& s_Move : s_Movements) {
        ZActor* s_Victim = nullptr;
        if ((p_ActiveMovements & (uint64_t { 1 } << static_cast<unsigned>(s_Move.type))) &&
            ReadVictim(p_Player, s_Move, s_Victim) && s_Victim)
            return s_Victim;
    }
    if (p_ActiveMovements & (uint64_t { 1 } << static_cast<unsigned>(Move::eMovementCloseCombat))) {
        // Front-facing takedowns and combat use the opponent selected by the combat movement.
        static const auto s_Combat = ResolveCloseCombat();
        return ReadCloseCombatOpponent(p_Player, s_Combat);
    }
    return nullptr;
}

ZActor* BodyStorage::GetSubdueTarget(const ZHitman5* p_Player) {
    // SilentTakedown reads this selection before it registers an active movement.
    static const auto s_Fields = [] {
        SubdueTarget s_Result;
        const auto s_Sites = CrashGuards::FindAll(
            "48 8B 43 38 48 8B 88 ?? ?? ?? ?? 48 8B 81 ?? ?? ?? ?? 48 85 C0 74 ?? "
            "F6 80 78 11 00 00 02 74 ?? 48 8B 81 ?? ?? ?? ?? 48 8B 91 ?? ?? ?? ?? EB ?? "
            "33 C0 8B D0 48 89 43 58 48 89 53 60");
        if (s_Sites.size() != 1)
            return s_Result;
        const auto* s_Code = reinterpret_cast<const uint8_t*>(s_Sites.front());
        uint32_t s_HeroField, s_RefField, s_ActorField;
        std::memcpy(&s_HeroField, s_Code + 7, sizeof(s_HeroField));
        std::memcpy(&s_RefField, s_Code + 35, sizeof(s_RefField));
        std::memcpy(&s_ActorField, s_Code + 14, sizeof(s_ActorField));
        if (s_HeroField && s_HeroField <= sizeof(ZHitman5) - sizeof(void*) && s_HeroField % alignof(void*) == 0 &&
            s_RefField && s_RefField <= 0x200 && s_RefField % alignof(void*) == 0 && s_ActorField == s_RefField + sizeof(ZEntityRef))
            s_Result = { s_HeroField, s_RefField };
        return s_Result;
    }();
    return p_Player && s_Fields.selector ? ReadSubdueTarget(p_Player, s_Fields) : nullptr;
}

bool BodyStorage::IsHidden(const ZActor* p_Body) {
    // SetBodyHidden tests byte 0x117C, mask 0x20. Both supported SDKs name bit 37 m_bUnk37.
    return p_Body && p_Body->m_bUnk37;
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
        p_Body->m_bUnk37 = true;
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
