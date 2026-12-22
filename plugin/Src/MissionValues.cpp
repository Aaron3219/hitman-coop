#include "MissionValues.h"

#include "BlackBox.h"
#include "Log.h"
#include "WorldScript.h"
#include "coop/Catalogue.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>

#include <Glacier/ZTypeRegistry.h>

#include "Globals.h"

using namespace Entities;

namespace {
coop::state::Value::Kind ValueKind(CatalogueRules::Kind p_Kind) {
    switch (p_Kind) {
    case CatalogueRules::Kind::Int:
    case CatalogueRules::Kind::Machine: return coop::state::Value::Kind::Int;
    default: return coop::state::Value::Kind::Bool; // a bool, or whether a state is current
    }
}

// A machine's list names each state by the entity placed for it (State, StateConditional, a helper
// with a State inside) and by the ZStateEntity interface it exposes: the state itself. Where in that
// object the entity's own reference and its m_bIsCurrent are is the same for every state, and is
// taken from one the walk found on its own.
struct StateLayout {
    ptrdiff_t entity = 0, current = 0;
};

std::optional<StateLayout> LayoutOf(const ZEntityRef& p_State, const uint8_t* p_Current) {
    const STypeID* s_Type = (*Globals::TypeRegistry)->GetTypeID(ZString("ZStateEntity"));
    const auto* s_Interface = s_Type ? static_cast<const uint8_t*>(p_State.QueryInterface(s_Type)) : nullptr;
    if (!s_Interface || !p_Current)
        return {};
    return StateLayout { reinterpret_cast<const uint8_t*>(p_State.m_pObj) - s_Interface, p_Current - s_Interface };
}
}

void MissionValues::Capture(uint64_t p_Resource, const STemplateEntityBlueprint& p_Data) {
    if (p_Data.rootEntityIndex < 0 || static_cast<size_t>(p_Data.rootEntityIndex) >= p_Data.subEntities.size())
        return;
    const bool s_Value = CatalogueRules::IsValueTemplate(MemberName(p_Data.subEntities[p_Data.rootEntityIndex]));
    std::lock_guard s_Lock(m_TemplatesMutex);
    m_Templates[p_Resource] = s_Value;
}

bool MissionValues::IsValueTemplate(ZEntityBlueprintFactoryBase* p_Factory) {
    if (!p_Factory || !p_Factory->IsTemplateEntityBlueprintFactory())
        return false;
    const uint64_t s_Rid = p_Factory->m_ridResource.GetID();
    {
        std::lock_guard s_Lock(m_TemplatesMutex);
        if (const auto s_It = m_Templates.find(s_Rid); s_It != m_Templates.end())
            return s_It->second;
    }
    // Loaded before the mod: from the live blueprint, where the game still has it.
    bool s_Value = false;
    if (const auto* s_Live = TemplateOf(p_Factory); s_Live && s_Live->rootEntityIndex >= 0 &&
        static_cast<size_t>(s_Live->rootEntityIndex) < s_Live->subEntities.size())
        s_Value = CatalogueRules::IsValueTemplate(MemberName(s_Live->subEntities[s_Live->rootEntityIndex]));
    std::lock_guard s_Lock(m_TemplatesMutex);
    m_Templates[s_Rid] = s_Value;
    return s_Value;
}

void MissionValues::Clear() {
    m_Built = false;
    m_Bricks.clear();
    m_Entries.clear();
    m_Slots.clear();
    m_ApplyCounts.clear();
}

std::vector<MissionValues::Holder> MissionValues::FindHolders(const std::vector<std::pair<ZEntityRef, uint64_t>>& p_Parts,
    const SceneKeys::Conversations& p_Conversations, const std::unordered_set<const void*>& p_Private,
    const std::unordered_set<const void*>& p_Stepped, LeftOut& p_LeftOut) {
    std::vector<Holder> s_Holders;
    std::unordered_set<const void*> s_Seen;
    for (uint32_t b = 0; b < p_Parts.size(); ++b) {
        const auto& [s_Part, s_PartKey] = p_Parts[b];
        const auto Add = [&](uint64_t p_Key, const ZEntityRef& p_Ref, bool p_Steps) {
            std::string s_Name = NativeTypeName(p_Ref);
            const auto s_Rule = CatalogueRules::Classify(s_Name);
            // A template whose root is the holder shows it twice, as the placement and as its
            // member: one entity, one key.
            if (!CatalogueRules::InCatalogue(s_Rule.kind) || !s_Seen.insert(p_Ref.m_pObj).second)
                return;
            if (p_Private.contains(p_Ref.m_pObj)) {
                ++p_LeftOut.oneSided;
                return;
            }
            const auto* s_At = PropertyAddress(p_Ref, s_Rule.field);
            // Not read as "false" and reported equal: left out, so the two games' digests differ where
            // only one can read it, and main's sharing keeps it.
            if (!s_At) {
                if (++p_LeftOut.unreadable <= 5)
                    CoopLog::Warn("catalog", s_Name + " has no " + s_Rule.field + " in this version of the game");
                return;
            }
            s_Holders.push_back({ p_Key, b, { s_At, ValueKind(s_Rule.kind), p_Ref, s_Rule, std::move(s_Name), p_Steps || s_Rule.kind == CatalogueRules::Kind::Int, {} } });
        };
        // Mission state only (CatalogueRules::IsValueTemplate): what the brick places directly,
        // and what sits inside value templates placed there; nothing inside anything else.
        std::function<void(ZEntityType**, ZEntityBlueprintFactoryBase*, uint64_t, bool, int)> s_Walk =
            [&](ZEntityType** p_Entity, ZEntityBlueprintFactoryBase* p_Blueprint, uint64_t p_Key, bool p_Steps, int p_Depth) {
                if (!p_Entity || !p_Blueprint || p_Depth > 8)
                    return;
                const int64_t s_Count = p_Blueprint->GetSubEntitiesCount();
                const auto s_Keys = s_Count > 0 ? KeysFor(p_Conversations, p_Blueprint) : MemberKeys {};
                for (int i = 0; i < s_Count; ++i) {
                    ZEntityType** s_Sub = p_Blueprint->GetSubEntity(p_Entity, i);
                    if (!s_Sub)
                        continue;
                    const uint64_t s_Key = s_Keys.Hop(p_Key, p_Blueprint->GetSubEntityId(i));
                    // The input can be the template's, which hands it on to the holder inside.
                    const bool s_Steps = p_Steps || p_Stepped.contains(s_Sub);
                    Add(s_Key, ZEntityRef(s_Sub), s_Steps);
                    auto* s_Child = p_Blueprint->GetSubEntityBlueprint(i);
                    if (IsValueTemplate(s_Child))
                        s_Walk(s_Sub, s_Child, s_Key, s_Steps, p_Depth + 1);
                }
            };
        Add(s_PartKey, s_Part, false);
        s_Walk(s_Part.m_pObj, s_Part.GetBlueprintFactory(), s_PartKey, false, 0);
    }
    return s_Holders;
}

// Once every part is walked: a machine's list may name a state in another one. A machine is whole, or
// not in the catalogue at all. Its states are never keys of their own, also where it is left out:
// alone, "not current" could not be applied to one.
MissionValues::Machines MissionValues::ResolveMachines(std::vector<Holder>& p_Holders) {
    Machines s_Out;
    std::optional<StateLayout> s_Layout;
    for (const auto& h : p_Holders)
        if (!s_Layout && h.slot.rule.kind == CatalogueRules::Kind::State)
            s_Layout = LayoutOf(h.slot.ref, h.slot.at);
    for (auto& h : p_Holders) {
        if (h.slot.rule.kind != CatalogueRules::Kind::Machine)
            continue;
        const auto* s_List = reinterpret_cast<const TArray<TEntityRef<ZEntityImpl>>*>(h.slot.at);
        bool s_Whole = s_List && s_Layout;
        for (size_t i = 0; s_List && s_Layout && i < s_List->size(); ++i) {
            const auto* s_Interface = reinterpret_cast<const uint8_t*>((*s_List)[i].m_pInterfaceRef);
            ZEntityRef s_State;
            if (s_Interface)
                s_State.m_pObj = reinterpret_cast<decltype(s_State.m_pObj)>(const_cast<uint8_t*>(s_Interface + s_Layout->entity));
            const uint8_t* s_At = s_Interface ? s_Interface + s_Layout->current : nullptr;
            uint8_t s_Now = 0;
            if (!s_Interface || NativeTypeName(s_State) != "ZStateEntity" || PropertyAddress(s_State, "m_bIsCurrent") != s_At || !ProbeBytes(s_At, &s_Now, 1)) {
                CoopLog::Fmt(coop::LogLevel::Warn, "catalog", "state machine %016llx: state %zu of %zu %s", static_cast<unsigned long long>(h.key), i,
                    static_cast<size_t>(s_List->size()), s_Interface ? ("is a " + NativeTypeName(s_State)).c_str() : "is not set");
                s_Whole = false;
                continue;
            }
            s_Out.states.insert(s_State.m_pObj);
            h.slot.states.emplace_back(s_State, s_At);
        }
        if (!s_Whole || h.slot.states.empty()) {
            s_Out.leftOut += !s_Whole;
            h.slot.states.clear();
        }
        else
            ++s_Out.whole;
    }
    return s_Out;
}

void MissionValues::Build(const std::vector<std::pair<ZEntityRef, uint64_t>>& p_Parts, const SceneKeys::Conversations& p_Conversations,
    const std::unordered_set<const void*>& p_Private, const std::unordered_set<const void*>& p_Stepped) {
    Clear();
    const auto s_Start = std::chrono::steady_clock::now();
    LeftOut s_LeftOut;
    auto s_Holders = FindHolders(p_Parts, p_Conversations, p_Private, p_Stepped, s_LeftOut);
    const auto s_Machines = ResolveMachines(s_Holders);

    // A brick is named by its key: two scene parts can share a resource id (the scene's root and a
    // brick of the same resource), and their keys tell them apart.
    std::vector<std::vector<coop::catalogue::Entry>> s_Digests(p_Parts.size());
    size_t s_Steps = 0;
    for (auto& h : s_Holders) {
        if (h.slot.rule.kind == CatalogueRules::Kind::Machine ? h.slot.states.empty() : s_Machines.states.contains(h.slot.ref.m_pObj))
            continue;
        s_Digests[h.brick].push_back({ h.key, static_cast<uint8_t>(h.slot.rule.kind) });
        m_Entries.push_back({ h.key, h.brick, h.slot.kind, h.slot.steps });
        s_Steps += h.slot.steps;
        m_Slots.push_back(std::move(h.slot));
    }
    for (size_t b = 0; b < p_Parts.size(); ++b)
        m_Bricks.push_back({ p_Parts[b].second, coop::catalogue::Digest(std::move(s_Digests[b])) });
    m_Built = true;
    CoopLog::Fmt(coop::LogLevel::Info, "catalog", "mission catalogue: %zu keys in %zu bricks, %zu of them state machines (%zu left out: a state not found), "
        "%zu stepped from what they hold, %zu values left out as one player's own, %zu that cannot be read, built in %.0f ms", m_Entries.size(), m_Bricks.size(), s_Machines.whole,
        s_Machines.leftOut, s_Steps, s_LeftOut.oneSided, s_LeftOut.unreadable,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s_Start).count());
}

std::optional<coop::state::Value> MissionValues::ReadSlot(const Slot& p_Slot) {
    using coop::state::Value;
    if (p_Slot.rule.kind == CatalogueRules::Kind::Machine) {
        for (size_t i = 0; i < p_Slot.states.size(); ++i) {
            uint8_t s_Current = 0;
            if (!ProbeBytes(p_Slot.states[i].second, &s_Current, 1))
                return {};
            if (s_Current)
                return Value::Int(static_cast<int64_t>(i));
        }
        return Value::Int(-1);
    }
    uint8_t s_Raw[4] {};
    if (!p_Slot.at || !ProbeBytes(p_Slot.at, s_Raw, p_Slot.kind == Value::Kind::Bool ? 1 : 4))
        return {};
    if (p_Slot.kind == Value::Kind::Bool)
        return Value::Bool(s_Raw[0] != 0);
    int32_t v;
    std::memcpy(&v, s_Raw, 4);
    return Value::Int(v);
}

void MissionValues::Read(std::vector<coop::state::Value>& p_Values) const {
    p_Values.resize(m_Slots.size());
    for (size_t i = 0; i < m_Slots.size(); ++i)
        if (const auto s_Value = ReadSlot(m_Slots[i]))
            p_Values[i] = *s_Value;
}

coop::ApplyOutcome MissionValues::Apply(size_t p_Entry, const coop::state::Value& p_Value, coop::state::Value& p_ReadBack) {
    using coop::ApplyOutcome;
    if (p_Entry >= m_Slots.size())
        return ApplyOutcome::Gone;
    const auto& s_Slot = m_Slots[p_Entry];
    const auto s_Before = ReadSlot(s_Slot);
    if (!s_Before)
        return ApplyOutcome::Gone;
    p_ReadBack = *s_Before;
    // Signalling a value it holds would run its wiring again, and one applied just before may have set
    // this one.
    if (*s_Before == p_Value)
        return ApplyOutcome::Already;

    // A machine takes a state by that state's own input; "none current" cannot be asked for.
    const bool s_Machine = s_Slot.rule.kind == CatalogueRules::Kind::Machine;
    if (s_Machine && (p_Value.i < 0 || p_Value.i >= static_cast<int64_t>(s_Slot.states.size())))
        return ApplyOutcome::Refused;
    const ZEntityRef s_Target = s_Machine ? s_Slot.states[static_cast<size_t>(p_Value.i)].first : s_Slot.ref;

    using How = CatalogueRules::ApplyStep::How;
    const BlackBox::Guarded s_Guarded("applying the partner's mission value");
    const WorldScript::ReplayScope s_Scope;
    const auto s_Plan = CatalogueRules::ApplyPlan(s_Slot.rule, s_Machine || p_Value.i != 0);
    const auto* s_Took = CatalogueRules::FirstThatTakes(s_Plan, [&](const CatalogueRules::ApplyStep& p_Step) {
        using CatalogueRules::StepResult;
        if (p_Step.how == How::Field) {
            uint8_t s_Raw[4] {};
            const int32_t v = static_cast<int32_t>(p_Value.i);
            std::memcpy(s_Raw, &v, 4); // little endian: a bool is its first byte
            return PokeBytes(const_cast<uint8_t*>(s_Slot.at), s_Raw, s_Slot.kind == coop::state::Value::Kind::Bool ? 1 : 4) ? StepResult::Took : StepResult::Stop;
        }
        ZObjectRef s_Data;
        if (p_Step.how == How::PinWithValue) {
            if (s_Slot.kind == coop::state::Value::Kind::Int)
                s_Data.Replace(static_cast<int32>(p_Value.i));
            else
                s_Data.Replace(p_Value.i != 0);
        }
        switch (TrySignalMissionPin(s_Target, WorldScript::PinId(p_Step.pin), s_Data, true)) {
        case PinSignal::Ran: return StepResult::Took;
        case PinSignal::NoInput: return StepResult::NotThere;
        default: return StepResult::Stop;
        }
    });
    const char* s_Way = !s_Took ? nullptr : s_Took->how == How::Field ? "field" : s_Took->pin;
    ++m_ApplyCounts[s_Slot.type][s_Way ? s_Way : "refused"];
    if (const auto s_After = ReadSlot(s_Slot))
        p_ReadBack = *s_After;
    return s_Way ? ApplyOutcome::Applied : ApplyOutcome::Refused;
}

std::vector<ZEntityRef> MissionValues::EntitiesOf(size_t p_Entry) const {
    const auto& s_Slot = m_Slots.at(p_Entry);
    std::vector<ZEntityRef> s_Out { s_Slot.ref };
    for (const auto& [s_State, s_At] : s_Slot.states)
        s_Out.push_back(s_State);
    return s_Out;
}

std::string MissionValues::DescribeApplies() const {
    std::string s_Out;
    for (const auto& [s_Type, s_Ways] : m_ApplyCounts) {
        s_Out += s_Type + ":";
        for (const auto& [s_Way, s_Count] : s_Ways)
            s_Out += " " + s_Way + " " + std::to_string(s_Count);
        s_Out += "; ";
    }
    return s_Out.empty() ? "nothing applied" : s_Out;
}
