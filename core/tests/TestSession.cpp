#include <algorithm>
#include <cmath>

#include "FakeWorld.h"
#include "SimNetwork.h"
#include "coop/MissionRecording.h"
#include <map>
#include <random>
#include <sstream>
#include "TestFramework.h"
#include "coop/BodyHandling.h"
#include "coop/Session.h"

using namespace coop;

static const SceneDesc c_Miami { "assembly:/_pro/scenes/missions/miami/scene_flamingo.entity",
    { "assembly:/_pro/scenes/missions/miami/mission_flamingo.brick" }, "flamingo" };

static const SceneDesc c_Paris { "assembly:/_pro/scenes/missions/paris/_scene_paris.entity",
    { "assembly:/_pro/scenes/missions/paris/mission_peacock.brick" }, "peacock" };

// Another mission at the same location, and a Part One location in the game's own capitalisation.
static const SceneDesc c_ParisOther { "assembly:/_pro/scenes/missions/paris/_scene_paris.entity",
    { "assembly:/_pro/scenes/missions/paris/mission_other.brick" }, "other" };

static const SceneDesc c_Sapienza { "assembly:/_PRO/Scenes/Missions/CoastalTown/_scene_mission_coastaltown.entity",
    { "assembly:/_PRO/Scenes/Missions/CoastalTown/mission_octopus.brick" }, "octopus" };

static const Endpoint c_HostEp { 0x0A000001, kDefaultPort };
static const Endpoint c_ClientEp { 0x0A000002, 50000 };

static bool HasNote(const FakeWorld& w, const std::string& needle) {
    return std::any_of(w.notes.begin(), w.notes.end(), [&](const std::string& n) { return n.find(needle) != std::string::npos; });
}

// Two players on a simulated network, stepped at 60 Hz.
struct Duo {
    explicit Duo(uint32_t p_Seed, SessionConfig p_HostCfg = {}, SessionConfig p_ClientCfg = {}) :
        net(SimNetwork::Create(p_Seed)),
        hostWorld("host"),
        clientWorld("client"),
        host(hostWorld, WithName(p_HostCfg, "Host")),
        client(clientWorld, WithName(p_ClientCfg, "Client")) {}

    static SessionConfig WithName(SessionConfig c, const char* n) {
        if (c.playerName == "Agent")
            c.playerName = n;

        return c;
    }

    void Start() {
        host.Host(net->Open(c_HostEp));
        client.Join(net->Open(c_ClientEp), c_HostEp, t);
    }

    void Step(double p_Seconds, bool p_MoveNpcs = true) {
        const double s_End = t + p_Seconds;

        while (t < s_End) {
            t += dt;
            net->SetTime(t);

            if (p_MoveNpcs) {
                hostWorld.StepNpcs(static_cast<float>(dt));
                clientWorld.StepNpcs(static_cast<float>(dt));
            }

            if (onStep) onStep(t);

            host.Tick(t, static_cast<float>(dt));
            client.Tick(t, static_cast<float>(dt));
        }
    }

    // Runs until both sides report sync, up to p_Max seconds.
    bool StepUntilSynced(double p_Max) {
        const double s_End = t + p_Max;

        while (t < s_End) {
            Step(dt);

            if (host.Synced() && client.Synced())
                return true;
        }

        return false;
    }

    void HostLoads(const SceneDesc& s, int npcs) {
        hostWorld.LoadScene(s, npcs, 0.f);
        host.OnLocalSceneLoaded();
    }

    void ClientLoads(const SceneDesc& s, int npcs, float phase) {
        clientWorld.LoadScene(s, npcs, phase);
        client.OnLocalSceneLoaded();
    }

    std::shared_ptr<SimNetwork> net;
    FakeWorld hostWorld, clientWorld;
    Session host, client;
    double t = 0.0;
    double dt = 1.0 / 60.0;
    std::function<void(double)> onStep;
};

TEST(Session_HandshakeAndFollowHostMission) {
    Duo d(10);
    d.HostLoads(c_Miami, 10);
    d.Start();
    d.Step(1.0);

    CHECK(d.host.Status().state == SessionState::Connected);
    CHECK(d.client.Status().state == SessionState::Connected);
    CHECK(d.client.Status().peerName == "Host");
    CHECK(d.host.Status().peerName == "Client");

    // Client is still in the menus: it knows where to go, nobody is synced yet.
    SceneDesc s_HostScene;
    CHECK(d.client.GetHostScene(s_HostScene) && s_HostScene.SameAs(c_Miami));
    CHECK(!d.host.Synced() && !d.client.Synced());

    d.ClientLoads(c_Miami, 10, 0.f);
    CHECK(d.StepUntilSynced(2.0));

    d.Step(0.5);
    CHECK(d.hostWorld.remoteShown && d.clientWorld.remoteShown);
    CHECK(d.hostWorld.remoteSpawns == 1 && d.clientWorld.remoteSpawns == 1);
    CHECK(HasNote(d.clientWorld, "Co-op active"));
}

// The host's answer to the Hello is lost on the way. The joining game, still waiting, keeps
// sending; that once read as an ack of the answer, which was never sent again, and the join ended
// in "No answer from the host".
TEST(Session_JoinSurvivesALostWelcome) {
    Duo d(115);
    d.HostLoads(c_Miami, 10);
    d.Start(); // the Hello is on its way
    d.net->config.cut = true; // and the host's answer is lost

    while (d.host.Status().peerName.empty() && d.t < 1.0)
        d.Step(d.dt);

    d.net->config.cut = false; // the joining game's next packets get there, before the answer is due again
    CHECK(d.host.Status().peerName == "Client");
    CHECK(d.client.Status().state == SessionState::Connecting);

    d.Step(2.0);
    CHECK(d.client.Status().state == SessionState::Connected);
    SceneDesc s_HostScene;
    CHECK(d.client.GetHostScene(s_HostScene) && s_HostScene.SameAs(c_Miami));
}

TEST(Session_WrongMissionIsNotSynced) {
    Duo d(11);
    d.HostLoads(c_Paris, 4);
    d.Start();
    d.ClientLoads(c_ParisOther, 4, 0.f);
    d.Step(2.0);

    CHECK(!d.host.Synced() && !d.client.Synced());
    CHECK(!d.hostWorld.remoteShown && !d.clientWorld.remoteShown);
    CHECK(HasNote(d.clientWorld, "different mission"));
    CHECK(HasNote(d.clientWorld, "any mission in Paris"));
}

// The same mission, each PC with its own simulation quality brick (a 6-core and an 8-core CPU).
TEST(Session_MachineBricksStillSync) {
    const std::string s_Dir = "assembly:/_pro/scenes/missions/skunk/";
    const SceneDesc s_Host { s_Dir + "scene_skunk.entity", { s_Dir + "mission_skunk.brick", s_Dir + "intel_8core_skunk.brick" }, "Skunk" };
    const SceneDesc s_Client { s_Dir + "scene_skunk.entity", { s_Dir + "intel_6core_skunk.brick", s_Dir + "mission_skunk.brick" }, "Skunk" };
    Duo d(18);
    d.HostLoads(s_Host, 4);
    d.Start();
    d.ClientLoads(s_Client, 4, 0.f);
    CHECK(d.StepUntilSynced(2.0));
    CHECK(!HasNote(d.clientWorld, "different mission"));

    // Already the host's mission: a client starting it isn't sent anywhere.
    SceneDesc s_Out;
    CHECK(!d.client.RedirectFor(s_Client, s_Out));
    CHECK(LocationDisplayName(s_Host.Location()) == "Whittleton Creek");
}

TEST(Session_DifferentDifficultyIsTold) {
    SceneDesc s_Master = c_Paris;
    s_Master.bricks.push_back("assembly:/_pro/scenes/missions/paris/difficulty_pro1_paris_fashionshow.brick");
    Duo d(19);
    d.HostLoads(c_Paris, 4);
    d.Start();
    d.ClientLoads(s_Master, 4, 0.f);
    d.Step(2.0);

    CHECK(!d.host.Synced() && !d.client.Synced());
    CHECK(HasNote(d.clientWorld, "different difficulties"));
    CHECK(HasNote(d.hostWorld, "different difficulty"));
}

TEST(Scene_LocationFromScenePath) {
    CHECK(c_Miami.Location() == "miami");
    CHECK(c_Sapienza.Location() == "coastaltown");
    CHECK(c_Paris.SameLocationAs(c_ParisOther));
    CHECK(!c_Paris.SameLocationAs(c_Sapienza));
    CHECK(LocationDisplayName(c_Sapienza.Location()) == "Sapienza");
    CHECK(LocationDisplayName("colorado_2") == "Colorado");
    CHECK(LocationDisplayName("somewhere") == "somewhere");

    // Menus and unknown layouts have no location, and never count as the same location.
    const SceneDesc s_Menu { "assembly:/_pro/scenes/frontend/mainmenu.entity", {}, "" };
    const SceneDesc s_Odd { "assembly:/_pro/scenes/missions/", {}, "" };
    CHECK(s_Menu.Location().empty() && s_Odd.Location().empty());
    CHECK(!s_Menu.SameLocationAs(s_Menu));
}

// A player with only some locations (Part One) is never sent to a location they didn't start.
TEST(Session_RedirectOnlyWithinTheSameLocation) {
    Duo d(16);
    d.HostLoads(c_Paris, 2);
    d.Start();
    d.Step(1.0);

    SceneDesc s_Out;
    CHECK(d.client.RedirectFor(c_ParisOther, s_Out) && s_Out.SameAs(c_Paris));
    CHECK(!d.client.RedirectFor(c_Sapienza, s_Out));
    CHECK(!d.client.RedirectFor(c_Miami, s_Out));
    CHECK(!d.client.RedirectFor(c_Paris, s_Out)); // already the host's mission
    CHECK(!d.host.RedirectFor(c_ParisOther, s_Out)); // host never redirects
    CHECK(HasNote(d.clientWorld, "Start any mission in Paris"));
}

TEST(Session_DifferentLocationsTellBothPlayers) {
    Duo d(17);
    d.HostLoads(c_Miami, 2);
    d.Start();
    d.ClientLoads(c_Sapienza, 2, 0.f);
    d.Step(1.5);

    CHECK(!d.host.Synced() && !d.client.Synced());
    CHECK(HasNote(d.clientWorld, "You are in Sapienza and Host is in Miami"));
    CHECK(HasNote(d.hostWorld, "Client is in Sapienza and you are in Miami"));
    CHECK(d.host.Status().peerScene.SameAs(c_Sapienza));

    // Host moves to the client's location: it is told, and the client can now follow.
    d.hostWorld.notes.clear();
    d.HostLoads(c_Sapienza, 2);
    d.Step(1.0);
    CHECK(!HasNote(d.hostWorld, "different location"));

    // Client back to the menus: the host forgets where it was.
    d.clientWorld.UnloadScene();
    d.client.OnLocalSceneUnloaded();
    d.Step(0.5);
    CHECK(d.host.Status().peerScene.Empty());

    d.ClientLoads(c_Sapienza, 2, 0.f);
    CHECK(d.StepUntilSynced(2.0));
    CHECK(d.host.Status().peerScene.Empty());
}

TEST(Session_AvatarsTrackEachOther) {
    Duo d(12);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    // Host runs in a straight line at 6 m/s, client strafes.
    float s_MaxLag = 0.f;
    d.onStep = [&](double t) {
        d.hostWorld.player.pos = { static_cast<float>(6.0 * t), 0.f, 0.f };
        d.clientWorld.player.pos = { 0.f, 0.f, static_cast<float>(3.0 * t) };
        d.hostWorld.player.rot = Normalize({ 0.f, std::sin(static_cast<float>(t) * 0.5f), 0.f, std::cos(static_cast<float>(t) * 0.5f) });
    };

    for (int i = 0; i < 300; ++i) {
        d.Step(1.0 / 60.0);
        // Skip the first half second: the host teleports onto the path when the test starts moving it.
        if (i > 30 && d.clientWorld.remoteShown)
            s_MaxLag = std::max(s_MaxLag, Distance(d.clientWorld.remoteXf.pos, d.hostWorld.player.pos));
    }

    // 200 ms interpolation + 20 ms best-case latency + up to one 33 ms send interval at 6 m/s is about 1.5 m.
    CHECK_MSG(s_MaxLag < 1.7f, "max lag %.2f m", s_MaxLag);

    // Once everyone stops, the stand-ins land exactly.
    d.onStep = nullptr;
    d.Step(1.0);
    CHECK(Distance(d.clientWorld.remoteXf.pos, d.hostWorld.player.pos) < 0.01f);
    CHECK(Distance(d.hostWorld.remoteXf.pos, d.clientWorld.player.pos) < 0.01f);
    CHECK(AngleBetween(d.clientWorld.remoteXf.rot, d.hostWorld.player.rot) < 0.01f);
}

TEST(Session_PoseFollowsTheAvatar) {
    Duo d(21);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    // The host's 47 swings one bone back and forth (a walking leg, say) while moving.
    d.hostWorld.pose.rotations.assign(231, Quat {});
    d.onStep = [&](double t) {
        const float s_A = 0.6f * std::sin(static_cast<float>(t) * 6.f);
        d.hostWorld.pose.rotations[40] = Normalize({ std::sin(s_A * 0.5f), 0.f, 0.f, std::cos(s_A * 0.5f) });
        d.hostWorld.pose.pelvisPos = { 0.f, 0.f, 0.95f + 0.05f * std::sin(static_cast<float>(t) * 12.f) };
        d.hostWorld.player.pos = { static_cast<float>(1.5 * t), 0.f, 0.f };
    };

    for (int i = 0; i < 240; ++i)
        d.Step(1.0 / 60.0);

    CHECK(d.clientWorld.remotePoses > 100);
    CHECK(d.clientWorld.remotePose.rotations.size() == 231);

    // Once the host holds still, the client's copy lands on the same pose.
    d.onStep = nullptr;
    d.Step(1.0);
    CHECK(AngleBetween(d.clientWorld.remotePose.rotations[40], d.hostWorld.pose.rotations[40]) < 0.005f);
    CHECK(Distance(d.clientWorld.remotePose.pelvisPos, d.hostWorld.pose.pelvisPos) < 0.001f);

    // A world without skeletons (the client here) sends no poses.
    CHECK(d.hostWorld.remotePoses == 0);
    CHECK(d.hostWorld.remoteVictimPoses == 0);
}

// The client's 47 takes down an NPC: its pose reaches the host from the first captured pose on,
// and the host's copy is let go only with the pair's outcome. The move lets go before the NPC's
// knock-out registers (the game's Pacify event comes later): the end waits for it, so the host's
// copy never stands up again before being knocked out from wherever it then stood.
TEST(Session_VictimStreamsFromItsFirstPoseAndEndsWithItsOutcome) {
    Duo d(22);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    constexpr uint64_t c_Npc = 0x1000;
    d.clientWorld.victim = { c_Npc, d.clientWorld.npcs[c_Npc].xf, {}, NpcFlag_Alive };
    d.clientWorld.victimTakedown = true;
    d.Step(0.5, false);
    CHECK(d.clientWorld.heldPair == c_Npc);
    CHECK_MSG(d.hostWorld.remoteVictimPoses == 0, "nothing played before a pose was captured");

    d.clientWorld.pose.rotations.resize(2);
    d.clientWorld.victim.pose.rotations.assign(231, Quat {});
    d.Step(2.0, false);
    CHECK(d.hostWorld.remoteVictimPoses > 30);
    CHECK(d.hostWorld.remoteVictim.id == c_Npc && d.hostWorld.remoteVictim.pose.rotations.size() == 231);
    CHECK(Distance(d.hostWorld.remoteVictim.xf.pos, d.clientWorld.victim.xf.pos) < 0.001f);

    // The move lets go; the NPC still reads as standing a while, then is knocked out.
    d.clientWorld.npcs[c_Npc].xf.pos.x += 0.6f; // where the animation left it
    const auto s_LetGo = d.clientWorld.npcs[c_Npc].xf;
    d.clientWorld.victim = {};
    d.Step(0.5, false);
    CHECK(d.clientWorld.heldPair == c_Npc);
    CHECK_MSG(d.hostWorld.remoteVictimReleases == 0 && d.hostWorld.remoteVictim.id == c_Npc, "held, not let go standing");
    CHECK(!d.hostWorld.knockOuts.count(c_Npc));

    d.clientWorld.npcs[c_Npc].flags |= NpcFlag_Pacified;
    d.Step(1.0, false);
    CHECK(d.clientWorld.heldPair == 0);
    CHECK(d.hostWorld.knockOuts[c_Npc] == 1);
    CHECK(d.hostWorld.remoteVictimReleases == 1 && d.hostWorld.remoteVictim.id == 0);
    REQUIRE(d.hostWorld.outcomePlacement);
    CHECK(Distance(d.hostWorld.outcomePlacement->pos, s_LetGo.pos) < 0.001f);

    // Told once, with the end: no separate knock-out after it, and nothing echoes back.
    d.Step(2.0, false);
    CHECK(d.hostWorld.knockOuts[c_Npc] == 1 && d.clientWorld.knockOuts.empty());
}

// A fist fight leaves the NPC dazed: the world is told while the pair only waits for the finish
// (so it can target the next NPC), and told again once the finish holds it.
TEST(Session_TheWorldIsToldWhileAPairWaitsForAFinish) {
    Duo d(23);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    constexpr uint64_t c_Npc = 0x1000;
    d.clientWorld.victim = { c_Npc, d.clientWorld.npcs[c_Npc].xf, {}, NpcFlag_Alive };
    d.Step(0.5, false);
    CHECK(d.clientWorld.heldPair == c_Npc && !d.clientWorld.heldPairWaits);

    d.clientWorld.victim = {};
    d.clientWorld.finishable = c_Npc;
    d.Step(0.5, false);
    CHECK(d.clientWorld.heldPair == c_Npc && d.clientWorld.heldPairWaits);

    d.clientWorld.victim = { c_Npc, d.clientWorld.npcs[c_Npc].xf, {}, NpcFlag_Alive };
    d.clientWorld.victimTakedown = true;
    d.Step(0.3, false);
    CHECK(d.clientWorld.heldPair == c_Npc && !d.clientWorld.heldPairWaits);

    d.clientWorld.victim = {};
    d.clientWorld.finishable = 0;
    d.clientWorld.npcs[c_Npc].flags |= NpcFlag_Pacified;
    d.Step(1.0, false);
    CHECK(d.clientWorld.heldPair == 0 && !d.clientWorld.heldPairWaits);
}

// The world keeps NPCs the move named off the partner's stream for the pair's read grace: the
// session tells it the grace it runs with, so the two can't drift apart.
TEST(Session_TheWorldIsToldThePairsReadGrace) {
    Duo d(23);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.Start();
    d.clientWorld.pairReadGrace = 0.5; // left from an earlier session: the world lives on
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(0.2, false);
    CHECK(d.clientWorld.pairReadGrace == PairTimings {}.readGrace);

    d.client.Config().pair.readGrace = 0.3;
    d.Step(0.2, false);
    CHECK(d.clientWorld.pairReadGrace == 0.3);
}

// While our pair only waits for 47 to finish its dazed NPC, the partner's game kills it (a shot):
// the wait ends and the kill applies here at once, not after the whole finish wait.
TEST(Session_APartnersKillEndsTheWaitForAFinish) {
    Duo d(23);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    constexpr uint64_t c_Npc = 0x1000;
    d.clientWorld.victim = { c_Npc, d.clientWorld.npcs[c_Npc].xf, {}, NpcFlag_Alive };
    d.Step(0.5, false);
    d.clientWorld.victim = {};
    d.clientWorld.finishable = c_Npc;
    d.Step(0.5, false);
    REQUIRE(d.clientWorld.heldPair == c_Npc && d.clientWorld.heldPairWaits);

    d.hostWorld.npcs[c_Npc].flags &= ~NpcFlag_Alive;
    d.Step(1.5, false);
    CHECK(d.clientWorld.heldPair == 0);
    CHECK(std::any_of(d.clientWorld.logLines.begin(), d.clientWorld.logLines.end(),
        [](const std::string& l) { return l.find("the partner's game told its outcome") != std::string::npos; }));
    CHECK(d.clientWorld.deathOutcomes[c_Npc] + d.clientWorld.killCalls[c_Npc] > 0);
}

// A takedown that kills: the kill rides on the end, and the host (who tells deaths) kills it once.
TEST(Session_AClientsPairedKillIsAppliedByTheHostOnce) {
    Duo d(23);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    constexpr uint64_t c_Npc = 0x1000;
    d.clientWorld.pose.rotations.resize(2);
    d.clientWorld.victim = { c_Npc, d.clientWorld.npcs[c_Npc].xf, { std::vector<Quat>(24), {}, {} }, NpcFlag_Alive };
    d.clientWorld.victimTakedown = true;
    d.Step(1.0, false);
    REQUIRE(d.hostWorld.remoteVictim.id == c_Npc);

    // A snap of the neck: it reads dead while the move still holds it, then the move lets go.
    d.clientWorld.npcs[c_Npc].flags = 0;
    d.clientWorld.victim.flags = 0;
    d.Step(0.3, false);
    d.clientWorld.victim = {};
    d.Step(1.5, false);
    CHECK(d.hostWorld.killCalls[c_Npc] == 1);
    CHECK(d.hostWorld.remoteVictimReleases == 1);
    CHECK(d.hostWorld.knockOuts.empty());
    d.Step(2.0, false);
    CHECK(d.hostWorld.killCalls[c_Npc] == 1 && d.clientWorld.killCalls[c_Npc] == 0);
}

// The client's pair ends in a kill of an NPC the host's game already has dead: not killed again.
TEST(Session_TheHostRefusesAPairedKillOfAnNpcDeadThere) {
    Duo d(27);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    constexpr uint64_t c_Npc = 0x1000;
    d.clientWorld.pose.rotations.resize(2);
    d.clientWorld.victim = { c_Npc, d.clientWorld.npcs[c_Npc].xf, { std::vector<Quat>(24), {}, {} }, NpcFlag_Alive };
    d.clientWorld.victimTakedown = true;
    d.Step(1.0, false);
    REQUIRE(d.hostWorld.remoteVictim.id == c_Npc);

    d.hostWorld.npcs[c_Npc].flags = 0; // died here meanwhile (a shot, an accident)
    d.Step(0.3, false);
    d.clientWorld.npcs[c_Npc].flags = 0;
    d.clientWorld.victim.flags = 0;
    d.Step(0.3, false);
    d.clientWorld.victim = {};
    d.Step(0.8, false);
    CHECK(d.clientWorld.heldPair == 0);
    CHECK_MSG(d.hostWorld.remoteVictimReleases == 1, "with no outcome to apply here, let go at the end, not held on");
    d.Step(1.0, false);
    CHECK_MSG(d.hostWorld.deathOutcomes[c_Npc] == 0, "the client's kill isn't applied to an NPC dead here");
}

// The stream falls silent mid-takedown (a burst of loss, a hitch): the watcher lets its copy go,
// and takes it up again with the pair's next frames.
TEST(Session_AVictimStreamThatResumesIsPlayedAgain) {
    Duo d(28);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    constexpr uint64_t c_Npc = 0x1000;
    d.clientWorld.pose.rotations.resize(2);
    d.clientWorld.victim = { c_Npc, d.clientWorld.npcs[c_Npc].xf, { std::vector<Quat>(24), {}, {} }, NpcFlag_Alive };
    d.clientWorld.victimTakedown = true;
    d.Step(1.0, false);
    REQUIRE(d.hostWorld.remoteVictim.id == c_Npc);

    d.net->config.cut = true;
    d.Step(0.9, false);
    d.net->config.cut = false;
    CHECK(d.hostWorld.remoteVictim.id == 0 && d.hostWorld.remoteVictimReleases == 1);
    d.Step(0.8, false);
    CHECK(d.clientWorld.heldPair == c_Npc);
    CHECK_MSG(d.hostWorld.remoteVictim.id == c_Npc, "the pair's next frames are played again");
}

// The pair ends with nothing settled (picked up while it read dead for a moment); the attacker's
// scans then tell the death. When that is here before the end plays, the copy waits for it,
// rather than standing up for a moment and then dropping from wherever it got to.
TEST(Session_AnOutcomeHereBeforeTheEndPlaysIsWaitedFor) {
    SessionConfig s_Config;
    s_Config.adaptiveDelay = false;
    s_Config.interpolationDelay = 0.45;
    Duo d(29, s_Config, s_Config);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    constexpr uint64_t c_Npc = 0x1000;
    d.clientWorld.pose.rotations.resize(2);
    d.clientWorld.victim = { c_Npc, d.clientWorld.npcs[c_Npc].xf, { std::vector<Quat>(24), {}, {} }, NpcFlag_Alive };
    d.clientWorld.victimTakedown = true;
    d.Step(1.0, false);
    REQUIRE(d.hostWorld.remoteVictim.id == c_Npc);

    d.clientWorld.victim = {};
    d.clientWorld.npcs[c_Npc].flags = 0;
    d.clientWorld.heldBody = c_Npc;
    bool s_ReleasedFirst = false;
    d.onStep = [&](double) {
        if (d.hostWorld.remoteVictimReleases && !d.hostWorld.killCalls[c_Npc])
            s_ReleasedFirst = true;
    };
    d.Step(2.0, false);
    d.onStep = nullptr;
    CHECK(d.clientWorld.heldPair == 0);
    CHECK(d.hostWorld.killCalls[c_Npc] == 1);
    CHECK_MSG(!s_ReleasedFirst, "held until the death was applied, not let go standing first");
}

// A fist fight let go with the NPC on its feet: the partner's copy is let go soon after, standing.
TEST(Session_AFightLetGoStandingReleasesTheNpcSoon) {
    Duo d(24);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    constexpr uint64_t c_Npc = 0x1000;
    d.hostWorld.pose.rotations.resize(2);
    d.hostWorld.victim = { c_Npc, d.hostWorld.npcs[c_Npc].xf, { std::vector<Quat>(24), {}, {} }, NpcFlag_Alive };
    d.Step(1.0, false);
    REQUIRE(d.clientWorld.remoteVictim.id == c_Npc);

    d.hostWorld.victim = {};
    d.Step(0.9, false);
    CHECK(d.clientWorld.remoteVictim.id == 0 && d.clientWorld.remoteVictimReleases == 1);
    CHECK(d.clientWorld.knockOuts.empty() && d.clientWorld.killCalls.empty());
}

// Dragging the body away right after the takedown: the pair ends at once, the body's sync has it.
TEST(Session_PickingUpTheVictimsBodyEndsThePair) {
    Duo d(25);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    constexpr uint64_t c_Npc = 0x1000;
    d.hostWorld.pose.rotations.resize(2);
    d.hostWorld.victim = { c_Npc, d.hostWorld.npcs[c_Npc].xf, { std::vector<Quat>(24), {}, {} }, NpcFlag_Alive | NpcFlag_Pacified };
    d.hostWorld.npcs[c_Npc].flags |= NpcFlag_Pacified;
    d.hostWorld.victimTakedown = true;
    d.Step(1.0, false);
    REQUIRE(d.hostWorld.heldPair == c_Npc);

    d.hostWorld.heldBody = c_Npc;
    d.Step(0.1, false);
    CHECK(d.hostWorld.heldPair == 0);
}

// A pose with another bone count mid-pair (the other animator's) is never played: placement only.
TEST(Session_OnePairPlaysOneBoneCount) {
    Duo d(26);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    constexpr uint64_t c_Npc = 0x1000;
    d.hostWorld.pose.rotations.resize(2);
    d.hostWorld.victim = { c_Npc, d.hostWorld.npcs[c_Npc].xf, { std::vector<Quat>(231), {}, {} }, NpcFlag_Alive };
    d.Step(0.6, false);
    REQUIRE(d.clientWorld.remoteVictim.pose.rotations.size() == 231);

    size_t s_Other = 0;
    d.hostWorld.victim.pose.rotations.assign(180, Quat {});
    d.onStep = [&](double) {
        if (d.clientWorld.remoteVictim.id && d.clientWorld.remoteVictim.pose.rotations.size() != 231)
            ++s_Other;
    };
    d.Step(0.6, false);
    d.onStep = nullptr;
    CHECK(s_Other == 0);
    CHECK(d.clientWorld.remoteVictim.id == c_Npc);
}

TEST(Session_VictimEndsOnTimeAndLatePosesCannotRestartIt) {
    SessionConfig s_Config;
    s_Config.adaptiveDelay = false;
    s_Config.interpolationDelay = 0.1;
    Duo d(232, s_Config, s_Config);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    d.clientWorld.victim = { 77, { { 2.f, 1.f, 0.f } }, { std::vector<Quat>(24), {}, {} }, NpcFlag_Alive };
    d.Step(0.35);
    REQUIRE(d.hostWorld.remoteVictim.id == 77);
    CHECK(d.hostWorld.remoteVictim.pose.rotations.size() == 24);

    d.net->config.minLatency = d.net->config.maxLatency = 0.3;
    d.Step(0.06); // old pose datagrams arrive after the end
    d.net->config.minLatency = d.net->config.maxLatency = 0.025;
    d.clientWorld.victim = {};
    d.Step(0.45); // unreadable: the pair ends after readGrace, then plays out on the 0.1 s delay
    CHECK(d.hostWorld.remoteVictim.id == 0);
    d.Step(0.35);
    CHECK(d.hostWorld.remoteVictim.id == 0 && d.hostWorld.remoteVictimReleases == 1);
    CHECK(d.hostWorld.knockOuts.empty() && d.hostWorld.killCalls.empty());
}

TEST(Session_OutfitChangesPropagate) {
    Duo d(13);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(0.5);

    CHECK(d.clientWorld.remoteOutfit == d.hostWorld.outfit);

    d.hostWorld.outfit = { "0a4ea2b1-4b4b-4e28-a5ad-d1a0c2dd2c7b", 1, 2 };
    d.Step(0.5);
    CHECK(d.clientWorld.remoteOutfit == d.hostWorld.outfit);

    d.clientWorld.outfit = { "11111111-2222-3333-4444-555555555555", 0, 3 };
    d.Step(0.5);
    CHECK(d.hostWorld.remoteOutfit == d.clientWorld.outfit);
}

TEST(Session_HostKillReplicatesToClient) {
    Duo d(14);
    d.HostLoads(c_Miami, 20);
    d.ClientLoads(c_Miami, 20, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(0.5);

    d.hostWorld.KillNpc(0x1005);
    d.Step(1.0);

    CHECK(!d.clientWorld.npcs[0x1005].Alive());
    CHECK(d.clientWorld.killCalls[0x1005] == 1);
    CHECK(d.clientWorld.npcs[0x1006].Alive());
}

TEST(Session_ClientKillIsMadeOfficialByHost) {
    Duo d(15);
    d.HostLoads(c_Miami, 20);
    d.ClientLoads(c_Miami, 20, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(0.5);

    d.clientWorld.npcs[0x1007].flags &= ~NpcFlag_Alive; // client's 47 killed it
    d.Step(1.5);

    CHECK(!d.hostWorld.npcs[0x1007].Alive());
    CHECK(d.hostWorld.killCalls[0x1007] == 1);
    CHECK(d.clientWorld.killCalls[0x1007] == 0); // already dead locally, no double kill
}

TEST(Session_NpcsAreSharedByOwner) {
    Duo d(16);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 2.5f); // client's NPCs start far round their circles
    d.clientWorld.player.pos = FakeWorld::Center(0x1000); // client stands in the middle of NPC 0's circle
    d.hostWorld.player.pos = { 1000.f, 0.f, 1000.f };     // host far from every NPC... but NPC 0 is nearest the client
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(5.0);

    // NPC 0 is the client's to run; every other NPC is nearer... the host is far from all of
    // them too, so ownership goes by who is nearer: the client, for all.
    CHECK(!d.clientWorld.puppets.count(0x1000));
    CHECK(d.hostWorld.puppets.count(0x1000));

    // Both games agree on every NPC, whoever runs it.
    float s_Worst = 0.f;
    for (const auto& [id, npc] : d.hostWorld.npcs)
        s_Worst = std::max(s_Worst, Distance(npc.xf.pos, d.clientWorld.npcs[id].xf.pos));

    CHECK_MSG(s_Worst < 1.0f, "worst disagreement %.2f m", s_Worst);
}

TEST(Session_NpcOwnershipFollowsThePlayers) {
    Duo d(33);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = FakeWorld::Center(0x1009);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);

    // Each runs the NPCs near them; the other plays them as puppets.
    CHECK(!d.hostWorld.puppets.count(0x1000) && d.clientWorld.puppets.count(0x1000));
    CHECK(!d.clientWorld.puppets.count(0x1009) && d.hostWorld.puppets.count(0x1009));

    // The client walks over to NPC 0: it changes hands.
    d.clientWorld.player.pos = FakeWorld::Center(0x1000);
    d.hostWorld.player.pos = FakeWorld::Center(0x1009);
    d.Step(9.0); // past ownerHoldTime (8 s) from the first hand-over
    CHECK(d.hostWorld.puppets.count(0x1000) && !d.clientWorld.puppets.count(0x1000));
    CHECK(d.clientWorld.puppets.count(0x1009) && !d.hostWorld.puppets.count(0x1009));

    float s_Worst = 0.f;
    for (const auto& [id, npc] : d.hostWorld.npcs)
        s_Worst = std::max(s_Worst, Distance(npc.xf.pos, d.clientWorld.npcs[id].xf.pos));

    CHECK_MSG(s_Worst < 1.0f, "worst disagreement %.2f m", s_Worst);

    // Each game logs how long an NPC it gave away stood without its new driver's first position.
    d.Step(10.0);
    for (const FakeWorld* w : { &d.hostWorld, &d.clientWorld }) {
        double s_Longest = 0.0;
        for (const auto& l : w->logLines) {
            const auto s_At = l.find("first data after ");
            const auto s_Max = s_At == std::string::npos ? s_At : l.find("max ", s_At);
            if (s_Max != std::string::npos)
                s_Longest = std::max(s_Longest, std::strtod(l.c_str() + s_Max + 4, nullptr));
        }
        CHECK_MSG(s_Longest > 0.0 && s_Longest < 0.6, "%s: longest %.3f s", w->name.c_str(), s_Longest);
    }

    // Out of sync: nobody's NPCs are puppets any more.
    d.client.Leave("bye", d.t);
    d.Step(1.0);
    CHECK(d.hostWorld.puppets.empty());
}

TEST(Session_NpcsComeBackWhenThePlayersMeet) {
    Duo d(37);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = FakeWorld::Center(0x1009);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);
    REQUIRE(d.hostWorld.puppets.count(0x1009));

    // The client comes over and stands beside the host: the host runs every NPC again.
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.Step(9.0); // past ownerHoldTime (8 s)
    CHECK_MSG(d.hostWorld.puppets.empty(), "%zu puppets left on the host", d.hostWorld.puppets.size());
    CHECK(d.clientWorld.puppets.size() == d.clientWorld.npcs.size());
}

// An NPC the host runs but doesn't have in its mission (pooled NPCs come in at different times in
// each game): the client's copy keeps its own AI instead of standing frozen as a puppet.
TEST(Session_NpcNobodySendsKeepsItsOwnAi) {
    Duo d(43);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.hostWorld.npcs.erase(0x1005);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);
    CHECK(d.clientWorld.puppets.count(0x1001));
    CHECK(!d.clientWorld.puppets.count(0x1005));

    // It walks on by itself.
    const Vec3 s_Before = d.clientWorld.npcs[0x1005].xf.pos;
    d.Step(1.0);
    CHECK(Distance(s_Before, d.clientWorld.npcs[0x1005].xf.pos) > 0.5f);

    // The host's game brings it in: from then on it is the host's puppet.
    d.hostWorld.npcs[0x1005] = d.clientWorld.npcs[0x1005];
    d.Step(2.0);
    CHECK(d.clientWorld.puppets.count(0x1005));

    // It leaves the host's mission again: its own AI once its positions have stopped coming.
    d.hostWorld.npcs.erase(0x1005);
    d.Step(6.5);
    CHECK(!d.clientWorld.puppets.count(0x1005));
}

// An NPC that leaves the mission of the game that runs it goes on from where it stands in the other
// game. It was put at the map's origin until the next look at who runs what, and its own AI went on
// from there: NPCs of Dartmoor stood under the floor of the manor.
static float FurthestStepWhileItLeaves(Duo& d, FakeWorld& p_Owner, FakeWorld& p_Other, uint64_t p_Id) {
    p_Owner.npcs.erase(p_Id);

    float s_Furthest = 0.f;
    Vec3 s_Last = p_Other.npcs.at(p_Id).xf.pos;
    for (int i = 0; i < 100; ++i) {
        d.Step(0.02);
        const Vec3 s_Now = p_Other.npcs.at(p_Id).xf.pos;
        s_Furthest = std::max(s_Furthest, Distance(s_Last, s_Now));
        s_Last = s_Now;
    }
    return s_Furthest;
}

TEST(Session_NpcThatLeavesTheOtherMissionGoesOnFromWhereItStands) {
    Duo d(44);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1001);
    d.clientWorld.player.pos = FakeWorld::Center(0x1009);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);

    REQUIRE(d.clientWorld.puppets.count(0x1001));
    const float s_FromHost = FurthestStepWhileItLeaves(d, d.hostWorld, d.clientWorld, 0x1001);
    CHECK_MSG(s_FromHost < 1.f, "moved %.1f m in one step on the client", s_FromHost);
    CHECK(!d.clientWorld.puppets.count(0x1001));

    REQUIRE(d.hostWorld.puppets.count(0x1009));
    const float s_FromClient = FurthestStepWhileItLeaves(d, d.clientWorld, d.hostWorld, 0x1009);
    CHECK_MSG(s_FromClient < 1.f, "moved %.1f m in one step on the host", s_FromClient);
    CHECK(!d.hostWorld.puppets.count(0x1009));
}

static bool HasLogLine(const FakeWorld& w, const std::string& needle);

TEST(Session_DriftDoesNotEnableADuplicateNpcDriver) {
    Duo d(44);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.clientWorld.unplaceable.insert(0x1001);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(1.0);
    CHECK(d.clientWorld.puppets.count(0x1000));
    d.Step(8.0);
    CHECK(d.clientWorld.puppets.count(0x1001));
    CHECK(d.clientWorld.puppets.count(0x1000)); // the others stay puppets

    d.clientWorld.unplaceable.clear();
    d.Step(1.0);
    CHECK(d.clientWorld.puppets.count(0x1001));
    CHECK(Distance(d.hostWorld.npcs.at(0x1001).xf.pos, d.clientWorld.npcs.at(0x1001).xf.pos) < 1.f);
}

TEST(Session_RejectedPlacementsAreNotReportedAsMovementAfterPlacement) {
    Duo d(44);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.hostWorld.player.pos = d.clientWorld.player.pos = FakeWorld::Center(0x1000);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(1.0, false);
    constexpr uint64_t c_Id = 0x1001;
    REQUIRE(d.clientWorld.puppets.contains(c_Id));
    d.clientWorld.unplaceable.insert(c_Id);
    d.hostWorld.npcs.at(c_Id).xf.pos.x += 20.f;
    d.Step(12.0, false);
    CHECK(HasLogLine(d.clientWorld, "placement blocked for 0000000000001001"));
    CHECK(HasLogLine(d.clientWorld, "placement rejected"));
    CHECK(!HasLogLine(d.clientWorld, "max 20.00 m"));
    d.clientWorld.unplaceable.clear();
    d.Step(1.0, false);
    CHECK(Distance(d.hostWorld.npcs.at(c_Id).xf.pos, d.clientWorld.npcs.at(c_Id).xf.pos) < 0.1f);
}

TEST(Session_StoryNpcKeepsTheGameRunningItsScene) {
    Duo d(45);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1001);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(2.0);
    REQUIRE(d.clientWorld.puppets.contains(0x1001));

    d.clientWorld.npcs.at(0x1001).flags |= NpcFlag_StoryScene;
    d.Step(2.0);
    REQUIRE(d.hostWorld.puppets.contains(0x1001));
    REQUIRE(!d.clientWorld.puppets.contains(0x1001));

    // Shared prerequisites can start the host's copy of the scene too. The NPC
    // stays with the client even when the host is nearer and placement drifts.
    d.hostWorld.npcs.at(0x1001).flags |= NpcFlag_StoryScene;
    d.hostWorld.unplaceable.insert(0x1001);
    d.Step(11.0);
    CHECK(d.hostWorld.puppets.contains(0x1001));
    CHECK(!d.clientWorld.puppets.contains(0x1001));
    CHECK(!HasLogLine(d.hostWorld, "1001 doesn't stay where it is put"));

    d.hostWorld.unplaceable.clear();
    d.hostWorld.npcs.at(0x1001).flags &= ~NpcFlag_StoryScene;
    d.clientWorld.npcs.at(0x1001).flags &= ~NpcFlag_StoryScene;
    d.Step(5.0);
    CHECK(!d.hostWorld.puppets.contains(0x1001));
    CHECK(d.clientWorld.puppets.contains(0x1001));
}

// Both games run an NPC's scenes, each on its own clock. Between two scenes (a routine ending, a
// story scene starting) the host's flag is down for a moment while the client's claim from the
// first scene still holds: that leftover claim must not take the NPC over (E38: the chauffeur went
// to the client at the start of his story scene, every time, and stood about 16 s when he came back).
TEST(Session_StoryNpcStaysWhenTheHostIsBetweenTwoScenes) {
    Duo d(46);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    constexpr uint64_t c_Id = 0x1001;
    d.hostWorld.player.pos = FakeWorld::Center(c_Id);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 30.f, 0.f, 0.f };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(2.0);
    REQUIRE(d.clientWorld.puppets.contains(c_Id));

    // The routine runs in both games.
    d.hostWorld.npcs.at(c_Id).flags |= NpcFlag_StoryScene;
    d.clientWorld.npcs.at(c_Id).flags |= NpcFlag_StoryScene;
    d.Step(3.0);
    REQUIRE(d.clientWorld.puppets.contains(c_Id));

    // The host's routine ends a moment before its story scene starts; the client's copy goes on.
    d.hostWorld.npcs.at(c_Id).flags &= ~NpcFlag_StoryScene;
    d.Step(0.6);
    d.hostWorld.npcs.at(c_Id).flags |= NpcFlag_StoryScene;
    d.Step(3.0);
    CHECK(d.clientWorld.puppets.contains(c_Id));
    CHECK(!d.hostWorld.puppets.contains(c_Id));
}

// The host's copy of a scene ends first; the client's copy runs a few seconds longer. That tail is
// the same scene, not the client's own: the NPC stays where it is.
TEST(Session_StoryNpcStaysWhenTheClientsCopyEndsLater) {
    Duo d(47);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    constexpr uint64_t c_Id = 0x1001;
    d.hostWorld.player.pos = FakeWorld::Center(c_Id);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 30.f, 0.f, 0.f };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(2.0);
    REQUIRE(d.clientWorld.puppets.contains(c_Id));

    d.hostWorld.npcs.at(c_Id).flags |= NpcFlag_StoryScene;
    d.clientWorld.npcs.at(c_Id).flags |= NpcFlag_StoryScene;
    d.Step(3.0);
    d.hostWorld.npcs.at(c_Id).flags &= ~NpcFlag_StoryScene;
    d.Step(4.0);
    CHECK(d.clientWorld.puppets.contains(c_Id));
    d.clientWorld.npcs.at(c_Id).flags &= ~NpcFlag_StoryScene;
    d.Step(4.0);
    CHECK(d.clientWorld.puppets.contains(c_Id));
    CHECK(!d.hostWorld.puppets.contains(c_Id));

    // A new scene only the client's game runs still goes to the client, as before.
    d.clientWorld.npcs.at(c_Id).flags |= NpcFlag_StoryScene;
    d.Step(3.0);
    CHECK(d.hostWorld.puppets.contains(c_Id));
    CHECK(!d.clientWorld.puppets.contains(c_Id));
}

TEST(Session_StoryTalkCanRunNearTheGuestAndTakesPriorityWhenAccepted) {
    Duo d(48);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    constexpr uint64_t c_TalkNpc = 0x1001;
    const auto s_At = d.hostWorld.npcs.at(c_TalkNpc).xf.pos;
    d.hostWorld.talkTargets.insert(c_TalkNpc);
    d.hostWorld.player.pos = s_At + Vec3 { 12.f, 0.f, 0.f };
    d.clientWorld.player.pos = s_At + Vec3 { 20.f, 0.f, 0.f };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(1.0, false);
    REQUIRE(d.clientWorld.puppets.contains(c_TalkNpc));

    d.clientWorld.player.pos = s_At + Vec3 { 3.f, 0.f, 0.f };
    d.Step(2.0, false);
    CHECK(d.hostWorld.puppets.contains(c_TalkNpc));
    CHECK(!d.clientWorld.puppets.contains(c_TalkNpc));

    d.hostWorld.player.pos = s_At;
    d.hostWorld.npcs.at(c_TalkNpc).flags |= NpcFlag_StoryScene;
    d.Step(2.0, false);
    REQUIRE(d.clientWorld.puppets.contains(c_TalkNpc));
    d.clientWorld.npcs.at(c_TalkNpc).flags |= NpcFlag_StoryScene;
    d.clientWorld.activeTalks.insert(c_TalkNpc);
    d.Step(2.0, false);
    CHECK(d.hostWorld.puppets.contains(c_TalkNpc));
    CHECK(!d.clientWorld.puppets.contains(c_TalkNpc));

    // Both scripts can activate Talk To. The non-owner must still follow the driver.
    d.hostWorld.activeTalks.insert(c_TalkNpc);
    d.clientWorld.npcs.at(c_TalkNpc).xf.pos.x += 7.f;
    d.Step(2.0, false);
    CHECK(d.hostWorld.puppets.contains(c_TalkNpc));
    CHECK(!d.clientWorld.puppets.contains(c_TalkNpc));
    CHECK(Distance(d.hostWorld.npcs.at(c_TalkNpc).xf.pos, d.clientWorld.npcs.at(c_TalkNpc).xf.pos) < 0.1f);

    // A grant resolves conflicting simulations even before a claim expires.
    d.hostWorld.talkOwners[c_TalkNpc] = NpcOwner_Host;
    d.Step(1.0, false);
    CHECK(d.clientWorld.puppets.contains(c_TalkNpc));
    d.clientWorld.activeTalks.clear();
    d.clientWorld.npcs.at(c_TalkNpc).flags &= ~NpcFlag_StoryScene;
    d.hostWorld.talkOwners[c_TalkNpc] = NpcOwner_Client;
    d.Step(3.0, false);
    CHECK(d.hostWorld.puppets.contains(c_TalkNpc));
}

// Players crossing back and forth by an NPC: it changes hands at most once in ownerHoldTime (each
// change wakes an AI with old orders: flipping NPCs slid and walked through walls).
TEST(Session_NpcOwnershipHoldsAWhile) {
    Duo d(47);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = FakeWorld::Center(0x1009);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(6.0);
    REQUIRE(!d.hostWorld.puppets.count(0x1000));

    int s_Flips = 0;
    bool s_Was = false;
    d.onStep = [&](double) {
        const bool s_Is = d.hostWorld.puppets.count(0x1000) != 0;
        s_Flips += s_Is != s_Was ? 1 : 0;
        s_Was = s_Is;
    };

    for (int i = 0; i < 4; ++i) {
        std::swap(d.hostWorld.player.pos, d.clientWorld.player.pos);
        d.Step(1.0);
    }

    d.onStep = nullptr;
    CHECK_MSG(s_Flips == 1, "%d changes in 4 s", s_Flips);

    // The players are back where they started: once the hold is over, it is the host's again.
    d.Step(6.0);
    CHECK(!d.hostWorld.puppets.count(0x1000));
}

static bool HasLogLine(const FakeWorld& w, const std::string& needle) {
    for (const auto& s_Line : w.logLines)
        if (s_Line.find(needle) != std::string::npos)
            return true;

    return false;
}

// The sync check: each game sends where it has every NPC; the other says how far apart they are,
// and why for the worst ones. All in the same place when sharing works.
TEST(Session_SyncCheckMeasuresHowFarApartTheGamesAre) {
    Duo d(53);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(16.0);

    auto s_Report = d.host.Status().npcCheck;
    REQUIRE(s_Report.at > 0.0);
    CHECK_MSG(s_Report.compared == 10 && s_Report.same == 10, "%zu compared, %zu same", s_Report.compared, s_Report.same);
    CHECK(d.client.Status().npcCheck.same == 10);

    // A puppet on the client that won't stay where it is put walks off: the host's check finds it
    // out of place, and says the host runs it and it is a puppet on the client.
    d.clientWorld.unplaceable.insert(0x1003);
    d.clientWorld.npcs[0x1003].xf.pos = d.clientWorld.npcs[0x1003].xf.pos + Vec3 { 30.f, 0.f, 0.f };
    // And an NPC only the host's game has.
    d.clientWorld.npcs.erase(0x1007);
    d.Step(11.0);

    s_Report = d.host.Status().npcCheck;
    CHECK_MSG(s_Report.onlyOurs == 1 && s_Report.same == 8, "%zu same, %zu only the host's", s_Report.same, s_Report.onlyOurs);
    CHECK_MSG(s_Report.worst.find("0000000000001003") != std::string::npos && s_Report.worst.find("there a puppet") != std::string::npos,
        "worst: %s", s_Report.worst.c_str());
    CHECK(d.clientWorld.puppets.contains(0x1003));
    CHECK(HasLogLine(d.hostWorld, "sync check: 9 NPCs in both games"));
}

TEST(Session_NpcRootRotationTravelsWithoutAFullPoseOrPositionChange) {
    Duo d(54);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.hostWorld.player.pos = d.clientWorld.player.pos = FakeWorld::Center(0x1000);
    auto& s_Actor = d.hostWorld.npcs.at(0x1001);
    s_Actor.flags |= NpcFlag_AnimatedRoot;
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(2.0, false);
    REQUIRE(d.clientWorld.npcRoots.contains(0x1001));
    const Vec3 s_At = d.clientWorld.npcs.at(0x1001).xf.pos;
    s_Actor.rootRotation = Normalize(Quat { 0.f, 0.f, 0.707f, 0.707f });
    d.Step(0.65, false);
    CHECK(AngleBetween(d.clientWorld.npcRoots.at(0x1001), s_Actor.rootRotation) < 0.004f);
    CHECK(Distance(s_At, d.clientWorld.npcs.at(0x1001).xf.pos) < 0.01f);
}

TEST(Session_VisualFacingSurvivesMissingAnimationSamples) {
    SessionConfig s_Config;
    s_Config.adaptiveDelay = false;
    s_Config.interpolationDelay = 0.1;
    Duo d(59, s_Config, s_Config);
    d.HostLoads(c_Miami, 2);
    d.ClientLoads(c_Miami, 2, 0.f);
    constexpr uint64_t c_NpcId = 0x1001;
    const Quat s_Facing { 0.f, 0.f, 1.f, 0.f };
    auto& s_Npc = d.hostWorld.npcs.at(c_NpcId);
    s_Npc.flags |= NpcFlag_AnimatedRoot;
    s_Npc.rootRotation = s_Facing;
    d.hostWorld.pose = { { s_Facing, Quat {} }, { 0.f, 0.f, 0.6f }, {} };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(0.6, false);
    REQUIRE(d.clientWorld.remoteAnimatedRoot && d.clientWorld.npcRoots.contains(c_NpcId));

    d.hostWorld.pose = {};
    d.hostWorld.player.pos.x += 2.f;
    s_Npc.flags &= ~NpcFlag_AnimatedRoot;
    s_Npc.xf.pos.x += 2.f;
    s_Npc.xf.rot = {};
    d.Step(0.35, false);
    REQUIRE(d.clientWorld.remoteAnimatedRoot && d.clientWorld.npcRoots.contains(c_NpcId));
    CHECK(AngleBetween(d.clientWorld.remoteAnimatedRoot->rot, s_Facing) < 0.01f);
    CHECK(AngleBetween(d.clientWorld.npcRoots.at(c_NpcId), s_Facing) < 0.01f);
    CHECK(Distance(d.clientWorld.remoteAnimatedRoot->pos, d.hostWorld.player.pos + Vec3 { 0.f, 0.f, 0.6f }) < 0.01f);
    CHECK(Distance(d.clientWorld.npcs.at(c_NpcId).xf.pos, s_Npc.xf.pos) < 0.01f);
}

TEST(Session_ShortDatagramBlackoutKeepsTheNpcWithItsOwner) {
    Duo d(55);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.hostWorld.player.pos = d.clientWorld.player.pos = FakeWorld::Center(0x1000);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(1.0);
    REQUIRE(d.clientWorld.puppets.contains(0x1001));
    d.net->config.cut = true;
    d.Step(6.0);
    CHECK(d.client.Synced() && d.clientWorld.puppets.contains(0x1001));
    d.net->config.cut = false;
    d.Step(2.0);
    CHECK(d.clientWorld.puppets.contains(0x1001));
    CHECK(Distance(d.hostWorld.npcs.at(0x1001).xf.pos, d.clientWorld.npcs.at(0x1001).xf.pos) < 1.f);
}

TEST(Session_ARecreatedReplicaResumesFollowingItsOwner) {
    Duo d(57);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.hostWorld.player.pos = d.clientWorld.player.pos = FakeWorld::Center(0x1000);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(2.0);
    REQUIRE(d.clientWorld.puppets.contains(0x1001));
    const auto s_Actor = d.clientWorld.npcs.at(0x1001);
    d.clientWorld.npcs.erase(0x1001);
    d.Step(1.0);
    CHECK(!d.clientWorld.puppets.contains(0x1001));
    d.clientWorld.npcs.emplace(0x1001, s_Actor);
    d.Step(1.0);
    CHECK(d.clientWorld.puppets.contains(0x1001));
    CHECK(Distance(d.hostWorld.npcs.at(0x1001).xf.pos, d.clientWorld.npcs.at(0x1001).xf.pos) < 1.f);
}

TEST(Session_NpcReturningToItsFirstOwnerRejectsThatOwnersOldMotion) {
    SessionConfig s_Config;
    s_Config.ownerHoldTime = 0.25;
    Duo d(56, s_Config, s_Config);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = d.clientWorld.player.pos = FakeWorld::Center(0x1000);
    uint64_t s_ConnectionId = 0;
    d.net->onSend = [&](const Endpoint& p_From, const Endpoint&, std::span<const uint8_t> p_Data) {
        if (p_From == c_ClientEp && !s_ConnectionId)
            s_ConnectionId = Connection::PacketId(p_Data.data(), p_Data.size()).value_or(0);
    };
    d.Start();
    d.net->onSend = {};
    REQUIRE(s_ConnectionId != 0);

    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(2.0);
    REQUIRE(d.clientWorld.puppets.contains(0x1000));

    d.hostWorld.player.pos = FakeWorld::Center(0x1009);
    d.Step(3.0);
    REQUIRE(d.hostWorld.puppets.contains(0x1000));
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.Step(3.0);
    REQUIRE(d.clientWorld.puppets.contains(0x1000));

    // The address and scene still match after the actor returns to the host.
    // Give the old authority's motion a fresh timestamp to exercise the authority check.
    MsgNpcSnapshot s_Old;
    s_Old.epoch = d.host.Status().epoch;
    s_Old.timeMs = static_cast<uint32_t>(d.t * 1000.0 + 500.0);
    s_Old.npcs.push_back({ .id = 0x1000, .xf = { { -500.f, 0.f, 0.f }, {} }, .flags = NpcFlag_Alive });
    Connection s_PreviousDriver(c_ClientEp, s_ConnectionId, 4000);
    REQUIRE(s_PreviousDriver.SendUnreliable(MsgType::NpcSnapshot, Encode(s_Old)));
    std::vector<std::vector<uint8_t>> s_Packets;
    s_PreviousDriver.Flush(d.t, s_Packets);
    REQUIRE(s_Packets.size() == 1);
    REQUIRE(d.net->Open(c_HostEp)->SendTo(c_ClientEp, s_Packets.front().data(), s_Packets.front().size()));
    d.Step(1.0);
    CHECK(Distance(d.clientWorld.npcs.at(0x1000).xf.pos, FakeWorld::Center(0x1000)) < 15.f);
}

// The 10-second health line, and nothing at all when the log is quiet.
TEST(Session_LogsItsHealthEveryTenSeconds) {
    Duo d(59);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = FakeWorld::Center(0x1009);
    d.clientWorld.logLevel = LogLevel::Warn;
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(12.0);

    CHECK(HasLogLine(d.hostWorld, "INFO net: hosting"));
    CHECK(HasLogLine(d.hostWorld, "joined from"));
    CHECK(HasLogLine(d.hostWorld, "INFO sync: together in the mission"));
    CHECK(HasLogLine(d.hostWorld, "INFO stats: together | link rtt"));
    CHECK(HasLogLine(d.hostWorld, "changed hands"));
    CHECK(HasLogLine(d.hostWorld, "DEBUG npc:") && HasLogLine(d.hostWorld, "to the client"));
    CHECK_MSG(d.clientWorld.logLines.empty(), "%zu lines on a quiet log", d.clientWorld.logLines.size());

    d.client.Leave("bye", d.t);
    d.Step(1.0);
    CHECK(HasLogLine(d.hostWorld, "partner gone:") && HasLogLine(d.hostWorld, "rtt "));
}

TEST(Session_NpcChasingTheClientGoesToTheClient) {
    Duo d(39);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);

    // Standing together: the host runs everything, the client plays puppets.
    REQUIRE(d.hostWorld.puppets.empty());
    REQUIRE(d.clientWorld.puppets.count(0x1001));

    // A guard arrests the client's 47 in the client's game: the client runs it from then on.
    d.clientWorld.alerts = { { 0x1001, 7 } };
    d.Step(2.0);
    CHECK(d.hostWorld.puppets.count(0x1001) && !d.clientWorld.puppets.count(0x1001));
    CHECK_MSG(d.hostWorld.puppets.size() == 1, "%zu puppets on the host", d.hostWorld.puppets.size());

    // Only looking around (alerted, not after them): no change for the others.
    d.clientWorld.alerts = { { 0x1001, 7 }, { 0x1002, 4 } };
    d.Step(2.0);
    CHECK(!d.hostWorld.puppets.count(0x1002));

    // It calms down: with the players together, it goes back to the host.
    d.clientWorld.alerts.clear();
    d.Step(9.0); // past ownerHoldTime (8 s)
    CHECK(!d.hostWorld.puppets.count(0x1001) && d.clientWorld.puppets.count(0x1001));
}

// A fist fight (or a takedown) the client starts on an NPC the host runs: the client's own game runs
// it at once (a puppet took no hits), and the host hands it over; one the host's 47 is on stays.
TEST(Session_NpcInTheClientsHandsIsRunByTheClient) {
    Duo d(41);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);
    REQUIRE(d.clientWorld.puppets.count(0x1003));

    d.clientWorld.victim.id = 0x1003;
    d.clientWorld.victim.flags = NpcFlag_Alive;
    d.clientWorld.victim.pose.rotations.assign(4, Quat {});
    d.Step(0.1);
    CHECK_MSG(!d.clientWorld.puppets.count(0x1003), "still a puppet on the client the moment its 47 is on it");
    d.Step(1.5);
    CHECK(d.hostWorld.puppets.count(0x1003) && !d.clientWorld.puppets.count(0x1003));

    // The host's 47 on the same NPC: the host keeps it.
    d.hostWorld.victim.id = 0x1004;
    d.hostWorld.victim.flags = NpcFlag_Alive;
    d.hostWorld.victim.pose.rotations.assign(4, Quat {});
    d.clientWorld.victim.id = 0x1004;
    d.Step(2.0);
    CHECK(!d.hostWorld.puppets.count(0x1004));

    // Both let go: with the players together, everything goes back to the host.
    d.clientWorld.victim.id = 0;
    d.hostWorld.victim.id = 0;
    d.Step(6.0);
    CHECK(!d.hostWorld.puppets.count(0x1003) && d.clientWorld.puppets.count(0x1003));
}

TEST(Session_NpcOurPlayerHitsIsOursToRun) {
    Duo d(43);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);
    REQUIRE(d.clientWorld.puppets.count(0x1005));

    // The client's 47 throws something at it: its own AI back at once (no wait for a round trip),
    // and the host hands it over.
    d.client.ClaimNpc(0x1005, d.t);
    CHECK_MSG(!d.clientWorld.puppets.count(0x1005), "still a puppet on the client right after its 47 hit it");
    d.Step(1.0);
    CHECK_MSG(d.hostWorld.puppets.count(0x1005), "the host didn't hand over an NPC the client's 47 hit");
    CHECK(!d.clientWorld.puppets.count(0x1005));

    // The host's 47 hits one of its own: nothing changes hands, nothing breaks.
    d.host.ClaimNpc(0x1006, d.t);
    d.Step(0.5);
    CHECK(!d.hostWorld.puppets.count(0x1006));

    // Left alone, with the players together: back to the host in time.
    d.Step(12.0);
    CHECK(!d.hostWorld.puppets.count(0x1005) && d.clientWorld.puppets.count(0x1005));
}

// A coin lands by an NPC in the client's game, which the host's game runs: the client's game runs
// the whole investigation (players saw the guard stand there with a "?" for good).
TEST(Session_NpcLookingIntoSomethingStaysWithItsGame) {
    Duo d(47);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);
    REQUIRE(d.clientWorld.puppets.count(0x1005));

    d.client.ClaimNpc(0x1005, d.t, 40.0, "looking into something here");
    CHECK_MSG(!d.clientWorld.puppets.count(0x1005), "still a puppet on the client right after its game claimed it");
    d.Step(1.0);
    CHECK(d.hostWorld.puppets.count(0x1005) && !d.clientWorld.puppets.count(0x1005));

    // Still the client's 20 s on, the players standing together (a hit's 3 s claim is long over).
    d.Step(20.0);
    CHECK_MSG(d.hostWorld.puppets.count(0x1005) && !d.clientWorld.puppets.count(0x1005), "handed back in the middle of the investigation");

    // Over: back to the host.
    d.Step(35.0);
    CHECK(!d.hostWorld.puppets.count(0x1005) && d.clientWorld.puppets.count(0x1005));

    // One the client runs already, claimed: the host doesn't take it back while the claim lasts.
    d.clientWorld.player.pos = FakeWorld::Center(0x1009);
    d.Step(8.0);
    REQUIRE(!d.clientWorld.puppets.count(0x1009) && d.hostWorld.puppets.count(0x1009));
    d.client.ClaimNpc(0x1009, d.t, 30.0, "looking into something here");
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.hostWorld.player.pos = FakeWorld::Center(0x1009);
    d.Step(15.0);
    CHECK_MSG(!d.clientWorld.puppets.count(0x1009) && d.hostWorld.puppets.count(0x1009), "the host took back an NPC the client's game had claimed");
    d.Step(30.0);
    CHECK(d.clientWorld.puppets.count(0x1009) && !d.hostWorld.puppets.count(0x1009));
}

// An NPC that is anything but calm stays with the game it is searching in (the other game's AI
// knows nothing of what it is looking for).
TEST(Session_NpcThatIsNotCalmDoesNotChangeHands) {
    Duo d(49);
    d.HostLoads(c_Miami, 10);
    d.ClientLoads(c_Miami, 10, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = FakeWorld::Center(0x1009);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);
    REQUIRE(!d.hostWorld.puppets.count(0x1000) && d.clientWorld.puppets.count(0x1000));

    // NPC 0 gets agitated in the host's game (below "alerted"), and the players swap places.
    d.hostWorld.npcs[0x1000].tension = 2;
    d.clientWorld.player.pos = FakeWorld::Center(0x1000);
    d.hostWorld.player.pos = FakeWorld::Center(0x1009);
    d.Step(8.0);
    CHECK_MSG(!d.hostWorld.puppets.count(0x1000) && d.clientWorld.puppets.count(0x1000), "an agitated NPC changed hands");
    CHECK_MSG(!d.hostWorld.puppets.count(0x1009) && d.clientWorld.puppets.count(0x1009), "a calm NPC didn't follow the players");

    // Calm again: it goes to the game that is nearer.
    d.hostWorld.npcs[0x1000].tension = 1;
    d.Step(8.0);
    CHECK(d.hostWorld.puppets.count(0x1000) && !d.clientWorld.puppets.count(0x1000));
}

TEST(Session_PauseHoldsBothGames) {
    Duo d(35);
    d.HostLoads(c_Miami, 2);
    d.ClientLoads(c_Miami, 2, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    d.clientWorld.paused = true;
    d.Step(0.5);
    CHECK(d.hostWorld.heldPaused);
    d.clientWorld.paused = false;
    d.Step(0.5);
    CHECK(!d.hostWorld.heldPaused);

    // Paused when the partner leaves: let go.
    d.hostWorld.paused = true;
    d.Step(0.5);
    CHECK(d.clientWorld.heldPaused);
    d.host.Leave("bye", d.t);
    d.Step(1.0);
    CHECK(!d.clientWorld.heldPaused);
}

TEST(Session_RestartReachesThePartnerInTheSameMission) {
    Duo d(36);
    d.HostLoads(c_Miami, 2);
    d.ClientLoads(c_Miami, 2, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    d.client.OnLocalRestart(c_Miami.scene);
    d.Step(0.5);
    CHECK(d.hostWorld.restarts == 1);

    // A restart of some other mission does nothing here.
    d.host.OnLocalRestart("assembly:/_pro/scenes/missions/paris/_scene_paris.entity");
    d.Step(0.5);
    CHECK(d.clientWorld.restarts == 0);
}

TEST(Session_NpcPosesReachTheOtherGame) {
    Duo d(34);
    d.HostLoads(c_Miami, 5);
    d.ClientLoads(c_Miami, 5, 0.f);
    d.hostWorld.player.pos = { 2.f, 0.f, 0.f };
    d.clientWorld.player.pos = { 3.f, 0.f, 0.f }; // the host is nearer NPC 0, and the client near too
    const Quat s_NpcFacing { 0.f, 0.f, 0.707107f, 0.707107f };
    d.hostWorld.npcs.at(0x1000).xf.rot = s_NpcFacing;
    Pose s_Pose;
    s_Pose.rotations.assign(5, Quat { 0.f, 0.f, 0.f, 1.f });
    s_Pose.rotations[0] = { 0.707107f, 0.f, 0.f, 0.707107f };
    s_Pose.rotations[2] = Quat { 0.f, 0.7071f, 0.f, 0.7071f };
    d.hostWorld.npcPoses[0x1000] = s_Pose;
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(2.0, false);

    CHECK(std::find(d.hostWorld.watchedNpcs.begin(), d.hostWorld.watchedNpcs.end(), 0x1000) != d.hostWorld.watchedNpcs.end());
    REQUIRE(d.clientWorld.shownNpcPoses.count(0x1000));
    CHECK(std::fabs(d.clientWorld.shownNpcPoses[0x1000].rotations[2].y - 0.7071f) < 0.01f);
    REQUIRE(d.clientWorld.npcRoots.contains(0x1000));
    CHECK(AngleBetween(d.clientWorld.npcRoots.at(0x1000), Multiply(s_NpcFacing, s_Pose.rotations.front())) < 0.01f);
}

// Puppets near the partner follow closely even over a laggy, lossy link.
TEST(Session_NearNpcsStayCloseUnderLag) {
    Duo d(41);
    d.net->config = { 0.03, 0.12, 0.05, 0.0, false };
    d.HostLoads(c_Miami, 25);
    d.ClientLoads(c_Miami, 25, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1006);
    d.clientWorld.player.pos = FakeWorld::Center(0x1006) + Vec3 { 1.f, 0.f, 0.f }; // together: the host runs all
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));
    d.Step(10.0);

    float s_Worst = 0.f;
    int s_Near = 0;

    for (const auto& [id, npc] : d.hostWorld.npcs) {
        if (Distance(npc.xf.pos, d.clientWorld.player.pos) > 60.f)
            continue;

        ++s_Near;
        s_Worst = std::max(s_Worst, Distance(npc.xf.pos, d.clientWorld.npcs[id].xf.pos));
    }

    CHECK(s_Near >= 5);
    // NPCs walk 1.2 m/s, played back about 0.2 s behind.
    CHECK_MSG(s_Worst < 0.6f, "worst near NPC %.2f m behind", s_Worst);
}

// NPCs far from the partner cost a fraction of what they did at the full rate.
TEST(Session_FarNpcsAreSentLessOften) {
    const auto s_Upload = [](float p_FarRange) -> double {
        SessionConfig s_Config;
        s_Config.npcFarRange = p_FarRange;
        Duo d(42, s_Config);
        d.HostLoads(c_Miami, 100);
        d.ClientLoads(c_Miami, 100, 0.f);
        d.hostWorld.player.pos = { 80.f, 0.f, 400.f };    // among the NPCs: the host runs them all
        d.clientWorld.player.pos = { 80.f, 0.f, 1400.f }; // 1 km off
        d.Start();

        if (!d.StepUntilSynced(3.0))
            return -1.0;

        d.Step(2.0);
        const auto s_Before = d.host.Status().stats.bytesSent;
        d.Step(5.0);
        return (d.host.Status().stats.bytesSent - s_Before) / 5.0;
    };

    const double s_Full = s_Upload(1e9f);
    const double s_Default = s_Upload(SessionConfig {}.npcFarRange);
    CHECK_MSG(s_Default > 0.0 && s_Default < s_Full * 0.45, "far NPCs %.0f B/s, at the full rate %.0f B/s", s_Default, s_Full);
}

TEST(Session_KnockOutsReachThePartnerOnce) {
    Duo d(43);
    d.HostLoads(c_Miami, 4);
    d.ClientLoads(c_Miami, 4, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(2.0);
    REQUIRE(d.clientWorld.puppets.count(0x1001));

    // The host's guard is knocked out (a thrown can, say): down on the client too, no longer a puppet.
    d.hostWorld.npcs[0x1001].flags |= NpcFlag_Pacified;
    d.Step(1.0);
    CHECK(d.clientWorld.knockOuts[0x1001] == 1);
    CHECK(!d.clientWorld.puppets.count(0x1001));

    // The client knocks one out itself: the host follows, and nothing echoes back.
    d.clientWorld.npcs[0x1002].flags |= NpcFlag_Pacified;
    d.Step(1.0);
    CHECK(d.hostWorld.knockOuts[0x1002] == 1);
    CHECK(d.hostWorld.knockOuts.count(0x1001) == 0);
    CHECK(d.clientWorld.knockOuts.count(0x1002) == 0);
    d.Step(2.0);
    CHECK(d.clientWorld.knockOuts[0x1001] == 1 && d.hostWorld.knockOuts[0x1002] == 1);
}

TEST(Session_KnockoutCommitsOnTheVictimsPlaybackTimeline) {
    SessionConfig s_Config;
    s_Config.adaptiveDelay = false;
    s_Config.interpolationDelay = 0.22;
    Duo d(43, s_Config, s_Config);
    d.net->config.minLatency = d.net->config.maxLatency = 0.025;
    d.HostLoads(c_Miami, 4);
    d.ClientLoads(c_Miami, 4, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    constexpr uint64_t c_Victim = 0x1001;
    d.hostWorld.pose.rotations.resize(2);
    d.hostWorld.victim = { c_Victim, d.hostWorld.npcs[c_Victim].xf, { std::vector<Quat>(24), {}, {} }, NpcFlag_Alive };
    d.Step(0.7, false);
    REQUIRE(d.clientWorld.remoteVictim.id == c_Victim);

    d.hostWorld.victim.flags |= NpcFlag_Pacified;
    d.hostWorld.npcs[c_Victim].flags |= NpcFlag_Pacified;
    d.Step(0.12, false);
    CHECK(d.clientWorld.remoteVictim.flags == NpcFlag_Alive);
    CHECK(!d.clientWorld.knockOuts.count(c_Victim));

    d.Step(0.30, false);
    CHECK(d.clientWorld.remoteVictim.flags == (NpcFlag_Alive | NpcFlag_Pacified));
    CHECK(!d.clientWorld.knockOuts.count(c_Victim));

    d.hostWorld.npcs[c_Victim].xf.pos.x += 0.8f; // release point after the animation displaced the actor
    const auto s_Placement = d.hostWorld.npcs[c_Victim].xf;
    d.hostWorld.victim = {};
    const auto s_Replica = d.clientWorld.npcs.at(c_Victim);
    d.clientWorld.npcs.erase(c_Victim);
    d.Step(11.0, false);
    CHECK(!d.clientWorld.knockOuts.count(c_Victim));
    d.clientWorld.npcs.emplace(c_Victim, s_Replica);
    d.Step(1.0, false);
    CHECK(d.clientWorld.knockOuts[c_Victim] == 1);
    REQUIRE(d.clientWorld.outcomePlacement);
    CHECK(Distance(d.clientWorld.outcomePlacement->pos, s_Placement.pos) < 0.001f);
    CHECK(!d.clientWorld.remoteVictim.id && !d.clientWorld.puppets.count(c_Victim));
    CHECK(!d.clientWorld.shownNpcPoses.count(c_Victim));

    d.hostWorld.npcs[c_Victim].flags = 0;
    d.Step(1.8, false);
    CHECK(d.clientWorld.killCalls[c_Victim] == 1);
    CHECK(d.clientWorld.knockOuts[c_Victim] == 1);
}

TEST(Session_ChatAndMarksReachThePartner) {
    Duo d(44);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    d.client.SendChat("guard at the stairs");
    d.host.SendChat("Wait for me", true);
    d.host.SendMark(0x1002, { 1.f, 2.f, 3.f });
    d.Step(0.5);

    REQUIRE(d.hostWorld.chat.size() == 1 && d.clientWorld.chat.size() == 1);
    CHECK(d.hostWorld.chat[0] == "guard at the stairs");
    CHECK(d.clientWorld.chat[0] == "!Wait for me");
    REQUIRE(d.clientWorld.marks.size() == 1);
    CHECK(d.clientWorld.marks[0].first == 0x1002 && std::fabs(d.clientWorld.marks[0].second.z - 3.f) < 1e-4f);
}

// Both learn the other's mod version; the host can send the partner away, who isn't left reconnecting.
TEST(Session_VersionsKnownAndKick) {
    SessionConfig s_Cfg;
    s_Cfg.modVersion = "9.9.9";
    Duo d(51, s_Cfg, s_Cfg);
    d.HostLoads(c_Miami, 2);
    d.ClientLoads(c_Miami, 2, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    CHECK(d.client.Status().peerModVersion == "9.9.9" && d.host.Status().peerModVersion == "9.9.9");

    d.host.KickPeer("the host wants to play alone", d.t);
    d.Step(1.0);
    CHECK(d.host.Status().state == SessionState::Listening);
    CHECK(d.client.Status().state == SessionState::Failed && !d.client.Status().lostConnection);
    CHECK(HasNote(d.clientWorld, "the host wants to play alone"));
    CHECK(HasNote(d.hostWorld, "You removed Client"));
}

// What a player is up to reaches the other soon after it changes, and is forgotten once unheard.
TEST(Session_PlayerStateReachesThePartner) {
    Duo d(46);
    d.HostLoads(c_Miami, 2);
    d.Start();
    d.Step(1.0); // connected, the client still in the menus: the state goes anyway

    MsgPlayerState s_State;
    s_State.flags = PlayerFlag_Trespassing;
    s_State.threat = Threat_Hunted;
    s_State.menu = 4;
    s_State.stats.kills = 2;
    s_State.stats.targets = 1;
    d.host.SetLocalPlayerState(s_State);
    d.Step(0.3);

    REQUIRE(d.client.Status().peerStateKnown);
    CHECK(d.client.Status().peerState == s_State);
    CHECK(d.client.Status().peerSilence < 0.2);

    s_State.threat = Threat_Calm;
    d.host.SetLocalPlayerState(s_State);
    d.Step(0.3);
    CHECK(d.client.Status().peerState.threat == Threat_Calm);

    // Unheard for a few seconds: not known any more (the connection itself lasts longer).
    d.net->config.cut = true;
    d.Step(4.0);
    CHECK(!d.client.Status().peerStateKnown);
    CHECK(d.client.Status().peerSilence > 3.5);
    CHECK(d.client.Status().state == SessionState::Connected);
}

// A partner's game sending chat (or marks) in a flood gets a few through, then one a second.
TEST(Session_FloodsAreCapped) {
    Duo d(47);
    d.HostLoads(c_Miami, 2);
    d.ClientLoads(c_Miami, 2, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    for (int i = 0; i < 100; ++i)
        d.client.SendChat("spam " + std::to_string(i));

    d.Step(2.0);
    CHECK(d.hostWorld.chat.size() >= 8 && d.hostWorld.chat.size() <= 12);
    CHECK(HasNote(d.hostWorld, "Too many messages"));
    CHECK(d.host.Status().floodDropped >= 85);

    // A while later, a line comes through as usual.
    d.Step(10.0);
    const size_t s_Before = d.hostWorld.chat.size();
    d.client.SendChat("are you there?");
    d.Step(0.5);
    REQUIRE(d.hostWorld.chat.size() == s_Before + 1);
    CHECK(d.hostWorld.chat.back() == "are you there?");
}

TEST(Session_MarkKindsReachThePartner) {
    Duo d(48);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    d.host.SendMark(0x1001, { 1.f, 2.f, 3.f }, MarkKind_Danger);
    d.Step(0.3);
    d.host.SendMark(0x1001, { 1.f, 2.f, 3.f }, MarkKind_Remove);
    d.Step(0.3);

    REQUIRE(d.clientWorld.markKinds.size() == 2);
    CHECK(d.clientWorld.markKinds[0] == MarkKind_Danger && d.clientWorld.markKinds[1] == MarkKind_Remove);

    // Taking marks back is never held back as a flood.
    for (int i = 0; i < 20; ++i)
        d.host.SendMark(0x1002, { 0.f, 0.f, 0.f }, MarkKind_Remove);

    d.Step(0.5);
    CHECK(d.clientWorld.markKinds.size() == 22);
}

TEST(Session_LoadingStageReachesThePartner) {
    Duo d(49);
    d.HostLoads(c_Paris, 2);
    d.ClientLoads(c_Paris, 2, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    d.client.NotifyBusy(d.t, 60, LoadStage_Preparing, c_Paris.scene);
    d.Step(0.3);
    auto s_Status = d.host.Status();
    CHECK(s_Status.peerBusy && s_Status.peerBusyStage == LoadStage_Preparing && s_Status.peerBusyScene == c_Paris.scene);

    d.client.NotifyBusy(d.t, 0);
    d.Step(0.3);
    s_Status = d.host.Status();
    CHECK(!s_Status.peerBusy && s_Status.peerBusyStage == LoadStage_None && s_Status.peerBusyScene.empty());
}

// Packet loss is measured from the partner's packets that never came.
TEST(Session_LossIsMeasured) {
    Duo d(50);
    d.HostLoads(c_Miami, 4);
    d.ClientLoads(c_Miami, 4, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(5.0);
    CHECK(d.client.Status().stats.lossPercent < 1.0);

    d.net->config.loss = 0.2;
    d.Step(15.0);
    const double s_Loss = d.client.Status().stats.lossPercent;
    CHECK(s_Loss > 12.0 && s_Loss < 28.0);
    CHECK(d.client.Status().stats.jitterMs >= 0.0);
}

// A partner whose game said it is loading is waited for, past the usual timeout.
TEST(Session_LoadingPartnerIsWaitedFor) {
    Duo d(45);
    d.HostLoads(c_Miami, 2);
    d.ClientLoads(c_Miami, 2, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    d.client.NotifyBusy(d.t, 60);
    d.Step(0.3);
    CHECK(d.host.Status().peerBusy);
    // The client's game stalls 20 s (no ticks at all), well past the 10 s timeout.
    for (const double s_End = d.t + 20.0; d.t < s_End;) {
        d.t += d.dt;
        d.net->SetTime(d.t);
        d.host.Tick(d.t, static_cast<float>(d.dt));
    }

    CHECK(d.host.Status().state == SessionState::Connected);
    d.client.OnLocalSceneLoaded(); // done: busy no more
    d.Step(2.0);
    CHECK(d.host.Status().state == SessionState::Connected && !d.host.Status().peerBusy);

    // Without a word, the same silence is a timeout.
    d.net->config.cut = true;
    d.Step(12.0);
    CHECK(d.host.Status().state == SessionState::Listening);
    CHECK(d.client.Status().lostConnection);
}

// The client's connection drops and it joins again from a new address: the host takes it back
// without waiting out the old one's timeout.
TEST(Session_ReconnectTakesTheOldPlace) {
    Duo d(46);
    d.HostLoads(c_Miami, 2);
    d.Start();
    d.Step(1.0);
    REQUIRE(d.host.Status().state == SessionState::Connected);

    d.net->config.cut = true;
    d.Step(4.0);
    d.net->config.cut = false;
    REQUIRE(d.host.Status().state == SessionState::Connected); // still holding the old address

    FakeWorld s_World("again");
    Session s_Again(s_World, Duo::WithName({}, "Client"));
    s_Again.Join(d.net->Open({ 0x0A000002, 50001 }), c_HostEp, d.t);

    for (int i = 0; i < 120; ++i) {
        d.Step(d.dt);
        s_Again.Tick(d.t, static_cast<float>(d.dt));
    }

    CHECK(s_Again.Status().state == SessionState::Connected);
    CHECK(d.host.Status().state == SessionState::Connected);
    CHECK(HasNote(d.hostWorld, "lost connection"));
}

// The Duo's client game is gone: only the host ticks, and p_Joiner (another game) if given.
static void StepWithoutClient(Duo& d, double p_Seconds, Session* p_Joiner = nullptr) {
    for (const double s_End = d.t + p_Seconds; d.t < s_End;) {
        d.t += d.dt;
        d.net->SetTime(d.t);
        d.host.Tick(d.t, static_cast<float>(d.dt));

        if (p_Joiner)
            p_Joiner->Tick(d.t, static_cast<float>(d.dt));
    }
}

// The Duo's client says it is loading, and its game crashes in the load: the host holds its place
// past the usual timeout. True if it does.
static bool ClientCrashesWhileLoading(Duo& d) {
    d.client.NotifyBusy(d.t, 120, LoadStage_Loading, c_Miami.scene);
    d.Step(0.3);

    if (!d.host.Status().peerBusy)
        return false;

    StepWithoutClient(d, 30.0); // the game restarts: three times the timeout, well inside the 120 s asked for
    return d.host.Status().state == SessionState::Connected && d.host.Status().peerBusy;
}

static constexpr char c_ReconnectKey[] = "825e69af287bf73bb352fb3af2741d1b";

// A game joins the Duo's host from p_From as p_Name, while the Duo's client is gone. Its status after 2 s.
static SessionStatus JoinWithoutClient(Duo& d, const Endpoint& p_From, const char* p_Name, const Endpoint& p_To = c_HostEp,
    SessionConfig p_Config = {}) {
    FakeWorld s_World("joiner");
    p_Config.playerName = p_Name;
    Session s_Joiner(s_World, p_Config);
    s_Joiner.Join(d.net->Open(p_From), p_To, d.t);
    StepWithoutClient(d, 2.0, &s_Joiner);
    return s_Joiner.Status();
}

// The client's game crashed while it loaded a mission and the player joins again from the
// restarted game: same machine, new port. The host takes them back at once, instead of turning
// them away ("already has two players") until the crashed game's loading time runs out.
TEST(Session_PartnerWhoCrashedWhileLoadingGetsBackIn) {
    SessionConfig s_Config;
    s_Config.reconnectKey = c_ReconnectKey;
    Duo d(108, {}, s_Config);
    d.HostLoads(c_Paris, 2);
    d.ClientLoads(c_Paris, 2, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    REQUIRE(ClientCrashesWhileLoading(d));

    const Endpoint s_Restarted { c_ClientEp.ip, 50001 };
    const SessionStatus s_Joiner = JoinWithoutClient(d, s_Restarted, "Client", c_HostEp, s_Config);
    CHECK_MSG(s_Joiner.state == SessionState::Connected, "joiner: %s", s_Joiner.message.c_str());

    const SessionStatus s_Host = d.host.Status();
    CHECK(s_Host.state == SessionState::Connected);
    CHECK(s_Host.peerAddress == s_Restarted.ToString());
    CHECK(s_Host.peerName == "Client");
    CHECK(!s_Host.peerBusy); // the crashed game's loading is over with it
}

// A returning player can get a different relay ID and change their name. Their reconnect key
// preserves their place, including when they start retrying before the brief silence has elapsed.
TEST(Session_PartnerWhoCrashedWhileLoadingGetsBackInThroughTheRelay) {
    SessionConfig s_Config;
    s_Config.reconnectKey = c_ReconnectKey;
    Duo d(109, {}, s_Config);
    const Endpoint s_HostRelay = Endpoint::Relay(1);
    d.HostLoads(c_Paris, 2);
    d.ClientLoads(c_Paris, 2, 0.f);
    d.host.Host(std::make_unique<MultiSocket>(d.net->Open(c_HostEp), d.net->Open(s_HostRelay)));
    d.client.Join(d.net->Open(Endpoint::Relay(2)), s_HostRelay, d.t);
    REQUIRE(d.StepUntilSynced(2.0));
    d.client.NotifyBusy(d.t, 120, LoadStage_Loading, c_Miami.scene);
    d.Step(0.3);
    REQUIRE(d.host.Status().peerBusy);

    SessionConfig s_Stranger;
    s_Stranger.reconnectKey = "f1b3cfa9c228b3b2211f77a430caaa04";
    const SessionStatus s_TurnedAway = JoinWithoutClient(d, Endpoint::Relay(3), "Client", s_HostRelay, s_Stranger);
    CHECK(s_TurnedAway.state == SessionState::Failed);
    CHECK(s_TurnedAway.message.find("two players") != std::string::npos);

    FakeWorld s_World("reconnect");
    s_Config.playerName = "Renamed";
    Session s_Joiner(s_World, s_Config);
    s_Joiner.Join(d.net->Open(Endpoint::Relay(4)), s_HostRelay, d.t);
    StepWithoutClient(d, 0.1, &s_Joiner);
    CHECK(s_Joiner.Status().state == SessionState::Connecting);
    CHECK(d.host.Status().peerAddress == Endpoint::Relay(2).ToString());
    StepWithoutClient(d, 4.0, &s_Joiner);

    const SessionStatus s_Status = s_Joiner.Status();
    CHECK_MSG(s_Status.state == SessionState::Connected, "joiner: %s", s_Status.message.c_str());
    CHECK(d.host.Status().state == SessionState::Connected);
    CHECK(d.host.Status().peerAddress == Endpoint::Relay(4).ToString());
    CHECK(d.host.Status().peerName == "Renamed");
}

// Over Steam the restarted game comes back at the very same address (the Steam ID), and Steam
// hands it what the host still sent the crashed game. The host takes the player back all the
// same, and they play on: nothing of the old connection gets mixed into the new one.
TEST(Session_PartnerWhoCrashedWhileLoadingGetsBackInOverSteam) {
    Duo d(113);
    const Endpoint s_HostSteam = Endpoint::Steam(76561198000000001ull);
    const Endpoint s_ClientSteam = Endpoint::Steam(76561198000000002ull);
    d.HostLoads(c_Paris, 2);
    d.ClientLoads(c_Paris, 2, 0.f);
    d.host.Host(std::make_unique<MultiSocket>(d.net->Open(c_HostEp), nullptr, d.net->Open(s_HostSteam)));
    d.client.Join(d.net->Open(s_ClientSteam), s_HostSteam, d.t);
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(5.0); // a while together: the old connection's sequence numbers are well past a new one's
    REQUIRE(ClientCrashesWhileLoading(d));

    FakeWorld s_World("again");
    Session s_Again(s_World, Duo::WithName({}, "Client"));
    s_Again.Join(d.net->Open(s_ClientSteam), s_HostSteam, d.t);
    StepWithoutClient(d, 2.0, &s_Again);

    CHECK_MSG(s_Again.Status().state == SessionState::Connected, "joiner: %s", s_Again.Status().message.c_str());
    const SessionStatus s_Host = d.host.Status();
    CHECK(s_Host.state == SessionState::Connected && s_Host.peerName == "Client" && !s_Host.peerBusy);

    // And they play on: the restarted game loads the mission and both sync.
    s_World.LoadScene(c_Paris, 2, 0.f);
    s_Again.OnLocalSceneLoaded();
    bool s_Synced = false;

    for (int i = 0; i < 240 && !s_Synced; ++i) {
        StepWithoutClient(d, d.dt, &s_Again);
        s_Synced = d.host.Synced() && s_Again.Synced();
    }

    CHECK(s_Synced);
}

TEST(Session_SteamJoinIgnoresAWelcomeForTheCrashedGame) {
    Duo d(121);
    d.net->config.minLatency = d.net->config.maxLatency = 0.05;
    const Endpoint s_HostSteam = Endpoint::Steam(76561198000000001ull);
    const Endpoint s_ClientSteam = Endpoint::Steam(76561198000000002ull);
    std::vector<uint8_t> s_PreviousHello;
    d.net->onSend = [&](const Endpoint& p_From, const Endpoint&, std::span<const uint8_t> p_Data) {
        if (p_From == s_ClientSteam && Connection::PacketId(p_Data.data(), p_Data.size()).value_or(0) != 0)
            s_PreviousHello.assign(p_Data.begin(), p_Data.end());
    };
    d.host.Host(d.net->Open(s_HostSteam));
    d.client.Join(d.net->Open(s_ClientSteam), s_HostSteam, 0.0);
    d.net->onSend = {};
    REQUIRE(!s_PreviousHello.empty());

    // The host received the first Hello and sent Welcome. Its recipient crashes before reading it.
    d.t = 0.1;
    d.net->SetTime(d.t);
    d.host.Tick(d.t, static_cast<float>(d.dt));
    REQUIRE(d.host.Status().state == SessionState::Connected);

    FakeWorld s_World("restarted client");
    Session s_Restarted(s_World, Duo::WithName({}, "Restarted"));
    s_Restarted.Join(d.net->Open(s_ClientSteam), s_HostSteam, d.t);
    d.t = 0.2;
    d.net->SetTime(d.t);
    s_Restarted.Tick(d.t, static_cast<float>(d.dt));

    // The only Welcome available is addressed to the previous client at the same Steam ID.
    CHECK(s_Restarted.Status().state == SessionState::Connecting);
    CHECK(d.host.Status().peerName == "Client");
    StepWithoutClient(d, 5.0, &s_Restarted);
    REQUIRE(s_Restarted.Status().state == SessionState::Connected);
    CHECK(d.host.Status().peerName == "Restarted");

    s_Restarted.Leave("test complete", d.t);
    StepWithoutClient(d, 0.2);
    REQUIRE(d.host.Status().state == SessionState::Listening);

    // A replay of the first game's Hello must leave the host free for a new join.
    d.net->Open(s_ClientSteam)->SendTo(s_HostSteam, s_PreviousHello.data(), s_PreviousHello.size());
    StepWithoutClient(d, 0.2);
    CHECK(d.host.Status().state == SessionState::Listening);
}

// The same when the game crashes in the first load, right after joining: the crashed game had sent
// few packets, so the restarted one's numbers come close to them. They aren't taken for late
// packets of the crashed game's, which would keep its connection alive and the player out.
TEST(Session_PartnerWhoCrashedInTheFirstLoadGetsBackInOverSteam) {
    Duo d(117);
    const Endpoint s_HostSteam = Endpoint::Steam(76561198000000001ull);
    const Endpoint s_ClientSteam = Endpoint::Steam(76561198000000002ull);
    d.HostLoads(c_Paris, 2);
    d.host.Host(std::make_unique<MultiSocket>(d.net->Open(c_HostEp), nullptr, d.net->Open(s_HostSteam)));
    d.client.Join(d.net->Open(s_ClientSteam), s_HostSteam, d.t);

    while (d.client.Status().state != SessionState::Connected && d.t < 2.0)
        d.Step(d.dt);

    REQUIRE(ClientCrashesWhileLoading(d)); // it loads the host's mission at once, and crashes

    FakeWorld s_World("again");
    Session s_Again(s_World, Duo::WithName({}, "Client"));
    s_Again.Join(d.net->Open(s_ClientSteam), s_HostSteam, d.t);
    StepWithoutClient(d, 2.0, &s_Again);

    CHECK_MSG(s_Again.Status().state == SessionState::Connected, "joiner: %s", s_Again.Status().message.c_str());
    const SessionStatus s_Host = d.host.Status();
    CHECK(s_Host.state == SessionState::Connected && s_Host.peerName == "Client" && !s_Host.peerBusy);

    s_World.LoadScene(c_Paris, 2, 0.f);
    s_Again.OnLocalSceneLoaded();
    bool s_Synced = false;

    for (int i = 0; i < 240 && !s_Synced; ++i) {
        StepWithoutClient(d, d.dt, &s_Again);
        s_Synced = d.host.Synced() && s_Again.Synced();
    }

    CHECK(s_Synced);
}

// The same address back soon (the mod retries 2 s after a dropped connection): over Steam that is
// the same Steam ID, so it's the partner, not a third player, even while their old connection's
// last packets are fresh. It isn't turned away, and gets in once that has been silent a moment.
TEST(Session_SameAddressBackSoonIsNotTurnedAway) {
    Duo d(114);
    const Endpoint s_HostSteam = Endpoint::Steam(76561198000000001ull);
    const Endpoint s_ClientSteam = Endpoint::Steam(76561198000000002ull);
    d.HostLoads(c_Paris, 2);
    d.ClientLoads(c_Paris, 2, 0.f);
    d.host.Host(std::make_unique<MultiSocket>(d.net->Open(c_HostEp), nullptr, d.net->Open(s_HostSteam)));
    d.client.Join(d.net->Open(s_ClientSteam), s_HostSteam, d.t);
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(5.0);

    StepWithoutClient(d, 1.0); // the client's session is gone, its last packets a second old

    FakeWorld s_World("again");
    Session s_Again(s_World, Duo::WithName({}, "Client"));
    s_Again.Join(d.net->Open(s_ClientSteam), s_HostSteam, d.t);
    StepWithoutClient(d, 4.0, &s_Again);

    CHECK_MSG(s_Again.Status().state == SessionState::Connected, "joiner: %s", s_Again.Status().message.c_str());
    CHECK(d.host.Status().state == SessionState::Connected && d.host.Status().peerName == "Client");
}

// Anyone else is still turned away while the partner loads: their place is kept. The host listens
// on every way in; the partner joined directly.
TEST(Session_OnlyThePartnerTakesTheLoadingPartnersPlace) {
    const Endpoint s_HostRelay = Endpoint::Relay(1);
    const Endpoint s_HostSteam = Endpoint::Steam(76561198000000001ull);

    const auto s_TurnedAway = [&](uint32_t p_Seed, const Endpoint& p_From, const char* p_Name, const Endpoint& p_To = c_HostEp) {
        Duo d(p_Seed);
        d.HostLoads(c_Paris, 2);
        d.ClientLoads(c_Paris, 2, 0.f);
        d.host.Host(std::make_unique<MultiSocket>(d.net->Open(c_HostEp), d.net->Open(s_HostRelay), d.net->Open(s_HostSteam)));
        d.client.Join(d.net->Open(c_ClientEp), c_HostEp, d.t);

        if (!d.StepUntilSynced(2.0) || !ClientCrashesWhileLoading(d))
            return false;

        const SessionStatus s_Joiner = JoinWithoutClient(d, p_From, p_Name, p_To);
        const SessionStatus s_Host = d.host.Status();
        return s_Joiner.state == SessionState::Failed && s_Joiner.message.find("two players") != std::string::npos &&
            s_Host.state == SessionState::Connected && s_Host.peerName == "Client" && s_Host.peerBusy &&
            s_Host.peerAddress == c_ClientEp.ToString();
    };

    CHECK(s_TurnedAway(110, { 0x0A000003, 50000 }, "Third"));             // someone else
    CHECK(s_TurnedAway(111, { c_ClientEp.ip, 50001 }, "Housemate"));      // behind the same router, another name
    CHECK(s_TurnedAway(112, { 0x0A000003, 50000 }, "Client"));            // the partner's name from another address
    CHECK(s_TurnedAway(120, { c_ClientEp.ip, 50001 }, "Client"));         // same name and IP, no matching key
    // The partner's name another way in: nothing there to tell whether it's the same player.
    CHECK(s_TurnedAway(118, Endpoint::Steam(76561198000000003ull), "Client", s_HostSteam));
    CHECK(s_TurnedAway(119, Endpoint::Relay(3), "Client", s_HostRelay));
}

// Playback lag follows the link: small on a steady one, larger when packets come unevenly.
TEST(Session_PlaybackDelayFollowsTheLink) {
    const auto s_Delay = [](double p_Min, double p_Max) -> double {
        Duo d(47);
        d.net->config = { p_Min, p_Max, 0.0, 0.0, false };
        d.HostLoads(c_Miami, 1);
        d.ClientLoads(c_Miami, 1, 0.f);
        d.Start();

        if (!d.StepUntilSynced(3.0))
            return -1.0;

        for (int i = 0; i < 600; ++i) {
            d.hostWorld.player.pos.x += 0.05f;
            d.Step(d.dt);
        }

        return d.client.Status().playbackDelayMs;
    };

    const double s_Steady = s_Delay(0.02, 0.025);
    const double s_Jittery = s_Delay(0.03, 0.2);
    CHECK_MSG(s_Steady < 100.0, "steady link: %.0f ms", s_Steady);
    CHECK_MSG(s_Jittery > 150.0, "jittery link: %.0f ms", s_Jittery);
}

TEST(Session_SlowLinkSendsLessNpcDetail) {
    Duo d(48);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);
    CHECK(!d.host.Status().congested);

    d.net->config.minLatency = d.net->config.maxLatency = 0.4; // the round trip jumps from ~80 to 800 ms
    d.Step(4.0);
    CHECK(d.host.Status().congested);
    CHECK(HasNote(d.hostWorld, "struggling"));

    d.net->config.minLatency = 0.02;
    d.net->config.maxLatency = 0.06;
    d.Step(12.0);
    CHECK(!d.host.Status().congested);
}

// A burst (a mission's first moments send many reliable messages at once) isn't a struggling link.
TEST(Session_BurstIsNotCongestion) {
    Duo d(50);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(2.0);

    // (Taken-back marks: reliable, and never held back as a flood, unlike chat.)
    for (int i = 0; i < 150; ++i)
        d.host.SendMark(0x1000 + i, { 0.f, 0.f, 0.f }, MarkKind_Remove);

    // And the partner's game hitches for 0.6 s (spawning, streaming in textures): one late ack.
    for (const double s_End = d.t + 0.6; d.t < s_End;) {
        d.t += d.dt;
        d.net->SetTime(d.t);
        d.host.Tick(d.t, static_cast<float>(d.dt));
        CHECK(!d.host.Status().congested);
    }

    for (int i = 0; i < 240; ++i) {
        d.Step(d.dt);
        CHECK(!d.host.Status().congested);
    }

    CHECK(!HasNote(d.hostWorld, "struggling"));
    CHECK(d.clientWorld.markKinds.size() == 150);
}


// Every NPC near the partner animates there (not only the nearest few), each from the bones that
// changed, laid over its last whole pose.
TEST(Session_EveryNpcNearThePartnerIsPosed) {
    // (The fake world's NPCs stand 40 m apart: the ranges scaled to have many in them.)
    SessionConfig s_Cfg;
    s_Cfg.npcPoseRange = 130.f;
    s_Cfg.npcPoseNear = 45.f;
    s_Cfg.npcPoseMid = 90.f;
    Duo d(61, s_Cfg);
    d.HostLoads(c_Miami, 30);
    d.ClientLoads(c_Miami, 30, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x100C); // the middle of the crowd
    d.clientWorld.player.pos = FakeWorld::Center(0x100C) + Vec3 { 1.f, 0.f, 0.f }; // together: the host runs them all
    Pose s_Pose;
    s_Pose.rotations.assign(231, Quat {});

    for (uint64_t s_Id = 0x1000; s_Id < 0x1000 + 30; ++s_Id)
        if (Distance(FakeWorld::Center(s_Id), d.clientWorld.player.pos) < 115.f)
            d.hostWorld.npcPoses[s_Id] = s_Pose;

    REQUIRE(d.hostWorld.npcPoses.size() >= 12);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);

    for (const auto& [s_Id, s_Unused] : d.hostWorld.npcPoses)
        CHECK_MSG(d.clientWorld.shownNpcPoses.count(s_Id), "npc %llx not posed (puppet %d, %.0f m)", static_cast<unsigned long long>(s_Id),
            int(d.clientWorld.puppets.count(s_Id)), Distance(FakeWorld::Center(s_Id), d.clientWorld.player.pos));

    // One bone of each turns: only that goes, and it shows.
    const Quat s_Turned = Normalize(Quat { 0.3f, 0.f, 0.f, 0.95f });
    const auto s_Before = d.host.Status().stats.bytesSent;

    for (auto& [s_Id, s_P] : d.hostWorld.npcPoses)
        s_P.rotations[42] = s_Turned;

    d.Step(1.0);
    const double s_Sent = static_cast<double>(d.host.Status().stats.bytesSent - s_Before);

    for (const auto& [s_Id, s_Unused] : d.hostWorld.npcPoses) {
        REQUIRE(d.clientWorld.shownNpcPoses.count(s_Id));
        CHECK(std::fabs(Dot(d.clientWorld.shownNpcPoses[s_Id].rotations[42], s_Turned)) > 0.999f);
        CHECK(d.clientWorld.shownNpcPoses[s_Id].rotations.size() == 231);
    }

    // Whole poses each time would be ~1 KB each, several a second for each NPC.
    CHECK_MSG(s_Sent < 60000.0, "%.0f bytes in a second for %zu npcs", s_Sent, d.hostWorld.npcPoses.size());
}

// The changes of a lost whole pose aren't laid over nothing: the puppet waits for the next whole
// one, and is posed right from then on, even over a lossy link.
TEST(Session_NpcPosesSurviveLoss) {
    Duo d(62);
    d.net->config = { 0.02, 0.06, 0.15, 0.0, false };
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = FakeWorld::Center(0x1000) + Vec3 { 1.f, 0.f, 0.f };
    Pose s_Pose;
    s_Pose.rotations.assign(231, Quat {});
    d.hostWorld.npcPoses[0x1000] = s_Pose;
    d.Start();
    REQUIRE(d.StepUntilSynced(4.0));

    for (int i = 0; i < 40; ++i) {
        const float a = 0.05f * static_cast<float>(i);
        d.hostWorld.npcPoses[0x1000].rotations[i % 231] = Normalize(Quat { std::sin(a), 0.f, 0.f, std::cos(a) });
        d.hostWorld.npcPoses[0x1000].rotations[200] = Normalize(Quat { 0.f, std::sin(a), 0.f, std::cos(a) });
        d.Step(0.25);
    }

    d.Step(3.0);
    REQUIRE(d.clientWorld.shownNpcPoses.count(0x1000));
    const auto& s_Shown = d.clientWorld.shownNpcPoses[0x1000];
    REQUIRE(s_Shown.rotations.size() == 231);

    for (size_t b = 0; b < 231; ++b)
        CHECK_MSG(std::fabs(Dot(s_Shown.rotations[b], d.hostWorld.npcPoses[0x1000].rotations[b])) > 0.9995f, "bone %zu", b);
}

// An NPC standing still isn't streamed over and over, and still keeps its pose there.
TEST(Session_StillNpcPosesAreNotResent) {
    Duo d(49);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = FakeWorld::Center(0x1000) + Vec3 { 1.f, 0.f, 0.f };
    Pose s_Pose;
    s_Pose.rotations.assign(200, Quat {});
    d.hostWorld.npcPoses[0x1000] = s_Pose;
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(2.0, false);
    const auto s_Before = d.host.Status().stats.bytesSent;
    d.Step(6.0, false);
    const double s_Rate = (d.host.Status().stats.bytesSent - s_Before) / 6.0;

    // 12 a second would be ~10 KB/s; one every ~0.45 s is about 2 KB/s.
    CHECK_MSG(s_Rate < 4000.0, "host upload %.0f B/s", s_Rate);
    CHECK(d.clientWorld.shownNpcPoses.count(0x1000));
}

TEST(Session_IdleNpcsCostLittleBandwidth) {
    Duo d(17);
    d.HostLoads(c_Miami, 200);
    d.ClientLoads(c_Miami, 200, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    d.Step(3.0, false); // nobody moves
    const auto s_Before = d.host.Status().stats.bytesSent;
    d.Step(10.0, false);
    const double s_Rate = (d.host.Status().stats.bytesSent - s_Before) / 10.0;

    // Only the 2-second refresh: ~200 * 29 B / 2 s + overhead.
    CHECK_MSG(s_Rate < 6000.0, "idle host upload %.0f B/s", s_Rate);
}

TEST(Session_NewMissionStartsNewEpoch) {
    Duo d(18);
    d.HostLoads(c_Miami, 5);
    d.ClientLoads(c_Miami, 5, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    const uint32_t s_FirstEpoch = d.host.Status().epoch;

    d.hostWorld.UnloadScene();
    d.host.OnLocalSceneUnloaded();
    d.Step(0.5);
    CHECK(!d.client.Synced());
    CHECK(!d.clientWorld.remoteShown);

    d.HostLoads(c_Paris, 5);
    d.Step(0.5);
    SceneDesc s_HostScene;
    CHECK(d.client.GetHostScene(s_HostScene) && s_HostScene.SameAs(c_Paris));
    CHECK(!d.client.Synced()); // client is still in Miami

    d.clientWorld.UnloadScene();
    d.client.OnLocalSceneUnloaded();
    d.ClientLoads(c_Paris, 5, 0.f);
    CHECK(d.StepUntilSynced(2.0));
    CHECK(d.host.Status().epoch == s_FirstEpoch + 1);
    CHECK(d.client.Status().epoch == s_FirstEpoch + 1);

    d.Step(0.5);
    CHECK(d.clientWorld.remoteShown && d.hostWorld.remoteShown);
}

TEST(Session_RestartSameMissionResyncs) {
    Duo d(19);
    d.HostLoads(c_Miami, 5);
    d.ClientLoads(c_Miami, 5, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    d.hostWorld.KillNpc(0x1001);
    d.Step(1.0);
    CHECK(!d.clientWorld.npcs[0x1001].Alive());

    // Both restart the mission; deaths from the old run must not leak into the new one.
    d.HostLoads(c_Miami, 5);
    d.ClientLoads(c_Miami, 5, 0.f);
    CHECK(d.StepUntilSynced(3.0));
    d.Step(1.0);
    CHECK(d.clientWorld.npcs[0x1001].Alive());
    CHECK(d.hostWorld.npcs[0x1001].Alive());
}

TEST(Session_LeaveIsSeenByHost) {
    Duo d(20);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(0.5);
    CHECK(d.hostWorld.remoteShown);

    d.client.Leave("Quit to menu", d.t);
    d.Step(1.0);

    CHECK(d.host.Status().state == SessionState::Listening);
    CHECK(!d.hostWorld.remoteShown);
    CHECK(HasNote(d.hostWorld, "left"));

    // A friend can join again afterwards.
    d.client.Join(d.net->Open({ 0x0A000002, 50001 }), c_HostEp, d.t);
    CHECK(d.StepUntilSynced(3.0));
}

TEST(Session_HostQuitEndsClientSession) {
    Duo d(21);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    d.host.Leave("Host quit", d.t);
    d.Step(1.0);
    CHECK(d.client.Status().state == SessionState::Failed);
    CHECK(!d.clientWorld.remoteShown);
    CHECK(HasNote(d.clientWorld, "ended the session"));
}

TEST(Session_TimeoutWhenLinkDies) {
    Duo d(22);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));

    d.net->config.cut = true;
    d.Step(d.host.Config().timeout + 1.0);

    CHECK(d.host.Status().state == SessionState::Listening);
    CHECK(d.client.Status().state == SessionState::Failed);
    CHECK(!d.hostWorld.remoteShown && !d.clientWorld.remoteShown);
}

TEST(Session_ConnectTimeoutHasHelpfulMessage) {
    Duo d(23);
    d.client.Join(d.net->Open(c_ClientEp), c_HostEp, d.t); // nobody hosting
    d.Step(d.client.Config().connectTimeout + 1.0);
    CHECK(d.client.Status().state == SessionState::Failed);
    CHECK(d.client.Status().message.find("forwarded UDP port") != std::string::npos);
}

TEST(Session_ThirdPlayerIsTurnedAway) {
    Duo d(24);
    d.HostLoads(c_Miami, 0);
    d.Start();
    d.Step(1.0);

    FakeWorld s_ThirdWorld("third");
    Session s_Third(s_ThirdWorld, SessionConfig {});
    s_Third.Join(d.net->Open({ 0x0A000003, 50000 }), c_HostEp, d.t);

    for (int i = 0; i < 120; ++i) {
        d.Step(1.0 / 60.0);
        s_Third.Tick(d.t, 1.f / 60.f);
    }

    CHECK(s_Third.Status().state == SessionState::Failed);
    CHECK(s_Third.Status().message.find("two players") != std::string::npos);
    CHECK(d.host.Status().peerName == "Client");
}

// The host listens on IP and the relay at once; a friend through the relay plays exactly like one over IP.
TEST(Session_HostOverIpAndRelayAtOnce) {
    auto s_Net = SimNetwork::Create(28);
    const Endpoint s_HostRelay = Endpoint::Relay(1);
    const Endpoint s_FriendRelay = Endpoint::Relay(2);

    FakeWorld s_HostWorld("host"), s_FriendWorld("friend"), s_ThirdWorld("third");
    Session s_Host(s_HostWorld, SessionConfig {}), s_Friend(s_FriendWorld, SessionConfig {}), s_Third(s_ThirdWorld, SessionConfig {});

    s_HostWorld.LoadScene(c_Paris, 3, 0.f);
    s_Host.Host(std::make_unique<MultiSocket>(s_Net->Open(c_HostEp), s_Net->Open(s_HostRelay)));
    s_Friend.Join(s_Net->Open(s_FriendRelay), s_HostRelay, 0.0);

    double t = 0.0;
    auto Step = [&](double p_Seconds) {
        for (const double s_End = t + p_Seconds; t < s_End;) {
            t += 1.0 / 60.0;
            s_Net->SetTime(t);
            s_Host.Tick(t, 1.f / 60.f);
            s_Friend.Tick(t, 1.f / 60.f);
            s_Third.Tick(t, 1.f / 60.f);
        }
    };

    Step(1.0);
    SceneDesc s_Scene;
    REQUIRE(s_Friend.GetHostScene(s_Scene));
    s_FriendWorld.LoadScene(s_Scene, 3, 0.f);
    s_Friend.OnLocalSceneLoaded();
    Step(1.0);

    CHECK(s_Host.Synced() && s_Friend.Synced());
    CHECK(s_Host.Status().peerAddress == s_FriendRelay.ToString());
    CHECK(s_HostWorld.remoteShown && s_FriendWorld.remoteShown);

    // Someone joining by IP while the relayed friend is in is turned away.
    s_Third.Join(s_Net->Open(c_ClientEp), c_HostEp, t);
    Step(2.0);
    CHECK(s_Third.Status().message.find("two players") != std::string::npos);
    CHECK(s_Host.Synced());
}

TEST(Session_ProtocolMismatchIsRejected) {
    auto s_Net = SimNetwork::Create(25);
    FakeWorld s_HostWorld("host");
    Session s_Host(s_HostWorld, SessionConfig {});
    s_Host.Host(s_Net->Open(c_HostEp));

    // A client from the previously merged build uses the original packet layout.
    auto s_Sock = s_Net->Open(c_ClientEp);
    Connection s_Conn(c_HostEp);
    MsgHello s_Hello;
    s_Hello.protocol = 29;
    s_Hello.playerName = "Previous";
    s_Hello.reconnectKey = c_ReconnectKey;
    s_Conn.SendReliable(MsgType::Hello, Encode(s_Hello));

    bool s_GotReject = false;

    for (double t = 0; t < 2.0 && !s_GotReject; t += 1.0 / 60.0) {
        s_Net->SetTime(t);
        std::vector<std::vector<uint8_t>> s_Out;
        s_Conn.Flush(t, s_Out);
        for (auto& p : s_Out) s_Sock->SendTo(c_HostEp, p.data(), p.size());

        s_Host.Tick(t, 1.f / 60.f);

        uint8_t s_Buf[2048];
        Endpoint s_From;
        int n;
        while ((n = s_Sock->RecvFrom(s_From, s_Buf, sizeof(s_Buf))) >= 0) {
            s_Conn.Receive(s_Buf, static_cast<size_t>(n), t);
            Message m;
            while (s_Conn.PopMessage(m)) {
                MsgReject r;
                if (m.type == MsgType::Reject && Decode(m.payload, r) && r.reason.find("protocol") != std::string::npos)
                    s_GotReject = true;
            }
        }
    }

    CHECK(s_GotReject);
    CHECK(s_Host.Status().state == SessionState::Listening);
}

TEST(Session_VersionProbeGetsAUsefulRejectionFromAnOlderHost) {
    auto s_Net = SimNetwork::Create(126);
    FakeWorld s_World("joining");
    SessionConfig s_Config;
    s_Config.reconnectKey = c_ReconnectKey;
    Session s_Client(s_World, s_Config);
    auto s_HostSocket = s_Net->Open(c_HostEp);
    Connection s_OldHost(c_ClientEp);
    s_Client.Join(s_Net->Open(c_ClientEp), c_HostEp, 0.0);

    // Reproduce the old decoder, which expects only these four fields in Hello.
    bool s_LegacyHello = false;
    for (double t = 0.1; t < 2.0 && s_Client.Status().state == SessionState::Connecting; t += 0.1) {
        s_Net->SetTime(t);
        uint8_t s_Buffer[2048];
        Endpoint s_From;
        int s_Size;

        while ((s_Size = s_HostSocket->RecvFrom(s_From, s_Buffer, sizeof(s_Buffer))) >= 0) {
            if (!s_OldHost.Receive(s_Buffer, static_cast<size_t>(s_Size), t))
                continue;

            Message s_Msg;
            while (s_OldHost.PopMessage(s_Msg)) {
                if (s_Msg.type != MsgType::Hello)
                    continue;

                ByteReader s_Reader(s_Msg.payload);
                MsgHello s_Hello;
                if (s_Reader.U32(s_Hello.protocol) && s_Reader.Str(s_Hello.modVersion, 64) &&
                    s_Reader.Str(s_Hello.gameVersion, 64) && s_Reader.Str(s_Hello.playerName, 64) &&
                    s_Reader.AtEnd() && s_Hello.protocol != 28) {
                    s_LegacyHello = true;
                    s_OldHost.SendReliable(MsgType::Reject, Encode(MsgReject { "Different HITMAN Co-op versions: protocol 28." }));
                }
            }
        }

        std::vector<std::vector<uint8_t>> s_Packets;
        s_OldHost.Flush(t, s_Packets);
        for (const auto& s_Packet : s_Packets)
            s_HostSocket->SendTo(c_ClientEp, s_Packet.data(), s_Packet.size());

        s_Client.Tick(t, 0.1f);
    }

    CHECK(s_LegacyHello);
    CHECK(s_Client.Status().state == SessionState::Failed);
    CHECK(s_Client.Status().message.find("Different HITMAN Co-op versions") != std::string::npos);
}

TEST(Session_GameVersionPolicy) {
    {
        SessionConfig h, c;
        h.gameVersion = "3.240.1";
        c.gameVersion = "3.230.0";
        Duo d(26, h, c);
        d.HostLoads(c_Miami, 0);
        d.Start();
        d.Step(1.0);
        CHECK(d.client.Status().state == SessionState::Connected); // allowed by default, with a warning
        CHECK(HasNote(d.clientWorld, "Game versions differ"));
    }
    {
        SessionConfig h, c;
        h.gameVersion = "3.240.1";
        h.allowGameVersionMismatch = false;
        c.gameVersion = "3.230.0";
        Duo d(27, h, c);
        d.Start();
        d.Step(1.0);
        CHECK(d.client.Status().state == SessionState::Failed);
        CHECK(d.client.Status().message.find("Game version mismatch") != std::string::npos);
    }
}

TEST(Session_MissionEventsReachPeer) {
    Duo d(28);
    d.HostLoads(c_Miami, 0);
    d.Start();
    d.Step(1.0);
    d.host.SendMissionEvent("ContractEnd", "{\"Value\":{}}");
    d.Step(0.5);
    REQUIRE(!d.clientWorld.peerEvents.empty());
    CHECK(d.clientWorld.peerEvents.back() == "ContractEnd:{\"Value\":{}}");
}

TEST(Session_WorldEventsUseTheCurrentMissionRunAndArriveInOrder) {
    Duo d(29);
    d.HostLoads(c_Miami, 0);
    d.Start();
    d.Step(1.0);
    d.host.SendWorldEvent("Coop_Pin", "while loading");

    d.ClientLoads(c_Miami, 0, 0.f);
    REQUIRE(d.StepUntilSynced(3.0));

    d.client.SendWorldEvent("Coop_QuestItem", "quest item");
    d.client.SendWorldEvent("Coop_Pin", "uses quest item");
    d.Step(0.5);
    CHECK((d.hostWorld.peerWorldEvents == std::vector<std::string> {
        "Coop_QuestItem:quest item", "Coop_Pin:uses quest item"
    }));
    CHECK(d.clientWorld.peerWorldEvents.empty());

    d.client.SendWorldEvent("Coop_Pin", "from the previous run");
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    REQUIRE(d.StepUntilSynced(3.0));
    d.host.SendWorldEvent("Coop_Pin", "from the current run");
    d.Step(0.5);
    CHECK(d.hostWorld.peerWorldEvents.size() == 2);
    CHECK((d.clientWorld.peerWorldEvents == std::vector<std::string> { "Coop_Pin:from the current run" }));
}

TEST(Session_StoryAuthorityChecksDirectionEpochAndPreservesBinaryValues) {
    Duo d(47);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));
    const std::string s_Binary(kMaxEventJson, '\0');
    d.client.SendWorldEvent("Coop_TalkState", "forged");
    d.client.SendWorldEvent("Coop_StoryState", s_Binary);
    d.host.SendWorldEvent("Coop_TalkRequest", "wrong direction");
    d.client.SendWorldEvent("Coop_TalkRequest", "ask");
    d.host.SendWorldEvent("Coop_TalkState", "grant");
    d.host.SendWorldEvent("Coop_StoryState", s_Binary);
    d.Step(0.5);
    CHECK((d.hostWorld.peerWorldEvents == std::vector<std::string>{ "Coop_TalkRequest:ask" }));
    CHECK((d.clientWorld.peerWorldEvents == std::vector<std::string>{ "Coop_TalkState:grant", "Coop_StoryState:" + s_Binary }));
    d.client.SendWorldEvent("Coop_TalkRequest", "old");
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    REQUIRE(d.StepUntilSynced(3.0));
    CHECK(d.hostWorld.peerWorldEvents.size() == 1);
}

TEST(Session_LiveDialogueHasItsOwnWorldEventBudget) {
    Duo d(30);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));

    for (int i = 0; i < 300; ++i)
        d.client.SendWorldEvent("Coop_Presence", "zone");
    d.client.SendWorldEvent("Coop_Voice", "line");

    d.Step(0.5);
    CHECK(d.host.Status().floodDropped > 0);
    CHECK(std::ranges::count(d.hostWorld.peerWorldEvents, "Coop_Voice:line") == 1);
}

TEST(Session_LateEquipmentSnapshotCannotUndoAnAttachmentChange) {
    Duo d(72);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));

    d.hostWorld.localEquipment[Equipment_RightHand] = { 7, "weapon", { { 0.2f, -0.3f, 1.f }, {} } };
    d.hostWorld.localEquipment[Equipment_LeftHand] = { 9, "item", {} };
    d.Step(0.35);
    REQUIRE(d.clientWorld.remoteEquipment[Equipment_RightHand].id == 7);

    // Packets for the hand are sent first and overtake the transition on the way.
    d.net->config.minLatency = d.net->config.maxLatency = 0.4;
    d.Step(0.2);
    auto& s_Equipment = d.hostWorld.localEquipment;
    s_Equipment[Equipment_Back] = { 7, "weapon", { { 0.f, 0.2f, 1.2f }, {} } };
    s_Equipment[Equipment_RightHand] = {};
    d.net->config.minLatency = d.net->config.maxLatency = 0.01;
    d.Step(0.6);
    CHECK(d.client.Status().stats.unreliableLate > 0);
    CHECK(d.clientWorld.remoteEquipment[Equipment_Back].id == 7);
    CHECK(d.clientWorld.remoteEquipment[Equipment_RightHand].id == 0);
    CHECK(d.clientWorld.remoteEquipment[Equipment_LeftHand].id == 9);

    s_Equipment[Equipment_Back] = {};
    d.Step(0.5);
    CHECK(d.clientWorld.remoteEquipment[Equipment_Back].id == 0);
}

TEST(Session_EquipmentAndWorldUpdatesKeepTheSameIdAcrossRepeatedDrops) {
    Duo d(203);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.net->config = { 0.02, 0.10, 0.07, 0.10, false };
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));

    constexpr uint64_t c_Item = 0x5ca7;
    constexpr char c_Repo[] = "1066917F-2E04-4C54-B8CB-55CB1DCC2F26";
    auto& s_Hand = d.hostWorld.localEquipment[Equipment_RightHand];

    for (int i = 0; i < 3; ++i) {
        s_Hand = { c_Item, c_Repo, { { 0.3f, 0.f, 1.f }, {} } };
        d.hostWorld.itemChanges.push_back({ c_Item, ItemFlag_Taken, {} });
        d.Step(1.0);
        REQUIRE(!d.clientWorld.peerItems.empty());
        CHECK(d.clientWorld.peerItems.back().id == c_Item && d.clientWorld.peerItems.back().Taken());
        CHECK(d.clientWorld.remoteEquipment[Equipment_RightHand].id == c_Item);

        s_Hand = {};
        d.hostWorld.itemChanges.push_back({ c_Item, 0, { { static_cast<float>(i), 2.f, 0.f }, {} }, c_Repo });
        d.hostWorld.itemChanges.push_back({ c_Item, ItemFlag_Rest, { { static_cast<float>(i), 2.5f, 0.f }, {} } });
        d.Step(1.0);
        CHECK(d.clientWorld.peerItems.back().id == c_Item && (d.clientWorld.peerItems.back().flags & ItemFlag_Rest));
        CHECK(d.clientWorld.remoteEquipment[Equipment_RightHand].id == 0);
    }
}

TEST(Session_ItemChangesReachPeer) {
    Duo d(30);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 1.0f);
    d.Start();
    REQUIRE(d.StepUntilSynced(5.0));

    d.clientWorld.itemChanges.push_back({ 0x42, ItemFlag_Taken, {} });
    d.Step(0.5);
    REQUIRE(d.hostWorld.peerItems.size() == 1);
    CHECK(d.hostWorld.peerItems[0].id == 0x42 && d.hostWorld.peerItems[0].Taken());

    ItemChange s_Dropped { 0x42, 0, {} };
    s_Dropped.xf.pos = { 3.f, 4.f, 0.5f };
    d.hostWorld.itemChanges.push_back(s_Dropped);
    d.Step(0.5);
    REQUIRE(d.clientWorld.peerItems.size() == 1);
    CHECK(!d.clientWorld.peerItems[0].Taken());
    CHECK(Distance(d.clientWorld.peerItems[0].xf.pos, s_Dropped.xf.pos) < 0.01f);

    // The item came to rest after being dropped.
    ItemChange s_Rest { 0x42, ItemFlag_Rest, {} };
    s_Rest.xf.pos = { 3.2f, 4.1f, 0.02f };
    d.hostWorld.itemChanges.push_back(s_Rest);
    d.Step(0.5);
    REQUIRE(d.clientWorld.peerItems.size() == 2);
    CHECK(d.clientWorld.peerItems[1].flags == ItemFlag_Rest && Distance(d.clientWorld.peerItems[1].xf.pos, s_Rest.xf.pos) < 0.01f);
}

TEST(Session_LocalDragIgnoresHeldPoseAndMotion) {
    Duo d(105);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));

    BodyChange body { 37, BodyPhase::Dragging, {}, true };
    body.grip.limb = DragLimb::RightFoot;
    d.hostWorld.bodyChanges.push_back({ body });
    d.hostWorld.heldBodies = { body };
    auto& pose = d.hostWorld.localBodyPose;
    pose.rotations.resize(kMaxPoseBones);
    pose.rotations[5] = Normalize({ .1f, .4f, .2f, .9f });
    pose.rootPos = { .5f, -.3f, .1f };
    pose.dragContact = Transform { { -.08f, .05f, .02f }, Normalize({ .1f, .2f, .4f, .8f }) };
    pose.dragAnchor = Transform { { -.04f, .01f, .03f }, Normalize({ .1f, .3f, .3f, .8f }) };
    d.Step(.4);
    REQUIRE(!d.clientWorld.peerBodyFrames.empty());
    body.xf.pos.x = 2.f;
    d.hostWorld.heldBodies = { body };
    d.Step(.4);
    for (const auto& seen : d.clientWorld.peerBodyFrames) {
        CHECK(seen.change.grip.limb == DragLimb::RightFoot);
        CHECK(seen.change.xf.pos.x == 0.f);
        CHECK(seen.pose.rotations.empty());
        CHECK(!seen.pose.dragContact && !seen.pose.dragAnchor);
    }
}

TEST(Session_BodyReleaseWinsOverLateDragPositions) {
    Duo d(105);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));

    BodyChange body { 37, BodyPhase::Dragging, {} };
    d.hostWorld.bodyChanges.push_back({ body });
    // The native constraint can become available after pickup, without a pose capture.
    body.grip = { DragLimb::LeftFoot, { 0.f, 1.f, 0.f, 0.f } };
    body.grip.joints = BodyJoints { { 1.f, 0.f, 0.f }, { 1.f, .4f, 0.f }, { 1.f, .7f, 0.f } };
    body.xf.pos.x = 1.f;
    d.hostWorld.heldBodies = { body };
    d.Step(0.25);
    REQUIRE(!d.clientWorld.peerBodies.empty());
    CHECK(d.clientWorld.peerBodies.back().Held());
    REQUIRE(!d.clientWorld.peerBodyFrames.empty());
    CHECK(d.clientWorld.peerBodyFrames.back().change.xf.pos.x == 0.f);
    CHECK(d.clientWorld.peerBodyFrames.back().change.grip.limb == DragLimb::LeftFoot);
    CHECK(!d.clientWorld.peerBodyFrames.back().change.grip.joints);
    CHECK(AngleBetween(d.clientWorld.peerBodyFrames.back().change.grip.rotation, {}) < .01f);
    CHECK(d.clientWorld.peerBodyFrames.back().pose.rotations.empty());

    d.net->config.minLatency = d.net->config.maxLatency = 0.6;
    body.xf.pos.x = 2.f;
    d.hostWorld.heldBodies = { body };
    d.Step(0.2);
    CHECK(!d.clientWorld.peerBodyFrames.back().change.grip.joints);

    d.net->config.minLatency = d.net->config.maxLatency = 0.01;
    d.hostWorld.heldBodies.clear();
    body.phase = BodyPhase::Released;
    body.xf.pos.x = 2.2f;
    Pose release { { { 1.f, 0.f, 0.f, 0.f }, {} }, { -0.5f, 0.f, 0.f } };
    release.joints = BodyJoints { { 2.2f, 0.f, 0.f }, { 2.2f, .4f, 0.f }, { 2.2f, .7f, 0.f } };
    d.hostWorld.bodyChanges.push_back({ body, release });
    d.Step(0.25);
    REQUIRE(d.clientWorld.peerBodies.back().phase == BodyPhase::Released);
    CHECK(d.clientWorld.peerBodies.back().grip.limb == DragLimb::None);
    REQUIRE(d.clientWorld.peerBodyKeyframes.size() == 1);
    CHECK(std::abs(d.clientWorld.peerBodyKeyframes.back().pose.rootPos.x + .5f) < .001f);
    REQUIRE(d.clientWorld.peerBodyKeyframes.back().pose.joints);
    CHECK(Distance(d.clientWorld.peerBodyKeyframes.back().pose.joints->hip, release.joints->hip) < .001f);
    const auto received = d.clientWorld.peerBodies.size();
    const auto frames = d.clientWorld.peerBodyFrames.size();

    d.Step(0.6);
    CHECK(d.clientWorld.peerBodies.size() == received);
    CHECK(d.clientWorld.peerBodyFrames.size() == frames);
    CHECK(!d.clientWorld.remoteVictim.id);
}

TEST(Session_LooseBodyInterpolatesAndKeepsItsReliableRestPose) {
    Duo d(127);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.hostWorld.avatarAvailable = false;
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));

    BodyFrame body { { 73, BodyPhase::Released, { { 10.f, 2.f, 1.f } }, true } };
    body.pose.rotations.resize(3);
    d.hostWorld.bodyChanges.push_back(body);
    d.Step(0.2);
    REQUIRE(d.clientWorld.peerBodies.size() == 1);

    auto falling = body;
    falling.pose.rootPos.z = -0.8f;
    falling.pose.rotations[0] = { 0.f, 1.f, 0.f, 0.f };
    falling.pose.rotations[2] = { 1.f, 0.f, 0.f, 0.f };
    d.hostWorld.movingBodies = { falling };
    d.Step(0.3);
    REQUIRE(std::ranges::any_of(d.clientWorld.peerLooseBodies, [](const BodyFrame& frame) {
        return frame.pose.rootPos.z < -0.05f && frame.pose.rootPos.z > -0.75f &&
            std::fabs(frame.pose.rotations[0].y) > 0.05f && std::fabs(frame.pose.rotations[0].w) > 0.05f;
    }));

    // Old motion remains in flight while the first transmission of the reliable keyframe is lost.
    d.net->config.minLatency = d.net->config.maxLatency = 0.65;
    falling.pose.rootPos.z = 0.7f;
    d.hostWorld.movingBodies = { falling };
    d.Step(0.12);
    d.hostWorld.movingBodies.clear();
    d.net->config.cut = true;
    body.change.phase = BodyPhase::Settled;
    body.change.xf.pos = { 10.f, 3.f, 0.f };
    body.pose.rootPos = { 0.2f, -0.3f, 0.12f };
    body.pose.pelvisPos.x = 0.31f;
    body.pose.rotations[0] = { 0.f, 0.f, 1.f, 0.f };
    body.pose.rotations[2] = { 0.f, 1.f, 0.f, 0.f };
    d.hostWorld.bodyChanges.push_back(body);
    d.Step(0.18);
    CHECK(d.clientWorld.peerBodyKeyframes.size() == 1);
    d.net->config.cut = false;
    d.net->config.minLatency = 0.01;
    d.net->config.maxLatency = 0.08;
    d.net->config.duplicate = 0.4;
    d.Step(1.0);

    REQUIRE(d.clientWorld.peerBodyKeyframes.size() == 2);
    const auto& settled = d.clientWorld.peerBodyKeyframes.back();
    CHECK(settled.change.phase == BodyPhase::Settled && settled.change.dead);
    CHECK(Distance(body.pose.rootPos, settled.pose.rootPos) < 0.001f);
    CHECK(AngleBetween(body.pose.rotations[0], settled.pose.rotations[0]) < 0.003f);
    CHECK(settled.pose.pelvisPos.x == body.pose.pelvisPos.x);
    CHECK(AngleBetween(settled.pose.rotations[2], body.pose.rotations[2]) < 0.003f);
    const auto frames = d.clientWorld.peerLooseBodies.size();
    d.Step(1.0);
    CHECK(d.clientWorld.peerLooseBodies.size() == frames);
    CHECK(d.clientWorld.peerBodies.size() == 2);
}

TEST(Session_ContainerAnimationAndStoredPoseSurviveLostMotion) {
    Duo d(137);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));

    BodyFrame frame { { 89, BodyPhase::Dumping, {}, false, 0xf188db4d08372f39ull } };
    frame.pose.rotations.resize(3);
    frame.pose.rootPos = { 28.5f, 4.f, 4.f };
    d.hostWorld.bodyChanges.push_back(frame);
    d.Step(0.25);
    REQUIRE(d.clientWorld.peerBodies.size() == 1);
    CHECK(d.clientWorld.peerBodies.front().container == frame.change.container);
    CHECK(!d.clientWorld.peerBodies.front().Stored());
    frame.pose.pelvisPos = { 0.9f, -1.3f, 1.04f };
    frame.change.closing = true;
    d.hostWorld.movingBodies = { frame };
    d.Step(0.4);
    CHECK(std::ranges::any_of(d.clientWorld.peerLooseBodies, [&](const BodyFrame& f) {
        return f.change.phase == BodyPhase::Dumping && f.change.container == frame.change.container &&
            f.change.closing && f.pose.pelvisPos.y < -1.f;
    }));

    d.net->config.cut = true;
    d.hostWorld.movingBodies.clear();
    frame.pose.pelvisPos.y = -1.52f;
    frame.change.phase = BodyPhase::Hidden;
    frame.change.closing = false;
    d.hostWorld.bodyChanges.push_back(frame);
    d.Step(0.3);
    d.net->config.cut = false;
    d.net->config.duplicate = 1.0;
    d.Step(1.0);
    REQUIRE(d.clientWorld.peerBodyKeyframes.size() == 2);
    const auto& stored = d.clientWorld.peerBodyKeyframes.back();
    CHECK(stored.change.Stored() && stored.change.container == frame.change.container);
    CHECK(stored.pose.pelvisPos.y == -1.52f);
    CHECK(d.clientWorld.peerBodyFrames.empty());

    // A settled skeleton for the same occupied slot is a new reliable
    // endpoint. A duplicated packet must not play it twice.
    frame.change.xf.pos = frame.pose.rootPos;
    frame.pose.joints = BodyJoints { { 29.f, 3.f, 5.f }, { 29.f, 3.f, 5.3f }, { 29.f, 3.f, 5.6f } };
    d.hostWorld.bodyChanges.push_back(frame);
    d.Step(.5);
    REQUIRE(d.clientWorld.peerBodyKeyframes.size() == 3);
    const auto& finalSlot = d.clientWorld.peerBodyKeyframes.back();
    REQUIRE(finalSlot.change.Stored() && finalSlot.pose.joints);
    CHECK(Distance(finalSlot.pose.joints->head, frame.pose.joints->head) < .001f);
}

TEST(Session_LedgeDisposalReplaysTheWorldPoseThroughLanding) {
    Duo d(129);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.clientWorld.avatarAvailable = false;
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));

    BodyFrame frame { { 89, BodyPhase::Dumping, { { 80.f, 20.f, 4.f } }, false, 0, true } };
    frame.pose.rotations.resize(3);
    frame.pose.rootPos = { 80.f, 20.f, 4.f };
    d.clientWorld.bodyChanges.push_back(frame);
    d.Step(0.17);
    REQUIRE(d.hostWorld.peerBodyKeyframes.size() == 1);
    CHECK(d.hostWorld.peerBodyKeyframes.front().change.overEdge);

    // The animation has passed the edge. The actor origin is still above it.
    frame.pose.rootPos = { 81.f, 20.f, -11.f };
    frame.pose.rotations[0] = { 0.f, 0.f, 1.f, 0.f };
    d.clientWorld.movingBodies = { frame };
    d.Step(0.4);
    CHECK(std::ranges::any_of(d.hostWorld.peerLooseBodies, [](const BodyFrame& f) {
        return f.change.phase == BodyPhase::Dumping && f.change.overEdge &&
            f.change.xf.pos.z == 4.f && f.pose.rootPos.z < 0.f && f.pose.rootPos.z > -10.f &&
            EdgeBodyPosition(f.change, f.pose).z == f.pose.rootPos.z;
    }));

    frame.change.phase = BodyPhase::Released;
    frame.change.xf.pos.z = -11.f;
    d.clientWorld.bodyChanges.push_back(frame);
    d.clientWorld.movingBodies.clear();
    d.Step(0.18);
    REQUIRE(d.hostWorld.peerBodyKeyframes.size() == 2);
    CHECK(d.hostWorld.peerBodyKeyframes.back().change.phase == BodyPhase::Released);

    frame.change.phase = BodyPhase::Settled;
    frame.change.xf.pos.z = -20.f;
    frame.pose.rootPos.z = -19.8f;
    frame.pose.rotations[2] = { 0.f, 1.f, 0.f, 0.f };
    d.clientWorld.bodyChanges.push_back(frame);
    d.Step(0.5);
    REQUIRE(d.hostWorld.peerBodyKeyframes.size() == 3);
    const auto& landed = d.hostWorld.peerBodyKeyframes.back();
    CHECK(landed.change.phase == BodyPhase::Settled && landed.change.overEdge);
    CHECK(landed.change.xf.pos.z == -20.f && landed.pose.rootPos.z == -19.8f);
    CHECK(EdgeBodyPosition(landed.change, landed.pose).z == -20.f);
    CHECK(AngleBetween(landed.pose.rotations[0], frame.pose.rotations[0]) < 0.003f);
    CHECK(AngleBetween(landed.pose.rotations[2], frame.pose.rotations[2]) < 0.003f);
    CHECK(d.hostWorld.peerBodyFrames.empty());
}

TEST(Session_ClientKnockoutAuthorsTheBodyOfAnNpcDrivenByTheHost) {
    Duo d(128);
    d.HostLoads(c_Miami, 1);
    d.ClientLoads(c_Miami, 1, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.clientWorld.noKillEvent.insert(0x1000);
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));
    d.Step(0.5);
    REQUIRE(d.clientWorld.puppets.contains(0x1000));

    BodyFrame rest { { 0x1000, BodyPhase::NaturalRest, {} } };
    rest.pose.rotations = { { 1.f, 0.f, 0.f, 0.f }, {} };
    d.clientWorld.unclaimedBody = rest;
    d.Step(0.25);
    CHECK(d.hostWorld.peerBodyKeyframes.empty());

    d.clientWorld.npcs[0x1000].flags |= NpcFlag_Pacified;
    d.Step(0.6);
    REQUIRE(d.hostWorld.peerBodyKeyframes.size() == 1);
    const auto& received = d.hostWorld.peerBodyKeyframes.front();
    CHECK(received.change.phase == BodyPhase::NaturalRest && !received.change.dead);
    CHECK(AngleBetween(received.pose.rotations[0], rest.pose.rotations[0]) < 0.003f);
}

TEST(Session_BodyDragAndDumpFollowTheAvatarClock) {
    SessionConfig cfg;
    cfg.adaptiveDelay = false;
    cfg.interpolationDelay = 0.20;
    cfg.avatarInterval = 0.10;
    Duo d(124, cfg, cfg);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.t = 4294966.5; // a drag can span the sender's 32-bit millisecond clock wrap
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));
    d.net->config.minLatency = 0.008;
    d.net->config.maxLatency = 0.035;

    auto& world = d.hostWorld;
    BodyChange body { 64, BodyPhase::Dragging, {} };
    body.grip.limb = DragLimb::RightHand;
    world.bodyChanges.push_back({ body });
    const double start = d.t;
    double dumpStart = 0.0;
    world.pose.rotations.resize(2);
    world.pose.rootPos = { 0.4f, 0.f, 0.f };
    world.pose.rotations.front() = { 0.f, 0.f, 1.f, 0.f };
    world.localGripOffset = Vec3 { 0.25f, -0.65f, 0.2f };
    world.localBodyAtGrip = true;
    world.localBodyPose.rotations.resize(2);
    d.onStep = [&](double now) {
        world.player.pos.x = static_cast<float>(2.0 * (now - start));
        // A missing body capture must preserve the attachment through a network frame.
        world.localBodyPose.rotations.resize(now - dumpStart > 0.36 && now - dumpStart < 0.48 ? 0 : 2);
        if (body.Held()) {
            body.xf.pos.x = world.player.pos.x - (body.phase == BodyPhase::Dragging ? 3.f : 1.f);
            body.xf.pos.z = body.phase == BodyPhase::Dumping ? static_cast<float>(now - dumpStart) : 0.f;
            world.localBodyPose.rootPos.z = body.xf.pos.z * 0.5f;
            world.heldBodies = { body };
        }
    };
    d.Step(0.55);
    dumpStart = d.t;
    body.phase = BodyPhase::Dumping;
    world.bodyChanges.push_back({ body });
    d.Step(0.9);
    body.phase = BodyPhase::Hidden;
    body.container = 0x55;
    world.heldBodies.clear();
    world.bodyChanges.push_back({ body });

    d.Step(0.06);
    auto& watch = d.clientWorld;
    REQUIRE(watch.peerBodies.size() == 2);
    CHECK(watch.peerBodies[0].phase == BodyPhase::Dragging);
    CHECK(watch.peerBodies[1].phase == BodyPhase::Dumping);
    REQUIRE(watch.remoteAnimatedRoot);
    CHECK(AngleBetween(watch.remoteAnimatedRoot->rot, { 0.f, 0.f, 1.f, 0.f }) < 0.01f);
    CHECK(std::count_if(watch.peerBodyFrames.begin(), watch.peerBodyFrames.end(), [](const auto& frame) {
        return frame.change.phase == BodyPhase::Dragging && frame.change.grip.limb == DragLimb::RightHand &&
            frame.pose.rotations.empty() && frame.change.xf.pos.x == 0.f;
    }) > 15);

    d.Step(0.3);
    REQUIRE(watch.peerBodies.size() == 3);
    CHECK(watch.peerBodies.back().phase == BodyPhase::Hidden && watch.peerBodies.back().container == body.container);
    CHECK(std::count_if(watch.peerBodyFrames.begin(), watch.peerBodyFrames.end(), [](const auto& frame) {
        // Mid-dump frames use the animated hero root, including its half-turn.
        return frame.change.phase == BodyPhase::Dumping && frame.change.grip.limb == DragLimb::None &&
            frame.change.xf.pos.z > 0.15f && frame.change.xf.pos.z < 0.75f &&
            std::abs(frame.change.xf.pos.z * 0.5f - frame.pose.rootPos.z) < 0.005f &&
            std::abs(frame.avatar.pos.x - frame.change.xf.pos.x - 1.4f) < 0.025f &&
            AngleBetween(frame.avatar.rot, { 0.f, 0.f, 1.f, 0.f }) < 0.015f;
    }) > 20);
    const auto s_CaptureGap = [](const auto& frame) {
        return frame.change.phase == BodyPhase::Dumping && frame.change.xf.pos.z > 0.37f && frame.change.xf.pos.z < 0.48f;
    };
    REQUIRE(std::ranges::any_of(watch.peerBodyFrames, s_CaptureGap));
    CHECK(std::ranges::none_of(watch.peerBodyFrames, [&](const auto& frame) {
        return s_CaptureGap(frame) && frame.pose.rotations.empty();
    }));
    const auto frames = watch.peerBodyFrames.size();
    d.Step(0.4);
    CHECK(watch.peerBodyFrames.size() == frames);
}

TEST(Session_LateJoinWhileTheHostIsAlreadyDragging) {
    Duo d(125);
    d.HostLoads(c_Miami, 0);
    d.hostWorld.heldBodies = { { 64, BodyPhase::Dragging, { { 3.f, 1.f, 0.f } } } };
    d.hostWorld.worldSnapshot.bodies = { { { 64, BodyPhase::Released, {} } } };
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));
    d.Step(0.6);
    REQUIRE(d.clientWorld.peerBodies.size() == 2);
    CHECK(d.clientWorld.peerBodies.front().phase == BodyPhase::Released);
    CHECK(d.clientWorld.peerBodies.back().phase == BodyPhase::Dragging);
    REQUIRE(!d.clientWorld.peerBodyFrames.empty());
    CHECK(d.clientWorld.peerBodyFrames.back().change.xf.pos.x == 3.f);
}

TEST(Session_BodyDumpAndHideAreReliable) {
    Duo d(106);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 0.f);
    d.Start();
    REQUIRE(d.StepUntilSynced(3.0));

    d.net->config.cut = true;
    BodyChange body { 37, BodyPhase::Dumping, {} };
    d.clientWorld.bodyChanges.push_back({ body });
    d.Step(0.25);
    body.phase = BodyPhase::Hidden;
    body.container = 0xabcdef01234567ull;
    d.clientWorld.bodyChanges.push_back({ body });
    d.Step(0.25);
    CHECK(d.hostWorld.peerBodies.empty());

    d.net->config.cut = false;
    d.net->config.duplicate = 1.0;
    d.Step(1.0);
    REQUIRE(d.hostWorld.peerBodies.size() == 2);
    CHECK(d.hostWorld.peerBodies[0].phase == BodyPhase::Dumping && d.hostWorld.peerBodies[0].id == body.id);
    CHECK(d.hostWorld.peerBodies[1].phase == BodyPhase::Hidden && d.hostWorld.peerBodies[1].id == body.id);
    CHECK(d.hostWorld.peerBodies[1].container == body.container);
}

TEST(Session_LateJoinAndReconnectRestoreTheHostsCurrentMissionState) {
    Duo d(107);
    d.HostLoads(c_Miami, 0);
    auto& snapshot = d.hostWorld.worldSnapshot;
    snapshot.items = {
        { 100, ItemFlag_Taken, {} },
        { 101, ItemFlag_Rest, { { -2.f, 1.f, 0.f } }, "fd56a934-f402-4b02-bdf7-9bf3d6ed9a2b" }
    };
    snapshot.bodies = { { { 37, BodyPhase::Hidden, {}, true, 0x1234 } }, { { 38, BodyPhase::NaturalRest, { { 1.f, 2.f, 3.f } } } } };
    snapshot.bodies.front().pose.rotations.resize(3);
    snapshot.bodies.front().pose.rootPos = { 29.5f, 2.4f, 4.f };
    auto& rest = snapshot.bodies.back();
    rest.pose.rotations = { { 0.f, 0.f, 1.f, 0.f }, {} };
    rest.pose.rootPos.z = 0.25f;
    snapshot.events = { { "Coop_QuestItem", "photo" }, { "Coop_Pin", "briefing complete" }, { "Coop_Story", "7" } };
    d.hostWorld.outfit = { "host-starting-suit", 0, 0 };
    d.clientWorld.worldSnapshot.events = { { "Coop_Story", "independent guest state" } };
    d.Start();
    d.Step(0.5);
    CHECK(d.clientWorld.restoredEvents.empty());

    d.net->config.loss = 0.15;
    d.net->config.duplicate = 0.25;
    d.ClientLoads(c_Miami, 0, 0.f);
    REQUIRE(d.StepUntilSynced(5.0));
    d.Step(1.0);
    REQUIRE(d.clientWorld.peerItems.size() == 2);
    CHECK(d.clientWorld.peerItems[0].Taken() && d.clientWorld.peerItems[0].id == 100);
    CHECK(d.clientWorld.peerItems[1].repositoryId == snapshot.items[1].repositoryId);
    CHECK(d.clientWorld.peerItems[1].xf.pos.x == -2.f);
    REQUIRE(d.clientWorld.peerBodies.size() == 2);
    CHECK(d.clientWorld.peerBodies[0].phase == BodyPhase::Hidden && d.clientWorld.peerBodies[0].dead);
    CHECK(d.clientWorld.peerBodies[0].container == 0x1234);
    CHECK(d.clientWorld.peerBodies[1].xf.pos.z == 3.f);
    REQUIRE(d.clientWorld.peerBodyKeyframes.size() == 2);
    CHECK(d.clientWorld.peerBodyKeyframes.front().pose.rootPos.x == 29.5f);
    CHECK(d.clientWorld.peerBodyKeyframes.back().pose.rootPos.z == 0.25f);
    CHECK(AngleBetween(d.clientWorld.peerBodyKeyframes.back().pose.rotations.front(), rest.pose.rotations.front()) < 0.003f);
    CHECK(d.clientWorld.remoteOutfit == d.hostWorld.outfit);
    CHECK((d.clientWorld.restoredEvents == std::vector<std::string> {
        "Coop_QuestItem:photo", "Coop_Pin:briefing complete", "Coop_Story:7"
    }));
    CHECK(d.hostWorld.restoredEvents.empty());

    d.net->config.loss = 0.0;
    d.client.Leave("test reconnect", d.t);
    d.Step(0.5);
    REQUIRE(d.host.Status().state == SessionState::Listening);
    snapshot.items = { { 100, ItemFlag_Rest, { { 4.f, 0.f, 0.f } } } };
    snapshot.events.back().json = "8";
    d.client.Join(d.net->Open(c_ClientEp), c_HostEp, d.t);
    REQUIRE(d.StepUntilSynced(5.0));
    d.Step(1.0);
    REQUIRE(d.clientWorld.peerItems.size() == 3);
    CHECK(d.clientWorld.peerItems.back().flags == ItemFlag_Rest && d.clientWorld.peerItems.back().xf.pos.x == 4.f);
    REQUIRE(d.clientWorld.peerBodyKeyframes.size() == 4);
    CHECK(d.clientWorld.peerBodyKeyframes[2].change.Stored());
    CHECK(d.clientWorld.peerBodyKeyframes[2].pose.rootPos.y == 2.4f);
    CHECK(d.clientWorld.peerBodyKeyframes.back().change.id == rest.change.id);
    CHECK(d.clientWorld.peerBodyKeyframes.back().pose.rootPos.z == 0.25f);
    REQUIRE(d.clientWorld.restoredEvents.size() == 6);
    CHECK(d.clientWorld.restoredEvents.back() == "Coop_Story:8");
}

TEST(Session_SkeletonSentOnceAndOnChange) {
    Duo d(32);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 1.0f);
    d.clientWorld.skeleton = { -1, 0, 1, 1, 0 };
    d.Start();
    REQUIRE(d.StepUntilSynced(5.0));
    d.Step(1.0);
    CHECK(d.hostWorld.remoteSkeleton == d.clientWorld.skeleton);
    CHECK(d.hostWorld.remoteSkeletons == 1); // not again while it is the same

    // A disguise with another skeleton.
    d.clientWorld.skeleton = { -1, 0, 1, 2, 0, 4 };
    d.Step(1.0);
    CHECK(d.hostWorld.remoteSkeleton == d.clientWorld.skeleton);
    CHECK(d.hostWorld.remoteSkeletons == 2);
}

TEST(Session_AlertsReachPeerBothWays) {
    Duo d(31);
    d.HostLoads(c_Miami, 0);
    d.ClientLoads(c_Miami, 0, 1.0f);
    d.Start();
    REQUIRE(d.StepUntilSynced(5.0));

    d.clientWorld.alerts = { { 0x77, 5 }, { 0x78, 3 } };
    d.hostWorld.alerts = { { 0x91, 8 } };
    d.Step(0.6);
    REQUIRE(d.hostWorld.peerAlerts.size() == 2);
    CHECK(d.hostWorld.peerAlerts[0].id == 0x77 && d.hostWorld.peerAlerts[0].tension == 5);
    REQUIRE(d.clientWorld.peerAlerts.size() == 1);
    CHECK(d.clientWorld.peerAlerts[0].tension == 8);

    // Calmed down there: the next set is empty, and so is ours of theirs.
    d.clientWorld.alerts.clear();
    d.Step(0.6);
    CHECK(d.hostWorld.peerAlerts.empty());
}

// Long run over a bad connection: everything must still converge.
TEST(Session_ChaosSoak) {
    Duo d(29);
    d.net->config = { 0.03, 0.25, 0.2, 0.05, false };
    d.HostLoads(c_Miami, 60);
    d.ClientLoads(c_Miami, 60, 1.0f);
    d.clientWorld.player.pos = { -500.f, 0.f, -500.f }; // away from every NPC
    d.Start();
    REQUIRE(d.StepUntilSynced(5.0));

    // Host and client each kill a batch of NPCs over a minute.
    for (int i = 0; i < 30; ++i) {
        d.Step(2.0);
        const uint64_t s_Id = 0x1000 + static_cast<uint64_t>(i * 2);

        if (i % 2 == 0)
            d.hostWorld.KillNpc(s_Id);
        else
            d.clientWorld.npcs[s_Id].flags &= ~NpcFlag_Alive;

        d.hostWorld.player.pos = { static_cast<float>(i), 0.f, 0.f };
    }

    d.Step(5.0);

    int s_Mismatched = 0;
    float s_WorstDrift = 0.f;

    for (const auto& [id, npc] : d.hostWorld.npcs) {
        const auto& s_Client = d.clientWorld.npcs[id];

        if (npc.Alive() != s_Client.Alive())
            ++s_Mismatched;
        else if (npc.Alive())
            s_WorstDrift = std::max(s_WorstDrift, Distance(npc.xf.pos, s_Client.xf.pos));
    }

    CHECK_MSG(s_Mismatched == 0, "%d NPCs disagree on alive/dead", s_Mismatched);
    // Every NPC is over 60 m from the client, so sent at a quarter of the rate (see the near test).
    CHECK_MSG(s_WorstDrift < 2.5f, "worst NPC drift %.2f m", s_WorstDrift);
    CHECK(Distance(d.clientWorld.remoteXf.pos, d.hostWorld.player.pos) < 0.05f);
    CHECK(d.host.Synced() && d.client.Synced());

    for (const auto& [id, n] : d.hostWorld.killCalls)
        CHECK_MSG(n == 1, "host killed %llx %d times", static_cast<unsigned long long>(id), n);

    for (const auto& [id, n] : d.clientWorld.killCalls)
        CHECK_MSG(n == 1, "client killed %llx %d times", static_cast<unsigned long long>(id), n);
}

// Same flow over real Winsock UDP sockets on 127.0.0.1.
TEST(Session_RealUdpLoopback) {
    std::string s_Error;
    auto s_HostSock = UdpSocket::Open(0, s_Error);
    REQUIRE(s_HostSock);
    const uint16_t s_Port = s_HostSock->LocalPort();

    auto s_ClientSock = UdpSocket::Open(0, s_Error);
    REQUIRE(s_ClientSock);

    Endpoint s_HostEp;
    REQUIRE(ResolveEndpoint("127.0.0.1:" + std::to_string(s_Port), kDefaultPort, s_HostEp, s_Error));
    CHECK(s_HostEp.ip == 0x7F000001 && s_HostEp.port == s_Port);

    FakeWorld s_HostWorld("host"), s_ClientWorld("client");
    Session s_Host(s_HostWorld, SessionConfig {}), s_Client(s_ClientWorld, SessionConfig {});

    s_HostWorld.LoadScene(c_Miami, 5, 0.f);
    s_ClientWorld.LoadScene(c_Miami, 5, 0.f);
    s_Host.Host(std::move(s_HostSock));
    s_Client.Join(std::move(s_ClientSock), s_HostEp, 0.0);

    bool s_Synced = false;
    for (double t = 0.0; t < 3.0 && !s_Synced; t += 1.0 / 60.0) {
        s_Host.Tick(t, 1.f / 60.f);
        s_Client.Tick(t, 1.f / 60.f);
        s_Synced = s_Host.Synced() && s_Client.Synced();
    }

    CHECK(s_Synced);

    s_HostWorld.player.pos = { 12.f, 3.f, -4.f };
    for (double t = 3.0; t < 4.0; t += 1.0 / 60.0) {
        s_Host.Tick(t, 1.f / 60.f);
        s_Client.Tick(t, 1.f / 60.f);
    }

    CHECK(s_ClientWorld.remoteShown && Distance(s_ClientWorld.remoteXf.pos, s_HostWorld.player.pos) < 0.01f);
}

TEST(Socket_ResolveRejectsBadInput) {
    Endpoint e;
    std::string err;
    CHECK(!ResolveEndpoint("", kDefaultPort, e, err));
    CHECK(!ResolveEndpoint("1.2.3.4:99999", kDefaultPort, e, err));
    CHECK(!ResolveEndpoint("1.2.3.4:abc", kDefaultPort, e, err));
    CHECK(ResolveEndpoint(" 10.0.0.5 ", kDefaultPort, e, err) && e.ip == 0x0A000005 && e.port == kDefaultPort);
    // Pasted from a chat, with a tab and a line end: was "Invalid port".
    CHECK(ResolveEndpoint("\t100.64.1.2:47050 \r\n", kDefaultPort, e, err) && e.ip == 0x64400102 && e.port == 47050);
    // IPv6: refused with a word about it, not as a port.
    CHECK(!ResolveEndpoint("fe80::1", kDefaultPort, e, err) && err.find("IPv6") != std::string::npos);
    CHECK(!ResolveEndpoint("[::1]:47047", kDefaultPort, e, err) && err.find("IPv6") != std::string::npos);
}

TEST(Socket_TailscaleAddressIsFromTheAdapters) {
    // Whatever this PC has: empty, or a 100.64.0.0/10 address (never a name lookup's leftovers).
    const std::string s_Address = LocalTailscaleAddress();

    if (!s_Address.empty()) {
        Endpoint e;
        std::string err;
        REQUIRE(ResolveEndpoint(s_Address, kDefaultPort, e, err));
        CHECK((e.ip & 0xFFC00000u) == 0x64400000u);
    }
}

TEST(Socket_SteamFriendAddresses) {
    Endpoint e;
    std::string err;
    CHECK(ResolveEndpoint("steam:12345678901234567", kDefaultPort, e, err) && e.IsSteam() && e.steamId == 12345678901234567ull && !e.IsRelay() && e.ip == 0);
    CHECK(ResolveEndpoint(" steam:12345678901234567\r\n", kDefaultPort, e, err) && e.steamId == 12345678901234567ull);
    CHECK(e.ToString() == "steam:12345678901234567");
    CHECK(!ResolveEndpoint("steam:123", kDefaultPort, e, err) && err.find("Steam") != std::string::npos);
    CHECK(!ResolveEndpoint("steam:1234567890123456x", kDefaultPort, e, err));
    CHECK(Endpoint::Steam(5) != Endpoint::Relay(5));
    CHECK(Endpoint::Steam(5) == Endpoint::Steam(5));
}

namespace {
    // A transport that records what it was given and hands out one datagram from a set endpoint.
    struct Recorder final : IDatagramSocket {
        int* sent;
        Endpoint from;
        bool pending = true;
        Recorder(int* p_Sent, Endpoint p_From) : sent(p_Sent), from(p_From) {}
        bool SendTo(const Endpoint&, const uint8_t*, size_t) override { ++*sent; return true; }
        int RecvFrom(Endpoint& p_From, uint8_t* p_Buffer, size_t) override {
            if (!pending) return -1;
            pending = false;
            p_From = from;
            p_Buffer[0] = 7;
            return 1;
        }
    };
}

TEST(Socket_MultiSocketRoutesThreeTransports) {
    int s_Udp = 0, s_Relay = 0, s_Steam = 0;
    MultiSocket s_Socket(std::make_unique<Recorder>(&s_Udp, Endpoint { 0x7F000001, 47047, 0, 0 }),
        std::make_unique<Recorder>(&s_Relay, Endpoint::Relay(1)), std::make_unique<Recorder>(&s_Steam, Endpoint::Steam(12345678901234567ull)));
    const uint8_t s_Byte = 1;
    CHECK(s_Socket.SendTo(Endpoint::Steam(9), &s_Byte, 1) && s_Steam == 1 && s_Udp == 0 && s_Relay == 0);
    CHECK(s_Socket.SendTo(Endpoint::Relay(2), &s_Byte, 1) && s_Relay == 1);
    CHECK(s_Socket.SendTo(Endpoint { 0x7F000001, 1, 0, 0 }, &s_Byte, 1) && s_Udp == 1);
    // All three transports are read, none starved.
    int s_Kinds = 0;
    for (int i = 0; i < 6; ++i) {
        Endpoint s_From;
        uint8_t s_Buffer[4];
        if (s_Socket.RecvFrom(s_From, s_Buffer, sizeof(s_Buffer)) == 1)
            s_Kinds |= s_From.IsSteam() ? 4 : s_From.IsRelay() ? 2 : 1;
    }
    CHECK(s_Kinds == 7);
    // Without a Steam transport, a Steam endpoint can't be sent to.
    MultiSocket s_NoSteam(std::make_unique<Recorder>(&s_Udp, Endpoint {}), nullptr);
    CHECK(!s_NoSteam.SendTo(Endpoint::Steam(9), &s_Byte, 1));
}

// The client walking round the host 10 m off: no NPC should change hands for it. With "whoever is
// nearer" every NPC the line between them swept over changed hands as they moved (a live session
// in Paris: puppets 1, 117, 24, 163, 212 from one ten seconds to the next).
TEST(Session_NpcsDontChangeHandsAsTheClientCirclesTheHost) {
    Duo d(41);
    d.HostLoads(c_Miami, 15);
    d.ClientLoads(c_Miami, 15, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1007);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 10.f, 0.f, 0.f };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(3.0);

    size_t s_Toggles = 0;
    std::set<uint64_t> s_Before(d.hostWorld.puppets.begin(), d.hostWorld.puppets.end());

    for (int i = 0; i < 80; ++i) {
        const float s_A = static_cast<float>(i) * 0.15f;
        d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 10.f * std::cos(s_A), 0.f, 10.f * std::sin(s_A) };
        d.Step(0.5);
        std::set<uint64_t> s_Now(d.hostWorld.puppets.begin(), d.hostWorld.puppets.end());
        for (uint64_t id : s_Now) s_Toggles += s_Before.count(id) ? 0 : 1;
        for (uint64_t id : s_Before) s_Toggles += s_Now.count(id) ? 0 : 1;
        s_Before = s_Now;
    }

    CHECK_MSG(s_Toggles <= 2, "%zu hand-overs while the client circled 10 m off", s_Toggles);
    CHECK_MSG(d.hostWorld.puppets.empty(), "%zu NPCs run by the client with the host right there", d.hostWorld.puppets.size());
}

// A puppet that only reads as dead in the client's game (nothing killed it there): the host's NPC,
// alive and well, stays alive. With the game's Kill event it is a kill, and the host's dies too.
TEST(Session_DeathIsToldOnlyByTheGameThatKilledIt) {
    Duo d(52);
    d.HostLoads(c_Miami, 3);
    d.ClientLoads(c_Miami, 3, 0.f);
    d.hostWorld.player.pos = FakeWorld::Center(0x1000);
    d.clientWorld.player.pos = d.hostWorld.player.pos + Vec3 { 1.f, 0.f, 0.f };
    d.Start();
    REQUIRE(d.StepUntilSynced(2.0));
    d.Step(2.0);
    REQUIRE(d.clientWorld.puppets.count(0x1001)); // the host runs it

    d.clientWorld.noKillEvent.insert(0x1001);
    d.clientWorld.npcs[0x1001].flags &= ~NpcFlag_Alive;
    d.Step(5.0);
    CHECK_MSG(d.hostWorld.npcs[0x1001].Alive(), "the host's NPC was killed for a puppet that only read as dead");
    CHECK(HasLogLine(d.clientWorld, "1001 reads as dead here, but the partner's game runs it"));

    // A real kill by the client's 47 (the game's Kill event): the host's dies too.
    d.clientWorld.npcs[0x1002].flags &= ~NpcFlag_Alive;
    d.Step(3.0);
    CHECK_MSG(!d.hostWorld.npcs[0x1002].Alive(), "the client's kill didn't reach the host");
}

// Shadow mode through the real session and a simulated network (docs/sync-design.md, step 1): once
// both games are together in the mission, the guest gets the host's values and finds them equal.
namespace {
struct SameMission final : IMissionWorld {
    std::vector<catalogue::BrickDigest> bricks;
    std::vector<MissionCatalogueEntry> entries;
    std::vector<state::Value> values;
    SameMission() {
        std::vector<catalogue::Entry> d;
        for (uint64_t k = 0; k < 500; ++k) {
            entries.push_back({ 0x7000 + k, 0, k % 3 == 0 ? state::Value::Kind::Bool : state::Value::Kind::Int });
            values.push_back(k % 3 == 0 ? state::Value::Bool(k % 2 != 0) : state::Value::Int(static_cast<int64_t>(k)));
            d.push_back({ 0x7000 + k, static_cast<uint8_t>(entries.back().kind) });
        }
        bricks.push_back({ 0xB21C, catalogue::Digest(d) });
    }
    bool MissionCatalogue(std::vector<catalogue::BrickDigest>& b, std::vector<MissionCatalogueEntry>& e) override { b = bricks; e = entries; return true; }
    bool ReadMissionValues(std::vector<state::Value>& v) override { v = values; return true; }
    ApplyOutcome ApplyMissionValue(size_t i, const state::Value& v, state::Value& back) override {
        if (i >= values.size())
            return ApplyOutcome::Gone;
        values[i] = v;
        back = v;
        return ApplyOutcome::Applied;
    }
};
}

TEST(Session_ShadowModeComparesTheMissionOnceInSync) {
    Duo d(4242);
    SameMission hostMission, clientMission;
    d.host.SetMissionWorld(&hostMission, {});
    MissionSync::Config c;
    c.shadow = true;
    d.client.SetMissionWorld(&clientMission, c);
    d.HostLoads(c_Miami, 4);
    d.Start();
    d.ClientLoads(c_Miami, 4, 0.3f);
    REQUIRE(d.StepUntilSynced(5.0));
    d.Step(6.0);
    REQUIRE(d.client.Mission());
    const auto s = d.client.Mission()->Summarize(d.t);
    CHECK(s.snapshotDone);
    CHECK(s.bricksSynced == 1);
    CHECK_MSG(s.equal == 500, "equal %zu, different %zu, not received %zu", s.equal, s.different, s.notReceived);
    CHECK(d.host.Mission()->Summarize(d.t).valuesSent == 500);

    // A change on the host arrives; the guest's copy follows, as its own wiring would.
    hostMission.values[7] = state::Value::Int(99);
    clientMission.values[7] = state::Value::Int(99);
    d.Step(2.0);
    CHECK(d.client.Mission()->Summarize(d.t).equal == 500);
}

// Full mode through real sessions over a lossy, reordering network with a cut (docs/sync-design.md,
// I10): while both games change values (the host by its own deeds, the guest by predictions of its
// own), and then once play stops, every key ends equal and none is contested.
TEST(Session_MissionSyncConvergesOverALossyNetwork) {
    uint64_t totalApplied = 0, totalRepairs = 0, dropped = 0;
    for (uint32_t seed = 1; seed <= 12; ++seed) {
        Duo d(seed * 7919u);
        d.net->config.loss = 0.2;
        d.net->config.maxLatency = 0.15;
        SameMission hostMission, clientMission;
        MissionSync::Config full;
        full.full = true;
        d.host.SetMissionWorld(&hostMission, full);
        d.client.SetMissionWorld(&clientMission, full);
        d.HostLoads(c_Miami, 4);
        d.Start();
        d.ClientLoads(c_Miami, 4, 0.3f);
        REQUIRE(d.StepUntilSynced(10.0));

        std::mt19937 rng(seed);
        const auto Pick = [&](size_t n) { return std::uniform_int_distribution<size_t>(0, n - 1)(rng); };
        uint64_t causes = 0; // changes that can each call for one apply in the guest's game
        const auto Change = [&](state::Value& v) {
            const state::Value was = v;
            v = v.kind == state::Value::Kind::Bool ? state::Value::Bool(Pick(2) != 0) : state::Value::Int(static_cast<int64_t>(Pick(3)));
            causes += v == was ? 0 : 1;
        };
        for (int step = 0; step < 60; ++step) {
            Change(hostMission.values[Pick(hostMission.values.size())]);
            if (Pick(3) == 0)
                Change(clientMission.values[Pick(clientMission.values.size())]);
            d.net->config.cut = step >= 25 && step < 35; // a two-second cut
            d.Step(0.2);
        }
        d.net->config.cut = false;
        d.Step(6.0);

        size_t differ = 0;
        for (size_t i = 0; i < hostMission.values.size(); ++i)
            differ += hostMission.values[i] != clientMission.values[i] ? 1 : 0;
        const auto s = d.client.Mission()->Summarize(d.t);
        CHECK_MSG(differ == 0 && s.contested == 0 && s.full, "seed %u: %zu keys differ, %zu contested, applied %llu, repaired %llu", seed, differ,
            s.contested, static_cast<unsigned long long>(s.applied), static_cast<unsigned long long>(s.repairs));
        // Nothing is applied that no change called for.
        CHECK_MSG(s.applied <= causes, "seed %u: %llu applied for %llu changes", seed, static_cast<unsigned long long>(s.applied),
            static_cast<unsigned long long>(causes));
        totalApplied += s.applied;
        totalRepairs += s.repairs;
        dropped += d.net->dropped;
    }
    std::printf("    12 runs: %llu values applied, %llu repaired, %llu datagrams lost\n", static_cast<unsigned long long>(totalApplied),
        static_cast<unsigned long long>(totalRepairs), static_cast<unsigned long long>(dropped));
    CHECK(totalApplied > 100 && totalRepairs > 0 && dropped > 0);
}

// The guest's 47 kills someone, and its script notes it at once. The host's copy can take a while to be put
// down (not activated yet): what the guest's game noted stands. The wait for it ends, and the host takes the note.
TEST(Session_AKillNotCarriedOutYetIsNotSaidToBeApplied) {
    for (const bool s_EverActive : { true, false }) {
        Duo d(4242);
        SameMission hostMission, clientMission;
        MissionSync::Config full;
        full.full = true;
        d.host.SetMissionWorld(&hostMission, full);
        d.client.SetMissionWorld(&clientMission, full);
        d.HostLoads(c_Miami, 4);
        d.Start();
        d.ClientLoads(c_Miami, 4, 0.3f);
        REQUIRE(d.StepUntilSynced(5.0));
        d.Step(34.0); // past the start of the run, in which nothing is offered
        constexpr uint64_t c_Npc = 0x1002;
        const auto s_Dead = state::Value::Bool(true); // key 0, false until then
        REQUIRE(clientMission.values[0] == state::Value::Bool(false));
        d.hostWorld.notActive.insert(c_Npc);
        d.clientWorld.npcs[c_Npc].flags &= ~NpcFlag_Alive;
        clientMission.values[0] = s_Dead;
        for (int i = 0; i < 12; ++i) {
            d.Step(0.5);
            CHECK_MSG(clientMission.values[0] == s_Dead, "taken back %.1f s after the kill", 0.5 * (i + 1));
        }
        REQUIRE(d.hostWorld.deathOutcomes[c_Npc] > 0); // it was asked for, and is still open
        if (s_EverActive) {
            d.hostWorld.notActive.clear();
            d.onStep = [&](double) {
                if (!d.hostWorld.npcs[c_Npc].Alive())
                    hostMission.values[0] = s_Dead;
            };
            d.Step(4.0);
            CHECK(clientMission.values[0] == s_Dead && d.client.Mission()->Summarize(d.t).applied == 0);
        }
        else {
            CHECK(hostMission.values[0] != s_Dead);
            d.Step(10.0);
            CHECK(clientMission.values[0] == s_Dead && hostMission.values[0] == s_Dead && d.client.Mission()->Summarize(d.t).applied == 0);
        }
    }
}

// Someone knocked out reads as dead for a second before the kill is told (deathConfirmDown), and the guest's
// script has noted it by then: until it is told, the host cannot have applied it.
TEST(Session_AKillNotToldYetIsNotTakenBack) {
    for (const double s_Latency : { 0.02, 0.06 })
        for (int s_Phase = 0; s_Phase < 10; ++s_Phase) { // against the checkpoints' half second
            Duo d(4242);
            d.net->config.minLatency = d.net->config.maxLatency = s_Latency;
            SameMission hostMission, clientMission;
            MissionSync::Config full;
            full.full = true;
            d.host.SetMissionWorld(&hostMission, full);
            d.client.SetMissionWorld(&clientMission, full);
            d.HostLoads(c_Miami, 4);
            d.Start();
            d.ClientLoads(c_Miami, 4, 0.3f);
            REQUIRE(d.StepUntilSynced(5.0));
            d.Step(3.0);
            constexpr uint64_t c_Npc = 0x1002;
            const auto s_Dead = state::Value::Bool(true); // key 0, false until then
            for (auto* w : { &d.hostWorld, &d.clientWorld })
                w->npcs[c_Npc].flags |= NpcFlag_Pacified;
            d.Step(2.0 + 0.05 * s_Phase);
            bool s_TakenBack = false, s_Noted = false;
            d.onStep = [&](double) {
                if (!d.hostWorld.npcs[c_Npc].Alive())
                    hostMission.values[0] = s_Dead;
                s_TakenBack |= s_Noted && clientMission.values[0] != s_Dead;
            };
            d.clientWorld.npcs[c_Npc].flags &= ~NpcFlag_Alive;
            clientMission.values[0] = s_Dead;
            s_Noted = true;
            d.Step(8.0);
            CHECK_MSG(!s_TakenBack && d.client.Mission()->Summarize(d.t).applied == 0, "latency %.2f, phase %d: taken back", s_Latency, s_Phase);
            CHECK(!d.hostWorld.npcs[c_Npc].Alive() && hostMission.values[0] == s_Dead);
        }
}

// What the guest noticed and has not told of yet is not offered as something the host may have missed: the message
// about it does that. The wait ends also where there is never a message, or nothing would be offered or repaired again.
TEST(Session_WhatIsNotToldYetIsNotOffered) {
    enum class How { LongTakedown, NeverSure, GoneFromTheList };
    for (const How s_How : { How::LongTakedown, How::NeverSure, How::GoneFromTheList }) {
        Duo d(4242);
        SameMission hostMission, clientMission;
        MissionSync::Config full;
        full.full = true;
        d.host.SetMissionWorld(&hostMission, full);
        d.client.SetMissionWorld(&clientMission, full);
        d.HostLoads(c_Miami, 1);
        d.Start();
        d.ClientLoads(c_Miami, 1, 0.f);
        REQUIRE(d.StepUntilSynced(5.0));
        d.Step(34.0, false); // past the start of the run, in which nothing is offered
        constexpr uint64_t c_Npc = 0x1000;
        const auto s_Set = state::Value::Bool(true); // keys 0 and 6, false until then
        const auto Offered = [&] { return d.client.Mission()->Summarize(d.t).offered; };
        if (s_How == How::LongTakedown) {
            d.clientWorld.pose.rotations.resize(2);
            d.clientWorld.victim = { c_Npc, d.clientWorld.npcs[c_Npc].xf, { std::vector<Quat>(24), {}, {} }, NpcFlag_Alive };
            d.clientWorld.victimTakedown = true;
            d.Step(1.0, false);
            d.clientWorld.victim.flags = 0;
        }
        else {
            d.clientWorld.noKillEvent.insert(c_Npc); // dead here, and nothing says that it was killed here
        }
        d.clientWorld.npcs[c_Npc].flags = 0;
        clientMission.values[0] = s_Set;
        d.Step(s_How == How::GoneFromTheList ? 1.0 : 5.5, false);
        CHECK_MSG(Offered() == 0, "case %d: offered before it was told", static_cast<int>(s_How));
        if (s_How == How::LongTakedown)
            d.clientWorld.victim = {};
        else if (s_How == How::GoneFromTheList)
            d.clientWorld.npcs.erase(c_Npc);
        d.Step(4.0, false);
        clientMission.values[6] = s_Set; // something else, later
        d.Step(6.0, false);
        CHECK_MSG(hostMission.values[6] == s_Set && clientMission.values[0] == s_Set && d.client.Mission()->Summarize(d.t).applied == 0,
            "case %d: %llu offered", static_cast<int>(s_How), static_cast<unsigned long long>(Offered()));
    }
}

// A takedown tells its outcome with the end of the pair, not with a message of its own, and the guest's script
// can note the death while the move still holds the body. The host's game may be slow to follow here too.
TEST(Session_ATakedownsDeathIsKeptUntilTheHostHasCarriedItOut) {
    for (const bool s_HostActive : { true, false })
        for (const bool s_NotedAtDeath : { true, false })
            for (int s_Phase = 0; s_Phase < 10; ++s_Phase) { // against the checkpoints' half second
                Duo d(4242);
                SameMission hostMission, clientMission;
                MissionSync::Config full;
                full.full = true;
                d.host.SetMissionWorld(&hostMission, full);
                d.client.SetMissionWorld(&clientMission, full);
                d.HostLoads(c_Miami, 1);
                d.Start();
                d.ClientLoads(c_Miami, 1, 0.f);
                REQUIRE(d.StepUntilSynced(5.0));
                d.Step(3.0 + 0.05 * s_Phase, false);
                constexpr uint64_t c_Npc = 0x1000;
                const auto s_Dead = state::Value::Bool(true); // key 0, false until then
                if (!s_HostActive)
                    d.hostWorld.notActive.insert(c_Npc);
                bool s_Noted = false, s_TakenBack = false;
                d.onStep = [&](double) {
                    if (!d.hostWorld.npcs[c_Npc].Alive())
                        hostMission.values[0] = s_Dead;
                    s_TakenBack |= s_Noted && clientMission.values[0] != s_Dead;
                };
                const auto Note = [&] { clientMission.values[0] = s_Dead; s_Noted = true; };

                d.clientWorld.pose.rotations.resize(2);
                d.clientWorld.victim = { c_Npc, d.clientWorld.npcs[c_Npc].xf, { std::vector<Quat>(24), {}, {} }, NpcFlag_Alive };
                d.clientWorld.victimTakedown = true;
                d.Step(1.0, false);
                d.clientWorld.npcs[c_Npc].flags = 0;
                d.clientWorld.victim.flags = 0;
                if (s_NotedAtDeath)
                    Note();
                d.Step(1.0, false);
                d.clientWorld.victim = {};
                if (!s_NotedAtDeath)
                    Note();
                d.Step(6.0, false);
                if (!s_HostActive) {
                    d.hostWorld.notActive.clear();
                    d.Step(3.0, false);
                }
                CHECK(!d.hostWorld.npcs[c_Npc].Alive() && clientMission.values[0] == s_Dead);
                CHECK_MSG(!s_TakenBack, "host's NPC active %d, noted at the %s, phase %d: taken back", s_HostActive, s_NotedAtDeath ? "death" : "end", s_Phase);
            }
}

// The apply test's replay (docs/sync-design.md): the test bot, as the host, plays a recording of a
// mission into a guest that loaded the same mission fresh. Over a lossy network the guest ends with
// the recording's last values, applying about one value per recorded change.
TEST(Session_AReplayedRecordingReachesTheGuest) {
    using recording::Recorder;
    std::vector<catalogue::BrickDigest> bricks;
    std::vector<MissionCatalogueEntry> entries;
    std::vector<catalogue::Entry> digest;
    std::vector<state::Value> first;
    for (uint64_t k = 0; k < 60; ++k) {
        const auto kind = k % 4 == 0 ? state::Value::Kind::Int : state::Value::Kind::Bool;
        entries.push_back({ 0x9000 + k, 0, kind });
        digest.push_back({ 0x9000 + k, static_cast<uint8_t>(kind) });
        first.push_back(kind == state::Value::Kind::Int ? state::Value::Int(0) : state::Value::Bool(false));
    }
    bricks.push_back({ 0xB21C, catalogue::Digest(digest) });

    // Recorded: every half second for 20 s, some keys change.
    Recorder rec;
    std::string text = rec.Begin(bricks, entries);
    std::vector<state::Value> values = first;
    std::mt19937 rng(3);
    for (int read = 0; read <= 40; ++read) {
        if (read > 0)
            for (int n = 0; n < 2; ++n) {
                const size_t k = std::uniform_int_distribution<size_t>(0, values.size() - 1)(rng);
                values[k] = values[k].kind == state::Value::Kind::Int ? state::Value::Int(values[k].i + 1) : state::Value::Bool(values[k].i == 0);
            }
        text += rec.Read(500.0 + read * 0.5, values);
    }
    std::istringstream in(text);
    recording::Recording parsed;
    std::string error;
    REQUIRE(recording::Parse(in, parsed, error));
    const uint64_t recordedChanges = rec.Changes() - entries.size();

    struct Guest final : IMissionWorld {
        std::vector<catalogue::BrickDigest> bricks;
        std::vector<MissionCatalogueEntry> entries;
        std::vector<state::Value> values;
        bool MissionCatalogue(std::vector<catalogue::BrickDigest>& b, std::vector<MissionCatalogueEntry>& e) override { b = bricks; e = entries; return true; }
        bool ReadMissionValues(std::vector<state::Value>& v) override { v = values; return true; }
        ApplyOutcome ApplyMissionValue(size_t i, const state::Value& v, state::Value& back) override { values[i] = v; back = v; return ApplyOutcome::Applied; }
    } guest;
    guest.bricks = bricks;
    guest.entries = entries;
    guest.values = first; // a fresh load of the same mission

    Duo d(4242);
    d.net->config.loss = 0.15;
    d.net->config.maxLatency = 0.12;
    recording::ReplayWorld replay;
    replay.Load(parsed);
    MissionSync::Config full;
    full.full = true;
    d.host.SetMissionWorld(&replay, full);
    d.client.SetMissionWorld(&guest, full);
    d.HostLoads(c_Miami, 4);
    d.Start();
    d.ClientLoads(c_Miami, 4, 0.3f);
    REQUIRE(d.StepUntilSynced(10.0));
    d.Step(3.0);
    CHECK(d.client.Mission()->Summarize(d.t).applied == 0); // the same as the fresh load: nothing to apply

    replay.Play(d.t);
    for (int i = 0; i < 260; ++i) { // 26 s
        replay.Advance(d.t);
        d.Step(0.1);
    }
    CHECK(replay.Played() == replay.Total());
    size_t differ = 0;
    for (size_t i = 0; i < values.size(); ++i)
        differ += values[i] == guest.values[i] ? 0 : 1;
    const auto s = d.client.Mission()->Summarize(d.t);
    CHECK_MSG(differ == 0 && s.contested == 0, "%zu differ, %zu contested", differ, s.contested);
    CHECK_MSG(s.applied > 0 && s.applied <= recordedChanges, "%llu applied for %llu recorded changes", static_cast<unsigned long long>(s.applied),
        static_cast<unsigned long long>(recordedChanges));
}

// Acts through real sessions over a lossy network with a cut: every act is answered once, an accepted
// one ran once on the host and once here, none runs on the host without an answer, and the values end
// equal, also those the acts wrote in both games.
TEST(Session_ActsAreAnsweredOnceOverALossyNetwork) {
    struct ActMission final : IMissionWorld {
        SameMission values;
        bool host = false;
        std::mt19937 rng { 1 };
        std::vector<MissionAct> held;
        std::map<uint64_t, int> performed, accepted, refused;
        bool MissionCatalogue(std::vector<catalogue::BrickDigest>& b, std::vector<MissionCatalogueEntry>& e) override { return values.MissionCatalogue(b, e); }
        bool ReadMissionValues(std::vector<state::Value>& v) override { return values.ReadMissionValues(v); }
        ApplyOutcome ApplyMissionValue(size_t i, const state::Value& v, state::Value& back) override { return values.ApplyMissionValue(i, v, back); }
        void TakeActs(std::vector<MissionAct>& a) override { a.swap(held); held.clear(); }
        void Write(const MissionAct& a) { values.values[1 + 3 * (a.key % 100)] = state::Value::Int(static_cast<int64_t>(a.bits)); }
        ActResult PerformAct(const MissionAct& a) override {
            const auto roll = std::uniform_int_distribution<int>(0, 9)(rng);
            if (roll == 0)
                return ActResult::Later;
            if (roll == 1)
                return ActResult::Impossible;
            ++performed[a.key];
            Write(a);
            return ActResult::Done;
        }
        void ResolveAct(const MissionAct& a, ActVerdict v) override {
            const bool ok = v == ActVerdict::Done;
            ++(ok ? accepted : refused)[a.key];
            if (ok)
                Write(a);
        }
    };
    uint64_t total = 0, dropped = 0;
    for (uint32_t seed = 1; seed <= 10; ++seed) {
        Duo d(seed * 104729u);
        d.net->config.loss = 0.2;
        d.net->config.maxLatency = 0.15;
        ActMission h, c;
        h.host = true;
        h.rng.seed(seed);
        MissionSync::Config on;
        on.full = on.acts = true;
        d.host.SetMissionWorld(&h, on);
        d.client.SetMissionWorld(&c, on);
        d.HostLoads(c_Miami, 4);
        d.Start();
        d.ClientLoads(c_Miami, 4, 0.3f);
        REQUIRE(d.StepUntilSynced(10.0));
        d.Step(1.0);
        std::mt19937 rng(seed);
        uint64_t next = 1;
        for (int step = 0; step < 50; ++step) {
            if (std::uniform_int_distribution<int>(0, 1)(rng))
                c.held.push_back({ next++, 7, 1, static_cast<uint32_t>(step + 1) });
            d.net->config.cut = step >= 20 && step < 30;
            d.Step(0.2);
        }
        d.net->config.cut = false;
        d.Step(8.0);
        const uint64_t asked = next - 1;
        size_t wrong = 0;
        for (uint64_t k = 1; k <= asked; ++k)
            wrong += c.accepted[k] + c.refused[k] != 1 || h.performed[k] != c.accepted[k];
        size_t differ = 0;
        for (size_t i = 0; i < h.values.values.size(); ++i)
            differ += h.values.values[i] != c.values.values[i];
        CHECK_MSG(wrong == 0 && differ == 0, "seed %u: %zu of %llu acts wrong, %zu values differ", seed, wrong, static_cast<unsigned long long>(asked), differ);
        total += asked;
        dropped += d.net->dropped;
    }
    std::printf("    10 runs: %llu acts, %llu datagrams lost\n", static_cast<unsigned long long>(total), static_cast<unsigned long long>(dropped));
    CHECK(total > 150 && dropped > 1000);
}

// However a session ends, both games get their mission back: the older way of sharing goes on, and an
// act nobody will answer is dropped. The next session starts from there, with the switches off or on.
TEST(Session_AnEndedSessionHandsTheMissionBack) {
    struct Mission final : IMissionWorld {
        SameMission values;
        bool actsTaken = false;
        size_t taken = 0;
        std::vector<MissionAct> held;
        int refused = 0;
        bool MissionCatalogue(std::vector<catalogue::BrickDigest>& b, std::vector<MissionCatalogueEntry>& e) override { return values.MissionCatalogue(b, e); }
        bool ReadMissionValues(std::vector<state::Value>& v) override { return values.ReadMissionValues(v); }
        ApplyOutcome ApplyMissionValue(size_t i, const state::Value& v, state::Value& back) override { return values.ApplyMissionValue(i, v, back); }
        void MissionSyncTakes(const std::vector<bool>& e, bool a) override {
            taken = static_cast<size_t>(std::count(e.begin(), e.end(), true));
            actsTaken = a;
        }
        void TakeActs(std::vector<MissionAct>& a) override { a.swap(held); held.clear(); }
        ActResult PerformAct(const MissionAct&) override { return ActResult::Later; }
        void ResolveAct(const MissionAct&, ActVerdict v) override { refused += v == ActVerdict::Ended; }
    };
    enum class End { GuestLeaves, HostLeaves, LinkLost, HostRemovesGuest };
    for (const End end : { End::GuestLeaves, End::HostLeaves, End::LinkLost, End::HostRemovesGuest }) {
        Duo d(77);
        Mission h, c;
        MissionSync::Config on;
        on.full = on.acts = true;
        d.host.SetMissionWorld(&h, on);
        d.client.SetMissionWorld(&c, on);
        d.HostLoads(c_Miami, 4);
        d.Start();
        d.ClientLoads(c_Miami, 4, 0.3f);
        REQUIRE(d.StepUntilSynced(10.0));
        d.Step(1.0);
        REQUIRE(h.taken > 0 && c.taken > 0 && h.actsTaken && c.actsTaken);
        c.held.push_back({ 1, 7, 1, 1 });
        d.Step(0.5);
        switch (end) {
        case End::GuestLeaves: d.client.Leave("bye", d.t); break;
        case End::HostLeaves: d.host.Leave("bye", d.t); break;
        case End::HostRemovesGuest: d.host.KickPeer("out", d.t); break;
        case End::LinkLost: d.net->config.cut = true; break;
        }
        d.Step(end == End::LinkLost ? 40.0 : 2.0);
        CHECK_MSG(c.taken == 0 && !c.actsTaken, "end %d: the guest keeps %zu values taken", static_cast<int>(end), c.taken);
        CHECK_MSG(h.taken == 0 && !h.actsTaken, "end %d: the host keeps %zu values taken", static_cast<int>(end), h.taken);
        CHECK_MSG(c.refused == 1, "end %d: the open act was dropped %d times", static_cast<int>(end), c.refused);
    }
}
