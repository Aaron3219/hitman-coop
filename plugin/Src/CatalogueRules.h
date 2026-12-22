#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Which placed entities hold shared mission state, and where (docs/sync-design.md, 4.1). Decided by
// the entity's type alone, so both games decide the same: the types that keep a value of their own.
// Every other value type works one out from others or passes one on (`_Get`, `_Poll`,
// `_Operation...`, `_EntityProperty`, `_Proxy`, comparators, delayed values) and is never synced:
// the game works it out again from what is. The list and the fields come from the types found in a
// running mission (`catalogue types`), and match tools/mission-census.py's "values and states".
// ZPersistentBool is none of them: it is what the player's profile keeps from one playthrough to the next
// ("Completed Death In The family"), so it is theirs. No scene or Talk To in any mission reads or sets one.
namespace CatalogueRules {

// Machine: a state controller, whose value is the index of its current state in its own list
// (m_States). Its states are not keys of their own: only one of them is current, "not current"
// cannot be applied to one alone, and a list with one state missing would leave a game where it
// was without anyone seeing it (Dartmoor's "Primary loop" has a StateConditional among its States).
enum class Kind : uint8_t { None, Bool, Int, Float, State, Machine };

// How the guest applies the host's value (docs/sync-design.md, 4.6): its native absolute input
// where the type has one (E22), else its field. Writing the field skips the wiring, so it is the
// last resort; a state is made current through its input and never written.
enum class Apply : uint8_t { None, BoolPins, SetValue, FieldOnly, State };

struct Rule {
    Kind kind = Kind::None;
    const char* field = nullptr; // the property that holds the value (a state: whether it is current)
    Apply apply = Apply::None;
};

inline Rule Classify(std::string_view p_Type) {
    struct Entry {
        std::string_view type;
        Rule rule;
    };
    static constexpr Entry c_Rules[] = {
        { "ZValueBoolBasic", { Kind::Bool, "m_bValue", Apply::BoolPins } },
        { "ZValueBool", { Kind::Bool, "m_bValue", Apply::BoolPins } },
        { "ZHM5ValueEntity_bool", { Kind::Bool, "m_Value", Apply::SetValue } },
        { "ZValueInt_Basic", { Kind::Int, "m_nValue", Apply::SetValue } },
        { "ZValueInt", { Kind::Int, "m_nValue", Apply::FieldOnly } },
        { "ZHM5ValueEntity_int32", { Kind::Int, "m_Value", Apply::SetValue } },
        { "ZValueFloat_Basic", { Kind::Float, "m_fValue", Apply::SetValue } },
        { "ZValueFloat", { Kind::Float, "m_fValue", Apply::FieldOnly } },
        { "ZHM5ValueEntity_float32", { Kind::Float, "m_Value", Apply::SetValue } },
        { "ZStateEntity", { Kind::State, "m_bIsCurrent", Apply::State } },
        { "ZStateControllerEntity", { Kind::Machine, "m_States", Apply::State } },
    };
    for (const auto& e : c_Rules)
        if (e.type == p_Type)
            return e.rule;
    return {};
}

// Floats are not mission state: over every mission in the game, no condition of a scene or Talk To
// refers to one, and one of 5,432 values they read or set is a float (tools/mission-census.py
// --catalogue; it times a scene's cooldown, whose bool is synced). What
// bricks keep in them is worked out every frame from the game's own player and sound: 47's
// position, an audio level (the apply test, sync-evidence.md).
inline bool InCatalogue(Kind p_Kind) {
    return p_Kind != Kind::None && p_Kind != Kind::Float;
}

// What only ever reports a game's own player, sound, camera or effects. A value written by nothing
// else is that game's own (wind in the foliage, "47 is in sight"), however it is used: synced, the
// two games would take it back from each other for as long as they differ. Told by the engine's own
// types; over every mission in the game none of them is the only writer of a value that a scene or a
// Talk To reads or sets (tools/mission-census.py --catalogue checks it).
inline bool IsLocalWriter(std::string_view p_Type) {
    static constexpr std::string_view c_Types[] = {
        "zaieventemitterentity", "zaudioevententity", "zcurveevaluator", "zfloatrangecomparatorentity", "zherosensorconditionentity",
        "zherostateconditionentity", "zhm5hmstatesoundcontroller", "zhm5instinctsoundcontroller", "zhm5trespasssoundcontroller",
        "zmenusoundcontrollerentity", "zparticleemitterboxentity", "zparticleemitterpointentity", "zplayerinvegetationqueryentity",
        "zrangetestentity", "zsoundambienceinsideoutsideswitch", "zsoundambiencetrigger", "ztriggerswitchentity", "zuioptioncondition",
        "zwaveformgeneratorentity", "zweaponsoundcontroller" };
    std::string s_Name(p_Type);
    for (char& c : s_Name)
        c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    for (const auto& t : c_Types)
        if (t == s_Name)
            return true;
    return false;
}

// Inputs that step a value from what it holds. Both games run the wiring that does it, so one's step must
// never be given to the other, which takes its own (core/include/coop/StateStream.h, StateGuest::Steps).
inline bool StepsValue(std::string_view p_Pin) {
    return p_Pin == "Increment" || p_Pin == "Decrement" || p_Pin == "Toggle" || p_Pin == "NextState" || p_Pin == "PreviousState";
}

// Mission state is what a brick holds as mission state, not what the things it places hold for
// themselves (docs/sync-design.md, check C6): a state holder placed directly in a brick, or inside
// a value template placed there (one level or several, value templates only). A value template is
// one of the engine's templates that keeps a value of its own, told by its root entity's name: State,
// ValueBool_Basic, ValueInt_StepCount, ValueBool_Timeout... One that works a value out (_Get, _Set,
// _Poll, _Operation, _Preserved, interpolators...) is derived and left out. Everything inside
// anything else (an NPC, an act, a story scene, a prop, a sensor, a music or HUD system) belongs to
// that thing: its driver or its own channel keeps it, and the scene table runs scenes.
// A StateControl is walked into for its controller.
inline bool IsValueTemplate(std::string_view p_RootName) {
    std::string s_Name(p_RootName);
    for (char& c : s_Name)
        c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    const bool s_Value = s_Name == "state" || s_Name == "statecontrol" || s_Name.starts_with("state_") || s_Name.starts_with("valuebool") ||
        s_Name.starts_with("valueint");
    if (!s_Value || s_Name.find("interpolator") != std::string::npos)
        return false;
    static constexpr std::string_view c_WorkedOut[] = { "_set", "_get", "_operation", "_operation_signal", "_poll", "_changed", "_comparator",
        "_proxy", "_delayed", "_preserved", "_evaluation", "_entityproperty" };
    for (const auto& suffix : c_WorkedOut)
        if (s_Name.ends_with(suffix))
            return false;
    return true;
}

// The ways to try, in order, until one takes: an input without data, an input with the value, or
// the field. Which inputs a live entity has is checked when it is applied.
struct ApplyStep {
    enum class How : uint8_t { Pin, PinWithValue, Field } how = How::Pin;
    const char* pin = nullptr;
};

inline std::vector<ApplyStep> ApplyPlan(const Rule& p_Rule, bool p_True) {
    using How = ApplyStep::How;
    switch (p_Rule.apply) {
    case Apply::BoolPins:
        return { { How::Pin, p_True ? "SetTrue" : "SetFalse" }, { How::PinWithValue, "SetValue" }, { How::Field, nullptr } };
    case Apply::SetValue:
        if (p_Rule.kind == Kind::Bool)
            return { { How::PinWithValue, "SetValue" }, { How::Pin, p_True ? "SetTrue" : "SetFalse" }, { How::Field, nullptr } };
        return { { How::PinWithValue, "SetValue" }, { How::Field, nullptr } };
    case Apply::FieldOnly:
        return { { How::Field, nullptr } };
    case Apply::State:
        // Not current follows from another state of its machine becoming current.
        if (p_True)
            return { { How::Pin, "SetCurrent" } };
        return {};
    default:
        return {};
    }
}

// How a way to apply went. The next one is tried only where this one is not there: one that ran into
// trouble may have run some of the wiring, which must not run twice, and one that is not allowed is not
// to be got round.
enum class StepResult : uint8_t { Took, NotThere, Stop };

// The step that took; null if none did. p_Try does one and says how it went.
template <typename Try>
const ApplyStep* FirstThatTakes(const std::vector<ApplyStep>& p_Plan, Try&& p_Try) {
    for (const auto& s_Step : p_Plan) {
        const StepResult s_Result = p_Try(s_Step);
        if (s_Result != StepResult::NotThere)
            return s_Result == StepResult::Took ? &s_Step : nullptr;
    }
    return nullptr;
}

inline const char* KindName(Kind p_Kind) {
    switch (p_Kind) {
    case Kind::Bool: return "bool";
    case Kind::Int: return "int";
    case Kind::Float: return "float";
    case Kind::State: return "state";
    case Kind::Machine: return "machine";
    default: return "none";
    }
}

} // namespace CatalogueRules
