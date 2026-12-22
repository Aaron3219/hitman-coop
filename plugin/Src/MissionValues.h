#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "CatalogueRules.h"
#include "Entities.h"
#include "coop/MissionWorld.h"

// The loaded mission's value holders (docs/sync-design.md, 4.1): finds them once per scene, reads what
// they hold, and sets the host's values through their own inputs. Which holders count, and how each is
// set, is in CatalogueRules.h.
class MissionValues {
public:
    // A template's blueprint loads (resource loader thread): whether it only holds a value.
    void Capture(uint64_t p_Resource, const STemplateEntityBlueprint& p_Data);

    // Walks the scene's parts, each with its key. p_Private: values that are one player's own. p_Stepped:
    // what an input steps from what it holds (CatalogueRules::StepsValue), or the template it is in.
    void Build(const std::vector<std::pair<ZEntityRef, uint64_t>>& p_Parts, const SceneKeys::Conversations& p_Conversations,
        const std::unordered_set<const void*>& p_Private, const std::unordered_set<const void*>& p_Stepped);
    bool Built() const { return m_Built; }
    // The scene is cleared.
    void Clear();

    const std::vector<coop::catalogue::BrickDigest>& Bricks() const { return m_Bricks; }
    const std::vector<coop::MissionCatalogueEntry>& Entries() const { return m_Entries; }
    // Every holder's value; one that cannot be read keeps what p_Values has for it.
    void Read(std::vector<coop::state::Value>& p_Values) const;
    // As coop::IMissionWorld::ApplyMissionValue.
    coop::ApplyOutcome Apply(size_t p_Entry, const coop::state::Value& p_Value, coop::state::Value& p_ReadBack);
    // The holder of an entry, and a state machine's states.
    std::vector<ZEntityRef> EntitiesOf(size_t p_Entry) const;

    // How values were applied since Build, per type and way ("SetTrue", "field", "refused"), for the test channel.
    std::string DescribeApplies() const;

private:
    struct Slot {
        const uint8_t* at = nullptr; // the field that holds it; a machine's: the list of its states
        coop::state::Value::Kind kind = coop::state::Value::Kind::Bool;
        ZEntityRef ref;
        CatalogueRules::Rule rule;
        std::string type;
        bool steps = false;
        std::vector<std::pair<ZEntityRef, const uint8_t*>> states; // a machine's, in its order, with where each says it is current
    };
    struct Holder {
        uint64_t key;
        uint32_t brick;
        Slot slot;
    };
    struct LeftOut {
        size_t oneSided = 0;   // one player's own
        size_t unreadable = 0; // their field is not where it should be in this game version
    };
    struct Machines {
        std::unordered_set<const void*> states; // of all of them: never keys of their own
        size_t whole = 0, leftOut = 0;
    };

    std::vector<Holder> FindHolders(const std::vector<std::pair<ZEntityRef, uint64_t>>& p_Parts, const SceneKeys::Conversations& p_Conversations,
        const std::unordered_set<const void*>& p_Private, const std::unordered_set<const void*>& p_Stepped, LeftOut& p_LeftOut);
    static Machines ResolveMachines(std::vector<Holder>& p_Holders);
    bool IsValueTemplate(ZEntityBlueprintFactoryBase* p_Factory);
    // What a holder has now; nothing if it cannot be read.
    static std::optional<coop::state::Value> ReadSlot(const Slot& p_Slot);

    bool m_Built = false;
    std::vector<coop::catalogue::BrickDigest> m_Bricks;
    std::vector<coop::MissionCatalogueEntry> m_Entries;
    std::vector<Slot> m_Slots; // as m_Entries
    std::map<std::string, std::map<std::string, uint32_t>> m_ApplyCounts;

    // Which templates only hold a value (CatalogueRules::IsValueTemplate), by blueprint resource: told by
    // their root entity's name as they load, or from the live blueprint for one loaded before the mod.
    std::mutex m_TemplatesMutex;
    std::unordered_map<uint64_t, bool> m_Templates;
};
