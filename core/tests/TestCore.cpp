#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

#include "SimNetwork.h"
#include "TestFramework.h"
#include "coop/BodyHandling.h"
#include "coop/Connection.h"
#include "coop/Interpolation.h"
#include "coop/NpcAuthority.h"
#include "coop/Protocol.h"

using namespace coop;

TEST(Bytes_RoundTrip) {
    ByteWriter w;
    w.U8(0xAB);
    w.U16(0xBEEF);
    w.U32(0xDEADBEEF);
    w.U64(0x0123456789ABCDEFull);
    w.I16(-1234);
    w.I32(-123456789);
    w.F32(3.5f);
    w.Bool(true);
    w.Str("assembly:/_pro/scenes/missions/miami/scene_flamingo.entity");

    ByteReader r(w.Data());
    uint8_t a; uint16_t b; uint32_t c; uint64_t d; int16_t e; int32_t f; float g; bool h; std::string s;

    CHECK(r.U8(a) && a == 0xAB);
    CHECK(r.U16(b) && b == 0xBEEF);
    CHECK(r.U32(c) && c == 0xDEADBEEF);
    CHECK(r.U64(d) && d == 0x0123456789ABCDEFull);
    CHECK(r.I16(e) && e == -1234);
    CHECK(r.I32(f) && f == -123456789);
    CHECK(r.F32(g) && g == 3.5f);
    CHECK(r.Bool(h) && h);
    CHECK(r.Str(s, 512) && s == "assembly:/_pro/scenes/missions/miami/scene_flamingo.entity");
    CHECK(r.AtEnd());
}

TEST(Bytes_ReaderFailsSafely) {
    const uint8_t s_Data[] = { 1, 2, 3 };
    ByteReader r(s_Data, sizeof(s_Data));
    uint32_t v;
    CHECK(!r.U32(v));
    CHECK(!r.Ok());

    uint8_t b;
    CHECK(!r.U8(b)); // stays failed

    // String longer than the limit.
    ByteWriter w;
    w.Str(std::string(100, 'x'));
    ByteReader r2(w.Data());
    std::string s;
    CHECK(!r2.Str(s, 99));

    // String length pointing past the end.
    const uint8_t s_Bad[] = { 0xFF, 0x00, 'a' };
    ByteReader r3(s_Bad, sizeof(s_Bad));
    CHECK(!r3.Str(s, 1000));
}

TEST(Bytes_RejectsNonFiniteFloats) {
    for (float s_Bad : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity() }) {
        ByteWriter w;
        w.F32(s_Bad);
        ByteReader r(w.Data());
        float f;
        CHECK(!r.F32(f));
    }
}

TEST(Protocol_RoundTripAll) {
    {
        MsgHello m { kProtocolVersion, "0.1.0", "3.240.1", "Alice", "825e69af287bf73bb352fb3af2741d1b" }, o;
        CHECK(Decode(Encode(m), o) && o.protocol == m.protocol && o.modVersion == "0.1.0" && o.gameVersion == "3.240.1" &&
            o.playerName == "Alice" && o.reconnectKey == m.reconnectKey);

        m.protocol = 28;
        m.reconnectKey.clear();
        CHECK(Decode(Encode(m), o) && o.protocol == 28 && o.reconnectKey.empty());
    }
    {
        MsgSceneInfo m, o;
        m.epoch = 7;
        m.scene.scene = "assembly:/_pro/scenes/missions/paris/_scene_paris.entity";
        m.scene.bricks = { "assembly:/_pro/scenes/missions/paris/mission_peacock.brick", "b2" };
        m.scene.codename = "peacock";
        CHECK(Decode(Encode(m), o) && o.epoch == 7 && o.scene.SameAs(m.scene) && o.scene.codename == "peacock");
    }
    {
        MsgAvatarState m, o;
        m.epoch = 3;
        m.timeMs = 99;
        m.xf.pos = { 1.5f, -2.25f, 30.f };
        m.xf.rot = Normalize({ 0.1f, 0.7f, -0.2f, 0.6f });
        m.animatedRoot = Transform { { 1.5f, -1.25f, 30.5f }, { 0.f, 0.f, 1.f, 0.f } };
        m.gripOffset = Vec3 { 0.2f, -0.4f, 0.7f };
        CHECK(Decode(Encode(m), o));
        CHECK(o.epoch == 3 && o.timeMs == 99);
        CHECK(Distance(o.xf.pos, m.xf.pos) < 1e-6f);
        CHECK(AngleBetween(o.xf.rot, m.xf.rot) < 0.001f);
        REQUIRE(o.animatedRoot && o.gripOffset);
        CHECK(Distance(o.animatedRoot->pos, m.animatedRoot->pos) < 0.001f);
        CHECK(AngleBetween(o.animatedRoot->rot, m.animatedRoot->rot) < 0.001f);
        CHECK(Distance(*o.gripOffset, *m.gripOffset) < 0.001f);
        m.gripOffset->z = 4.f;
        CHECK(!Decode(Encode(m), o));
        m.animatedRoot.reset();
        REQUIRE(Decode(Encode(m), o));
        CHECK(!o.animatedRoot && !o.gripOffset);
    }
    {
        MsgNpcSnapshot m, o;
        m.epoch = 2;
        m.tick = 5;

        for (uint16_t i = 0; i < kMaxNpcsPerSnapshot; ++i) {
            NpcState s;
            s.id = 0xFEEDE71590000000ull + i;
            s.xf.pos = { static_cast<float>(i), 1.f, 2.f };
            s.flags = NpcFlag_Alive | NpcFlag_AnimatedRoot;
            s.authority = i + 1;
            s.rootRotation = Normalize(Quat { 0.1f, 0.2f, 0.3f, 0.9f });
            s.rootOffset = { 0.333f, -0.812f, 1.24f };
            m.npcs.push_back(s);
        }

        const auto s_Bytes = Encode(m);
        CHECK(s_Bytes.size() <= kMaxMessageSize);
        CHECK(Decode(s_Bytes, o) && o.npcs.size() == kMaxNpcsPerSnapshot && o.npcs.back().id == m.npcs.back().id);
        CHECK(Distance(o.npcs.back().rootOffset, m.npcs.back().rootOffset) < 0.001f);
        CHECK(o.npcs.back().authority == m.npcs.back().authority && AngleBetween(o.npcs.back().rootRotation, m.npcs.back().rootRotation) < 0.004f);
        auto s_Truncated = s_Bytes;
        s_Truncated.pop_back();
        CHECK(!Decode(s_Truncated, o));
        m.npcs.back().rootOffset.x = 25.f;
        CHECK(!Decode(Encode(m), o));
        m.npcs.back().rootOffset = {};

        m.npcs.push_back(m.npcs[0]); // one over the cap
        CHECK(!Decode(Encode(m), o));
    }
    {
        MsgOutfit m { { "fd56a934-f402-4b02-bdf7-9bf3d6ed9a2b", 2, 1 } }, o;
        CHECK(Decode(Encode(m), o) && o.outfit == m.outfit);

        m.outfit.charset = -1;
        CHECK(!Decode(Encode(m), o));
    }
    {
        MsgNpcDied m { 4, 0x1234, 1850 }, o;
        CHECK(Decode(Encode(m), o) && o.epoch == 4 && o.id == 0x1234 && o.timeMs == 1850);
        m.placement = Transform { { 1.f, 2.f, 3.f }, { 0.f, 0.f, 1.f, 0.f } };
        REQUIRE(Decode(Encode(m), o) && o.placement);
        CHECK(Distance(o.placement->pos, m.placement->pos) < 0.001f);
        CHECK(AngleBetween(o.placement->rot, m.placement->rot) < 0.001f);
        m.placement.reset();
        CHECK(Decode(Encode(m), o) && !o.placement);
    }
    {
        MsgMissionEvent m { "ContractEnd", "{\"x\":1}" }, o;
        CHECK(Decode(Encode(m), o) && o.name == m.name && o.json == m.json && o.epoch == 0);
        m.epoch = 7;
        CHECK(Decode(Encode(m), o) && o.epoch == 7);
    }
    {
        MsgChat m { 1, "Wait for me" }, o;
        CHECK(Decode(Encode(m), o) && o.quick == 1 && o.text == m.text);
        m.text.assign(kMaxChatLen + 1, 'x');
        CHECK(!Decode(Encode(m), o));
    }
    {
        MsgMark m { 3, 0x1002, { 1.f, -2.f, 3.5f } }, o;
        CHECK(Decode(Encode(m), o) && o.epoch == 3 && o.id == 0x1002 && Distance(o.pos, m.pos) < 1e-6f);
        m.pos.x = 1e7f;
        CHECK(!Decode(Encode(m), o));
    }
    {
        MsgBusy m { 120 }, o;
        CHECK(Decode(Encode(m), o) && o.seconds == 120 && o.stage == LoadStage_None && o.scene.empty());
        m = { 60, LoadStage_Preparing, "assembly:/_pro/scenes/missions/paris/_scene_paris.entity" };
        CHECK(Decode(Encode(m), o) && o.stage == LoadStage_Preparing && o.scene == m.scene);
        m.stage = LoadStage_Count;
        CHECK(!Decode(Encode(m), o));
    }
    {
        // Marks: their kind, and never a NaN or far-off place.
        MsgMark m { 3, 7, { 1.f, 2.f, 3.f }, MarkKind_Danger }, o;
        CHECK(Decode(Encode(m), o) && o.kind == MarkKind_Danger);
        m.kind = 9;
        CHECK(!Decode(Encode(m), o));
        m.kind = MarkKind_Remove;
        m.pos.y = std::numeric_limits<float>::quiet_NaN();
        CHECK(!Decode(Encode(m), o));
    }
    {
        // A NaN position anywhere a transform is read is refused (the game's physics can't take one).
        MsgAvatarState m, o;
        m.xf.pos = { 1.f, std::numeric_limits<float>::quiet_NaN(), 0.f };
        CHECK(!Decode(Encode(m), o));
        m.xf.pos = { 1.f, std::numeric_limits<float>::infinity(), 0.f };
        CHECK(!Decode(Encode(m), o));
        MsgNpcSnapshot s, so;
        NpcState n;
        n.xf.pos = { std::numeric_limits<float>::quiet_NaN(), 0.f, 0.f };
        s.npcs.push_back(n);
        CHECK(!Decode(Encode(s), so));
    }
    {
        MsgPlayerState m, o;
        m.flags = PlayerFlag_Trespassing;
        m.threat = Threat_Hunted;
        m.menu = 4;
        m.stats.kills = 3;
        m.stats.challenges = 65535;
        m.colour = 0x3080FF;
        m.flags |= PlayerFlag_Away;
        CHECK(Decode(Encode(m), o) && o == m);
        m.colour = 0x1000000;
        CHECK(!Decode(Encode(m), o));
        m.colour = 0;
        m.threat = Threat_Count;
        CHECK(!Decode(Encode(m), o));
        m.threat = 0;
        m.flags = 0x80;
        CHECK(!Decode(Encode(m), o));
    }
    {
        // NPC snapshots pack rotations into 32 bits: still well within a degree.
        MsgNpcSnapshot m, o;
        NpcState s;
        s.id = 7;
        s.xf.pos = { -310.25f, 12.5f, 4.f };
        s.xf.rot = Normalize({ 0.f, 0.f, 0.38f, 0.92f });
        s.flags = NpcFlag_Alive | NpcFlag_Pacified;
        m.npcs.push_back(s);
        CHECK(Decode(Encode(m), o) && o.npcs.size() == 1 && Distance(o.npcs[0].xf.pos, s.xf.pos) < 1e-6f);
        CHECK(AngleBetween(o.npcs[0].xf.rot, s.xf.rot) < 0.01f && o.npcs[0].flags == s.flags);
    }
}

TEST(Math_QuatPackingIsAccurate) {
    std::mt19937 s_Rng(7);
    std::uniform_real_distribution<float> s_Dist(-1.f, 1.f);
    float s_Worst = 0.f;

    for (int i = 0; i < 20000; ++i) {
        const Quat s_Q = Normalize({ s_Dist(s_Rng), s_Dist(s_Rng), s_Dist(s_Rng), s_Dist(s_Rng) });
        s_Worst = std::max(s_Worst, AngleBetween(s_Q, UnpackQuat(PackQuat(s_Q))));
    }

    // Identity and its negation survive exactly enough.
    CHECK(AngleBetween(UnpackQuat(PackQuat({ 0.f, 0.f, 0.f, 1.f })), {}) < 0.002f);
    CHECK(AngleBetween(UnpackQuat(PackQuat({ 0.f, 0.f, 0.f, -1.f })), {}) < 0.002f);
    CHECK_MSG(s_Worst < 0.25f * 3.14159265f / 180.f, "worst error %.3f degrees", s_Worst * 180.f / 3.14159265f);
}

TEST(Protocol_PoseFitsAndRoundTrips) {
    std::mt19937 s_Rng(3);
    std::uniform_real_distribution<float> s_Dist(-1.f, 1.f);
    MsgPose m, o;
    m.epoch = 9;
    m.timeMs = 1234;
    m.pose.rootPos = { 0.f, 0.f, 0.02f };
    m.pose.pelvisPos = { 0.01f, -0.03f, 0.95f };

    for (int i = 0; i < 231; ++i)
        m.pose.rotations.push_back(Normalize({ s_Dist(s_Rng), s_Dist(s_Rng), s_Dist(s_Rng), s_Dist(s_Rng) }));

    const auto s_Bytes = Encode(m);
    CHECK_MSG(s_Bytes.size() <= kMaxMessageSize, "%zu bytes", s_Bytes.size());
    REQUIRE(Decode(s_Bytes, o));
    CHECK(o.epoch == 9 && o.timeMs == 1234 && o.pose.rotations.size() == 231);
    CHECK(Distance(o.pose.pelvisPos, m.pose.pelvisPos) < 1e-6f);

    float s_Worst = 0.f;
    for (size_t i = 0; i < 231; ++i)
        s_Worst = std::max(s_Worst, AngleBetween(o.pose.rotations[i], m.pose.rotations[i]));
    CHECK(s_Worst < 0.004f);

    // The largest rig still fits; a pelvis kilometres away doesn't decode.
    m.pose.rotations.resize(kMaxPoseBones);
    CHECK(Encode(m).size() <= kMaxMessageSize);
    m.pose.pelvisPos.z = 5000.f;
    CHECK(!Decode(Encode(m), o));
}


TEST(Authority_MotionUsesShortestArcAndIgnoresDiscontinuities) {
    NpcOwnership seed;
    seed.xf = { { .2f, 0, -.1f }, { 0, 0, -std::sin(.1f), -std::cos(.1f) } };
    EstimateMotion(seed, {}, .1);
    CHECK(std::abs(seed.velocity.x - 2.f) < .001f);
    CHECK(std::abs(seed.velocity.z + 1.f) < .001f);
    CHECK(std::abs(seed.angularVelocity.z - 2.f) < .001f);
    EstimateMotion(seed, {}, 0.);
    CHECK(Length(seed.velocity) == 0 && Length(seed.angularVelocity) == 0);
    seed.xf.pos.z = 9.f;
    EstimateMotion(seed, {}, .05);
    CHECK(Length(seed.velocity) == 0);
}

TEST(Authority_ContestedPromptKeepsDriverUnlessHigherPriorityClaimWins) {
    NpcClaims claims {};
    claims.talkTarget = true;
    CHECK(ChooseNpcOwner(claims, NpcOwner_Client, 1, 7, {}).owner == NpcOwner_Client);
    CHECK(ChooseNpcOwner(claims, NpcOwner_Host, 7, 1, {}).owner == NpcOwner_Host);
    claims.directed = claims.clientInvestigation = true;
    CHECK(ChooseNpcOwner(claims, NpcOwner_Client, 7, 1, {}).owner == NpcOwner_Host);
    claims.clientContact = true;
    CHECK(ChooseNpcOwner(claims, NpcOwner_Host, 1, 7, {}).owner == NpcOwner_Client);
}

TEST(Protocol_HandoffChecksVersionRootAndPacketBudget) {
    MsgNpcOwners m, out;
    m.epoch = 4;
    m.phase = HandoffPhase::Offer;
    NpcOwnership entry { 13, NpcOwner_Client, 2, {} };
    entry.root = Transform { { 1.f, 2.f, 3.f }, {} };
    entry.sampleMs = 123;
    entry.velocity = { 1.f, -2.f, 3.f };
    entry.angularVelocity = { 0.f, 0.f, 1.5f };
    m.owners.assign(kMaxOwnershipsPerMsg, entry);
    const auto bytes = Encode(m);
    CHECK(bytes.size() <= kMaxMessageSize);
    REQUIRE(Decode(bytes, out));
    CHECK(out.phase == HandoffPhase::Offer);
    REQUIRE(out.owners.back().root.has_value());
    CHECK(out.owners.back().root->pos.z == 3.f && out.owners.back().sampleMs == 123);
    CHECK(out.owners.back().velocity.y == -2.f && out.owners.back().angularVelocity.z == 1.5f);
    m.owners.front().velocity.z = 100000.f;
    CHECK(!Decode(Encode(m), out));
    m.owners.front().velocity = {};
    m.owners.front().root->pos.z = 100.f;
    CHECK(!Decode(Encode(m), out));
    m.owners.front().root.reset();
    m.owners.front().authority = 0;
    CHECK(!Decode(Encode(m), out));
}

TEST(Protocol_NpcClaimRoundTripsAndRejectsNoId) {
    MsgNpcClaim m { 7, 0x1234abcdull, 450 }, o;
    REQUIRE(Decode(Encode(m), o));
    CHECK(o.epoch == 7 && o.id == 0x1234abcdull && o.tenths == 450 && o.kind == NpcClaim_Contact);
    m.kind = NpcClaim_StoryTalk;
    REQUIRE(Decode(Encode(m), o));
    CHECK(o.kind == NpcClaim_StoryTalk);
    CHECK(!Decode(Encode(MsgNpcClaim { 7, 0x1234abcdull, 30, 3 }), o));
    // An id of 0 names no NPC: refused, not applied to "nobody".
    CHECK(!Decode(Encode(MsgNpcClaim { 7, 0 }), o));
    // Cut short: refused.
    auto s_Bytes = Encode(m);
    s_Bytes.pop_back();
    CHECK(!Decode(s_Bytes, o));
}

TEST(Protocol_NpcPoseCarriesOnlyChangedBones) {
    MsgNpcPose m, o;
    m.epoch = 3;
    m.timeMs = 1234;
    m.id = 0xfeedfacecafebeefull;
    m.authority = 9;
    m.baseTimeMs = m.timeMs;
    m.xf = { { 27.f, 18.f, 12.f }, Normalize(Quat { 0.f, 0.f, 0.6f, 0.8f }) };
    m.full = true;
    m.boneCount = 231;
    m.rootPos = { 0.001f, -0.25f, 0.f };
    m.pelvisPos = { 0.f, 0.02f, 1.05f };
    m.rotations.assign(231, Quat {});
    m.rotations[7] = Normalize(Quat { 0.2f, 0.1f, 0.f, 0.97f });

    // A whole one: every bone, and it fits a packet.
    auto s_Bytes = Encode(m);
    CHECK_MSG(s_Bytes.size() <= kMaxMessageSize, "%zu bytes", s_Bytes.size());
    REQUIRE(Decode(s_Bytes, o));
    CHECK(o.full && o.boneCount == 231 && o.rotations.size() == 231 && o.id == m.id);
    CHECK(Distance(o.xf.pos, m.xf.pos) < 0.001f && AngleBetween(o.xf.rot, m.xf.rot) < 0.001f);
    CHECK(std::fabs(o.pelvisPos.z - 1.05f) < 0.001f && std::fabs(o.rootPos.y + 0.25f) < 0.001f);
    Pose s_Have;
    REQUIRE(o.ApplyTo(s_Have));
    CHECK(s_Have.rotations.size() == 231 && std::fabs(Dot(s_Have.rotations[7], m.rotations[7])) > 0.9999f);

    // Three bones changed: a small message, laid over the whole one.
    MsgNpcPose c;
    c.epoch = 3;
    c.timeMs = 1300;
    c.id = m.id;
    c.authority = m.authority;
    c.baseTimeMs = m.timeMs;
    c.full = false;
    c.boneCount = 231;
    c.pelvisPos = { 0.f, 0.03f, 1.04f };
    c.changed.assign((231 + 7) / 8, 0);
    const Quat s_Turned = Normalize(Quat { 0.f, 0.38f, 0.f, 0.92f });

    for (const int b : { 1, 100, 230 }) {
        c.changed[b / 8] |= static_cast<uint8_t>(1u << (b % 8));
        c.rotations.push_back(s_Turned);
    }

    s_Bytes = Encode(c);
    CHECK_MSG(s_Bytes.size() <= 100, "%zu bytes", s_Bytes.size());
    REQUIRE(Decode(s_Bytes, o));
    CHECK(!o.full && o.rotations.size() == 3);
    REQUIRE(o.ApplyTo(s_Have));
    CHECK(std::fabs(Dot(s_Have.rotations[100], s_Turned)) > 0.9999f && std::fabs(Dot(s_Have.rotations[230], s_Turned)) > 0.9999f);
    CHECK(std::fabs(Dot(s_Have.rotations[7], m.rotations[7])) > 0.9999f); // untouched
    CHECK(std::fabs(s_Have.pelvisPos.z - 1.04f) < 0.001f);
    CHECK(o.authority == m.authority && o.baseTimeMs == m.timeMs);
    Pose s_Keyframe;
    REQUIRE(m.ApplyTo(s_Keyframe));
    Pose s_Decoded;
    CHECK(!o.DecodeAgainst(s_Keyframe, m.timeMs - 1, s_Decoded));
    REQUIRE(o.DecodeAgainst(s_Keyframe, m.timeMs, s_Decoded));
    CHECK(AngleBetween(s_Decoded.rotations[100], s_Turned) < 0.004f);

    // The following frame returned to the keyframe. Its empty delta also works
    // if the previous delta was lost or a different pose is currently visible.
    c.timeMs += 40;
    std::fill(c.changed.begin(), c.changed.end(), uint8_t { 0 });
    c.rotations.clear();
    REQUIRE(Decode(Encode(c), o));
    REQUIRE(o.DecodeAgainst(s_Keyframe, m.timeMs, s_Decoded));
    CHECK(AngleBetween(s_Decoded.rotations[100], s_Keyframe.rotations[100]) < 0.004f);

    // Changes for a pose of another size (or none yet) can't be laid down.
    Pose s_None;
    CHECK(!o.ApplyTo(s_None));

    // A bit past the last bone is a broken message.
    c.boneCount = 230;
    c.changed.assign((230 + 7) / 8, 0);
    c.changed.back() = 0x80;
    c.rotations.assign(1, Quat {});
    auto s_Bad = Encode(c);
    CHECK(!Decode(s_Bad, o));
}

TEST(Protocol_VictimPoseFitsAndRoundTrips) {
    MsgVictimPose m, o;
    m.body.epoch = 4;
    m.body.timeMs = 77;
    m.body.pose.rotations.assign(231, Quat {});
    m.id = 0x1234567890abcdefull;
    m.pair = 0xfffe;
    m.xf.pos = { 3.f, -2.f, 1.f };
    m.flags = NpcFlag_Pacified;

    const auto s_Bytes = Encode(m);
    CHECK_MSG(s_Bytes.size() <= kMaxMessageSize, "%zu bytes", s_Bytes.size());
    REQUIRE(Decode(s_Bytes, o));
    CHECK(o.id == m.id && o.pair == 0xfffe && o.flags == NpcFlag_Pacified && o.body.pose.rotations.size() == 231);
    CHECK(Distance(o.xf.pos, m.xf.pos) < 1e-6f);
    CHECK(!o.ended && o.outcome == PairOutcome::None);

    // Only the end of a pair carries an outcome, and an end carries no pose.
    m.outcome = PairOutcome::KnockedOut;
    CHECK(!Decode(Encode(m), o));
    m.ended = true;
    CHECK(!Decode(Encode(m), o));
    m.body.pose = {};
    REQUIRE(Decode(Encode(m), o));
    CHECK(o.ended && o.id == m.id && o.pair == 0xfffe && o.outcome == PairOutcome::KnockedOut && o.body.pose.rotations.empty());
    m.outcome = PairOutcome::Killed;
    REQUIRE(Decode(Encode(m), o));
    CHECK(o.outcome == PairOutcome::Killed);

    auto s_Unknown = Encode(m);
    s_Unknown.back() = 3; // past Killed
    CHECK(!Decode(s_Unknown, o));
}

TEST(Protocol_RejectsTrailingBytes) {
    auto s_Bytes = Encode(MsgSceneReady { 5 });
    s_Bytes.push_back(0);
    MsgSceneReady o;
    CHECK(!Decode(s_Bytes, o));
}

TEST(Protocol_BodyRoundTripAndValidation) {
    MsgBody m { 8, 41, { 15, BodyPhase::Dumping, {} }, 2902, MsgBody::Motion };
    m.change.xf.pos = { 12.f, -5.f, 3.f };
    m.change.dead = true;
    m.pose.rotations.assign(kMaxPoseBones, Quat {});
    m.pose.pelvisPos.x = 0.5f;
    m.atGrip = true;
    const auto motion = Encode(m);
    MsgBody decoded;
    CHECK(motion.size() <= kMaxMessageSize);
    REQUIRE(Decode(motion, decoded));
    CHECK(decoded.epoch == m.epoch && decoded.sequence == m.sequence);
    CHECK(decoded.timeMs == m.timeMs && decoded.update == MsgBody::Motion);
    CHECK(decoded.change.id == m.change.id && decoded.change.phase == BodyPhase::Dumping);
    CHECK(decoded.change.dead);
    CHECK(Distance(decoded.change.xf.pos, m.change.xf.pos) < 0.001f);
    CHECK(decoded.pose.rotations.size() == kMaxPoseBones && decoded.pose.pelvisPos.x == 0.5f);
    CHECK(decoded.atGrip);
    m.pose = {};
    CHECK(!Decode(Encode(m), decoded));

    m.change.phase = BodyPhase::Hidden;
    m.change.container = 0xabcd0123456789efull;
    CHECK(!Decode(Encode(m), decoded)); // an unreliable frame cannot store a body

    m.update = MsgBody::Snapshot;
    auto stored = Encode(m);
    REQUIRE(Decode(stored, decoded));
    CHECK(decoded.update == MsgBody::Snapshot && decoded.change.container == m.change.container);
    CHECK(decoded.pose.rotations.empty() && !decoded.atGrip);
    stored.pop_back();
    CHECK(!Decode(stored, decoded));

    m.change.container = 0;
    m.change.phase = BodyPhase::Count;
    CHECK(!Decode(Encode(m), decoded));
    m.change.phase = BodyPhase::Released;
    m.update = MsgBody::Motion;
    CHECK(!Decode(Encode(m), decoded)); // loose motion needs an atomic transform and pose
    m.pose.rotations.assign(kMaxPoseBones, Quat {});
    m.pose.rotations[0] = { 0.f, 0.f, 1.f, 0.f };
    m.pose.rootPos.y = -0.75f;
    REQUIRE(Decode(Encode(m), decoded));
    CHECK(!decoded.atGrip && decoded.pose.rootPos.y == -0.75f);
    CHECK(AngleBetween(decoded.pose.rotations.front(), m.pose.rotations.front()) < 0.003f);
    m.change.phase = BodyPhase::Dumping;
    m.change.overEdge = true;
    m.pose.rootPos.z = -54.f;
    REQUIRE(Decode(Encode(m), decoded));
    CHECK(decoded.change.overEdge && !decoded.atGrip && decoded.pose.rootPos.z == -54.f);
    m.change.overEdge = false;
    CHECK(!Decode(Encode(m), decoded)); // an attached pose cannot contain a world position
    m.change.phase = BodyPhase::Settled;
    CHECK(!Decode(Encode(m), decoded));
    for (const auto update : { MsgBody::Transition, MsgBody::Snapshot }) {
        m.update = update;
        const auto keyframe = Encode(m);
        CHECK(keyframe.size() <= kMaxMessageSize);
        REQUIRE(Decode(keyframe, decoded));
        CHECK(decoded.change.phase == BodyPhase::Settled && decoded.pose.rotations.size() == kMaxPoseBones);
        CHECK(decoded.pose.rootPos.y == -0.75f);
    }
    m.change.xf.pos.z = std::numeric_limits<float>::quiet_NaN();
    CHECK(!Decode(Encode(m), decoded));
    m.change.xf.pos.z = 3.f;
    m.change.id = 0;
    CHECK(!Decode(Encode(m), decoded));
}

TEST(Protocol_DragContactFitsAndOnlyTravelsWithDragMotion) {
    MsgBody m { 8, 41, { 15, BodyPhase::Dragging, {} }, 2902, MsgBody::Motion };
    m.pose.rotations.assign(kMaxPoseBones, Quat {});
    m.atGrip = true;
    MsgBody decoded;
    for (auto limb : { DragLimb::LeftHand, DragLimb::RightHand, DragLimb::LeftFoot, DragLimb::RightFoot, DragLimb::Head }) {
        m.change.grip = { limb, Normalize({ 1.f, -1.f, 2.f, 2.f }) };
        m.change.grip.joints = BodyJoints { { .4f, .1f, 0.f }, { .8f, .1f, 0.f }, { 1.f, .2f, .1f } };
        auto bytes = Encode(m);
        CHECK(bytes.size() <= kMaxMessageSize);
        REQUIRE(Decode(bytes, decoded));
        CHECK(decoded.change.grip.limb == limb);
        REQUIRE(decoded.change.grip.joints);
        CHECK(Distance(decoded.change.grip.joints->head, m.change.grip.joints->head) < .001f);
        CHECK(AngleBetween(decoded.change.grip.rotation, m.change.grip.rotation) < 0.01f);
        CHECK(decoded.atGrip && decoded.pose.rotations.size() == kMaxPoseBones);
        bytes.pop_back();
        CHECK(!Decode(bytes, decoded));
    }
    m.change.grip.limb = DragLimb::Count;
    CHECK(!Decode(Encode(m), decoded));
    m.change.grip.limb = DragLimb::RightHand;
    m.change.phase = BodyPhase::Dumping;
    REQUIRE(Decode(Encode(m), decoded));
    CHECK(decoded.change.grip.limb == DragLimb::None && !decoded.change.grip.joints);
}

TEST(Protocol_DragMeasurementsValidateAndWorldEndpointsKeepTheHip) {
    MsgBody m { 8, 41, { 15, BodyPhase::Dragging, {} }, 2902, MsgBody::Motion };
    const BodyJoints joints { { 60.5f, 0.f, 1.f }, { 60.5f, .4f, 1.f }, { 60.5f, .65f, .97f } };
    m.change.xf.pos = { 60.f, 0.f, 1.f };
    m.change.grip = { DragLimb::LeftFoot, {}, joints };
    MsgBody decoded;
    REQUIRE(Decode(Encode(m), decoded));
    CHECK(decoded.change.grip.joints && decoded.pose.rotations.empty());
    m.change.grip.joints->head.x = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(Decode(Encode(m), decoded));
    CHECK(!decoded.change.grip.joints);

    m.pose.rotations.resize(kMaxPoseBones);
    m.pose.rotations.front() = Normalize({ .4f, .2f, -.6f, .2f });
    m.pose.rootPos = m.change.xf.pos;
    m.pose.joints = joints;
    for (auto phase : { BodyPhase::Released, BodyPhase::Settled }) {
        m.change.phase = phase;
        m.update = MsgBody::Transition;
        REQUIRE(Decode(Encode(m), decoded));
        REQUIRE(decoded.pose.joints);
        CHECK(!decoded.change.grip.joints);
        CHECK(Distance(decoded.pose.rootPos + Rotate(decoded.pose.rotations.front(), decoded.pose.pelvisPos), joints.hip) < .001f);
    }
}

TEST(BodyHandling_DragUsesRenderedHandsAndInterpolatesOnlyTheSameLimb) {
    BodyChange a { 12, BodyPhase::Dragging, {} };
    a.grip.limb = DragLimb::RightFoot;
    a.grip.joints = BodyJoints { {}, { 0.f, .4f, 0.f }, { 0.f, .6f, 0.f } };
    auto b = a;
    b.xf.pos.x = 2.f;
    b.grip.joints = BodyJoints { { 2.f, 0.f, 0.f }, { 2.f, .4f, 0.f }, { 2.f, .6f, 0.f } };
    b.grip.rotation = { 0.f, 0.f, 1.f, 0.f };
    const auto mid = Lerp(a, b, 0.5f);
    CHECK(mid.xf.pos.x == 1.f);
    REQUIRE(mid.grip.joints);
    CHECK(mid.grip.joints->hip.x == 1.f && mid.grip.joints->head.x == 1.f);
    CHECK(std::abs(AngleBetween(a.grip.rotation, mid.grip.rotation) - 1.5708f) < 0.001f);
    Transform target { { 1.1f, 1.f, .8f }, mid.grip.rotation };
    CHECK(ValidDragTarget(mid.grip.limb, target, {}, mid.xf.pos));
    CHECK(!ValidDragTarget(DragLimb::None, target, {}, {}));
    CHECK(!ValidDragTarget(mid.grip.limb, target, { 1.f, 1.f, 8.f }, {}));
    CHECK(!ValidDragTarget(mid.grip.limb, target, {}, { 100.f, 0.f, 0.f }));
    target.pos.x = std::numeric_limits<float>::quiet_NaN();
    CHECK(!ValidDragTarget(mid.grip.limb, target, {}, {}));
    b.grip.limb = DragLimb::LeftHand;
    CHECK(!Lerp(a, b, 0.9f).grip.joints);
    CHECK(Lerp(a, b, 0.9f).grip.rotation.w == 1.f);
    CHECK(Lerp(a, b, 1.f).grip.limb == b.grip.limb);
}

TEST(BodyHandling_DragJointRotationMatchesMeasuredDartmoorFoot) {
    // World root and stored pelvis, thigh, calf and foot from one captured
    // frame. The expected rotation was queried separately on the linked mesh.
    Quat q { 0.f, 0.f, -.8615336f, .5077007f };
    const Quat joints[] {
        { .1259231f, .1093179f, .9858810f, .0152215f },
        { -.2255546f, .9658610f, -.0719561f, -.1051666f },
        { .0124539f, .0179890f, .7372369f, .6752800f },
        { .0719561f, -.1383771f, .0138377f, .9876652f }
    };
    for (auto joint : joints)
        q = DragJointRotation(q, joint);
    CHECK(AngleBetween(q, { .9665626f, -.0013838f, .1854253f, -.1771226f }) < .007f);
}

TEST(BodyHandling_PairedDragPreservesKneeAndRealGripOffset) {
    const Transform hand { { 1.f, -4.f, .75f }, Normalize({ .1f, 0.f, .5f, .2f }) };
    const Transform limb { { 1.15f, -4.f, .78f }, Normalize({ .5f, .4f, 0.f, .7f }) };
    Pose p;
    p.rootPos = { .3f, -4.f, .1f };
    p.rotations = { Normalize({ .1f, .2f, .3f, .4f }), Normalize({ 0.f, .4f, .7f, 0.f }) };
    const auto original = p;
    REQUIRE(CaptureDragPose(p, hand, limb));
    REQUIRE(p.dragContact);
    CHECK(Length(p.dragContact->pos) > .14f);
    CHECK(Distance(PoseRootInWorld(hand, p).pos, original.rootPos) < .001f);
    CHECK(AngleBetween(PoseRootInWorld(hand, p).rot, original.rotations.front()) < .001f);
    CHECK(AngleBetween(p.rotations[1], original.rotations[1]) < .001f);
    const Transform move { { 6, 8, 2 }, Normalize({ 0, 0, 1, 1 }) };
    const auto other = FromDragFrame(move, hand);
    const auto observed = FromDragFrame(other, *p.dragContact);
    CHECK(Distance(observed.pos, FromDragFrame(move, limb).pos) < .001f);
    CHECK(AngleBetween(observed.rot, FromDragFrame(move, limb).rot) < .001f);
    CHECK(Distance(PoseRootInWorld(other, p).pos, FromDragFrame(move, { original.rootPos }).pos) < .001f);
    auto next = p;
    next.dragContact->pos.x += .2f;
    const auto mid = Lerp(p, next, .5f);
    REQUIRE(mid.dragContact);
    CHECK(std::abs(mid.dragContact->pos.x - p.dragContact->pos.x - .1f) < .0001f);
    CHECK(!Lerp(original, p, .1f).dragContact);
    CHECK(!CaptureDragPose(next, hand, { { 10.f, 0.f, 0.f } }));
}

TEST(BodyHandling_DragHandsFollowLimbWithoutMovingVictim) {
    for (float side : { -1.f, 1.f }) {
        DragArm arm;
        arm.clavicle.rot = Normalize({ .1f, 0.f, .2f, .8f });
        arm.shoulder = { { 3, 5, 1 }, Normalize({ .4f, .3f, .1f, .7f }) };
        arm.elbow = { { 3 + side * .14f, 5.18f, .8f }, Normalize({ .15f, -.3f, .04f, .9f }) };
        arm.wrist = { { 3 + side * .03f, 5.4f, .66f }, Normalize({ .05f, .06f, .7f, .5f }) };
        const auto upper = InDragFrame(arm.shoulder, arm.elbow);
        const auto lower = InDragFrame(arm.elbow, arm.wrist);
        for (auto delta : { Vec3 {}, Vec3 { .03f, -.04f, .05f }, Vec3 { -.015f, .01f, -.023f } }) {
            const auto pose = ReachDragGrip(arm, delta);
            REQUIRE(pose);
            const Transform shoulder { arm.shoulder.pos, DragJointRotation(arm.clavicle.rot, pose->shoulder) };
            const Transform elbow { FromDragFrame(shoulder, upper).pos, DragJointRotation(shoulder.rot, pose->elbow) };
            const Transform wrist { FromDragFrame(elbow, lower).pos, DragJointRotation(elbow.rot, pose->wrist) };
            CHECK(Distance(wrist.pos, arm.wrist.pos + delta) < .0001f);
            CHECK(Distance(wrist.pos, pose->reached) < .0001f);
            CHECK(AngleBetween(wrist.rot, arm.wrist.rot) < .002f);
            CHECK((elbow.pos.x - 3.f) * side > 0.f);
        }
        CHECK(!ReachDragGrip(arm, { 1, 0, 0 }));
        const auto far = ReachDragGrip(arm, { 0, .15f, -.1f });
        REQUIRE(far);
        CHECK(Distance(far->reached, arm.shoulder.pos) <= Length(upper.pos) + Length(lower.pos) + .0001f);
    }
}

TEST(BodyHandling_FullyExtendedArmUsesShoulderWithoutStretch) {
    DragArm arm;
    arm.shoulder.pos = { .15f, 0, 0 };
    arm.elbow.pos = { .15f, .3f, 0 };
    arm.wrist.pos = { .15f, .6f, 0 };
    arm.little = { .03f, .7f, 0 };
    arm.index = { -.03f, .7f, 0 };
    for (float dy : { -.03f, .04f }) {
        const auto pose = ReachDragGrip(arm, { 0, dy, 0 });
        REQUIRE(pose);
        const auto shoulder = Rotate(pose->clavicleWorld, arm.shoulder.pos);
        const auto upper = DragJointRotation(pose->clavicleWorld, pose->shoulder);
        const auto lower = DragJointRotation(upper, pose->elbow);
        const auto wrist = shoulder + Rotate(upper, { 0, .3f, 0 }) + Rotate(lower, { 0, .3f, 0 });
        CHECK(Distance(wrist, { .15f, .6f + dy, 0 }) < .0002f);
    }
}

TEST(BodyHandling_GripUsesBothPalmsAndLimbAxis) {
    DragArm left, right;
    left.index = right.index = { .03f, 0, 0 };
    left.little = right.little = { -.03f, 0, 0 };
    left.thumb = left.middle = { .01f, .02f, .01f };
    right.thumb = right.middle = { .05f, -.02f, .01f };
    const auto grasp = DragGripPoint(left, right, {}, { .42f, 0, 0 });
    REQUIRE(grasp);
    CHECK(Distance(*grasp, { .05f, 0, 0 }) < .0001f);
    CHECK(!DragGripPoint(left, right, {}, {}));
    CHECK(!DragGripPoint(left, {}, {}, { .4f, 0, 0 }));
    right.thumb.x = 2.f;
    CHECK(!DragGripPoint(left, right, {}, { .4f, 0, 0 }));
}

TEST(BodyHandling_JoinerSeatsBothPalmsEvenWithPerfectMidpoint) {
    DragArm left, right;
    left.shoulder.pos = left.clavicle.pos = { -.15f, 0, 0 };
    right.shoulder.pos = right.clavicle.pos = { .15f, 0, 0 };
    left.elbow.pos = { -.29f, .22f, 0 };
    right.elbow.pos = { .29f, .22f, 0 };
    left.wrist.pos = left.thumb = left.middle = { -.06f, .45f, .05f };
    right.wrist.pos = right.thumb = right.middle = { .06f, .45f, .11f };
    const Vec3 end { 0, .45f, 0 }, parent { 0, .45f, .4f };
    CHECK(DragPalmDistance((left.Grip() + right.Grip()) * .5f, end, parent) < .0001f);
    CHECK(DragPalmDistance(left.Grip(), end, parent) > .059f);
    CHECK(DragPalmDistance(right.Grip(), end, parent) > .059f);
    const auto offset = DragPalmCorrection(left.Grip(), right.Grip(), parent - end);
    const auto pair = ReachDragPair(left, right, {}, offset);
    REQUIRE(pair);
    for (const auto& arm : *pair)
        CHECK(DragPalmDistance(arm.reached, end, parent) < .001f);
    CHECK(std::abs((*pair)[1].reached.z - (*pair)[0].reached.z - .06f) < .001f);
    CHECK(Length(DragPalmCorrection(left.Grip(), right.Grip(), {})) == 0.f);
    CHECK(Distance(DragPalmContact({ 0, .45f, -.3f }, end, parent), end) < .001f);
}

TEST(BodyHandling_NativeAnchorUsesEvaluatedBoneLengths) {
    // A branch off the pelvis is unrelated to the held joint.
    DragPin pin;
    REQUIRE(pin.Bind({ -1, 0, 1, 1, 3, 4 }, 5));
    const Quat turn = Normalize({ 0, 0, 1, 1 });
    const Transform bones[] = { {}, { { 0, 0, .1f }, {} }, { { 7, 0, 0 }, {} },
        { { .1f, 0, 0 }, turn }, { { 0, .36f, 0 }, {} }, { { 0, .4f, 0 }, {} } };
    const Transform root { { 2, 3, .2f }, turn };
    pin.target = { 2.03f, 3.8f, .34f };
    const auto joint = [&](size_t i) { return bones[i]; };
    const auto corrected = pin.Root(6, root, joint);
    REQUIRE(corrected);
    CHECK(Distance(*corrected + Vec3 { 0, .86f, .1f }, pin.target) < .0001f);
    CHECK(!pin.Root(5, root, joint));
    pin.target.x += 8.f;
    CHECK(!pin.Root(6, root, joint));
    CHECK(!pin.Bind({ -1, 0, 2 }, 2));
    CHECK(!pin.Bind({ -1, 0, 0 }, 2));
    CHECK(!pin.Root(6, root, joint));
}

TEST(BodyHandling_NativeAnchorTracksTheHandFrame) {
    const Transform hands { { 3, 4, .8f }, Normalize({ .2f, 0, .1f, .8f }) };
    const Transform target { { 3.05f, 4, .78f }, Normalize({ 0, .1f, .5f, .8f }) };
    const Transform foot { { 3.08f, 4, .72f }, {} };
    Pose p;
    p.rotations.resize(3);
    p.rootPos = { 3, 4, .1f };
    REQUIRE(CaptureDragPose(p, hands, foot, target));
    REQUIRE(p.dragAnchor);
    const auto replay = FromDragFrame(hands, *p.dragAnchor);
    CHECK(Distance(replay.pos, target.pos) < .0001f);
    CHECK(AngleBetween(replay.rot, target.rot) < .002f);
    auto other = p;
    other.dragAnchor->pos.x += .1f;
    const auto mid = Lerp(p, other, .5f);
    REQUIRE(mid.dragAnchor);
    CHECK(std::abs(mid.dragAnchor->pos.x - p.dragAnchor->pos.x - .05f) < .0001f);
    other.rootPos = { 3, 4, .1f };
    REQUIRE(CaptureDragPose(other, hands, foot, Transform { { 30, 0, 0 } }));
    CHECK(!other.dragAnchor);
}

TEST(BodyHandling_PositionOnlyConstraintRetainsTheEvaluatedLimbOrientation) {
    const Transform hand { { 1, 2, 1 }, Normalize({ .1f, 0, .3f, .8f }) };
    const Transform wrist { { 1.03f, 2, .95f }, Normalize({ 0, .5f, .2f, .8f }) };
    Transform target { { 1.05f, 2, .96f }, { 0, 0, 0, 0 } };
    Pose p;
    p.rotations.resize(2);
    REQUIRE(CaptureDragPose(p, hand, wrist, target));
    REQUIRE(p.dragAnchor);
    const auto copy = FromDragFrame(hand, *p.dragAnchor);
    CHECK(AngleBetween(copy.rot, wrist.rot) < .001f);
    CHECK(Distance(copy.pos, target.pos) < .0001f);
}

TEST(BodyHandling_ShorterReachDoesNotSplitTheGrip) {
    DragArm left, right;
    left.shoulder.pos = left.clavicle.pos = { -.05f, 0, 0 };
    right.shoulder.pos = right.clavicle.pos = { .05f, 0, 0 };
    left.elbow.pos = { -.13f, .29f, 0 };
    right.elbow.pos = { .21f, .29f, 0 };
    left.wrist.pos = { -.05f, .58f, 0 };
    right.wrist.pos = { .05f, .58f, 0 };
    const Vec3 shift { 0, .15f, 0 };
    const auto pair = ReachDragPair(left, right, shift);
    REQUIRE(pair);
    const auto l = (*pair)[0].reached, r = (*pair)[1].reached;
    CHECK(l.y > .60f && l.y < .603f);
    CHECK(Distance(l - left.wrist.pos, r - right.wrist.pos) <= .001f);
    const auto mid = (left.wrist.pos + right.wrist.pos) * .5f;
    const auto residual = DragGripResidual(shift, mid, l, r);
    CHECK(Distance(left.wrist.pos + shift + residual, l) < .001f);
    CHECK(Distance(right.wrist.pos + shift + residual, r) < .001f);
    CHECK(!ReachDragPair(left, right, { 0, .8f, 0 }));
}

TEST(BodyHandling_PairedPinClosesGapAtFullReach) {
    const Vec3 mid { 5, 2, 1 };
    const Vec3 shift { .15f, 0, 0 };
    const auto left = mid + Vec3 { .015f, .06f, 0 };
    const auto right = mid + Vec3 { .027f, -.06f, 0 };
    const auto residual = DragGripResidual(shift, mid, left, right);
    CHECK(std::abs(Length(residual) - .129f) < .0001f);
    const auto palms = mid + Vec3 { .08f, 0, 0 };
    const auto inset = Vec3 { .06f, 0, 0 };
    const auto foot = palms + shift - inset;
    DragPin pin;
    REQUIRE(pin.Bind({ -1, 0, 1, 2 }, 3));
    pin.target = foot + residual;
    const Vec3 offset { .41f, 0, 0 };
    const auto root = pin.Root(4, Transform { foot - offset * 2.f }, [&](size_t i) {
        return Transform { i == 1 ? Vec3 {} : offset };
    });
    REQUIRE(root);
    CHECK(Distance(*root + offset * 2.f + inset, palms + ((left + right) * .5f - mid)) < .0001f);
    CHECK(Length(DragGripResidual(shift, mid, mid + shift, mid + shift)) < .0001f);
}

TEST(Protocol_PairedGripWithFullRig) {
    MsgBody m { 8, 41, { 15, BodyPhase::Dragging, {} }, 2902, MsgBody::Motion };
    m.pose.rotations.resize(kMaxPoseBones);
    m.change.grip.limb = DragLimb::LeftFoot;
    m.change.grip.joints = BodyJoints { {}, { 0, 0, .4f }, { 0, 0, .6f } };
    m.pose.dragContact = Transform { { .15f, 0.f, .04f }, Normalize({ .2f, .4f, 0.f, .3f }) };
    m.pose.dragAnchor = Transform { { .08f, 0.f, .06f }, {} };
    auto bytes = Encode(m);
    CHECK(bytes.size() <= kMaxMessageSize);
    MsgBody out;
    REQUIRE(Decode(bytes, out));
    REQUIRE(out.pose.dragContact && out.change.grip.joints && out.pose.dragAnchor);
    CHECK(Distance(out.pose.dragAnchor->pos, m.pose.dragAnchor->pos) < .0001f);
    m.pose.dragAnchor->pos.x = -1.f;
    CHECK(!Decode(Encode(m), out));
    m.pose.dragAnchor.reset();
    REQUIRE(Decode(Encode(m), out));
    CHECK(!out.pose.dragAnchor);
    CHECK(Distance(out.pose.dragContact->pos, m.pose.dragContact->pos) < .001f);
    CHECK(AngleBetween(out.pose.dragContact->rot, m.pose.dragContact->rot) < .001f);
    bytes.pop_back();
    CHECK(!Decode(bytes, out));
    m.atGrip = true;
    CHECK(!Decode(Encode(m), out));
    m.atGrip = false;
    m.pose.dragContact->pos.z = 5.f;
    CHECK(!Decode(Encode(m), out));
    m.pose.dragContact.reset();
    REQUIRE(Decode(Encode(m), out));
    CHECK(!out.pose.dragContact);
}

TEST(BodyHandling_DragCorrectionDampsDriftAndResetsBetweenContacts) {
    const BodyJoints local { {}, { 0.f, .4f, 0.f }, { 0.f, .6f, 0.f } };
    DragGrip grip { DragLimb::LeftFoot, {}, local };
    DragCorrection control;
    const auto step = [&](float dt) { return control.Step(grip, local, {}, {}, dt); };
    constexpr float dt = 1.f / 60.f;
    grip.joints->hip.x = .015f;
    step(dt);
    CHECK(Length(step(dt).hip) == 0.f);
    grip.joints->hip.x = .20f;
    grip.joints->chest.x = -.20f;
    const auto twist = step(dt);
    CHECK(twist.hip.x > 0.f && twist.chest.x < 0.f);
    CHECK(Length(twist.hip) <= 55.f * dt + .001f);
    CHECK(Length(twist.chest) <= 40.f * dt + .001f);
    grip.limb = DragLimb::RightHand;
    CHECK(Length(step(dt).hip) == 0.f);
    const auto steady = step(dt);
    grip.joints->hip.x = .17f;
    CHECK(step(dt).hip.x < steady.hip.x);
    CHECK(Length(step(.25f).hip) == 0.f);
    grip.joints.reset();
    CHECK(Length(step(dt).chest) == 0.f);
}

TEST(BodyHandling_DragCorrectionConvergesAcrossFrameRates) {
    const BodyJoints target { {}, { 0.f, .4f, 0.f }, { 0.f, .7f, 0.f } };
    const DragGrip grip { DragLimb::LeftHand, {}, target };
    for (const int fps : { 30, 60, 144 }) {
        DragCorrection control;
        float offset = .45f, velocity = 0.f;
        const float dt = 1.f / fps;
        // Isolate translation on a simple shared mass, with no game physics.
        for (int i = 0; i < fps * 3; ++i) {
            auto local = target;
            local.hip.x = local.chest.x = local.head.x = offset;
            const auto push = control.Step(grip, local, {}, {}, dt);
            velocity += (push.hip.x + push.chest.x) / 50.f;
            offset += velocity * dt;
            CHECK(std::abs(offset) <= .45f);
        }
        CHECK(std::abs(offset) < .05f);
    }
}

TEST(BodyHandling_DragLandingWithoutNewAnimationKeepsJointOffsets) {
    Pose pose;
    pose.rootPos = { 12.f, 4.f, 3.f };
    pose.pelvisPos = { 0.f, 0.f, .2f };
    pose.joints = BodyJoints { { 12.f, 4.f, 3.2f }, { 12.f, 4.4f, 3.2f }, { 12.f, 4.7f, 3.2f } };
    ShiftWorldPose(pose, { 1.f, -2.f, -3.f });
    CHECK(Distance(pose.rootPos, { 13.f, 2.f, 0.f }) < .001f);
    CHECK(Distance(pose.joints->hip, pose.rootPos + pose.pelvisPos) < .001f);
    CHECK(Distance(pose.joints->head, { 13.f, 2.7f, .2f }) < .001f);
    CHECK(pose.joints->Valid(pose.rootPos));
}

TEST(Protocol_ContainerMotionAndStoredPoseFitWithFullSkeleton) {
    MsgBody m { 8, 41, { 15, BodyPhase::Dumping, {}, false, 0xabcd0123456789efull }, 2902, MsgBody::Motion };
    m.pose.rootPos = { 28.54f, 3.94f, 4.04f };
    m.pose.pelvisPos = { 0.98f, -1.52f, 1.02f };
    m.pose.rotations.assign(kMaxPoseBones, Quat {});
    m.change.closing = true;
    MsgBody decoded;
    const auto motion = Encode(m);
    CHECK(motion.size() <= kMaxMessageSize);
    REQUIRE(Decode(motion, decoded));
    CHECK(decoded.change.container == m.change.container && !decoded.change.Stored());
    CHECK(decoded.change.closing && decoded.change.WorldPose() && !decoded.atGrip);
    CHECK(decoded.pose.rotations.size() == kMaxPoseBones);
    m.change.overEdge = true;
    CHECK(!Decode(Encode(m), decoded));
    m.change.overEdge = false;
    m.change.phase = BodyPhase::Hidden;
    m.update = MsgBody::Transition;
    CHECK(!Decode(Encode(m), decoded)); // a closing flag is only meaningful during motion
    m.change.closing = false;
    for (const auto update : { MsgBody::Transition, MsgBody::Snapshot }) {
        m.update = update;
        auto stored = Encode(m);
        CHECK(stored.size() <= kMaxMessageSize);
        REQUIRE(Decode(stored, decoded));
        CHECK(decoded.change.Stored() && decoded.change.container == m.change.container);
        CHECK(decoded.pose.rotations.size() == kMaxPoseBones);
        CHECK(Distance(decoded.pose.rootPos, m.pose.rootPos) < 0.001f);
        stored.pop_back();
        CHECK(!Decode(stored, decoded));
    }
}

TEST(BodyHandling_MeasuredJointsFitFullRigAndCorrectOnlySharedDrift) {
    MsgBody m { 8, 41, { 71, BodyPhase::Dumping, {}, false, 123 }, 2902, MsgBody::Motion };
    m.change.xf.pos = m.pose.rootPos = { 28.54f, 3.94f, 4.04f };
    m.pose.rotations.resize(kMaxPoseBones);
    const BodyJoints target { { 29.56f, 2.44f, 5.06f }, { 29.55f, 2.44f, 5.42f }, { 29.51f, 2.46f, 5.76f } };
    m.pose.joints = target;
    MsgBody copy;
    for (auto update : { MsgBody::Motion, MsgBody::Transition, MsgBody::Snapshot }) {
        m.update = update;
        if (update != MsgBody::Motion)
            m.change.phase = BodyPhase::Hidden;
        auto bytes = Encode(m);
        CHECK(bytes.size() <= kMaxMessageSize);
        REQUIRE(Decode(bytes, copy));
        REQUIRE(copy.pose.joints.has_value());
        CHECK(Distance(copy.pose.joints->head, target.head) < 0.001f);
        CHECK(Distance(copy.pose.joints->chest, target.chest) < 0.001f);
        CHECK(Distance(copy.pose.rootPos + Rotate(copy.pose.rotations.front(), copy.pose.pelvisPos), target.hip) < 0.001f);
    }
    const Vec3 shift { 1.f, -1.5f, .2f };
    BodyPlacement placement { target, {} };
    BodyJoints actual { target.hip - shift, target.chest - shift, target.head - shift };
    CHECK(Distance(placement.Adjust(actual), shift) < 0.001f);
    actual.head = target.head;
    CHECK(Length(placement.Adjust(actual)) == 0.f);
    placement.correction = shift;
    CHECK(Distance(placement.Adjust(target), shift) < 0.001f);
    m.pose.joints.reset();
    REQUIRE(Decode(Encode(m), copy));
    CHECK(!copy.pose.joints);
}

TEST(BodyHandling_WardrobeSlotsKeepTheirNativeOriginAcrossSnapshots) {
    MsgBody m { 8, 41, { 71, BodyPhase::Hidden, {}, false, 123 }, 2902, MsgBody::Snapshot };
    m.pose.rootPos = { 28.54f, 3.94f, 4.04f };
    m.pose.rotations = { Normalize({ 0.f, 0.f, 0.012f, 1.f }), {} };
    m.change.xf = { m.pose.rootPos, m.pose.rotations.front() };
    for (const auto offset : { Vec3 { 0.98f, -1.52f, 1.02f }, Vec3 { 0.43f, -1.58f, 0.56f } }) {
        m.pose.pelvisPos = offset;
        MsgBody copy;
        REQUIRE(Decode(Encode(m), copy));
        const auto root = ContainerModelRoot(copy.pose, copy.change.xf);
        CHECK(Length(root.pos) < 0.001f);
        CHECK(Distance(offset, copy.pose.pelvisPos) < 0.001f);
        const auto hip = copy.change.xf.pos + Rotate(copy.change.xf.rot, root.pos + Rotate(root.rot, offset));
        CHECK(Distance(hip, copy.pose.rootPos + Rotate(copy.pose.rotations.front(), offset)) < 0.00001f);
        // The wire rotation has ten bits per component. At a two metre reach
        // the quantization alone can move the hip a few millimetres.
        CHECK(Distance(hip, m.pose.rootPos + Rotate(m.pose.rotations.front(), offset)) < 0.005f);
    }
}

TEST(BodyHandling_StoredPoseCanSettleAfterInventoryInsertion) {
    BodyFrame first { { 71, BodyPhase::Hidden, { { 16.30f, 15.93f, 4.04f } }, false, 123 } };
    first.pose.rootPos = first.change.xf.pos;
    first.pose.rotations = { Normalize({ .2f, .1f, 0, .8f }), Normalize({ 0, .1f, .7f, .6f }) };
    first.pose.joints = BodyJoints { { 17.804f, 16.915f, 5.022f }, { 17.80f, 16.92f, 5.35f }, { 17.83f, 16.93f, 5.62f } };
    auto second = first;
    CHECK(!StoredPoseChanged(first, second));
    second.pose.joints->head.x += .003f;
    CHECK(!StoredPoseChanged(first, second));
    second.pose.joints->hip.z -= .13f;
    CHECK(StoredPoseChanged(first, second));
    for (const Transform model : { first.change.xf, Transform { { 17.2f, 16.4f, 4.04f }, Normalize({ 0, 0, .6f, .8f }) } }) {
        auto hip = ContainerPelvis(second.pose, model);
        CHECK(Distance(model.pos + Rotate(model.rot, hip.pos), second.pose.joints->hip) < .0001f);
        CHECK(AngleBetween(DragJointRotation(model.rot, hip.rot),
            DragJointRotation(second.pose.rotations[0], second.pose.rotations[1])) < .002f);
    }
    second.change.container++;
    CHECK(!StoredPoseChanged(first, second));
    second.change.container--;
    second.pose.joints.reset();
    CHECK(!StoredPoseChanged(first, second));
    CHECK(StoredPoseChanged(second, first));
}

TEST(BodyHandling_HeadFollowsTheEvaluatedSkeleton) {
    BodyJointPath path;
    REQUIRE(path.Bind({ -1, 0, 1, 2 }, 3));
    // A prone pelvis turns the spine towards +X. The root then turns it towards +Y.
    const auto half = std::sqrt(.5f);
    Transform root { { 1.f, 2.f, 3.f }, { 0.f, 0.f, half, half } };
    Transform bones[] { {}, { { 0.f, 0.f, .1f }, { 0.f, -half, 0.f, half } },
        { { 0.f, 0.f, .4f } }, { { 0.f, 0.f, .3f } } };
    const auto sample = [&](size_t i) { return bones[i]; };
    const auto head = path.Position(4, root, sample);
    REQUIRE(head);
    CHECK(Distance(*head, { 1.f, 2.7f, 3.1f }) < .0001f);
    root.pos.x += 2.f;
    bones[3].pos.z += .1f;
    const auto moved = path.Position(4, root, sample);
    REQUIRE(moved);
    CHECK(Distance(*moved, { 3.f, 2.8f, 3.1f }) < .0001f);
    CHECK(!path.Position(3, root, sample));
    CHECK(!path.Bind({ -1, 0, 2, 2 }, 3));
}

TEST(BodyHandling_WorldHipPreservesHeadAcrossDifferentModelFrames) {
    Pose pose;
    pose.rootPos = { 27.1f, 14.f, 4.f };
    pose.pelvisPos = { .657f, .1f, .2f };
    pose.rotations = { Normalize({ 0.f, 0.f, .6f, .8f }), Normalize({ .6f, .8f, 0.f, 0.f }) };
    const Vec3 neck { .2f, .3f, .4f };
    const auto hip = BodyWorldHip(pose);
    const auto head = pose.rootPos + Rotate(pose.rotations[0], pose.pelvisPos + Rotate(Conjugate(pose.rotations[1]), neck));
    CHECK(Distance(hip.pos + Rotate(hip.rot, neck), head) < .0001f);
    const Transform model { { 27.9f, 14.2f, 4.f }, Normalize({ .4f, -.2f, .5f, .7f }) };
    const auto local = InDragFrame(model, hip);
    CHECK(Distance(model.pos + Rotate(model.rot, local.pos + Rotate(local.rot, neck)), head) < .0001f);
    pose.joints = BodyJoints { { 26.9f, 14.1f, 4.1f }, {}, {} };
    CHECK(Distance(BodyWorldHip(pose).pos, pose.joints->hip) < .0001f);
}

TEST(BodyHandling_DragReleaseStartsLocalAndFinishesAtLatestPose) {
    const DragRelease release { { { 1.f, 2.f, 3.f } }, { {}, {}, {} }, 1000 };
    Transform target { { 2.f, 2.f, 3.f }, { 0.f, 0.f, 1.f, 0.f } };
    CHECK(release.Weight(999) == 0.f);
    CHECK(release.Weight(1000) == 0.f);
    CHECK(release.Weight(1060) < .25f);
    const auto mid = Lerp(release.hip, target, release.Weight(1120));
    CHECK(Distance(mid.pos, { 1.5f, 2.f, 3.f }) < .0001f);
    CHECK(std::abs(AngleBetween(mid.rot, target.rot) - 1.570796f) < .001f);
    target.pos.z = 2.8f;
    CHECK(release.Weight(1180) > .75f);
    CHECK(release.Weight(1240) == 1.f);
    CHECK(Distance(Lerp(release.hip, target, release.Weight(1500)).pos, target.pos) < .0001f);
}

TEST(BodyHandling_LinkedRootChangesAfterTheAnimationJob) {
    Pose pose;
    pose.rootPos = { 28.54f, 3.94f, 4.04f };
    pose.rotations = { Normalize({ 0.f, 0.f, 0.012f, 1.f }), Normalize({ -0.41f, 0.58f, -0.29f, 0.64f }) };
    pose.pelvisPos = { 0.98f, -1.52f, 1.02f };
    const Transform seen { { 29.36f, 4.06f, 4.14f }, Normalize({ 0.f, 0.f, 0.74f, 0.67f }) };
    const auto hip = ContainerPelvis(pose, seen);
    CHECK(Distance(seen.pos + Rotate(seen.rot, hip.pos), { 29.56f, 2.44f, 5.06f }) < 0.01f);
    CHECK(AngleBetween(DragJointRotation(seen.rot, hip.rot), DragJointRotation(pose.rotations[0], pose.rotations[1])) < 0.001f);
}

TEST(BodyHandling_WardrobeMotionAndFinalPoseFollowTheMeshThroughAnOutfitChange) {
    BodyFrame frame { { 71, BodyPhase::Dumping, {}, false, 123 } };
    frame.pose.rootPos = { 28.54f, 3.94f, 4.04f };
    frame.pose.rotations = { Normalize({ 0.f, 0.f, 0.012f, 1.f }), {} };
    // Samples from the Dartmoor wardrobe. The animation root stays by the door.
    for (auto pelvis : { Vec3 { 0.63f, -0.18f, 1.15f }, Vec3 { 0.75f, -0.97f, 1.18f }, Vec3 { 0.98f, -1.52f, 1.02f } }) {
        frame.pose.pelvisPos = pelvis;
        if (pelvis.y < -1.5f)
            frame.change.phase = BodyPhase::Hidden;
        const Transform anchor { frame.pose.rootPos, frame.pose.rotations.front() };
        const Transform previous { { 29.36f, 4.06f, 4.14f }, Normalize({ 0.f, 0.f, 0.74f, 0.67f }) };
        const Transform replacement { { 29.2f, 2.54f, 3.68f }, { 0.f, 0.f, 1.f, 0.f } };
        for (auto model : { previous, anchor, replacement }) {
            const auto local = ContainerModelRoot(frame.pose, model);
            const auto hip = model.pos + Rotate(model.rot, local.pos + Rotate(local.rot, pelvis));
            CHECK(Distance(hip, anchor.pos + Rotate(anchor.rot, pelvis)) < 0.001f);
            CHECK(AngleBetween(Multiply(model.rot, local.rot), frame.pose.rotations.front()) < 0.001f);
        }
    }
}

TEST(BodyHandling_ChestUsesTheFullTiltedAnimation) {
    BodyFrame frame { { 17, BodyPhase::Dumping, { { 10.f, 5.f, 2.f } }, false, 42 } };
    frame.pose.rootPos = { 9.f, 4.f, 2.f };
    frame.pose.rotations = { Normalize({ 0.3f, -0.1f, 0.4f, 0.8f }), {} };
    frame.pose.pelvisPos = { -0.4f, 1.2f, 0.41f };
    const Transform model { { 10.f, 4.5f, 2.1f }, Normalize({ -0.2f, 0.4f, -0.6f, 0.5f }) };
    const auto local = ContainerModelRoot(frame.pose, model);
    const auto hip = model.pos + Rotate(model.rot, local.pos + Rotate(local.rot, frame.pose.pelvisPos));
    CHECK(Distance(hip, frame.pose.rootPos + Rotate(frame.pose.rotations.front(), frame.pose.pelvisPos)) < 0.001f);
}

TEST(BodyHandling_DestinationIsNotAnOccupiedSlot) {
    BodyHandling handling;
    BodyChange sample { 71, BodyPhase::Dumping, {} };
    REQUIRE(handling.Observe(sample, 0.0));
    sample.container = 111;
    REQUIRE(handling.Observe(sample, 0.1));
    sample.closing = true;
    CHECK(!handling.Observe(sample, 0.2));
    REQUIRE(handling.ObserveMissing(true, 0.3));
    CHECK(!handling.Latest().Stored() && !handling.Latest().closing);
    REQUIRE(handling.ConfirmHidden(sample));
    CHECK(handling.Latest().Stored() && !handling.Latest().closing);
    CHECK(!handling.ConfirmHidden(sample));
}

TEST(BodyHandling_ShortDragReleasesAndSettles) {
    BodyHandling handling;
    BodyChange sample { 71, BodyPhase::Released, {} };
    CHECK(!handling.Observe(sample, 0.0)); // the initial fall is independent of dragging
    sample.phase = BodyPhase::Dragging;
    REQUIRE(handling.Observe(sample, 0.12));
    sample.xf.pos.x = 0.4f;
    CHECK(!handling.Observe(sample, 0.16));
    CHECK(handling.Latest().xf.pos.x == 0.4f);
    sample.phase = BodyPhase::Released;
    REQUIRE(handling.Observe(sample, 0.2));
    CHECK(handling.Latest().phase == BodyPhase::Released);
    sample.xf.pos.z = -1.f;
    CHECK(!handling.Observe(sample, 0.6));
    CHECK(!handling.Observe(sample, 1.15));
    CHECK(!handling.Observe(sample, 1.3));
    handling.ConfirmSettled(sample);
    CHECK(handling.Latest().phase == BodyPhase::Settled && handling.Latest().xf.pos.z == -1.f);
    sample.phase = BodyPhase::Hidden;
    CHECK(!handling.Observe(sample, 3.5)); // later removal was not part of this drag
}

TEST(BodyHandling_CanHideImmediatelyAfterStartingADump) {
    BodyHandling handling;
    BodyChange sample { 71, BodyPhase::Hidden, {} };
    CHECK(!handling.Observe(sample, 0.0)); // initially absent or hidden by the game itself
    sample.phase = BodyPhase::Dragging;
    REQUIRE(handling.Observe(sample, 0.1));
    sample.phase = BodyPhase::Dumping;
    REQUIRE(handling.Observe(sample, 0.2));
    sample.phase = BodyPhase::Hidden;
    REQUIRE(handling.Observe(sample, 0.21));
    CHECK(handling.Latest().phase == BodyPhase::Hidden);
    CHECK(!handling.Observe(sample, 1.0));
    sample.phase = BodyPhase::Released;
    CHECK(!handling.Observe(sample, 2.0));
}

TEST(BodyHandling_TracksADumpThatRemovesTheActor) {
    BodyHandling handling;
    BodyChange sample { 77, BodyPhase::Dumping, {} };
    REQUIRE(handling.Observe(sample, 0.0));
    sample.phase = BodyPhase::Released;
    REQUIRE(handling.Observe(sample, 0.4));
    handling.ConfirmSettled(sample);
    CHECK(handling.Latest().phase == BodyPhase::Settled);
    REQUIRE(handling.ObserveMissing(false, 1.25));
    CHECK(handling.Latest().phase == BodyPhase::Hidden);
    CHECK(!handling.ObserveMissing(false, 1.4));
}

TEST(BodyHandling_GameConfirmsAHideAfterTheBodyIsAlreadySettled) {
    BodyHandling handling;
    BodyChange sample { 77, BodyPhase::Dragging, {}, true };
    REQUIRE(handling.Observe(sample, 0.1));
    sample.phase = BodyPhase::Released;
    REQUIRE(handling.Observe(sample, 0.5));
    handling.ConfirmSettled(sample);
    CHECK(handling.Latest().phase == BodyPhase::Settled);

    REQUIRE(handling.ConfirmHidden(sample));
    CHECK(!handling.ConfirmHidden(sample));
    sample.container = 0x1234;
    REQUIRE(handling.ConfirmHidden(sample));
    CHECK(!handling.ConfirmHidden(sample));
    CHECK(handling.Latest().container == 0x1234);
    sample.phase = BodyPhase::Dumping;
    CHECK(!handling.Observe(sample, 2.0));
    CHECK(handling.Latest().phase == BodyPhase::Hidden && handling.Latest().dead);
}

TEST(BodyHandling_RestUsesWorldRootAndLimbMotion) {
    BodyFrame last { { 1, BodyPhase::Released, { { 10.f, 2.f, 0.f } } } };
    last.pose.rotations.resize(3);
    last.pose.rootPos = last.change.xf.pos;
    BodyFrame sample = last;
    sample.change.xf.pos.x += 1.f;
    sample.change.xf.rot = { 0.f, 0.f, 1.f, 0.f };
    sample.pose.rotations[2].w = -1.f;
    CHECK(!LooseBodyMoved(last, sample));
    const auto middle = Lerp(last, sample, 0.5f);
    CHECK(Distance(middle.pose.rootPos, last.pose.rootPos) < 0.001f);

    sample.pose.rotations[2] = { 1.f, 0.f, 0.f, 0.f };
    CHECK(LooseBodyMoved(last, sample)); // a limb can still fall even though the actor is still
    sample.pose.rotations[2] = {};
    sample.pose.rootPos.x += 0.1f;
    CHECK(LooseBodyMoved(last, sample));
}

TEST(BodyHandling_LedgeReleaseSurvivesATemporaryMissingActor) {
    BodyHandling handling;
    BodyChange edge { 71, BodyPhase::Dumping, {}, false, 0, true };
    REQUIRE(handling.Observe(edge, 0.0));
    REQUIRE(handling.ObserveMissing(false, 0.4));
    CHECK(handling.Latest().phase == BodyPhase::Released && handling.Latest().overEdge);
    CHECK(!handling.ObserveMissing(false, 0.5));

    edge.phase = BodyPhase::Released;
    edge.xf.pos.z = -14.f;
    handling.ConfirmSettled(edge);
    CHECK(handling.Latest().phase == BodyPhase::Settled && handling.Latest().overEdge);
    CHECK(handling.Latest().xf.pos.z == -14.f);
}

TEST(Equipment_AvatarPlaybackKeepsTheSameItemThroughAHandToBackMove) {
    MsgAvatarState s_Hand, s_Back, s_RoundTrip;
    s_Hand.equipment[Equipment_RightHand] = { 7, "weapon", { { 1.f, 0.f, 1.f }, {} }, true };
    s_Hand.equipment[Equipment_LeftHand] = { 9, "item", { { -1.f, 0.f, 1.f }, {} } };
    s_Back.equipment[Equipment_Back] = { 7, "weapon", { { 0.f, 1.f, 1.f }, {} }, true };

    REQUIRE(Decode(Encode(s_Back), s_RoundTrip));
    CHECK(s_RoundTrip.equipment[Equipment_Back].id == 7);
    CHECK(s_RoundTrip.equipment[Equipment_Back].attachmentPivot);
    CHECK(s_RoundTrip.equipment[Equipment_Back].repositoryId == "weapon");
    CHECK(s_RoundTrip.equipment[Equipment_RightHand].id == 0);

    const auto s_Between = Lerp(s_Hand, s_Back, 0.5f);
    CHECK(s_Between.equipment[Equipment_RightHand].id == 7);
    CHECK(Distance(s_Between.equipment[Equipment_RightHand].relative.pos, { 0.5f, 0.5f, 1.f }) < 0.01f);
    CHECK(s_Between.equipment[Equipment_LeftHand].id == 9);
    CHECK(Lerp(s_Hand, s_Back, 1.f).equipment[Equipment_Back].id == 7);
    CHECK(Lerp(s_Hand, s_Back, 1.f).equipment[Equipment_LeftHand].id == 0);

    s_Hand.equipment[Equipment_RightHand].attachmentPivot = false;
    const auto s_ChangingFrame = Lerp(s_Hand, s_Back, 0.5f);
    CHECK(!s_ChangingFrame.equipment[Equipment_RightHand].attachmentPivot);
    CHECK(Distance(s_ChangingFrame.equipment[Equipment_RightHand].relative.pos, { 1.f, 0.f, 1.f }) < 0.01f);

    s_Back.equipment[Equipment_Rifle] = s_Back.equipment[Equipment_Back];
    CHECK(!Decode(Encode(s_Back), s_RoundTrip));
    s_Back.equipment[Equipment_Rifle] = {};
    s_Back.equipment[Equipment_Back].relative.pos.z = 8.f;
    CHECK(!Decode(Encode(s_Back), s_RoundTrip));
}

TEST(Protocol_RejectsAbsurdPositions) {
    MsgAvatarState m;
    m.xf.pos = { 1e9f, 0.f, 0.f };
    MsgAvatarState o;
    CHECK(!Decode(Encode(m), o));
}

TEST(Protocol_SceneCompareIgnoresCase) {
    SceneDesc a { "assembly:/_PRO/Scenes/Missions/Miami/scene_flamingo.entity", { "assembly:/_PRO/a.brick" }, "" };
    SceneDesc b { "assembly:/_pro/scenes/missions/miami/scene_flamingo.entity", { "assembly:/_pro/a.brick" }, "x" };
    CHECK(a.SameAs(b));
    b.bricks.push_back("extra");
    CHECK(!a.SameAs(b));
}

// New York, Whittleton Creek and others add a brick for the PC's core count: two PCs with
// different CPUs are still in the same mission (both were told they weren't, 0.11.0).
TEST(Protocol_SceneCompareIgnoresMachineBricks) {
    const std::string s_Mission = "assembly:/_PRO/scenes/missions/skunk/mission_skunk.brick";
    SceneDesc a { "assembly:/_pro/scenes/missions/skunk/scene_skunk.entity",
        { s_Mission, "assembly:/_pro/scenes/missions/skunk/intel_8core_skunk.brick" }, "Skunk" };
    SceneDesc b { "assembly:/_pro/scenes/missions/skunk/scene_skunk.entity", { s_Mission }, "Skunk" };
    CHECK(a.SameAs(b) && b.SameAs(a));

    b.bricks.push_back("assembly:/_pro/scenes/missions/skunk/intel_6core_skunk.brick");
    CHECK(a.SameAs(b));
    CHECK(SceneDesc::IsMachineBrick("assembly:/_pro/scenes/missions/miami/scenario_flamingo_intel_6cores.brick"));
    CHECK(SceneDesc::IsMachineBrick("assembly:/_pro/scenes/missions/Greedy/mission_raccoon/intel_8core_racoon.brick"));
    CHECK(!SceneDesc::IsMachineBrick(s_Mission));
    CHECK(!SceneDesc::IsMachineBrick("assembly:/_pro/scenes/missions/x/intel_core.brick"));
    CHECK(!SceneDesc::IsMachineBrick("assembly:/_pro/intel_8core/mission.brick")); // only the file name counts

    // Order doesn't matter either; another mission brick does.
    SceneDesc c { a.scene, { "y.brick", "x.brick" }, "" };
    SceneDesc d { a.scene, { "X.brick", "y.brick" }, "" };
    CHECK(c.SameAs(d));
    d.bricks.push_back("z.brick");
    CHECK(!c.SameAs(d) && !c.DiffersInDifficulty(d));
}

TEST(Protocol_SceneDifficultyDifference) {
    const std::string s_Scene = "assembly:/_pro/scenes/missions/Greedy/mission_raccoon/scene_raccoon_basic.entity";
    const std::string s_Mission = "assembly:/_pro/scenes/missions/Greedy/mission_raccoon/mission_raccoon.brick";
    SceneDesc s_Normal { s_Scene, { s_Mission }, "Raccoon" };
    SceneDesc s_Master { s_Scene, { s_Mission, "assembly:/_pro/scenes/missions/Greedy/mission_raccoon/difficulty_hard_raccoon.brick" }, "Raccoon" };
    CHECK(!s_Normal.SameAs(s_Master));
    CHECK(s_Normal.DiffersInDifficulty(s_Master) && s_Master.DiffersInDifficulty(s_Normal));
    CHECK(!s_Normal.DiffersInDifficulty(s_Normal));
}

template <class T>
static void FuzzDecoder(std::mt19937& p_Rng, const std::vector<uint8_t>& p_Seed, int p_Iterations) {
    std::uniform_int_distribution<int> s_Byte(0, 255);

    for (int i = 0; i < p_Iterations; ++i) {
        std::vector<uint8_t> s_Data = p_Seed;
        const int s_Mutations = 1 + static_cast<int>(p_Rng() % 8);

        for (int m = 0; m < s_Mutations; ++m) {
            switch (p_Rng() % 4) {
                case 0:
                    if (!s_Data.empty())
                        s_Data[p_Rng() % s_Data.size()] = static_cast<uint8_t>(s_Byte(p_Rng));
                    break;
                case 1:
                    if (!s_Data.empty())
                        s_Data.resize(p_Rng() % s_Data.size());
                    break;
                case 2:
                    s_Data.push_back(static_cast<uint8_t>(s_Byte(p_Rng)));
                    break;
                default:
                    s_Data.insert(s_Data.begin() + (s_Data.empty() ? 0 : p_Rng() % s_Data.size()),
                        static_cast<uint8_t>(s_Byte(p_Rng)));
                    break;
            }
        }

        T s_Out;
        Decode(s_Data, s_Out); // must not crash or overread; result doesn't matter
    }
}

TEST(Fuzz_AllDecoders) {
    std::mt19937 s_Rng(1234);
    constexpr int c_Iterations = 20000;

    MsgSceneInfo s_Scene;
    s_Scene.scene.scene = "assembly:/_pro/scenes/missions/paris/_scene_paris.entity";
    s_Scene.scene.bricks = { "a", "b", "c" };

    MsgNpcSnapshot s_Snapshot;
    s_Snapshot.npcs.resize(5);

    FuzzDecoder<MsgHello>(s_Rng, Encode(MsgHello { 1, "0.1.0", "3.240.1", "Bob" }), c_Iterations);
    FuzzDecoder<MsgWelcome>(s_Rng, Encode(MsgWelcome { "Host", "3.240.1" }), c_Iterations);
    FuzzDecoder<MsgReject>(s_Rng, Encode(MsgReject { "nope" }), c_Iterations);
    FuzzDecoder<MsgSceneInfo>(s_Rng, Encode(s_Scene), c_Iterations);
    FuzzDecoder<MsgSceneReady>(s_Rng, Encode(MsgSceneReady { 1 }), c_Iterations);
    FuzzDecoder<MsgAvatarState>(s_Rng, Encode(MsgAvatarState {}), c_Iterations);
    {
        MsgPose s_Pose;
        s_Pose.pose.rotations.resize(40);
        FuzzDecoder<MsgPose>(s_Rng, Encode(s_Pose), c_Iterations);
    }
    FuzzDecoder<MsgOutfit>(s_Rng, Encode(MsgOutfit {}), c_Iterations);
    FuzzDecoder<MsgNpcSnapshot>(s_Rng, Encode(s_Snapshot), c_Iterations);
    FuzzDecoder<MsgNpcDied>(s_Rng, Encode(MsgNpcDied { 1, 2 }), c_Iterations);
    FuzzDecoder<MsgMissionEvent>(s_Rng, Encode(MsgMissionEvent { "Kill", "{}" }), c_Iterations);
    FuzzDecoder<MsgChat>(s_Rng, Encode(MsgChat { 0, "hello there" }), c_Iterations);
    FuzzDecoder<MsgMark>(s_Rng, Encode(MsgMark { 1, 2, { 3.f, 4.f, 5.f } }), c_Iterations);
    FuzzDecoder<MsgBusy>(s_Rng, Encode(MsgBusy { 60, LoadStage_Loading, "scene" }), c_Iterations);
    FuzzDecoder<MsgPlayerState>(s_Rng, Encode(MsgPlayerState { PlayerFlag_Trespassing, 2, 3, {} }), c_Iterations);
}

static constexpr uint64_t c_ConnectionId = 0xDEB34B290C559CB5ull;
static constexpr uint64_t c_NewConnectionId = 0x055211F1F4C8BF71ull;

// Drives two Connections over the simulated network.
struct ConnectionPair {
    ConnectionPair(uint32_t p_Seed, uint16_t p_Seq, uint16_t p_RelId) :
        net(SimNetwork::Create(p_Seed)),
        sa(net->Open({ 1, 1 })),
        sb(net->Open({ 2, 2 })),
        a({ 2, 2 }, c_ConnectionId, p_Seq, p_RelId),
        b({ 1, 1 }, c_ConnectionId, static_cast<uint16_t>(p_Seq + 31000), p_RelId) {}

    void Step(double p_Now) {
        net->SetTime(p_Now);
        Pump(*sa, a, p_Now, inboxA);
        Pump(*sb, b, p_Now, inboxB);

        std::vector<std::vector<uint8_t>> s_Out;
        a.Flush(p_Now, s_Out);
        for (auto& d : s_Out) sa->SendTo({ 2, 2 }, d.data(), d.size());

        s_Out.clear();
        b.Flush(p_Now, s_Out);
        for (auto& d : s_Out) sb->SendTo({ 1, 1 }, d.data(), d.size());
    }

    static void Pump(IDatagramSocket& p_Sock, Connection& p_Conn, double p_Now, std::vector<Message>& p_Inbox) {
        uint8_t s_Buf[2048];
        Endpoint s_From;
        int n;

        while ((n = p_Sock.RecvFrom(s_From, s_Buf, sizeof(s_Buf))) >= 0) {
            p_Conn.Receive(s_Buf, static_cast<size_t>(n), p_Now);
            Message m;
            while (p_Conn.PopMessage(m)) p_Inbox.push_back(std::move(m));
        }
    }

    std::shared_ptr<SimNetwork> net;
    std::unique_ptr<IDatagramSocket> sa, sb;
    Connection a, b;
    std::vector<Message> inboxA, inboxB;
};

static void RunReliableChaos(uint32_t p_Seed, uint16_t p_Seq, uint16_t p_RelId, double p_Loss, int p_Count) {
    ConnectionPair p(p_Seed, p_Seq, p_RelId);
    p.net->config = { 0.01, 0.2, p_Loss, 0.1, false };

    int s_Sent = 0;
    int s_Unreliable = 0;
    double t = 0.0;

    for (; t < 120.0; t += 1.0 / 60.0) {
        // Feed a few messages per tick in both directions, mixed with unreliable traffic.
        for (int k = 0; k < 4 && s_Sent < p_Count; ++k, ++s_Sent) {
            ByteWriter w;
            w.U32(static_cast<uint32_t>(s_Sent));
            p.a.SendReliable(MsgType::MissionEvent, w.Data());
            p.b.SendReliable(MsgType::MissionEvent, w.Data());
        }

        ByteWriter u;
        u.U32(static_cast<uint32_t>(s_Unreliable++));
        p.a.SendUnreliable(MsgType::AvatarState, u.Data());

        p.Step(t);

        if (s_Sent == p_Count && p.a.Stats().reliablePending == 0 && p.b.Stats().reliablePending == 0)
            break;
    }

    const auto s_Check = [&](const std::vector<Message>& p_Inbox, const char* p_Side) {
        uint32_t s_Expected = 0;
        bool s_InOrder = true;
        int64_t s_LastUnreliable = -1;
        bool s_UnreliableMonotonic = true;
        size_t s_Late = 0;

        for (const auto& m : p_Inbox) {
            ByteReader r(m.payload);
            uint32_t v = 0;
            r.U32(v);

            if (m.type == MsgType::MissionEvent) {
                if (v != s_Expected) s_InOrder = false;
                ++s_Expected;
            }
            // Unreliable ones arrive newest first, each newer than the last, except those marked
            // late (in a packet a newer one overtook), which are older.
            else if (m.late) {
                if (static_cast<int64_t>(v) >= s_LastUnreliable) s_UnreliableMonotonic = false;
                ++s_Late;
            }
            else {
                if (static_cast<int64_t>(v) <= s_LastUnreliable) s_UnreliableMonotonic = false;
                s_LastUnreliable = v;
            }
        }

        CHECK_MSG(s_InOrder && s_Expected == static_cast<uint32_t>(p_Count), "%s got %u of %d reliable, in order=%d",
            p_Side, s_Expected, p_Count, s_InOrder);
        CHECK_MSG(s_UnreliableMonotonic, "%s saw stale unreliable messages not marked late (%zu late)", p_Side, s_Late);
    };

    s_Check(p.inboxB, "B");
    s_Check(p.inboxA, "A");
    CHECK_MSG(t < 120.0, "did not drain within 120 s (pending a=%zu b=%zu)", p.a.Stats().reliablePending,
        p.b.Stats().reliablePending);
}

TEST(Connection_ReliableInOrderUnderChaos) {
    RunReliableChaos(1, 0, 0, 0.25, 3000);
}

TEST(Connection_ReliableSurvivesSequenceWrap) {
    RunReliableChaos(2, 65400, 64000, 0.2, 4000);
}

TEST(Connection_ReliableUnderHeavyLoss) {
    RunReliableChaos(3, 100, 100, 0.5, 600);
}

TEST(Connection_MeasuresRtt) {
    ConnectionPair p(4, 0, 0);
    p.net->config = { 0.05, 0.05, 0.0, 0.0, false };

    for (double t = 0.0; t < 3.0; t += 1.0 / 60.0)
        p.Step(t);

    // 50 ms each way plus up to one tick of ack delay on each side.
    const double s_Rtt = p.a.Stats().rttMs;
    CHECK_MSG(s_Rtt > 95.0 && s_Rtt < 140.0, "rtt %.1f ms", s_Rtt);
}

// The partner sends (and so acks) only every 100 ms, as a quiet client does: the ping players see
// stays the link's own round trip, the playback estimate covers the ack wait too ("double ping").
TEST(Connection_PingIsTheLinkNotTheAckWait) {
    ConnectionPair p(5, 0, 0);
    p.net->config = { 0.03, 0.03, 0.0, 0.0, false };
    int s_Tick = 0;

    for (double t = 0.0; t < 6.0; t += 1.0 / 60.0, ++s_Tick) {
        p.net->SetTime(t);
        ConnectionPair::Pump(*p.sa, p.a, t, p.inboxA);
        ByteWriter u;
        u.U32(static_cast<uint32_t>(s_Tick));
        p.a.SendUnreliable(MsgType::AvatarState, u.Data());
        std::vector<std::vector<uint8_t>> s_Out;
        p.a.Flush(t, s_Out);
        for (auto& d : s_Out) p.sa->SendTo({ 2, 2 }, d.data(), d.size());

        // B takes in and answers only every sixth tick.
        if (s_Tick % 6 == 0) {
            ConnectionPair::Pump(*p.sb, p.b, t, p.inboxB);
            s_Out.clear();
            p.b.Flush(t, s_Out);
            for (auto& d : s_Out) p.sb->SendTo({ 1, 1 }, d.data(), d.size());
        }
    }

    const auto s_Stats = p.a.Stats();
    CHECK_MSG(s_Stats.pingMs > 55.0 && s_Stats.pingMs < 95.0, "ping %.1f ms (link 60 ms)", s_Stats.pingMs);
    CHECK_MSG(s_Stats.rttMs > s_Stats.pingMs + 15.0, "rtt %.1f ms should cover the ack wait over ping %.1f", s_Stats.rttMs, s_Stats.pingMs);
}

TEST(Connection_RejectsOversizedMessages) {
    Connection c({ 1, 1 });
    CHECK(!c.SendReliable(MsgType::MissionEvent, std::vector<uint8_t>(kMaxMessageSize + 1)));
    CHECK(c.SendReliable(MsgType::MissionEvent, std::vector<uint8_t>(kMaxMessageSize)));

    std::vector<std::vector<uint8_t>> s_Out;
    c.Flush(0.0, s_Out);
    REQUIRE(!s_Out.empty());

    for (const auto& d : s_Out)
        CHECK(d.size() <= kMaxPacketSize);
}

// A burst of unreliable messages bigger than one flush goes out over the next flushes, in order;
// only what is still waiting after kUnreliableHold is dropped.
TEST(Connection_UnreliableBurstSpreadsOverFlushes) {
    Connection s_Sender({ 1, 1 });
    Connection s_Receiver({ 2, 2 });

    for (int i = 0; i < 40; ++i) {
        std::vector<uint8_t> s_Payload(1000, static_cast<uint8_t>(i));
        s_Sender.SendUnreliable(MsgType::NpcSnapshot, std::move(s_Payload));
    }

    std::vector<std::vector<uint8_t>> s_Out;
    s_Sender.Flush(0.0, s_Out);
    CHECK_MSG(s_Out.size() <= Connection::kMaxPacketsPerFlush + 1, "%zu packets in one flush", s_Out.size());
    const size_t s_First = s_Out.size();

    for (double t = 1.0 / 60.0; t < 0.1; t += 1.0 / 60.0)
        s_Sender.Flush(t, s_Out);

    for (const auto& d : s_Out)
        s_Receiver.Receive(d.data(), d.size(), 0.2);

    Message s_Msg;
    int s_Got = 0, s_Expected = 0;
    bool s_InOrder = true;

    while (s_Receiver.PopMessage(s_Msg)) {
        if (s_Msg.type != MsgType::NpcSnapshot)
            continue;

        s_InOrder &= !s_Msg.payload.empty() && s_Msg.payload[0] == s_Expected;
        ++s_Expected;
        ++s_Got;
    }

    CHECK_MSG(s_Got == 40, "%d of 40 arrived (first flush %zu packets)", s_Got, s_First);
    CHECK(s_InOrder);
    CHECK(s_Sender.Stats().unreliableDropped == 0 && s_Sender.Stats().unreliableDeferred > 0);

    // Waiting longer than the hold: stale, dropped.
    for (int i = 0; i < 40; ++i)
        s_Sender.SendUnreliable(MsgType::NpcSnapshot, std::vector<uint8_t>(1000, 1));

    s_Out.clear();
    s_Sender.Flush(1.0, s_Out);
    s_Sender.Flush(1.0 + Connection::kUnreliableHold + 0.05, s_Out);
    CHECK(s_Sender.Stats().unreliableDropped > 0);
}

// What p_From has to send now, into p_To. How many datagrams p_To took.
static int Deliver(Connection& p_From, Connection& p_To, double p_Now) {
    std::vector<std::vector<uint8_t>> s_Out;
    p_From.Flush(p_Now, s_Out);
    int s_Taken = 0;

    for (const auto& d : s_Out)
        s_Taken += p_To.Receive(d.data(), d.size(), p_Now) ? 1 : 0;

    return s_Taken;
}

// A host's connection to a partner that has been playing a while (both heard each other), with
// reliable messages still waiting for the partner's ack.
struct PlayedConnection {
    PlayedConnection() {
        partner.SendReliable(MsgType::Hello, Encode(MsgHello {}));

        for (int i = 0; i < 10; ++i) {
            host.SendReliable(MsgType::MissionEvent, std::vector<uint8_t>(4, static_cast<uint8_t>(i)));
            Deliver(partner, host, i * 0.1);
            Deliver(host, partner, i * 0.1);
        }

        Message m;
        while (host.PopMessage(m)) {}
        while (partner.PopMessage(m)) {}

        host.SendReliable(MsgType::MissionEvent, std::vector<uint8_t>(4, 99)); // the partner's game is gone before this
    }

    // Numbers far from a new connection's, as after minutes of play (both start the reliable ids
    // at the same number, as a connection's two ends do).
    Connection host { { 1, 1 }, c_ConnectionId, 20000, 500 };
    Connection partner { { 2, 2 }, c_ConnectionId, 40000, 500 };
};

// A restarted game can reuse the same Steam address and has its own connection ID.
TEST(Connection_IgnoresARestartedRemote) {
    PlayedConnection p;
    REQUIRE(p.host.HasReceived());
    const double s_Heard = p.host.LastReceiveTime();

    Connection s_Restarted({ 1, 1 }, c_NewConnectionId);
    s_Restarted.SendReliable(MsgType::Hello, Encode(MsgHello {}));
    CHECK(Deliver(s_Restarted, p.host, 60.0) == 0);
    CHECK(p.host.LastReceiveTime() == s_Heard);

    Message m;
    CHECK(!p.host.PopMessage(m));

    // The old partner, had it been only stalled, is still heard.
    p.partner.SendReliable(MsgType::MissionEvent, std::vector<uint8_t>(4, 1));
    CHECK(Deliver(p.partner, p.host, 61.0) > 0);
    CHECK(p.host.PopMessage(m) && m.type == MsgType::MissionEvent);
}

// But a packet the partner sent before it had heard us, overtaken on the way by a newer one that
// acks us, is this connection's: still taken.
TEST(Connection_TakesAnEarlyPacketThatCameLate) {
    Connection s_Host({ 1, 1 }, c_ConnectionId);
    Connection s_Partner({ 2, 2 }, c_ConnectionId);
    s_Partner.SendReliable(MsgType::Hello, Encode(MsgHello {}));
    std::vector<std::vector<uint8_t>> s_Early;
    s_Partner.Flush(0.0, s_Early); // acks nothing: it has heard nothing yet
    REQUIRE(!s_Early.empty());

    CHECK(Deliver(s_Host, s_Partner, 0.0) == 1);
    s_Partner.SendUnreliable(MsgType::AvatarState, Encode(MsgAvatarState {}));
    CHECK(Deliver(s_Partner, s_Host, 0.1) > 0); // acks the host's packet (before the Hello is due again)

    CHECK(s_Host.Receive(s_Early[0].data(), s_Early[0].size(), 0.11));
    Message m;
    CHECK(s_Host.PopMessage(m) && m.type == MsgType::AvatarState);
    CHECK(s_Host.PopMessage(m) && m.type == MsgType::Hello);
}

// Steam can deliver packets queued for the game that was previously at the address.
TEST(Connection_IgnoresPacketsMeantForAnEarlierGame) {
    PlayedConnection p;
    Connection s_Game({ 1, 1 }, c_NewConnectionId);
    s_Game.SendReliable(MsgType::Hello, Encode(MsgHello {}));
    std::vector<std::vector<uint8_t>> s_Hello;
    s_Game.Flush(60.0, s_Hello);

    CHECK(Deliver(p.host, s_Game, 60.0) == 0);
    CHECK(!s_Game.HasReceived());

    // The host's new connection answers the Hello, and that is read.
    Connection s_Answer({ 2, 2 }, c_NewConnectionId);

    for (const auto& d : s_Hello)
        s_Answer.Receive(d.data(), d.size(), 60.0);

    s_Answer.SendReliable(MsgType::Welcome, Encode(MsgWelcome {}));
    s_Answer.SendReliable(MsgType::MissionEvent, std::vector<uint8_t>(4, 7));
    CHECK(Deliver(s_Answer, s_Game, 60.1) > 0);

    Message m;
    CHECK(s_Game.PopMessage(m) && m.type == MsgType::Welcome);
    CHECK(s_Game.PopMessage(m) && m.type == MsgType::MissionEvent && m.payload[0] == 7);

    // A straggler for the earlier game, after the answer: still not taken.
    CHECK(Deliver(p.host, s_Game, 60.2) == 0);
    s_Answer.SendReliable(MsgType::MissionEvent, std::vector<uint8_t>(4, 8));
    CHECK(Deliver(s_Answer, s_Game, 60.3) > 0);
    CHECK(s_Game.PopMessage(m) && m.type == MsgType::MissionEvent && m.payload[0] == 8);
}

TEST(Connection_IgnoresAnImmediateRestartWithOverlappingSequenceNumbers) {
    Connection s_Host({ 1, 1 }, c_ConnectionId);
    Connection s_Partner({ 2, 2 }, c_ConnectionId);
    s_Partner.SendReliable(MsgType::Hello, Encode(MsgHello {}));

    for (int i = 0; i < 10; ++i) {
        Deliver(s_Partner, s_Host, i * 0.1);
        Deliver(s_Host, s_Partner, i * 0.1);
    }

    Connection s_Restarted({ 1, 1 }, c_NewConnectionId);
    s_Restarted.SendReliable(MsgType::Hello, Encode(MsgHello {}));
    CHECK(Deliver(s_Restarted, s_Host, 1.0) == 0);
    CHECK(s_Host.Stats().packetsForeign == 1);
}

TEST(Connection_AnAckForThePreviousConnectionLeavesTheNewWelcomePending) {
    Connection s_OldHost({ 1, 1 }, c_ConnectionId);
    Connection s_OldClient({ 2, 2 }, c_ConnectionId);
    REQUIRE(Deliver(s_OldHost, s_OldClient, 0.0) == 1);

    Connection s_Host({ 1, 1 }, c_NewConnectionId);
    Connection s_Client({ 2, 2 }, c_NewConnectionId);
    REQUIRE(s_Host.SendReliable(MsgType::Welcome, Encode(MsgWelcome {})));
    REQUIRE(Deliver(s_Host, s_Client, 0.1) == 1);

    // Both hosts sent sequence 1. Only the matching connection can acknowledge it.
    CHECK(Deliver(s_OldClient, s_Host, 0.2) == 0);
    CHECK(s_Host.Stats().reliablePending == 1);
    CHECK(Deliver(s_Client, s_Host, 0.3) == 1);
    CHECK(s_Host.Stats().reliablePending == 0);
}

// Nor is "none yet" an ack of our first packet. Read as one, it counted the reliable messages in
// that packet as delivered: a host whose Welcome was lost never sent it again, because the client,
// still waiting, had sent a packet meanwhile.
TEST(Connection_NoAckYetLeavesTheFirstPacketUnacked) {
    Connection s_Host({ 1, 1 });
    Connection s_Client({ 2, 2 });
    s_Client.SendReliable(MsgType::Hello, Encode(MsgHello {}));
    CHECK(Deliver(s_Client, s_Host, 0.0) == 1);

    Message m;
    CHECK(s_Host.PopMessage(m) && m.type == MsgType::Hello);
    s_Host.SendReliable(MsgType::Welcome, Encode(MsgWelcome {}));
    std::vector<std::vector<uint8_t>> s_Lost;
    s_Host.Flush(0.0, s_Lost);
    REQUIRE(s_Lost.size() == 1);

    CHECK(Deliver(s_Client, s_Host, 0.1) == 1); // has heard nothing yet
    CHECK(s_Host.Stats().reliablePending == 1);

    CHECK(Deliver(s_Host, s_Client, 0.5) == 1);
    CHECK(s_Client.PopMessage(m) && m.type == MsgType::Welcome);
}

TEST(Fuzz_ConnectionReceive) {
    std::mt19937 s_Rng(99);

    // Real packets to mutate.
    Connection s_Sender({ 1, 1 });
    for (int i = 0; i < 20; ++i) {
        s_Sender.SendReliable(MsgType::Outfit, Encode(MsgOutfit {}));
        s_Sender.SendUnreliable(MsgType::AvatarState, Encode(MsgAvatarState {}));
    }

    std::vector<std::vector<uint8_t>> s_Seeds;
    s_Sender.Flush(0.0, s_Seeds);
    REQUIRE(!s_Seeds.empty());

    Connection s_Victim({ 2, 2 });

    for (int i = 0; i < 100000; ++i) {
        std::vector<uint8_t> d = s_Seeds[s_Rng() % s_Seeds.size()];

        if (i % 3 == 0) {
            d.resize(s_Rng() % 64);
            for (auto& b : d) b = static_cast<uint8_t>(s_Rng());
            if (d.size() >= 2) { d[0] = kPacketMagic & 0xFF; d[1] = kPacketMagic >> 8; }
        }
        else {
            const int s_Mut = 1 + static_cast<int>(s_Rng() % 6);
            for (int m = 0; m < s_Mut && !d.empty(); ++m) d[2 + s_Rng() % (d.size() - 2)] = static_cast<uint8_t>(s_Rng());
            if (s_Rng() % 4 == 0) d.resize(s_Rng() % (d.size() + 1));
        }

        s_Victim.Receive(d.data(), d.size(), i * 0.001);

        Message m;
        while (s_Victim.PopMessage(m)) {
            CHECK(m.payload.size() <= kMaxMessageSize);
        }
    }

    CHECK(s_Victim.Stats().packetsMalformed > 0);
}

TEST(Interpolation_PlaysBackWithDelay) {
    SnapshotBuffer b(0.1);
    Transform x0, x1;
    x0.pos = { 0, 0, 0 };
    x1.pos = { 10, 0, 0 };

    Transform out;
    CHECK(!b.Sample(0.0, out));

    b.Push(1.0, 1000, x0);
    b.Push(2.0, 2000, x1);

    CHECK(b.Sample(1.05, out) && out.pos.x == 0.f);           // before the first snapshot + delay
    CHECK(b.Sample(1.6, out) && std::fabs(out.pos.x - 5.f) < 1e-4f); // halfway (1.5 + 0.1)
    CHECK(b.Sample(5.0, out) && out.pos.x == 10.f);           // holds the last pose

    // Out-of-order snapshots are dropped.
    Transform stale;
    stale.pos = { -100, 0, 0 };
    b.Push(2.1, 1000, stale);
    CHECK(b.Sample(5.0, out) && out.pos.x == 10.f);
}

TEST(Interpolation_OneClockSamplesPoseAndMotionAcrossSenderWrap) {
    SnapshotBuffer s_Motion(0.1);
    PoseBuffer s_Poses(0.2);
    s_Motion.Push(20.0, UINT32_MAX - 99, {});
    s_Motion.Push(20.2, 100, { { 2.f, 0.f, 0.f }, {} });
    Pose s_A, s_B, s_Pose;
    s_B.rootPos.x = 2.f;
    s_Poses.Push(20.18, 0, s_A);
    s_Poses.Push(20.39, 200, s_B);
    const auto s_Time = s_Motion.PlaybackTime(20.25);
    REQUIRE(s_Time.has_value());
    REQUIRE(s_Poses.SampleAt(*s_Time, s_Pose));
    CHECK(std::fabs(s_Pose.rootPos.x - 0.5f) < 0.0001f);
}

// NPCs are sent only while they move: one standing 1.5 s and then walking must stand still in
// playback until it really walks, not glide across the whole gap.
TEST(Interpolation_StillGapIsHeld) {
    SnapshotBuffer b(0.1);
    b.SetHoldGap(0.6);
    Transform x;
    Transform out;

    x.pos = { 0, 0, 0 };
    b.Push(1.0, 1000, x); // stops here
    x.pos = { 0.1f, 0, 0 };
    b.Push(2.5, 2500, x); // walks off 1.5 s later
    x.pos = { 0.2f, 0, 0 };
    b.Push(2.567, 2567, x);

    // 1.0 s into the stand (sender time 2.0, played back at 2.1): still where it stopped.
    CHECK(b.Sample(2.1, out) && out.pos.x == 0.f);
    // And just after it set off, moving as sent.
    CHECK(b.Sample(2.6, out) && out.pos.x > 0.05f && out.pos.x <= 0.1f);

    // Without the hold (the avatar stream, sent all the time), a gap is played across as before.
    SnapshotBuffer c(0.1);
    x.pos = { 0, 0, 0 };
    c.Push(1.0, 1000, x);
    x.pos = { 0.1f, 0, 0 };
    c.Push(2.5, 2500, x);
    CHECK(c.Sample(2.1, out) && out.pos.x > 0.f);
}

TEST(Interpolation_SmoothUnderJitter) {
    // Sender moves at 6 m/s and sends every 33 ms; each packet takes 20-80 ms.
    // Jitter (60 ms) plus the send interval fits inside the 100 ms playback delay.
    SnapshotBuffer b(0.1);
    std::mt19937 s_Rng(5);
    std::uniform_real_distribution<double> s_Latency(0.02, 0.08);

    struct Pending { double arrive; uint32_t ms; float x; };
    std::vector<Pending> s_InFlight;
    float s_MaxJump = 0.f, s_Prev = 0.f;
    bool s_HavePrev = false;
    const double c_Clock = 5000.0; // sender clock runs 5000 s ahead of ours

    for (int frame = 0; frame < 600; ++frame) {
        const double t = frame / 60.0;

        if (frame % 2 == 0)
            s_InFlight.push_back({ t + s_Latency(s_Rng), static_cast<uint32_t>((t + c_Clock) * 1000.0), static_cast<float>(6.0 * t) });

        std::sort(s_InFlight.begin(), s_InFlight.end(), [](auto& a, auto& b) { return a.arrive < b.arrive; });

        while (!s_InFlight.empty() && s_InFlight.front().arrive <= t) {
            Transform x;
            x.pos.x = s_InFlight.front().x;
            b.Push(t, s_InFlight.front().ms, x);
            s_InFlight.erase(s_InFlight.begin());
        }

        Transform out;
        if (frame > 30 && b.Sample(t, out)) {
            if (s_HavePrev) s_MaxJump = std::max(s_MaxJump, std::fabs(out.pos.x - s_Prev));
            s_Prev = out.pos.x;
            s_HavePrev = true;
        }
    }

    // Ideal per-frame step is 0.1 m; a stall would show up as a 0.2 m catch-up step.
    CHECK_MSG(s_MaxJump < 0.12f, "max per-frame jump %.3f m", s_MaxJump);
}

TEST(Interpolation_CorrectionPolicy) {
    NpcCorrectionPolicy p;
    using A = NpcCorrectionPolicy::Action;

    CHECK(p.Decide(0.2f, 50.f) == A::None);  // tiny drift
    CHECK(p.Decide(2.f, 50.f) == A::Blend);  // drift, far from the player
    CHECK(p.Decide(20.f, 50.f) == A::Snap);  // way off
    CHECK(p.Decide(20.f, 3.f) == A::None);   // near the local player: leave it alone

    Transform a, b;
    b.pos = { 10, 0, 0 };
    const auto s_Half = p.Blend(a, b, 0.125f); // 4/s * 0.125 s = halfway
    CHECK(std::fabs(s_Half.pos.x - 5.f) < 1e-4f);
}
