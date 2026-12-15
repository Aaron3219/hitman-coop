#include "SceneKeys.h"
#include "TestFramework.h"

#include <string_view>
#include <vector>

namespace {
struct Member {
    uint64_t id;
    std::string_view name;
};

struct Template {
    int64_t root;
    std::vector<Member> members;
};

// Dartmoor's scenario brick, the butler's introduction conversation in it, and the stock
// DialogLine template's speak entity, as Max's Steam game (content chunk3patch4) holds them.
constexpr uint64_t c_ScenarioBrick = 0x004F945201F83AB1;
constexpr uint64_t c_ButlerIntroduction = 0xdd00003897760bff;
constexpr uint64_t c_DialogLineSpeaker = 0x342d3f1994b78c4e;
constexpr std::string_view c_ButlerLine = "dr41138_murderbutlerintroducetopi472_BULLDOG_BUTLER_M_002";
constexpr std::string_view c_HeroLine = "dr41138_murderbutlerintroducetopi472_47_001";
constexpr Member c_Root { 0x0123456789abcdef, "Conversation" };

// The same conversation template in three content builds: IOI's dialogue export gives its members
// new ids (and a new order) each time, the names stay. The root is never the first member.
const Template c_Chunk3 { 2, { { 0xf202a246623a54fc, c_ButlerLine }, { 0xd6926b9c30127726, c_HeroLine }, c_Root } };
const Template c_Patch3 { 1, { { 0xd145a8a37b3c2a4e, c_HeroLine }, c_Root, { 0xb8064fcccb0f64bf, c_ButlerLine } } };
const Template c_Patch4 { 2, { { 0x90b39e03bb664ccd, c_ButlerLine }, { 0x924d616d470a2b70, c_HeroLine }, c_Root } };

uint64_t Part(const Template& p_Template, uint64_t p_Id) {
    return SceneKeys::TemplateMemberPart(p_Id, p_Template.root, p_Template.members, [](const Member& p) { return p.id; },
        [](const Member& p) { return p.name; });
}

uint64_t LineKey(const Template& p_Conversation, std::string_view p_Line) {
    uint64_t s_Id = 0;
    for (const auto& s_Member : p_Conversation.members)
        if (s_Member.name == p_Line)
            s_Id = s_Member.id;

    const uint64_t s_Chain = SceneKeys::Hop(SceneKeys::Hop(SceneKeys::Hop(SceneKeys::BrickKey(c_ScenarioBrick), c_ButlerIntroduction),
        Part(p_Conversation, s_Id)), c_DialogLineSpeaker);
    return SceneKeys::WatchKey(s_Chain);
}
}

TEST(SceneKeys_TheChainOfIdsGivesTheKeyTheGameSent) {
    // b0d2ceff91886fdd is what Max's game logged for the butler's line: the id chain, unchanged
    // where ids are stable, is the same formula the walk has always used.
    const uint64_t s_Chain = SceneKeys::Hop(SceneKeys::Hop(SceneKeys::Hop(SceneKeys::BrickKey(c_ScenarioBrick), c_ButlerIntroduction),
        0x90b39e03bb664ccd), c_DialogLineSpeaker);
    CHECK(SceneKeys::WatchKey(s_Chain) == 0xb0d2ceff91886fddull);
}

TEST(SceneKeys_ALineInAConversationKeepsItsKeyAcrossContentBuilds) {
    // The offline walk of the real game files gives this key for the line in every Steam build.
    const uint64_t s_Butler = LineKey(c_Patch4, c_ButlerLine);
    CHECK(s_Butler == 0x83690860086a56e5ull);
    CHECK(LineKey(c_Patch3, c_ButlerLine) == s_Butler);
    CHECK(LineKey(c_Chunk3, c_ButlerLine) == s_Butler);

    const uint64_t s_Hero = LineKey(c_Patch4, c_HeroLine);
    CHECK(s_Hero == 0x5371bdb0b0ac37a7ull);
    CHECK(LineKey(c_Patch3, c_HeroLine) == s_Hero);
    CHECK(LineKey(c_Chunk3, c_HeroLine) == s_Hero);
}

TEST(SceneKeys_OnlyTemplatesRootedInAConversationAreKeyedByName) {
    CHECK(SceneKeys::KeyedByName("Conversation"));
    CHECK(!SceneKeys::KeyedByName("DialogLine"));
    CHECK(!SceneKeys::KeyedByName("conversation"));
    CHECK(!SceneKeys::KeyedByName(""));

    // Another template's members keep their ids, also when one is named like a conversation root.
    const Template s_Other { 0, { { 5, "DialogLine" }, { 6, "Conversation" } } };
    CHECK(Part(s_Other, 6) == 6);
    CHECK(Part(s_Other, 5) == 5);

    // A root that isn't a member decides nothing.
    for (const int64_t s_Root : { -1, 3 }) {
        const Template s_Broken { s_Root, c_Patch4.members };
        CHECK(Part(s_Broken, 0x90b39e03bb664ccd) == 0x90b39e03bb664ccd);
    }
}

TEST(SceneKeys_AConversationMemberWithoutANameKeepsItsId) {
    const Template s_Members { 0, { c_Root, { 7, "" }, { 8, "Named" } } };
    CHECK(Part(s_Members, 7) == 7);
    CHECK(Part(s_Members, 9) == 9);
    CHECK(Part(s_Members, 8) == SceneKeys::NamedMember("Named"));
}

TEST(SceneKeys_ConversationSurvivesReleaseOfTheBlueprintData) {
    SceneKeys::Conversations s_Catalog;
    const auto s_Load = [&](uint64_t p_Resource, Template p_Data) {
        s_Catalog.Capture(p_Resource, p_Data.root, p_Data.members, [](const Member& p) { return p.id; },
            [](const Member& p) { return p.name; });
    };
    // At scene scan time the factory still supplies resource and member ids, but no blueprint.
    s_Load(11, c_Patch4);
    s_Load(12, c_Patch3);
    const auto s_First = s_Catalog.Find(11);
    const auto s_Second = s_Catalog.Find(12);
    CHECK(s_First && s_Second);
    if (!s_First || !s_Second)
        return;
    CHECK(s_First->Part(0x90b39e03bb664ccd) == SceneKeys::NamedMember(c_ButlerLine));
    CHECK(s_First->Part(0x90b39e03bb664ccd) == s_Second->Part(0xb8064fcccb0f64bf));
    CHECK(s_First->Part(7) == 7);
    CHECK(!s_Catalog.Find(13));

    // Reloading a resource replaces its mapping without invalidating a walk already in progress.
    s_Load(11, c_Patch3);
    CHECK(s_Catalog.Find(11)->Part(0x90b39e03bb664ccd) == 0x90b39e03bb664ccd);
    CHECK(s_First->Part(0x90b39e03bb664ccd) == SceneKeys::NamedMember(c_ButlerLine));
    s_Load(11, { 0, { { 1, "DialogLine" } } });
    CHECK(!s_Catalog.Find(11));
    s_Load(12, { -1, {} });
    CHECK(!s_Catalog.Find(12));
}
