#pragma once

// (The SDK's EntityFactory.h needs these two before it.)
#include <Glacier/ZObject.h>
#include <Glacier/ZEntity.h>
#include <Glacier/EntityFactory.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "SceneKeys.h"

// Reading and signalling the game's placed entities through its own reflection data, so it holds
// across game versions: what a template's members are called and keyed by, where a property is, and
// an entity's pins.
namespace Entities {
// A template factory's live blueprint; none once the game has let it go.
const STemplateEntityBlueprint* TemplateOf(ZEntityBlueprintFactoryBase* p_Blueprint);
std::string_view MemberName(const STemplateBlueprintSubEntity& p_Member);

// Resolve once per factory walk. Keep the live blueprint path for resources loaded before
// the plugin and SDK builds that still expose the source data.
struct MemberKeys {
    const STemplateEntityBlueprint* live;
    std::shared_ptr<const SceneKeys::Conversations::Members> captured;

    uint64_t Hop(uint64_t p_Parent, uint64_t p_Id) const {
        if (captured)
            return SceneKeys::Hop(p_Parent, captured->Part(p_Id));
        return SceneKeys::Hop(p_Parent, live ? SceneKeys::TemplateMemberPart(p_Id, live->rootEntityIndex,
            live->subEntities, [](const STemplateBlueprintSubEntity& p_Sub) { return p_Sub.entityId; }, MemberName) : p_Id);
    }
};

MemberKeys KeysFor(const SceneKeys::Conversations& p_Catalog, ZEntityBlueprintFactoryBase* p_Factory);

// A property's address in an entity, found by name in the running game's reflection data (so it
// holds across game versions). Only for plain fields (no getter).
const uint8_t* PropertyAddress(const ZEntityRef& p_Ref, const char* p_Name, std::string_view* p_TypeName = nullptr);
const uint8_t* PropertyAddress(const ZEntityRef& p_Ref, uint32_t p_Id, std::string_view* p_TypeName = nullptr);
// The name of an entity's own class, empty if it cannot be read.
std::string NativeTypeName(const ZEntityRef& p_Ref);

// Memory and types the game may have freed meanwhile: false instead of a crash.
bool ProbeBytes(const void* p_At, uint8_t* p_Out, size_t p_Size) noexcept;
bool PokeBytes(void* p_At, const uint8_t* p_In, size_t p_Size) noexcept;
bool ProbeTypeName(const STypeID* p_Type, char* p_Out, size_t p_Size) noexcept;

bool HasMissionInput(const ZEntityRef& p_Ref, uint32_t p_Pin);
// What became of a pin signalled.
enum class PinSignal : uint8_t {
    Ran,
    NoInput, // the entity has no such input: nothing happened
    Blocked, // a replay must not touch it (WorldScript::BlocksReplay): nothing happened
    Threw,   // the game threw it out, and part of its wiring may have run
};
PinSignal TrySignalMissionPin(const ZEntityRef& p_Ref, uint32_t p_Pin, const ZObjectRef& p_Data, bool p_Input) noexcept;
// The same where only whether it ran matters.
bool SignalMissionPin(const ZEntityRef& p_Ref, uint32_t p_Pin, const ZObjectRef& p_Data, bool p_Input) noexcept;
}
