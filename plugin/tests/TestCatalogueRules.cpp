#include "../../core/tests/TestFramework.h"
#include "../Src/CatalogueRules.h"

#include <cstring>

using CatalogueRules::Classify;
using CatalogueRules::Kind;
using CatalogueRules::ApplyPlan;
using How = CatalogueRules::ApplyStep::How;

TEST(CatalogueRules_ValueTypesHoldStateInTheirOwnField) {
    CHECK(Classify("ZValueBoolBasic").kind == Kind::Bool && std::strcmp(Classify("ZValueBoolBasic").field, "m_bValue") == 0);
    CHECK(Classify("ZValueBool").kind == Kind::Bool);
    CHECK(Classify("ZValueInt_Basic").kind == Kind::Int && std::strcmp(Classify("ZValueInt_Basic").field, "m_nValue") == 0);
    CHECK(Classify("ZValueInt").kind == Kind::Int);
    CHECK(Classify("ZValueFloat_Basic").kind == Kind::Float && std::strcmp(Classify("ZValueFloat_Basic").field, "m_fValue") == 0);
    CHECK(Classify("ZValueFloat").kind == Kind::Float);
    CHECK(Classify("ZStateEntity").kind == Kind::State && std::strcmp(Classify("ZStateEntity").field, "m_bIsCurrent") == 0);
    CHECK(Classify("ZHM5ValueEntity_bool").kind == Kind::Bool && std::strcmp(Classify("ZHM5ValueEntity_bool").field, "m_Value") == 0);
}

TEST(CatalogueRules_TypesThatWorkAValueOutOrPassItOnAreNotState) {
    for (const char* t : { "ZValueBool_Operation_Signal", "ZValueBool_Poll", "ZValueBool_Get", "ZValueBool_Set", "ZValueBool_EntityProperty",
             "ZValueBool_Proxy", "ZValueBoolDelayed", "ZValueBool_Operation", "ZValueFloat_Poll", "ZValueFloat_Get", "ZValueFloat_Set",
             "ZValueInt_Poll", "ZValueInt_Comparator", "ZStateProxyEntity", "ZCounterEntity", "ZMetricValue_ZString",
             "ZHM5ValueEntity_ZString", "" })
        CHECK_MSG(Classify(t).kind == Kind::None, "%s", t);
}

// What a player's profile keeps from one playthrough to the next ("Completed Death In The family") is theirs.
TEST(CatalogueRules_WhatTheProfileKeepsIsNotSynced) {
    CHECK(!CatalogueRules::InCatalogue(Classify("ZPersistentBool").kind));
    CHECK(!CatalogueRules::IsValueTemplate("PersistentBool") && !CatalogueRules::IsValueTemplate("persistentbool"));
}

TEST(CatalogueRules_StepsAreToldByTheirInput) {
    for (const char* p : { "Increment", "Decrement", "Toggle", "NextState", "PreviousState" })
        CHECK_MSG(CatalogueRules::StepsValue(p), "%s", p);
    for (const char* p : { "SetTrue", "SetFalse", "SetValue", "SetCurrent", "InitialState", "Poll", "" })
        CHECK_MSG(!CatalogueRules::StepsValue(p), "%s", p);
}

TEST(CatalogueRules_ValueTemplatesAreToldByTheirRootName) {
    for (const char* t : { "State", "State_Default", "ValueBool_Basic", "valuebool_basic", "ValueBool_Timeout", "ValueBool_Monostable", "ValueInt_StepCount",
             "ValueInt_Basic", "ValueInt", "ValueBool", "StateControl" })
        CHECK_MSG(CatalogueRules::IsValueTemplate(t), "%s", t);
    for (const char* t : { "ValueFloat_Get", "ValueFloat_Basic", "ValueFloat", "ValueBool_Set", "ValueBool_Poll", "ValueBool_Operation_Signal", "ValueBool_Preserved",
             "ValueInterpolator_StartStop", "ValueInt_Comparator", "NPCActor", "DramaSituation", "DramaHelper_TalkTo", "Role", "Act_MR_Stand_Basic",
             "door_double_bulldog_a", "StateControlProxy", "State_Get", "State_Set", "" })
        CHECK_MSG(!CatalogueRules::IsValueTemplate(t), "%s", t);
}

TEST(CatalogueRules_ApplyingUsesTheNativeInputFirstAndTheFieldLast) {
    // Bools: their absolute inputs (E22 for ValueBool_Timeout), then SetValue, then the field.
    const auto b = ApplyPlan(Classify("ZValueBoolBasic"), true);
    CHECK(b.size() == 3 && b[0].how == How::Pin && std::strcmp(b[0].pin, "SetTrue") == 0 && b[2].how == How::Field);
    CHECK(std::strcmp(ApplyPlan(Classify("ZValueBool"), false)[0].pin, "SetFalse") == 0);
    // Numbers with an input take the value through SetValue (E22).
    const auto i = ApplyPlan(Classify("ZValueInt_Basic"), true);
    CHECK(i.size() == 2 && i[0].how == How::PinWithValue && std::strcmp(i[0].pin, "SetValue") == 0 && i[1].how == How::Field);
    CHECK(ApplyPlan(Classify("ZValueFloat_Basic"), true)[0].how == How::PinWithValue);
    // A plain counter has no input: its field (E22).
    const auto c = ApplyPlan(Classify("ZValueInt"), true);
    CHECK(c.size() == 1 && c[0].how == How::Field);
    // The engine's own value entities: SetValue first.
    CHECK(ApplyPlan(Classify("ZHM5ValueEntity_bool"), true)[0].how == How::PinWithValue);
    // A state is made current through its input and never written; not current needs nothing.
    const auto s = ApplyPlan(Classify("ZStateEntity"), true);
    CHECK(s.size() == 1 && s[0].how == How::Pin && std::strcmp(s[0].pin, "SetCurrent") == 0);
    CHECK(ApplyPlan(Classify("ZStateEntity"), false).empty());
    CHECK(ApplyPlan(Classify("ZValueBool_Get"), true).empty());
}

// A way that ran into trouble may have run half of the wiring: the next would run it again.
TEST(CatalogueRules_TheNextWayIsTriedOnlyWhereOneIsNotThere) {
    using CatalogueRules::StepResult;
    const auto s_Plan = ApplyPlan(Classify("ZValueBoolBasic"), true);
    const auto s_Tried = [&](std::vector<StepResult> p_Results, const char* p_Took) {
        size_t n = 0;
        const auto* s_Step = CatalogueRules::FirstThatTakes(s_Plan, [&](const auto&) { return p_Results[n++]; });
        CHECK(p_Took ? s_Step && s_Step->pin && std::strcmp(s_Step->pin, p_Took) == 0 : !s_Step);
        return n;
    };
    CHECK(s_Tried({ StepResult::Took }, "SetTrue") == 1);
    CHECK(s_Tried({ StepResult::NotThere, StepResult::Took }, "SetValue") == 2);
    CHECK(s_Tried({ StepResult::Stop }, nullptr) == 1);
    CHECK(s_Tried({ StepResult::NotThere, StepResult::Stop }, nullptr) == 2);
    CHECK(s_Tried({ StepResult::NotThere, StepResult::NotThere, StepResult::NotThere }, nullptr) == 3);
}

// 47's position and an audio level were sent to the other game and written into it (the apply
// test); no story in any mission reads a float.
TEST(CatalogueRules_FloatsAreNotMissionState) {
    for (const char* t : { "ZValueFloat_Basic", "ZValueFloat", "ZHM5ValueEntity_float32", "ZActor" })
        CHECK_MSG(!CatalogueRules::InCatalogue(Classify(t).kind), "%s", t);
    for (const char* t : { "ZValueBoolBasic", "ZValueInt", "ZStateEntity", "ZStateControllerEntity" })
        CHECK_MSG(CatalogueRules::InCatalogue(Classify(t).kind), "%s", t);
}

TEST(CatalogueRules_AMachineIsOneKeyAppliedThroughItsState) {
    const auto r = Classify("ZStateControllerEntity");
    CHECK(r.kind == Kind::Machine && std::strcmp(r.field, "m_States") == 0);
    const auto p = ApplyPlan(r, true);
    CHECK(p.size() == 1 && p[0].how == How::Pin && std::strcmp(p[0].pin, "SetCurrent") == 0);
}

TEST(CatalogueRules_WritersThatReportOneGamesOwnPlayerOrSound) {
    for (const char* t : { "ZFloatRangeComparatorEntity", "ZAIEventEmitterEntity", "ZAudioEventEntity" })
        CHECK_MSG(CatalogueRules::IsLocalWriter(t), "%s", t);
    for (const char* t : { "ZDramaSituation2", "ZValueBool_Operation", "ZActorDeathEntity", "ZVolumeTriggerCharacter", "ZEntity", "" })
        CHECK_MSG(!CatalogueRules::IsLocalWriter(t), "%s", t);
}
