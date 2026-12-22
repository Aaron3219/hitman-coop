#include "TestFramework.h"

#include <sstream>

#include "coop/MissionRecording.h"

using namespace coop;
using namespace coop::recording;
using state::Value;

namespace {
struct Catalogue {
    std::vector<catalogue::BrickDigest> bricks { { 0xB1, 0xD1 }, { 0xB2, 0xD2 } };
    std::vector<MissionCatalogueEntry> entries {
        { 0x10, 0, Value::Kind::Bool }, { 0x11, 0, Value::Kind::Int }, { 0x20, 1, Value::Kind::Int } };
};

std::string Record(const std::vector<std::pair<double, std::vector<Value>>>& p_Reads) {
    Catalogue c;
    Recorder r;
    std::string s_Out = r.Begin(c.bricks, c.entries);
    for (const auto& [t, values] : p_Reads)
        s_Out += r.Read(t, values);
    return s_Out;
}
}

TEST(MissionRecording_RoundTripsAndReplaysOnItsTimeline) {
    const std::string s_Text = Record({
        { 100.0, { Value::Bool(false), Value::Int(0), Value::Int(15) } },
        { 100.5, { Value::Bool(false), Value::Int(0), Value::Int(15) } }, // nothing changed: no line
        { 102.0, { Value::Bool(true), Value::Int(0), Value::Int(15) } },
        { 105.0, { Value::Bool(true), Value::Int(3), Value::Int(-2) } },
    });
    std::istringstream s_In(s_Text);
    Recording s_Rec;
    std::string s_Error;
    const bool s_Parsed = Parse(s_In, s_Rec, s_Error);
    CHECK_MSG(s_Parsed, "%s", s_Error.c_str());
    REQUIRE(s_Parsed);
    CHECK(s_Rec.bricks.size() == 2 && s_Rec.entries.size() == 3);
    CHECK(s_Rec.changes.size() == 6); // 3 at the first read, then 1, then 2
    CHECK(s_Rec.changes[3].t == 2.0 && s_Rec.changes[3].key == 0x10);

    ReplayWorld w;
    w.Load(s_Rec);
    std::vector<catalogue::BrickDigest> b;
    std::vector<MissionCatalogueEntry> e;
    CHECK(w.MissionCatalogue(b, e) && b.size() == 2 && e[2].key == 0x20 && e[2].brick == 1);
    std::vector<Value> v;
    CHECK(w.ReadMissionValues(v) && v[0].i == 0 && v[2].i == 15); // as first read, before playing

    w.Advance(50.0); // not playing: nothing moves
    CHECK(w.ReadMissionValues(v) && v[0].i == 0);
    w.Play(10.0);
    w.Advance(12.5);
    CHECK(w.ReadMissionValues(v) && v[0].i == 1 && v[1].i == 0);
    w.Pause(13.0);
    w.Advance(40.0); // paused at 3 s
    CHECK(w.ReadMissionValues(v) && v[1].i == 0);
    w.Play(50.0);
    w.Advance(52.0); // 5 s
    CHECK(w.ReadMissionValues(v) && v[1].i == 3 && v[2].i == -2);
    CHECK(w.Played() == w.Total() && w.Length() == 5.0);

    Value s_Back; // the partner's values, taken or not, and a change of its own
    CHECK(w.ApplyMissionValue(1, Value::Int(9), s_Back) == ApplyOutcome::Applied && s_Back.i == 9);
    CHECK(w.ApplyMissionValue(1, Value::Int(9), s_Back) == ApplyOutcome::Already);
    CHECK(w.ApplyMissionValue(3, Value::Int(9), s_Back) == ApplyOutcome::Gone);
    w.accept = false;
    CHECK(w.ApplyMissionValue(1, Value::Int(4), s_Back) == ApplyOutcome::Refused && s_Back.i == 9);
    CHECK(w.Set(0x20, 7) && !w.Set(0x99, 7) && w.ReadMissionValues(v) && v[1].i == 9 && v[2].i == 7);
}

TEST(MissionRecording_RefusesWhatIsNotARecording) {
    const auto Bad = [](const std::string& p_Text) {
        std::istringstream s_In(p_Text);
        Recording r;
        std::string s_Error;
        return !Parse(s_In, r, s_Error) && !s_Error.empty();
    };
    CHECK(Bad("entry 10 0 b\n"));                                        // no such brick
    CHECK(Bad("brick b1 d1\nentry 10 0 x\n"));                           // bad kind
    CHECK(Bad("brick b1 d1\nentry 10 0 b\nentry 10 0 i\n"));             // a key twice
    CHECK(Bad("brick b1 d1\nentry 10 0 b\nv 0 11 1\n"));                 // unknown key
    CHECK(Bad("brick b1 d1\nentry 10 0 b\nv 2 10 1\nv 1 10 0\n"));       // out of order
    CHECK(Bad("brick b1 d1\nentry 10 0 i\nv 0 10 x\n"));                 // not a number
    CHECK(Bad("nonsense\n"));
}
