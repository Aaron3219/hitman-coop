#pragma once
#include "coop/BodyHandling.h"

#include <array>
#include "coop/Protocol.h"

#include <Glacier/ZEntity.h>

class ZActor;
class ZHM5BaseCharacter;
class ZHitman5;
class ZRagdollHandler;
struct float4;

namespace BodyStorage {

void AlignBodyIcons(float p_Height);

struct Contents {
    std::array<TEntityRef<ZActor>, 2> actors {};
    uint32_t count = 0;
    uint32_t capacity = 0;
};

// The engine's body-container inventory and its native insertion routine.
bool Available();
bool Read(const void* p_Container, Contents& p_Out);
bool Store(const TEntityRef<ZActor>& p_Body, const ZEntityRef& p_Ref, void* p_Container, bool& p_BecameFull);
void AnimateContainer(void* p_Container, bool p_Start);
bool Closing(const void* p_Container);
bool IsHidden(const ZActor* p_Body);
struct TorsoRig {
    int32_t hip = -1;
    int32_t chest = -1;
};
bool WorldJoints(const ZActor* p_Actor, coop::BodyJoints& p_Out, TorsoRig* p_Rig = nullptr) noexcept;
enum class Action { Drag, Container, OverEdge };
// The native disposal movement owns the target after dragging gives it up.
bool GetPlayerBody(ZHitman5* p_Player, uint64_t p_ActiveMovements, ZActor*& p_Body, Action& p_Action, void** p_Container = nullptr);
// Relocate all the live rigid bodies by the same world delta, preserving the ragdoll's joints.
bool TranslateRagdoll(const ZActor* p_Body, const float4& p_From, const float4& p_To);
bool WorldGrip(const ZActor* p_Body, coop::DragLimb p_Limb, coop::Transform& p_Out);
coop::DragGrip DragContact(const ZActor* p_Body);
bool HandFrame(const ZHM5BaseCharacter* p_Actor, coop::Transform& p_Out);
struct ArmRig {
    int32_t shoulder, elbow, wrist, thumb, middle, index, little;
};
bool ReadArmRig(const ZActor* p_Actor, bool p_Left, ArmRig& p_Rig, coop::Vec3& p_Pinch);
std::optional<coop::Vec3> LimbAxis(const ZActor* p_Body, coop::DragLimb p_Limb,
    const coop::Pose& p_Pose, coop::Quat p_EndRotation);
// A borrowed handler and exactly the constraint this replica created. Never
// release a replacement constraint owned by the local player or NPC AI.
struct NativeDrag {
    ZRagdollHandler* handler = nullptr;
    void* constraint = nullptr;
    coop::DragLimb limb = coop::DragLimb::None;

    bool Drive(ZActor* p_Actor, coop::DragLimb p_Limb, const coop::Transform& p_Target);
    void Release(ZActor* p_Actor);
};
// The hero's current movement as a mask, "1 << EBaseMovementType" (0: none or unreadable), what
// GetPairedVictim and GetPlayerBody take (see HeroMovement.h), and its type (-1: none).
uint64_t CurrentMovementMask(const ZHitman5* p_Player);
int32_t CurrentMovementType(const ZHitman5* p_Player);
// The hero's offset of its current movement, found from the game's code (0: not found).
uint32_t CurrentMovementSlot();
// The local hero may only select ordinary NPCs for the window and ledge actions.
void SetLedgePartner(ZHitman5* p_Player, ZActor* p_Partner);
void UninstallLedgeHooks();
ZActor* GetPairedVictim(ZHitman5* p_Player, uint64_t p_ActiveMovements);
// Dazed by a fist fight, so 47 can still finish it with a coup de grace (see WoundedFlag.h). The
// game's query tests only this; the caller also checks it is alive and not pacified.
bool Wounded(const ZActor* p_Actor);
ZActor* GetSubdueTarget(const ZHitman5* p_Player);
void MarkHidden(ZActor* p_Body);
void ClearActorIcon(ZActor* p_Body);

}
