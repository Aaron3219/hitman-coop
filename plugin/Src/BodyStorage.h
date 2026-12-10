#pragma once

#include <array>

#include <Glacier/ZEntity.h>

class ZActor;
class ZHitman5;

namespace BodyStorage {

struct Contents {
    std::array<TEntityRef<ZActor>, 2> actors {};
    uint32_t count = 0;
    uint32_t capacity = 0;
};

// The engine's body-container inventory and its native insertion routine.
bool Available();
bool Read(const void* p_Container, Contents& p_Out);
bool Store(const TEntityRef<ZActor>& p_Body, const ZEntityRef& p_Ref, void* p_Container, bool& p_BecameFull);
// The target owned by the active player movement. Dumping takes it over from dragging.
bool GetPlayerBody(ZHitman5* p_Player, uint64_t p_ActiveMovements, ZActor*& p_Body, bool& p_Dumping);
// Rig index of the limb held by the native drag constraint, or -1.
int32_t DragGripBone(const ZActor* p_Body);
ZActor* GetPairedVictim(ZHitman5* p_Player, uint64_t p_ActiveMovements);
void MarkHidden(ZActor* p_Body);
void ClearActorIcon(ZActor* p_Body);

}
