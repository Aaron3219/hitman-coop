#include "coop/Session.h"
#include "coop/NpcAuthority.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>

#include <Windows.h>
#include <bcrypt.h>

namespace coop {

namespace {
// Hunting, arresting or fighting (EGameTension 6 and up): after a 47, not just looking around.
constexpr uint8_t c_ChasingTension = 6;
constexpr size_t c_RememberedConnections = 32;
constexpr std::string_view c_VersionMismatch = "Different HITMAN Co-op versions:";
}


// NPCs that haven't moved are still resent this often, so a lost snapshot can't leave one stale forever.
static constexpr double c_NpcRefreshInterval = 2.0;
static constexpr float c_NpcMoveThreshold = 0.05f;
static constexpr float c_NpcTurnThreshold = 0.035f; // about 2 degrees
// A newcomer may take the place of a partner silent this long (they are likely the same player
// reconnecting, whose old address the host still holds).
static constexpr double c_ReplaceSilence = 2.5;
// A frame gap this long is our own stall: the partner isn't timed out for what we didn't read.
static constexpr double c_StallGap = 1.5;
static constexpr double c_PoseHold = 1.5; // a puppet keeps its last pose this long without a new one
// A client frame stall can delay the next story claim by more than its wire
// lifetime. Keep a lapsed story claim for a short grace before proximity can
// hand the actor away, so the queued claim does not bounce it back a frame later.
static constexpr double c_StoryClaimGrace = 2.0;

// Tools (the connection test, the bot) send no game version, so they never trigger the warning.
static bool VersionsDiffer(const std::string& p_A, const std::string& p_B) {
    return !p_A.empty() && !p_B.empty() && p_A != p_B;
}

const char* SessionStateName(SessionState p_State) {
    switch (p_State) {
        case SessionState::Idle: return "Idle";
        case SessionState::Listening: return "Hosting, waiting for a friend";
        case SessionState::Connecting: return "Connecting";
        case SessionState::Connected: return "Connected";
        case SessionState::Failed: return "Failed";
        default: return "Unknown";
    }
}

Session::Session(IGameWorld& p_World, SessionConfig p_Config) :
    m_World(p_World),
    m_Config(std::move(p_Config)),
    m_RemoteAvatar(m_Config.interpolationDelay),
    m_RemotePose(m_Config.interpolationDelay, 16),
    m_VictimMotion(m_Config.interpolationDelay, 16) {}

void Session::ResetVictim(const char* p_Why) {
    if (m_VictimShown)
        m_World.ReleaseRemoteVictim();

    if (m_VictimId && p_Why) {
        const auto& s = m_VictimInStats;
        Log(LogLevel::Info, "victim", "partner's pair %u with %016llx let go here (%s) after %.2f s: %u frames, %u played, %u not held, %u dropped, %zu bones",
            m_VictimPair, static_cast<unsigned long long>(m_VictimId), p_Why, m_TickNow - s.began, s.frames, s.shown, s.notHeld, s.dropped,
            s.bones);
    }

    m_VictimShown = false;
    m_VictimId = 0;
    m_VictimEndMs.reset();
    m_VictimOutcome = PairOutcome::None;
    m_VictimMotion.Clear();
}

void Session::ResetVictimStream() {
    ResetVictim();
    m_VictimIn.Reset();
    if (m_PairOut.Id())
        m_World.HoldLocalPair(0);
    m_PairOut.Reset();
    m_PairOutWaits = false;
}

void Session::Puppet::PushMotion(double p_Now, uint32_t p_TimeMs, NpcMotion p_Motion) {
    if (p_Motion.root)
        rootMissingSinceMs.reset();
    else if (latest.root && Distance(p_Motion.xf.pos, latest.xf.pos) < 6.f) {
        if (!rootMissingSinceMs)
            rootMissingSinceMs = p_TimeMs;
        if (p_TimeMs - *rootMissingSinceMs <= 500) {
            p_Motion.root = latest.root;
            p_Motion.root->pos = p_Motion.xf.pos + (latest.root->pos - latest.xf.pos);
        }
    }
    latest = p_Motion;
    motion.Push(p_Now, p_TimeMs, latest);
    motionTimeMs = p_TimeMs;
    hasMotionTime = present = true;
}

Session::~Session() = default;

void Session::Host(std::unique_ptr<IDatagramSocket> p_Socket) {
    m_Socket = std::move(p_Socket);
    m_Conn.reset();
    m_LegacyProbe.reset();
    m_RetiredConnectionIds.clear();
    m_Role = SessionRole::Host;
    m_State = SessionState::Listening;
    m_Message = "Hosting. Waiting for a friend to join.";
    m_PeerHandshaken = false;
    m_PeerReadyEpoch = 0;

    // The host may already be in a mission when it starts hosting.
    m_LocalInScene = m_World.IsInScene();

    if (m_LocalInScene && ++m_Epoch == 0)
        ++m_Epoch;

    Log(LogLevel::Info, "net", "hosting (mod %s, protocol %u, game %s, %s)", m_Config.modVersion.c_str(), kProtocolVersion,
        m_Config.gameVersion.c_str(), m_LocalInScene ? "already in a mission" : "not in a mission yet");
}

void Session::Join(std::unique_ptr<IDatagramSocket> p_Socket, const Endpoint& p_Host, double p_Now) {
    uint64_t s_ConnectionId = 0;
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&s_ConnectionId), sizeof(s_ConnectionId), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0 ||
        s_ConnectionId == 0) {
        Fail("Could not start the connection.");
        return;
    }

    m_Socket = std::move(p_Socket);
    m_Conn = std::make_unique<Connection>(p_Host, s_ConnectionId);
    m_LegacyProbe = std::make_unique<Connection>(p_Host);
    m_Role = SessionRole::Client;
    m_State = SessionState::Connecting;
    m_Message = "Connecting to " + p_Host.ToString() + "...";
    m_ConnectStart = p_Now;
    m_LostConnection = false;
    m_PeerStateAt = -1.0;
    m_PeerBusyUntil = 0.0;
    m_Epoch = 0;
    m_HostScene = {};
    m_LocalReadyEpoch = 0;
    m_LocalInScene = m_World.IsInScene();

    Log(LogLevel::Info, "net", "joining %s %s (mod %s, protocol %u, game %s)", p_Host.IsSteam() ? "through Steam," : p_Host.IsRelay() ? "through the co-op server," : "directly,",
        p_Host.ToString().c_str(), m_Config.modVersion.c_str(), kProtocolVersion, m_Config.gameVersion.c_str());

    MsgHello s_Hello;
    s_Hello.modVersion = m_Config.modVersion;
    s_Hello.gameVersion = m_Config.gameVersion;
    s_Hello.playerName = m_Config.playerName;
    s_Hello.reconnectKey = m_Config.reconnectKey;
    m_Conn->SendReliable(MsgType::Hello, Encode(s_Hello));

    // The original Hello layout lets older builds return their version mismatch message.
    s_Hello.reconnectKey.clear();
    m_LegacyProbe->SendReliable(MsgType::Hello, Encode(s_Hello));
    FlushTo(p_Now);
}

void Session::Leave(const std::string& p_Reason, double p_Now) {
    Log(LogLevel::Info, "net", "leaving: %s%s", p_Reason.c_str(), LinkSummary().c_str());

    if (m_Conn) {
        MsgReject s_Bye { p_Reason };
        m_Conn->SendReliable(MsgType::Disconnect, Encode(s_Bye));
        FlushTo(p_Now);
    }

    ResetSceneState();
    m_Conn.reset();
    m_LegacyProbe.reset();
    m_Socket.reset();
    m_Role = SessionRole::None;
    m_State = SessionState::Idle;
    m_Message = p_Reason;
    m_LostConnection = false;
    m_PeerStateAt = -1.0;
    m_PeerName.clear();
    m_PeerReconnectKey.clear();
    m_PeerGameVersion.clear();
    m_PeerHandshaken = false;
    m_Epoch = 0;
    m_HostScene = {};
    m_PeerReadyEpoch = 0;
    m_LocalReadyEpoch = 0;
}

void Session::KickPeer(const std::string& p_Reason, double p_Now) {
    if (m_Role != SessionRole::Host || !m_Conn || !m_PeerHandshaken)
        return;

    const std::string s_Name = m_PeerName;
    m_Conn->SendReliable(MsgType::Disconnect, Encode(MsgReject { p_Reason }));
    FlushTo(p_Now);
    DropPeer("You removed " + s_Name + ".");
}

void Session::Fail(const std::string& p_Reason) {
    Log(LogLevel::Warn, "net", "session ended: %s%s", p_Reason.c_str(), LinkSummary().c_str());
    ResetSceneState();
    m_Conn.reset();
    m_LegacyProbe.reset();
    m_Socket.reset();
    m_Role = SessionRole::None;
    m_State = SessionState::Failed;
    m_Message = p_Reason;
    m_PeerStateAt = -1.0;
    m_PeerHandshaken = false;
    m_World.Notify(p_Reason);
}

void Session::DropPeer(const std::string& p_Reason) {
    Log(LogLevel::Info, "net", "partner gone: %s%s", p_Reason.c_str(), LinkSummary().c_str());
    ResetSceneState();
    m_PeerScene = {};

    // A delayed Hello from a connection we already accepted cannot start another session.
    if (m_Conn) {
        if (m_RetiredConnectionIds.size() == c_RememberedConnections)
            m_RetiredConnectionIds.pop_front();

        m_RetiredConnectionIds.push_back(m_Conn->Id());
    }

    m_Conn.reset();
    m_State = SessionState::Listening;
    m_Message = p_Reason + " Waiting for a friend to join.";
    m_PeerStateAt = -1.0;
    m_PeerBusyUntil = 0.0;
    m_PeerName.clear();
    m_PeerReconnectKey.clear();
    m_PeerGameVersion.clear();
    m_PeerHandshaken = false;
    m_PeerReadyEpoch = 0;
    m_World.Notify(p_Reason);
}

void Session::ResetSceneState() {
    if (m_WasSynced)
        OnSyncChanged(false);

    m_WasSynced = false;
    m_RemoteAvatar.Clear();
    m_LastRemoteAvatarMs.reset();
    m_LastAvatarRootMs.reset();
    m_RemotePlaybackTime.reset();
    m_RemotePose.Clear();
    ResetVictimStream();
    m_HostNpcAlive.clear();
    m_DeadSince.clear();
    m_HostNpcs.clear();
    m_HostDead.clear();
    m_NpcOutcomes.clear();
    m_ClientNpcAlive.clear();
    m_KillRequested.clear();
    m_KillApplied.clear();
    m_NpcSent.clear();
    m_KnownDown.clear();
    m_PoseSent.clear();
    m_NpcCacheValid = false;
    m_ToldAboutMismatch = false;
}

void Session::OnLocalSceneLoaded() {
    ResetSceneState();
    m_LocalInScene = true;

    if (m_Role == SessionRole::Host) {
        ++m_Epoch;

        if (m_Epoch == 0)
            ++m_Epoch;

        SendSceneInfo();

        if (!m_PeerScene.Empty() && !m_PeerScene.SameLocationAs(m_World.CurrentScene())) {
            m_World.Notify(m_PeerName + " is in " + LocationDisplayName(m_PeerScene.Location()) +
                ", a different location. Pick a location you both own.");
        }
    }
    else if (m_Role == SessionRole::Client) {
        m_LocalReadyEpoch = 0;
    }

    // Our load is done: the partner stops waiting.
    if (m_Conn && m_State == SessionState::Connected)
        m_Conn->SendReliable(MsgType::Busy, Encode(MsgBusy { 0 }));
}

void Session::OnLocalSceneUnloaded() {
    ResetSceneState();
    m_LocalInScene = false;

    if (m_Role == SessionRole::Host) {
        SendSceneInfo();
    }
    else if (m_Role == SessionRole::Client) {
        if (m_LocalReadyEpoch != 0) {
            SendSceneReady(0);
            m_LocalReadyEpoch = 0;
        }

        SendClientScene(); // back in the menus
    }
}

void Session::SendMissionEvent(const std::string& p_Name, const std::string& p_Json) {
    if (m_State != SessionState::Connected || !m_Conn)
        return;

    MsgMissionEvent s_Event { p_Name, p_Json.size() > kMaxEventJson ? p_Json.substr(0, kMaxEventJson) : p_Json };
    m_Conn->SendReliable(MsgType::MissionEvent, Encode(s_Event));
}

void Session::SendWorldEvent(const std::string& p_Name, const std::string& p_Data) {
    if (IsSynced() && m_Conn && p_Data.size() <= kMaxEventJson)
        m_Conn->SendReliable(MsgType::MissionEvent, Encode(MsgMissionEvent { p_Name, p_Data, m_Epoch }));
}

void Session::InvestigateNpc(uint64_t p_Id, double p_Now, double p_Seconds) {
    if (!p_Id || !IsSynced() || !m_Conn || !std::isfinite(p_Seconds))
        return;
    const double s_For = std::clamp(p_Seconds, 0.5, 120.0);
    auto& s_Until = m_Investigating[p_Id];
    if (s_Until > p_Now && s_Until + 1.0 >= p_Now + s_For)
        return;
    s_Until = p_Now + s_For;
    if (m_Role == SessionRole::Client)
        m_Conn->SendReliable(MsgType::NpcClaim, Encode(MsgNpcClaim { m_Epoch, p_Id,
            static_cast<uint16_t>(s_For * 10.0), NpcClaim_Investigation }));
    else
        m_NextOwnerCheck = std::min(m_NextOwnerCheck, p_Now);
}

void Session::ClaimNpc(uint64_t p_Id, double p_Now, double p_Seconds, const char* p_Why) {
    if (p_Id == 0 || !IsSynced() || !m_Conn)
        return;

    p_Seconds = std::clamp(p_Seconds, 0.5, 120.0);
    const bool s_New = !Claimed(p_Id);
    double& s_Until = m_ClaimedUntil[p_Id];
    s_Until = std::max(s_Until, p_Now + p_Seconds);
    const bool s_Theirs = OwnerOf(p_Id) != MyOwner();

    // Client: the host hears of a new claim, and of one kept going before what it knows runs out.
    if (m_Role == SessionRole::Client) {
        double& s_Told = m_ClaimToldUntil[p_Id];

        if (s_New || s_Told < p_Now + 1.5 || s_Until > s_Told + 5.0) {
            const double s_For = std::clamp(s_Until - p_Now, 0.5, 120.0);
            m_Conn->SendReliable(MsgType::NpcClaim, Encode(MsgNpcClaim { m_Epoch, p_Id, static_cast<uint16_t>(s_For * 10.0) }));
            s_Told = s_Until;
        }
    }

    if (!s_New)
        return;

    ++m_LogCount.claims;
    Log(LogLevel::Debug, "npc", "%016llx %s%s (ours for %.0f s)", static_cast<unsigned long long>(p_Id), p_Why ? p_Why : "claimed",
        s_Theirs ? ": ours to run from now" : "", p_Seconds);

    // A puppet here: its own AI back at once, before the hit's reaction is decided.
    if (m_Puppeted.count(p_Id))
        ReconcilePuppets();

    // Host: the owners are looked at now, so the client's game hears straight away that this NPC
    // is ours (both games ran it until the next look).
    if (m_Role == SessionRole::Host && s_Theirs)
        m_NextOwnerCheck = std::min(m_NextOwnerCheck, p_Now);

    // Old claims go (a long fight keeps renewing its own).
    std::erase_if(m_ClaimedUntil, [&](const auto& p_Claim) { return p_Claim.second < p_Now - 10.0; });
    std::erase_if(m_ClaimToldUntil, [&](const auto& p_Claim) { return p_Claim.second < p_Now - 10.0; });
}

void Session::SendChat(const std::string& p_Text, bool p_Quick) {
    if (m_State != SessionState::Connected || !m_Conn || p_Text.empty())
        return;

    m_Conn->SendReliable(MsgType::Chat, Encode(MsgChat { static_cast<uint8_t>(p_Quick ? 1 : 0), p_Text.substr(0, kMaxChatLen) }));
}

void Session::SendMark(uint64_t p_Id, const Vec3& p_Pos, uint8_t p_Kind) {
    if (IsSynced())
        m_Conn->SendReliable(MsgType::Mark, Encode(MsgMark { m_Epoch, p_Id, p_Pos, p_Kind }));
}

void Session::NotifyBusy(double p_Now, uint16_t p_Seconds, uint8_t p_Stage, const std::string& p_Scene) {
    if (m_State != SessionState::Connected || !m_Conn)
        return;

    MsgBusy s_Busy { p_Seconds, p_Seconds == 0 ? static_cast<uint8_t>(LoadStage_None) : p_Stage, p_Seconds == 0 ? std::string() : p_Scene.substr(0, 256) };
    m_Conn->SendReliable(MsgType::Busy, Encode(s_Busy));
    FlushTo(p_Now); // now: the stall may come before the next tick
}

bool Session::Admit(RateGate& p_Gate, double p_Now, double p_PerSecond, double p_Burst) {
    if (p_Gate.Take(p_Now, p_PerSecond, p_Burst))
        return true;

    ++m_FloodDropped;

    if (p_Now - m_FloodToldAt > 30.0) {
        m_FloodToldAt = p_Now;
        m_World.Notify("Too many messages from " + (m_PeerName.empty() ? std::string("your partner") : m_PeerName) +
            " at once: some were left out.");
    }

    return false;
}

void Session::UpdatePlayerState(double p_Now) {
    if (!m_Conn)
        return;

    // Twice a second, and soon after a change (unreliable: a lost one is replaced by the next).
    const bool s_Changed = !(m_LocalState == m_LocalStateSent);

    if (p_Now < m_NextStateSend && !(s_Changed && p_Now - m_LastStateSend > 0.15))
        return;

    m_Conn->SendUnreliable(MsgType::PlayerState, Encode(m_LocalState));
    m_LocalStateSent = m_LocalState;
    m_LastStateSend = p_Now;
    m_NextStateSend = p_Now + 0.5;
}

bool Session::GetHostScene(SceneDesc& p_Out) const {
    if (m_Role != SessionRole::Client || m_State != SessionState::Connected || m_HostScene.Empty())
        return false;

    p_Out = m_HostScene;
    return true;
}

void Session::GetHostNpcs(std::vector<NpcState>& p_Out) const {
    for (const auto& [s_Id, s_Npc] : m_HostNpcs) {
        NpcState s_State = s_Npc;

        if (m_HostDead.count(s_Id))
            s_State.flags &= ~NpcFlag_Alive;

        p_Out.push_back(s_State);
    }
}

bool Session::RedirectFor(const SceneDesc& p_Loading, SceneDesc& p_Out) const {
    SceneDesc s_Host;

    if (!GetHostScene(s_Host) || s_Host.SameAs(p_Loading) || !s_Host.SameLocationAs(p_Loading))
        return false;

    p_Out = s_Host;
    return true;
}

SessionStatus Session::Status() const {
    SessionStatus s_Status;
    s_Status.role = m_Role;
    s_Status.state = m_State;
    s_Status.message = m_Message;
    s_Status.peerName = m_PeerName;
    s_Status.peerGameVersion = m_PeerGameVersion;
    s_Status.peerModVersion = m_PeerModVersion;
    s_Status.synced = IsSynced();
    s_Status.epoch = m_Epoch;
    s_Status.hostScene = m_Role == SessionRole::Client ? m_HostScene : SceneDesc {};
    s_Status.peerScene = m_Role == SessionRole::Host ? m_PeerScene : SceneDesc {};
    s_Status.npcsTracked = m_Role == SessionRole::Host ? m_HostNpcAlive.size() : m_HostNpcs.size();
    s_Status.posesReceived = m_PosesReceived;

    if (m_Conn) {
        s_Status.stats = m_Conn->Stats();
        s_Status.peerAddress = m_Conn->Remote().ToString();
    }

    s_Status.npcsPuppeted = m_Puppeted.size();
    s_Status.ownerCheck = m_OwnerCheck;
    s_Status.npcCheck = m_LastCheck;

    for (const auto& [s_Id, s_Owner] : m_NpcOwner)
        s_Status.npcsOwnedByClient += s_Owner.owner == NpcOwner_Client ? 1 : 0;

    s_Status.peerBusy = m_PeerBusyUntil > m_LastTick;
    s_Status.peerPaused = m_PartnerPaused;
    s_Status.congested = m_Congested;
    s_Status.lostConnection = m_LostConnection;
    s_Status.playbackDelayMs = m_RemoteAvatar.Delay() * 1000.0;
    s_Status.sendKbps = m_SendKbps;

    if (s_Status.peerBusy) {
        s_Status.peerBusyStage = m_PeerBusyStage;
        s_Status.peerBusyScene = m_PeerBusyScene;
    }

    s_Status.peerStateKnown = m_State == SessionState::Connected && m_PeerStateAt >= 0.0 && m_LastTick - m_PeerStateAt < 3.0;

    if (s_Status.peerStateKnown)
        s_Status.peerState = m_PeerState;

    if (m_Conn && m_State == SessionState::Connected && m_Conn->HasReceived())
        s_Status.peerSilence = std::max(0.0, m_LastTick - m_Conn->LastReceiveTime());

    s_Status.floodDropped = m_FloodDropped;
    return s_Status;
}

bool Session::IsSynced() const {
    if (m_State != SessionState::Connected || !m_LocalInScene || m_Epoch == 0 || !m_World.IsInScene())
        return false;

    if (m_Role == SessionRole::Host)
        return m_PeerReadyEpoch == m_Epoch;

    return !m_HostScene.Empty() && m_LocalReadyEpoch == m_Epoch;
}

uint32_t Session::SyncedEpoch() const {
    return IsSynced() ? m_Epoch : 0;
}

void Session::Tick(double p_Now, float p_Dt) {
    if (m_Role == SessionRole::None)
        return;

    m_TickNow = p_Now;

    // A long gap since the last tick is our own stall (a load): what the partner sent meanwhile is
    // only being read now, so their silence isn't counted until it has been.
    if (m_LastTick >= 0.0 && p_Now - m_LastTick > c_StallGap)
        m_StallGraceUntil = p_Now + 3.0;

    m_LastTick = p_Now;
    m_NpcCacheValid = false;
    ReceivePackets(p_Now);

    if (m_Role == SessionRole::None)
        return;

    if (m_Role == SessionRole::Client && m_State == SessionState::Connecting &&
        p_Now - m_ConnectStart > m_Config.connectTimeout) {
        if (m_Conn && m_Conn->Remote().IsSteam())
            Fail("No answer from your friend through Steam. Check that their game is still hosting, and that they have this HITMAN Co-op version too.");
        else if (m_Conn && m_Conn->Remote().IsRelay())
            Fail("No answer from the host through the co-op server. Check the join code, and that the host's game is still hosting.");
        else
            Fail("No answer from the host. Check the address, and that the host forwarded UDP port " +
                std::to_string(m_Conn ? m_Conn->Remote().port : kDefaultPort) + " or that you share a VPN like Tailscale.");

        m_LostConnection = true; // no answer, not a refusal: worth another try if this host was reachable before
        return;
    }

    if (m_Conn) {
        const double s_Silence = p_Now - m_Conn->LastReceiveTime();

        if (m_Conn->Overflowed()) {
            if (m_Role == SessionRole::Host)
                DropPeer("Connection to your friend was overloaded.");
            else {
                Fail("Connection to the host was overloaded.");
                m_LostConnection = true;
            }

            return;
        }
        else if (m_State == SessionState::Connected && m_Conn->HasReceived() &&
            s_Silence > m_Config.timeout && p_Now >= m_StallGraceUntil && p_Now >= m_PeerBusyUntil) {
            if (m_Role == SessionRole::Host)
                DropPeer(m_PeerName + " timed out.");
            else {
                Fail("Lost connection to the host.");
                m_LostConnection = true;
            }

            return;
        }
    }

    if (m_State == SessionState::Connected) {
        LogStats(p_Now);
        UpdateLink(p_Now);
        UpdatePlayerState(p_Now);
        UpdateScene();
        UpdateOutfit();
        UpdateSkeleton(p_Now);
        UpdateAvatar(p_Now);
        UpdateNpcOutcomes(p_Now);
        UpdateBodies(p_Now);
        UpdateItems();
        UpdateAlerts(p_Now);
        UpdateSharedNpcs(p_Now);
        SendNpcCheck(p_Now);
        UpdatePause();

        // Walking every actor in the level is the most expensive thing the mod does, so it runs at
        // npcScanRate instead of every frame. The client's blend uses the time since the last scan.
        m_NpcScanDt += p_Dt;

        if (p_Now >= m_NextNpcScan) {
            m_NextNpcScan = std::max(m_NextNpcScan + 1.0 / m_Config.npcScanRate, p_Now);

            if (m_Role == SessionRole::Host)
                UpdateNpcsHost(p_Now);
            else
                UpdateNpcsClient(std::min(m_NpcScanDt, 0.25f));

            m_NpcScanDt = 0.f;
        }
    }

    FlushTo(p_Now);
}

void Session::FlushTo(double p_Now) {
    if (!m_Conn || !m_Socket)
        return;

    m_OutScratch.clear();
    m_Conn->Flush(p_Now, m_OutScratch);

    if (m_LegacyProbe)
        m_LegacyProbe->Flush(p_Now, m_OutScratch);

    for (const auto& s_Datagram : m_OutScratch)
        m_Socket->SendTo(m_Conn->Remote(), s_Datagram.data(), s_Datagram.size());
}

void Session::ReceivePackets(double p_Now) {
    uint8_t s_Buffer[2048];
    Endpoint s_From;

    for (int s_Guard = 0; s_Guard < 512 && m_Socket; ++s_Guard) {
        const int s_Size = m_Socket->RecvFrom(s_From, s_Buffer, sizeof(s_Buffer));

        if (s_Size < 0)
            break;

        const size_t s_Length = static_cast<size_t>(s_Size);
        const auto s_ConnectionId = Connection::PacketId(s_Buffer, s_Length);
        if (!s_ConnectionId)
            continue;

        const bool s_FromPeer = m_Conn && s_From == m_Conn->Remote();
        const bool s_Ours = s_FromPeer && *s_ConnectionId != 0 && m_Conn->Receive(s_Buffer, s_Length, p_Now);

        if (!s_Ours && m_Role == SessionRole::Client) {
            if (s_FromPeer && *s_ConnectionId == 0 && m_LegacyProbe && m_LegacyProbe->Receive(s_Buffer, s_Length, p_Now)) {
                Message s_Msg;
                while (m_LegacyProbe && m_LegacyProbe->PopMessage(s_Msg)) {
                    MsgReject s_Reject;
                    if (s_Msg.type == MsgType::Reject && Decode(s_Msg.payload, s_Reject) && s_Reject.reason.starts_with(c_VersionMismatch))
                        Fail("The host refused the connection: " + s_Reject.reason);
                }
            }

            continue;
        }

        if (!s_Ours) {
            if (std::ranges::find(m_RetiredConnectionIds, *s_ConnectionId) != m_RetiredConnectionIds.end())
                continue;

            Connection s_Offer(s_From, *s_ConnectionId);
            Message s_Handshake;
            MsgHello s_Hello;

            if (!s_Offer.Receive(s_Buffer, s_Length, p_Now) ||
                !s_Offer.PopMessage(s_Handshake) || s_Handshake.type != MsgType::Hello || !Decode(s_Handshake.payload, s_Hello))
                continue;

            if (*s_ConnectionId == 0 && s_Hello.protocol == kProtocolVersion)
                continue; // the joining game's compatibility probe

            if (const std::string s_Reason = HelloRejection(s_Hello); !s_Reason.empty()) {
                Log(LogLevel::Warn, "net", "refused '%s' (mod %s, protocol %u, game %s): %s", s_Hello.playerName.c_str(),
                    s_Hello.modVersion.c_str(), s_Hello.protocol, s_Hello.gameVersion.c_str(), s_Reason.c_str());
                RejectStranger(s_Offer, s_Reason, p_Now);
                continue;
            }

            if (m_Conn) {
                const double s_QuietFor = p_Now - m_Conn->LastReceiveTime();
                const bool s_Silent = s_QuietFor > c_ReplaceSilence;
                const bool s_Busy = p_Now < m_PeerBusyUntil;
                const bool s_PartnerBack = m_PeerHandshaken && IsReturningPartner(s_Hello, s_From);

                if (s_Silent && (!s_Busy || s_PartnerBack)) {
                    if (s_Busy)
                        Log(LogLevel::Info, "net", "'%s' is back from %s (silent %.0f s while their game loaded): taking them back",
                            m_PeerName.c_str(), s_From.ToString().c_str(), s_QuietFor);

                    DropPeer((m_PeerName.empty() ? std::string("Your friend") : m_PeerName) + " lost connection.");
                }
                else if (s_PartnerBack || s_From == m_Conn->Remote()) {
                    // Wait for a brief silence before replacing a connection. A returning partner
                    // retries this Hello even if restarting changed their port or relay peer ID.
                    continue;
                }
                else {
                    RejectStranger(s_Offer, "This session already has two players.", p_Now);
                    continue;
                }
            }

            m_Conn = std::make_unique<Connection>(std::move(s_Offer));
            HandleHello(s_Hello, p_Now);
        }

        Message s_Msg;

        while (m_Conn && m_Conn->PopMessage(s_Msg))
            HandleMessage(s_Msg, p_Now);
    }
}

void Session::RejectStranger(Connection& p_Offer, const std::string& p_Reason, double p_Now) {
    p_Offer.SendReliable(MsgType::Reject, Encode(MsgReject { p_Reason }));

    std::vector<std::vector<uint8_t>> s_Out;
    p_Offer.Flush(p_Now, s_Out);

    for (const auto& s_Datagram : s_Out)
        m_Socket->SendTo(p_Offer.Remote(), s_Datagram.data(), s_Datagram.size());
}

void Session::HandleMessage(const Message& p_Msg, double p_Now) {
    if (m_Role == SessionRole::Client && m_State == SessionState::Connecting && p_Msg.type != MsgType::Welcome &&
        p_Msg.type != MsgType::Reject)
        return;

    // Overtaken on the way: only streams that carry their own time (each value is placed on the
    // sender's timeline, older ones than held are dropped there) take it. A player's state or the
    // alerts would go back to what they were.
    if (p_Msg.late && p_Msg.type != MsgType::NpcSnapshot && p_Msg.type != MsgType::NpcPose && p_Msg.type != MsgType::Pose &&
        p_Msg.type != MsgType::AvatarState && p_Msg.type != MsgType::VictimPose && p_Msg.type != MsgType::NpcCheck && p_Msg.type != MsgType::Body)
        return;

    switch (p_Msg.type) {
        case MsgType::Welcome: {
            MsgWelcome s_Welcome;

            if (m_Role != SessionRole::Client || m_State != SessionState::Connecting || !Decode(p_Msg.payload, s_Welcome))
                break;

            m_LegacyProbe.reset();
            m_State = SessionState::Connected;
            m_PeerName = s_Welcome.hostName;
            m_PeerGameVersion = s_Welcome.gameVersion;
            m_PeerModVersion = s_Welcome.modVersion;
            m_ConnectedAt = p_Now;
            m_NextStatsLog = p_Now + 10.0;
            m_LogCount = {};
            Log(LogLevel::Info, "net", "connected to host '%s' in %.1f s: mod %s, game %s (ours %s)", m_PeerName.c_str(),
                p_Now - m_ConnectStart, s_Welcome.modVersion.c_str(), s_Welcome.gameVersion.c_str(), m_Config.gameVersion.c_str());
            m_Message = "Connected to " + m_PeerName + ".";
            m_World.Notify("Connected to " + m_PeerName + ".");

            if (VersionsDiffer(s_Welcome.gameVersion, m_Config.gameVersion)) {
                m_World.Notify("Game versions differ (host " + s_Welcome.gameVersion + ", you " + m_Config.gameVersion +
                    "). Some NPCs may not sync.");
            }

            break;
        }

        case MsgType::Reject: {
            MsgReject s_Reject;

            if (m_Role == SessionRole::Client && Decode(p_Msg.payload, s_Reject))
                Fail("The host refused the connection: " + s_Reject.reason);

            break;
        }

        case MsgType::Disconnect: {
            MsgReject s_Bye;
            Decode(p_Msg.payload, s_Bye);

            if (m_Role == SessionRole::Host)
                DropPeer(m_PeerName + " left (" + s_Bye.reason + ").");
            else
                Fail("The host ended the session (" + s_Bye.reason + ").");

            break;
        }

        case MsgType::SceneInfo: {
            MsgSceneInfo s_Info;

            if (!Decode(p_Msg.payload, s_Info))
                break;

            if (m_Role == SessionRole::Host) {
                // The client is somewhere other than our mission.
                const bool s_Changed = !s_Info.scene.SameAs(m_PeerScene);
                m_PeerScene = s_Info.scene;

                if (s_Changed && !m_PeerScene.Empty() && m_LocalInScene) {
                    const SceneDesc s_Mine = m_World.CurrentScene();

                    if (!m_PeerScene.SameLocationAs(s_Mine)) {
                        m_World.Notify(m_PeerName + " is in " + LocationDisplayName(m_PeerScene.Location()) + " and you are in " +
                            LocationDisplayName(s_Mine.Location()) + ". Pick a location you both own.");
                    }
                    else if (m_PeerScene.DiffersInDifficulty(s_Mine)) {
                        m_World.Notify(m_PeerName + " started this mission on a different difficulty. They have to start it again on yours.");
                    }
                }

                break;
            }

            if (m_Role != SessionRole::Client)
                break;

            if (s_Info.epoch != m_Epoch || !s_Info.scene.SameAs(m_HostScene)) {
                ResetSceneState();
                m_Epoch = s_Info.epoch;
                m_HostScene = s_Info.scene;
                m_PeerSharesScripts = s_Info.shareScripts;

                if (m_LocalReadyEpoch != 0) {
                    SendSceneReady(0);
                    m_LocalReadyEpoch = 0;
                }

                if (m_HostScene.Empty()) {
                    m_World.Notify(m_PeerName + " is in the menus.");
                }
                else {
                    const std::string s_Where = LocationDisplayName(m_HostScene.Location());
                    m_World.Notify(m_PeerName + " started a mission in " + s_Where + ". Start any mission in " +
                        s_Where + " to join them.");
                }
            }

            break;
        }

        case MsgType::SceneReady: {
            MsgSceneReady s_Ready;

            if (m_Role == SessionRole::Host && Decode(p_Msg.payload, s_Ready)) {
                // Not while ours is reloading too (a restart takes both out of the mission a moment).
                if (s_Ready.epoch == 0 && m_PeerReadyEpoch != 0 && m_PeerReadyEpoch == m_Epoch && m_LocalInScene && m_World.IsInScene())
                    m_World.Notify(m_PeerName + " left the mission.");

                if (s_Ready.epoch && s_Ready.epoch != m_Epoch)
                    break;
                m_PeerReadyEpoch = s_Ready.epoch;
                m_PeerSharesScripts = s_Ready.shareScripts;

                if (s_Ready.epoch != 0)
                    m_PeerScene = {};
                // The next reliable event in this receive batch may already
                // be the guest's first interaction in the new mission.
                UpdateScene();
            }

            break;
        }

        case MsgType::AvatarState: {
            MsgAvatarState s_State;

            if (Decode(p_Msg.payload, s_State) && IsSynced() && s_State.epoch == m_Epoch) {
                if (m_LastRemoteAvatarMs && static_cast<int32_t>(s_State.timeMs - *m_LastRemoteAvatarMs) <= 0)
                    break;
                if (s_State.animatedRoot) {
                    m_LastAvatarRootMs = s_State.timeMs;
                    m_LastAvatarRootOffset = { s_State.animatedRoot->pos - s_State.xf.pos, s_State.animatedRoot->rot };
                }
                else if (m_LastAvatarRootMs && s_State.timeMs - *m_LastAvatarRootMs <= 500 &&
                    Distance(m_RemoteAvatarLast.pos, s_State.xf.pos) < 6.f) {
                    // The last sampled facing survives a missed pose evaluation. Position follows the new movement.
                    s_State.animatedRoot = { s_State.xf.pos + m_LastAvatarRootOffset.pos, m_LastAvatarRootOffset.rot };
                }
                else
                    m_LastAvatarRootMs.reset();

                m_RemoteAvatar.Push(p_Now, s_State.timeMs, s_State);
                m_LastRemoteAvatarMs = s_State.timeMs;
                m_RemoteAvatarLast = s_State.xf;
                m_HaveRemoteAvatar = true;
            }

            break;
        }

        case MsgType::Pose: {
            MsgPose s_Pose;

            if (Decode(p_Msg.payload, s_Pose) && IsSynced() && s_Pose.epoch == m_Epoch) {
                m_RemotePose.Push(p_Now, s_Pose.timeMs, s_Pose.pose);
                ++m_PosesReceived;
            }

            break;
        }

        case MsgType::VictimPose: {
            MsgVictimPose s_Victim;

            if (Decode(p_Msg.payload, s_Victim) && IsSynced() && s_Victim.body.epoch == m_Epoch)
                OnPeerVictim(s_Victim, p_Now);

            break;
        }

        case MsgType::Skeleton: {
            MsgSkeleton s_Skeleton;

            if (Decode(p_Msg.payload, s_Skeleton))
                m_World.SetRemoteSkeleton(s_Skeleton.parents);

            break;
        }

        case MsgType::Outfit: {
            MsgOutfit s_Outfit;

            if (Decode(p_Msg.payload, s_Outfit) && s_Outfit.epoch == m_Epoch && IsSynced() && !s_Outfit.outfit.repositoryId.empty())
                m_World.SetRemoteOutfit(s_Outfit.outfit);

            break;
        }

        case MsgType::NpcSnapshot: {
            MsgNpcSnapshot s_Snapshot;

            if (!Decode(p_Msg.payload, s_Snapshot) || s_Snapshot.epoch != m_Epoch || !IsSynced())
                break;

            ++m_LogCount.snapshotsIn;
            m_LogCount.npcsIn += static_cast<uint32_t>(s_Snapshot.npcs.size());

            for (const auto& s_Npc : s_Snapshot.npcs) {
                if (OwnerOf(s_Npc.id) == MyOwner() || s_Npc.authority != AuthorityOf(s_Npc.id))
                    continue;

                auto& s_Puppet = m_Puppets[s_Npc.id];
                if (s_Puppet.hasMotionTime && static_cast<int32_t>(s_Snapshot.timeMs - s_Puppet.motionTimeMs) <= 0)
                    continue;

                if (m_Role == SessionRole::Host)
                    m_NpcOwner.at(s_Npc.id).Observe(!(s_Npc.flags & NpcFlag_Absent));
                if (s_Npc.flags & NpcFlag_Absent) {
                    m_NextOwnerCheck = std::min(m_NextOwnerCheck, p_Now);
                    s_Puppet = {};
                    s_Puppet.poseTimeMs = s_Snapshot.timeMs;
                    s_Puppet.hasPoseTime = true;
                    m_HostNpcs.erase(s_Npc.id);
                }
                else {
                    NpcMotion s_Motion { s_Npc.xf, {} };
                    if (s_Npc.flags & NpcFlag_AnimatedRoot)
                        s_Motion.root = Transform { s_Npc.xf.pos + s_Npc.rootOffset, s_Npc.rootRotation };
                    s_Puppet.PushMotion(p_Now, s_Snapshot.timeMs, s_Motion);
                    if (m_Role == SessionRole::Client)
                        m_HostNpcs[s_Npc.id] = s_Npc;
                }
                s_Puppet.motionTimeMs = s_Snapshot.timeMs;
                s_Puppet.hasMotionTime = true;
            }

            break;
        }

        case MsgType::NpcCheck: {
            MsgNpcCheck s_Check;

            if (Decode(p_Msg.payload, s_Check) && s_Check.epoch == m_Epoch && IsSynced())
                OnNpcCheck(s_Check, p_Now);

            break;
        }

        case MsgType::Restart: {
            MsgRestart s_Restart;

            // Only into the same mission: the partner restarting something else changes nothing here.
            if (Decode(p_Msg.payload, s_Restart) && m_World.IsInScene() && m_World.CurrentScene().scene == s_Restart.scene) {
                m_World.Notify(m_PeerName + " restarted the mission.");
                m_World.RestartMission();
            }

            break;
        }

        case MsgType::Busy: {
            MsgBusy s_Busy;

            if (Decode(p_Msg.payload, s_Busy)) {
                m_PeerBusyUntil = s_Busy.seconds == 0 ? 0.0 : p_Now + std::min<double>(s_Busy.seconds, m_Config.busyGraceMax);
                m_PeerBusyStage = s_Busy.seconds == 0 ? static_cast<uint8_t>(LoadStage_None) : s_Busy.stage;
                m_PeerBusyScene = s_Busy.seconds == 0 ? std::string() : s_Busy.scene;
            }

            break;
        }

        case MsgType::Chat: {
            MsgChat s_Chat;

            // At most 8 at once, then one a second.
            if (Decode(p_Msg.payload, s_Chat) && !s_Chat.text.empty() && Admit(m_ChatGate, p_Now, 1.0, 8.0))
                m_World.OnPeerChat(s_Chat.text, s_Chat.quick != 0);

            break;
        }

        case MsgType::Mark: {
            MsgMark s_Mark;

            if (Decode(p_Msg.payload, s_Mark) && s_Mark.epoch == m_Epoch && IsSynced() &&
                (s_Mark.kind == MarkKind_Remove || Admit(m_MarkGate, p_Now, 1.5, 5.0)))
                m_World.OnPeerMark(s_Mark.id, s_Mark.pos, s_Mark.kind);

            break;
        }

        case MsgType::NpcKnockedOut: {
            MsgNpcDied s_Down;

            if (!Decode(p_Msg.payload, s_Down) || s_Down.epoch != m_Epoch || !IsSynced() || m_KnownDown.contains(s_Down.id))
                break;

            QueueNpcOutcome(s_Down, false, p_Now);
            break;
        }

        case MsgType::PlayerState: {
            MsgPlayerState s_State;

            if (Decode(p_Msg.payload, s_State)) {
                m_PeerState = s_State;
                m_PeerStateAt = p_Now;
            }

            break;
        }

        case MsgType::Pause: {
            MsgPause s_Pause;

            if (Decode(p_Msg.payload, s_Pause) && IsSynced() && (s_Pause.paused != 0) != m_PartnerPaused) {
                m_PartnerPaused = s_Pause.paused != 0;
                m_World.SetPartnerPaused(m_PartnerPaused);
                m_World.Notify(m_PartnerPaused ? m_PeerName + " paused the game." : m_PeerName + " is back.");
            }

            break;
        }

        case MsgType::NpcOwners: {
            MsgNpcOwners s_Owners;

            if (Decode(p_Msg.payload, s_Owners) && s_Owners.epoch == m_Epoch && IsSynced())
                ReceiveOwners(s_Owners, p_Now);

            break;
        }

        case MsgType::NpcPose: {
            MsgNpcPose s_Pose;

            if (!Decode(p_Msg.payload, s_Pose) || s_Pose.epoch != m_Epoch || !IsSynced() || OwnerOf(s_Pose.id) == MyOwner() ||
                s_Pose.authority != AuthorityOf(s_Pose.id))
                break;

            auto& s_Puppet = m_Puppets[s_Pose.id];

            // Older than one already laid down (packets overtake each other): its changes are stale.
            if (s_Puppet.hasPoseTime && static_cast<int32_t>(s_Pose.timeMs - s_Puppet.poseTimeMs) <= 0)
                break;

            // Changes to a pose we haven't got (its full one lost, or the NPC new to us): wait for
            // the next full one.
            Pose s_Decoded;
            if (!s_Pose.DecodeAgainst(s_Puppet.keyframe, s_Puppet.keyframeTimeMs, s_Decoded)) {
                ++m_LogCount.posesWaiting;
                break;
            }

            if (s_Pose.full) {
                s_Puppet.keyframe = s_Decoded;
                s_Puppet.keyframeTimeMs = s_Pose.timeMs;
            }

            s_Puppet.poseTimeMs = s_Pose.timeMs;
            s_Puppet.hasPoseTime = true;
            s_Puppet.pose.Push(p_Now, s_Pose.timeMs, s_Decoded);
            s_Puppet.lastPose = p_Now;
            if (!s_Puppet.hasMotionTime || static_cast<int32_t>(s_Pose.timeMs - s_Puppet.motionTimeMs) > 0) {
                s_Puppet.PushMotion(p_Now, s_Pose.timeMs,
                    { s_Pose.xf, s_Decoded.rotations.empty() ? std::nullopt : std::optional(PoseRootInWorld(s_Pose.xf, s_Decoded)) });
            }
            ++m_LogCount.posesIn;
            break;
        }

        case MsgType::NpcDied: {
            MsgNpcDied s_Died;

            if (m_Role == SessionRole::Client && IsSynced() && Decode(p_Msg.payload, s_Died) && s_Died.epoch == m_Epoch) {
                QueueNpcOutcome(s_Died, true, p_Now);
                Log(LogLevel::Debug, "npc", "host says %016llx is dead", static_cast<unsigned long long>(s_Died.id));
            }

            break;
        }

        case MsgType::NpcKillRequest: {
            MsgNpcDied s_Request;

            if (m_Role != SessionRole::Host || !Decode(p_Msg.payload, s_Request) || s_Request.epoch != m_Epoch ||
                !IsSynced())
                break;

            if (HostAcceptsKill(s_Request.id, s_Request.placement.has_value())) {
                Log(LogLevel::Debug, "npc", "client killed %016llx: killed here too", static_cast<unsigned long long>(s_Request.id));
                QueueNpcOutcome(s_Request, true, p_Now);
            }
            else
                Log(LogLevel::Debug, "npc", "client asked to kill %016llx, which isn't alive here", static_cast<unsigned long long>(s_Request.id));

            break;
        }

        case MsgType::Alerts: {
            MsgAlerts s_Alerts;

            if (Decode(p_Msg.payload, s_Alerts) && s_Alerts.epoch == m_Epoch && IsSynced()) {
                m_World.ApplyPeerAlerts(s_Alerts.alerts);

                if (m_Role == SessionRole::Host)
                    for (const auto& s_Alert : s_Alerts.alerts)
                        if (s_Alert.tension >= c_ChasingTension)
                            m_ClientChasedUntil[s_Alert.id] = p_Now + 2.0;
            }

            break;
        }

        case MsgType::Item: {
            MsgItem s_Item;

            if (Decode(p_Msg.payload, s_Item) && s_Item.epoch == m_Epoch && IsSynced())
                m_World.ApplyPeerItem(s_Item.change);

            break;
        }

        case MsgType::Body: {
            MsgBody s_Body;

            if (IsSynced() && Decode(p_Msg.payload, s_Body) && s_Body.epoch == m_Epoch)
                ReceiveBody(s_Body, p_Now);
            break;
        }

        case MsgType::NpcClaim: {
            MsgNpcClaim s_Claim;

            // Record the reason independently so a noise cannot extend a physical claim.
            if (m_Role == SessionRole::Host && Decode(p_Msg.payload, s_Claim) && s_Claim.epoch == m_Epoch && IsSynced()) {
                if (s_Claim.kind == NpcClaim_StoryScene || s_Claim.kind == NpcClaim_StoryTalk) {
                    const auto s_Previous = m_ClientStoryClaims.find(s_Claim.id);
                    const bool s_Changed = s_Previous == m_ClientStoryClaims.end() || s_Previous->second.kind != s_Claim.kind;
                    m_ClientStoryClaims[s_Claim.id] = { p_Now + std::clamp(s_Claim.tenths / 10.0, 0.5, 3.0) + c_StoryClaimGrace,
                        s_Claim.kind };
                    if (s_Changed)
                        Log(LogLevel::Debug, "npc", "%016llx claimed by the client's story (%s) for %.1f s",
                            static_cast<unsigned long long>(s_Claim.id),
                            s_Claim.kind == NpcClaim_StoryTalk ? "talk" : "scene", s_Claim.tenths / 10.0);
                    m_NextOwnerCheck = std::min(m_NextOwnerCheck, p_Now);
                    break;
                }
                double& s_Until = (s_Claim.kind == NpcClaim_Investigation ? m_ClientInvestigating : m_ClientContactUntil)[s_Claim.id];
                s_Until = std::max(s_Until, p_Now + std::clamp(s_Claim.tenths / 10.0, 0.5, 120.0));
                m_NextOwnerCheck = std::min(m_NextOwnerCheck, p_Now);
                Log(LogLevel::Debug, "npc", "%016llx claimed by the client's game for %.1f s", static_cast<unsigned long long>(s_Claim.id),
                    s_Claim.tenths / 10.0);
            }

            break;
        }

        case MsgType::MissionEvent: {
            MsgMissionEvent s_Event;

            if (!Decode(p_Msg.payload, s_Event))
                break;

            if (s_Event.epoch) {
                if (s_Event.epoch == m_Epoch && IsSynced()) {
                    const bool s_Allowed = s_Event.name == "Coop_Voice"
                        ? Admit(m_VoiceGate, p_Now, 24.0, 64.0)
                        : s_Event.name == "Coop_Talk" ? Admit(m_TalkGate, p_Now, 16.0, 32.0)
                        : s_Event.name == "Coop_Gate" ? Admit(m_StoryGate, p_Now, 32.0, 128.0)
                        : Admit(m_WorldEventGate, p_Now, 60.0, 256.0);
                    if (s_Allowed)
                        m_World.OnPeerWorldEvent(s_Event.name, s_Event.json);
                }

                break;
            }

            // A big explosion is a burst of kills: 60 at once, then 15 a second.
            if (Admit(m_EventGate, p_Now, 15.0, 60.0))
                m_World.OnPeerMissionEvent(s_Event.name, s_Event.json);

            break;
        }

        case MsgType::WorldStateEvent: {
            MsgMissionEvent s_Event;

            if (m_Role == SessionRole::Client && IsSynced() && m_WorldStateEvents < 2048 &&
                Decode(p_Msg.payload, s_Event) && s_Event.epoch == m_Epoch) {
                ++m_WorldStateEvents;
                m_World.OnPeerWorldState(s_Event.name, s_Event.json);
            }

            break;
        }

        default:
            break;
    }
}

std::string Session::HelloRejection(const MsgHello& p_Hello) const {
    if (p_Hello.protocol != kProtocolVersion) {
        return std::string(c_VersionMismatch) + " the host has " + m_Config.modVersion + ", you have " +
            (p_Hello.modVersion.empty() ? std::string("an older one") : p_Hello.modVersion) +
            ". Both players need the same version: get it from the HITMAN Co-op Discord or GitHub page and run its setup (mod protocol " +
            std::to_string(kProtocolVersion) + " vs " + std::to_string(p_Hello.protocol) + ").";
    }

    if (!m_Config.allowGameVersionMismatch && p_Hello.gameVersion != m_Config.gameVersion)
        return "Game version mismatch (host " + m_Config.gameVersion + ", you " + p_Hello.gameVersion + ").";

    return {};
}

bool Session::IsReturningPartner(const MsgHello& p_Hello, const Endpoint& p_From) const {
    const Endpoint& s_Partner = m_Conn->Remote();

    if (p_From.IsSteam() || s_Partner.IsSteam())
        return p_From.IsSteam() && s_Partner.IsSteam() && p_From.steamId == s_Partner.steamId;

    // Relay peer numbers and UDP ports can change when a game restarts.
    return p_From.IsRelay() == s_Partner.IsRelay() && !m_PeerReconnectKey.empty() &&
        p_Hello.reconnectKey == m_PeerReconnectKey;
}

void Session::HandleHello(const MsgHello& p_Hello, double p_Now) {
    MsgWelcome s_Welcome;
    s_Welcome.hostName = m_Config.playerName;
    s_Welcome.gameVersion = m_Config.gameVersion;
    s_Welcome.modVersion = m_Config.modVersion;
    m_Conn->SendReliable(MsgType::Welcome, Encode(s_Welcome));

    m_PeerHandshaken = true;
    m_PeerName = p_Hello.playerName.empty() ? "Your friend" : p_Hello.playerName;
    m_PeerReconnectKey = p_Hello.reconnectKey;
    m_PeerGameVersion = p_Hello.gameVersion;
    m_PeerModVersion = p_Hello.modVersion;
    m_PeerReadyEpoch = 0;
    m_State = SessionState::Connected;
    m_Message = m_PeerName + " joined.";
    m_ConnectedAt = p_Now;
    m_NextStatsLog = p_Now + 10.0;
    m_LogCount = {};
    Log(LogLevel::Info, "net", "'%s' joined from %s: mod %s, game %s (ours %s)", m_PeerName.c_str(),
        m_Conn->Remote().ToString().c_str(), p_Hello.modVersion.c_str(), p_Hello.gameVersion.c_str(), m_Config.gameVersion.c_str());
    m_World.Notify(m_PeerName + " joined.");

    if (VersionsDiffer(p_Hello.gameVersion, m_Config.gameVersion)) {
        m_World.Notify("Game versions differ (you " + m_Config.gameVersion + ", " + m_PeerName + " " +
            p_Hello.gameVersion + "). Some NPCs may not sync.");
    }

    SendSceneInfo();
}

void Session::SendSceneInfo() {
    if (m_Role != SessionRole::Host || m_State != SessionState::Connected || !m_Conn || !m_PeerHandshaken)
        return;

    MsgSceneInfo s_Info;
    s_Info.epoch = m_Epoch;
    s_Info.shareScripts = m_World.SharesScripts();
    m_AdvertisedScriptSharing = s_Info.shareScripts;

    if (m_LocalInScene)
        s_Info.scene = m_World.CurrentScene();

    m_Conn->SendReliable(MsgType::SceneInfo, Encode(s_Info));
}

// Client to host: "I'm in this mission, not yours", so the host can see why nobody is syncing.
void Session::SendClientScene() {
    if (m_Role != SessionRole::Client || m_State != SessionState::Connected || !m_Conn)
        return;

    MsgSceneInfo s_Info;
    s_Info.epoch = 0;

    if (m_LocalInScene && m_World.IsInScene())
        s_Info.scene = m_World.CurrentScene();

    m_Conn->SendReliable(MsgType::SceneInfo, Encode(s_Info));
}

void Session::SendSceneReady(uint32_t p_Epoch) {
    if (m_Conn && m_State == SessionState::Connected)
        m_Conn->SendReliable(MsgType::SceneReady, Encode(MsgSceneReady { p_Epoch, p_Epoch != 0 && m_World.SharesScripts() }));
}

void Session::UpdateScene() {
    // Sharing can change while the guest loads. Invalidate the previous
    // offer before accepting its Ready, including in the same receive batch.
    if (m_Role == SessionRole::Host && m_PeerHandshaken && m_LocalInScene && !m_WasSynced &&
        m_AdvertisedScriptSharing != m_World.SharesScripts()) {
        m_PeerReadyEpoch = 0;
        if (++m_Epoch == 0)
            ++m_Epoch;
        SendSceneInfo();
    }

    if (m_Role == SessionRole::Client && m_LocalInScene && m_World.IsInScene() && !m_HostScene.Empty()) {
        if (m_World.CurrentScene().SameAs(m_HostScene)) {
            if (m_LocalReadyEpoch != m_Epoch) {
                m_LocalReadyEpoch = m_Epoch;
                SendSceneReady(m_Epoch);
            }
        }
        else if (!m_ToldAboutMismatch) {
            m_ToldAboutMismatch = true;
            const SceneDesc s_Mine = m_World.CurrentScene();
            const std::string s_There = LocationDisplayName(m_HostScene.Location());

            if (s_Mine.DiffersInDifficulty(m_HostScene)) {
                m_World.Notify("You and " + m_PeerName + " picked different difficulties. Go back to the menu and start the mission "
                    "again on the same difficulty as them.");
            }
            else if (s_Mine.SameLocationAs(m_HostScene)) {
                m_World.Notify("You are in a different mission from " + m_PeerName + ". Go back to the menu and start any mission in " +
                    s_There + " to follow them.");
            }
            else {
                m_World.Notify("You are in " + LocationDisplayName(s_Mine.Location()) + " and " + m_PeerName + " is in " + s_There +
                    ". You can only play together at a location you both own.");
            }

            SendClientScene();
        }
    }

    const bool s_Synced = IsSynced();

    if (s_Synced != m_WasSynced) {
        m_WasSynced = s_Synced;
        OnSyncChanged(s_Synced);
    }
}

void Session::OnSyncChanged(bool p_Synced) {
    if (p_Synced) {
        m_NextStateSend = 0.0;
        m_HasLocalOutfitSent = false;
        m_HasLocalSkeletonSent = false;
        m_NextAvatarSend = 0.0;
        m_NextNpcSend = 0.0;
        m_WorldStateEvents = 0;
        m_World.BeginWorldSync(m_Role == SessionRole::Host, m_PeerSharesScripts && m_World.SharesScripts());
        UpdateOutfit();

        if (m_Role == SessionRole::Host)
            SendWorldSnapshot();

        Log(LogLevel::Info, "sync", "together in the mission (epoch %u, %s)", m_Epoch, m_World.CurrentScene().scene.c_str());
        m_World.Notify("Co-op active: " + m_PeerName + " is in the mission with you.");
        return;
    }

    Log(LogLevel::Info, "sync", "no longer together in a mission (epoch %u): %zu puppets released", m_Epoch, m_Puppeted.size());

    if (m_RemoteAvatarShown) {
        m_World.HideRemoteAvatar();
        m_RemoteAvatarShown = false;
    }

    m_World.EndWorldSync();
    m_World.ResetItems();
    m_World.ResetBodySync();
    m_World.ClearRemoteOutfit();
    m_PeerBodies.clear();
    m_SentBodyPhases.clear();
    m_NextLooseBodySend = 0.0;
    m_NextLooseBody = 0;
    m_World.ApplyPeerAlerts({});
    ReleasePuppets();

    // Never left paused by a partner who is gone; their next pause is told again.
    if (m_PartnerPaused)
        m_World.SetPartnerPaused(false);

    m_PartnerPaused = false;
    m_SentPause = false;

    m_RemoteAvatar.Clear();
    m_LastRemoteAvatarMs.reset();
    m_LastAvatarRootMs.reset();
    m_RemotePlaybackTime.reset();
    m_RemotePose.Clear();
    ResetVictimStream();
    m_NpcOutcomes.clear();
    m_HostNpcs.clear();
    m_NpcSent.clear();
    m_CheckIn = {};
    m_LastCheck = {};
}

void Session::SendWorldSnapshot() {
    WorldSnapshot s_World;
    m_World.CollectWorldSnapshot(s_World);

    // Queue the complete state before later live changes. The connection's reliable window
    // paces its delivery and gives subsequent changes precedence over restored values.
    for (const auto& s_Body : s_World.bodies)
        m_Conn->SendReliable(MsgType::Body, Encode(MsgBody { m_Epoch, ++m_NextBodySequence, s_Body.change, 0, MsgBody::Snapshot, s_Body.pose }));

    for (const auto& s_Item : s_World.items)
        m_Conn->SendReliable(MsgType::Item, Encode(MsgItem { m_Epoch, s_Item }));

    for (auto& s_Event : s_World.events) {
        s_Event.epoch = m_Epoch;
        m_Conn->SendReliable(MsgType::WorldStateEvent, Encode(s_Event));
    }
}

void Session::UpdateOutfit() {
    if (!IsSynced())
        return;

    OutfitDesc s_Outfit;

    if (!m_World.GetLocalOutfit(s_Outfit))
        return;

    if (!m_HasLocalOutfitSent || s_Outfit != m_LastSentOutfit) {
        m_Conn->SendReliable(MsgType::Outfit, Encode(MsgOutfit { s_Outfit, m_Epoch }));
        m_LastSentOutfit = s_Outfit;
        m_HasLocalOutfitSent = true;
    }
}

void Session::UpdateSkeleton(double p_Now) {
    // A few times a second: an outfit change can bring another skeleton a moment after the outfit.
    if (!IsSynced() || p_Now < m_NextSkeletonCheck)
        return;

    m_NextSkeletonCheck = p_Now + 0.25;
    m_SkeletonScratch.clear();

    if (!m_World.GetLocalSkeleton(m_SkeletonScratch) || m_SkeletonScratch.empty())
        return;

    if (!m_HasLocalSkeletonSent || m_SkeletonScratch != m_LastSentSkeleton) {
        m_Conn->SendReliable(MsgType::Skeleton, Encode(MsgSkeleton { m_SkeletonScratch }));
        m_LastSentSkeleton = m_SkeletonScratch;
        m_HasLocalSkeletonSent = true;
    }
}

void Session::UpdateAvatar(double p_Now) {
    m_AvatarSentThisTick = false;
    m_RemotePairedFrame.reset();
    if (!IsSynced()) {
        if (m_PairOut.Id()) {
            m_World.HoldLocalPair(0);
            m_PairOut.Reset();
            m_PairOutWaits = false;
        }
        return;
    }

    if (p_Now >= m_NextAvatarSend) {
        MsgAvatarState s_State;
        s_State.epoch = m_Epoch;
        s_State.timeMs = static_cast<uint32_t>(static_cast<uint64_t>(p_Now * 1000.0));

        if (m_World.GetLocalAvatar(s_State.xf)) {
            m_AvatarSentThisTick = true;
            s_State.equipment = m_World.GetLocalEquipment(s_State.xf);

            // The pose goes with the same timestamp, so both play back in step.
            MsgPose s_Pose;
            s_Pose.epoch = m_Epoch;
            s_Pose.timeMs = s_State.timeMs;

            const bool s_HavePose = m_World.GetLocalPose(s_State.xf, s_Pose.pose, s_State.gripOffset) && !s_Pose.pose.rotations.empty();
            if (s_HavePose) {
                const auto s_Root = PoseRootInWorld(s_State.xf, s_Pose.pose);
                if (Distance(s_State.xf.pos, s_Root.pos) <= 10.f) {
                    s_State.animatedRoot = s_Root;
                }
            }
            m_Conn->SendUnreliable(MsgType::AvatarState, Encode(s_State));
            if (s_HavePose)
                m_Conn->SendUnreliable(MsgType::Pose, Encode(s_Pose));

            m_LocalAvatarFrame = s_State.animatedRoot.value_or(s_State.xf);
        }

        UpdateLocalPair(p_Now, s_State.timeMs);
        m_NextAvatarSend = std::max(m_NextAvatarSend + m_Config.avatarInterval, p_Now);
    }

    if (m_Config.adaptiveDelay) {
        double s_Delay = m_RemoteAvatar.Wanted(m_Config.interpolationMin, m_Config.interpolationMax);
        if (!m_RemotePose.Empty())
            s_Delay = std::max(s_Delay, m_RemotePose.Wanted(m_Config.interpolationMin, m_Config.interpolationMax));
        if (!m_VictimMotion.Empty())
            s_Delay = std::max(s_Delay, m_VictimMotion.Wanted(m_Config.interpolationMin, m_Config.interpolationMax));
        for (const auto& [s_Id, s_Phases] : m_PeerBodies) {
            const auto& s_Phase = s_Phases.front();
            if (!s_Phase.motion.Empty() && p_Now - s_Phase.lastMotion <= 0.75)
                s_Delay = std::max(s_Delay, s_Phase.motion.Wanted(m_Config.interpolationMin, m_Config.interpolationMax));
        }
        m_RemoteAvatar.Retarget(s_Delay);
    }
    m_RemotePlaybackTime = m_RemoteAvatar.PlaybackTime(p_Now);
    MsgAvatarState s_State;

    const bool s_HaveAvatar = m_RemotePlaybackTime && m_RemoteAvatar.SampleAt(*m_RemotePlaybackTime, s_State);
    if (s_HaveAvatar) {
        m_World.ShowRemoteAvatar(s_State.xf, s_State.animatedRoot);
        m_World.ShowRemoteEquipment(s_State.xf, s_State.equipment);
        m_RemoteAvatarShown = true;

        if (m_RemotePose.SampleAt(*m_RemotePlaybackTime, m_PoseScratch) && !m_PoseScratch.rotations.empty())
            m_World.ShowRemotePose(m_PoseScratch);

        m_RemotePairedFrame = s_State.animatedRoot.value_or(s_State.xf);
    }

    // The partner's victim, played back on the same delay as the partner. Its end lets it go when
    // the pair left it standing; with an outcome, UpdateNpcOutcomes applies it at the end's time,
    // from the frame played last, and lets it go then.
    if (!m_VictimId)
        return;
    const bool s_EndReached = m_VictimEndMs && m_RemotePlaybackTime &&
        *m_RemotePlaybackTime >= UnwrapSenderTime(*m_VictimEndMs / 1000.0, *m_RemotePlaybackTime);
    const double s_Silence = p_Now - m_VictimLastReceive;
    // An outcome the scans told is here already: held for it like one the end told.
    const bool s_OutcomeHere = m_VictimOutcome != PairOutcome::None || m_NpcOutcomes.contains(m_VictimId);
    if (s_EndReached && !s_OutcomeHere)
        ResetVictim("let go standing");
    else if (m_VictimEndMs && s_Silence > m_Config.victimOutcomeHold)
        ResetVictim("its outcome couldn't be applied in time, it is applied when it can");
    else if (!m_VictimEndMs && s_Silence > m_Config.victimSilence)
        ResetVictim("the stream fell silent");
    else if (m_RemotePlaybackTime && *m_RemotePlaybackTime >= UnwrapSenderTime(m_FirstVictimUpdateMs / 1000.0, *m_RemotePlaybackTime) &&
        m_VictimMotion.SampleAt(*m_RemotePlaybackTime, m_VictimScratch)) {
        if (m_World.ShowRemoteVictim(m_VictimId, m_VictimScratch.xf, m_VictimScratch.pose, m_VictimScratch.flags)) {
            m_VictimShown = true;
            ++m_VictimInStats.shown;
        }
        else
            ++m_VictimInStats.notHeld;
    }
}

void Session::OnPeerVictim(const MsgVictimPose& p_Msg, double p_Now) {
    const auto s_Accept = m_VictimIn.Receive(p_Msg);
    if (s_Accept == VictimPairReceiver::Accept::Drop) {
        if (p_Msg.id == m_VictimId)
            ++m_VictimInStats.dropped;
        return;
    }
    if (s_Accept == VictimPairReceiver::Accept::LateEnd) {
        // Its frames are long gone; its outcome was told only here.
        const auto s_Queued = QueuePeerPairOutcome(p_Msg, p_Now);
        Log(LogLevel::Info, "victim", "partner's pair %u with %016llx: its end came after the next pair began (%s)", p_Msg.pair,
            static_cast<unsigned long long>(p_Msg.id), s_Queued == PairOutcome::None ? "nothing to apply here" : "its outcome is applied");
        return;
    }

    // A new pair, or more of the one played after this game let it go when it fell silent.
    const bool s_Begin = s_Accept == VictimPairReceiver::Accept::Begin;
    if (s_Begin || m_VictimId != p_Msg.id) {
        ResetVictim(m_VictimId ? "the partner's next pair began" : nullptr);
        m_VictimId = p_Msg.id;
        m_VictimPair = p_Msg.pair;
        m_FirstVictimUpdateMs = p_Msg.body.timeMs;
        m_VictimInStats = {};
        m_VictimInStats.began = p_Now;
        Log(LogLevel::Debug, "victim", "partner's pair %u with %016llx %s", p_Msg.pair, static_cast<unsigned long long>(p_Msg.id),
            s_Begin ? "began" : "taken up again after a silence");
    }

    m_VictimLastReceive = p_Now;
    if (!p_Msg.ended) {
        ++m_VictimInStats.frames;
        m_VictimInStats.bones = std::max(m_VictimInStats.bones, p_Msg.body.pose.rotations.size());
        m_VictimMotion.Push(p_Now, p_Msg.body.timeMs, { p_Msg.xf, p_Msg.body.pose, p_Msg.flags });
        if (m_Role == SessionRole::Host && (p_Msg.flags & NpcFlag_Alive) && !(p_Msg.flags & NpcFlag_Pacified)) {
            auto& s_Until = m_ClientContactUntil[p_Msg.id];
            s_Until = std::max(s_Until, p_Now + 1.5);
            if (s_Begin)
                m_NextOwnerCheck = std::min(m_NextOwnerCheck, p_Now);
        }
        return;
    }

    m_VictimEndMs = p_Msg.body.timeMs;
    // With nothing to apply here (down here already), it is let go at the end like a standing one.
    m_VictimOutcome = QueuePeerPairOutcome(p_Msg, p_Now);
    Log(LogLevel::Debug, "victim", "partner's pair %u with %016llx ended: %s", p_Msg.pair, static_cast<unsigned long long>(p_Msg.id),
        p_Msg.outcome == PairOutcome::Killed ? "killed" : p_Msg.outcome == PairOutcome::KnockedOut ? "knocked out" : "standing");
}

PairOutcome Session::QueuePeerPairOutcome(const MsgVictimPose& p_End, double p_Now) {
    // The outcome lands on the victim's playback timeline, where the pair let it go.
    const MsgNpcDied s_Outcome { m_Epoch, p_End.id, p_End.body.timeMs, p_End.xf };
    if (p_End.outcome == PairOutcome::KnockedOut && !m_KnownDown.contains(p_End.id)) {
        QueueNpcOutcome(s_Outcome, false, p_Now);
        return PairOutcome::KnockedOut;
    }
    if (p_End.outcome == PairOutcome::Killed) {
        if (m_Role == SessionRole::Client || HostAcceptsKill(p_End.id, true)) {
            QueueNpcOutcome(s_Outcome, true, p_Now);
            return PairOutcome::Killed;
        }
        Log(LogLevel::Debug, "npc", "client's pair killed %016llx, which isn't alive here", static_cast<unsigned long long>(p_End.id));
    }
    return PairOutcome::None;
}

// A kill the client's game made: the host's game kills it too, if it is alive here. A paired
// victim can finish before the host's first scan of that actor, so one not yet seen counts.
bool Session::HostAcceptsKill(uint64_t p_Id, bool p_Placed) const {
    const auto s_It = m_HostNpcAlive.find(p_Id);
    return (s_It != m_HostNpcAlive.end() && s_It->second) || (p_Placed && s_It == m_HostNpcAlive.end());
}

// Our 47's paired move, once a send tick: VictimPairSender decides the pair and its end; this
// samples the victim, sends its frames, and tells the outcome with the end.
void Session::UpdateLocalPair(double p_Now, uint32_t p_TimeMs) {
    m_PairOut.Timings() = m_Config.pair;
    m_PairOut.Timings().deathConfirm = m_Config.deathConfirm;
    if (m_PairGraceTold != m_Config.pair.readGrace) { // every session tells it once: the world outlives sessions
        m_PairGraceTold = m_Config.pair.readGrace;
        m_World.LocalPairReadGrace(m_Config.pair.readGrace);
    }

    auto& s_Frame = m_VictimSend;
    s_Frame.body.pose = {};
    std::optional<uint8_t> s_Flags;
    if (m_PairOut.Id() && m_World.SampleLocalPair(s_Frame.xf, s_Frame.body.pose, s_Frame.flags)) {
        s_Frame.flags &= NpcFlag_Alive | NpcFlag_Pacified;
        s_Flags = s_Frame.flags;
        m_PairLastXf = s_Frame.xf;
    }

    PairMove s_Move = m_World.LocalPairMove();
    // An outcome the partner's game told for our pair's NPC is held back while the pair lasts (see
    // UpdateNpcOutcomes); a pair only waiting for a finish ends on it.
    if (m_PairOut.Id() && m_NpcOutcomes.count(m_PairOut.Id()))
        s_Move.outcomeTold = m_PairOut.Id();
    const auto s_Event = m_PairOut.Update(p_Now, s_Move, s_Flags);
    if (s_Event.kind == VictimPairSender::Event::Kind::End) {
        EndLocalPair(s_Event, p_Now, p_TimeMs);
        return;
    }
    if (s_Event.kind == VictimPairSender::Event::Kind::Begin) {
        BeginLocalPair(s_Event, p_Now); // sampled from the next tick, once the world holds it
        return;
    }
    if (!m_PairOut.Id())
        return;

    m_ContactId = m_PairOut.Id();
    m_ContactUntil = p_Now + m_Config.victimContactHold;
    if (m_PairOut.WaitingForFinish() != m_PairOutWaits) {
        m_PairOutWaits = m_PairOut.WaitingForFinish();
        m_World.LocalPairWaitsForFinish(m_PairOutWaits);
    }
    if (!s_Flags)
        return;

    // One bone count a pair: a pose with another (the other animator's) is sent as placement
    // only. Nothing goes out before the first pose, so the partner's copy never starts unposed;
    // after it, a frame without one holds the last pose there and keeps the stream alive.
    auto& s_Stats = m_PairOutStats;
    auto& s_Pose = s_Frame.body.pose;
    if (!s_Pose.rotations.empty() && s_Stats.bones && s_Pose.rotations.size() != s_Stats.bones) {
        ++s_Stats.otherBones;
        s_Pose = {};
    }
    if (s_Pose.rotations.empty()) {
        ++s_Stats.noPose;
        if (!s_Stats.frames)
            return;
    }
    else if (!s_Stats.bones)
        s_Stats.bones = s_Pose.rotations.size();

    s_Frame.body.epoch = m_Epoch;
    s_Frame.body.timeMs = p_TimeMs;
    s_Frame.id = m_PairOut.Id();
    s_Frame.pair = m_PairOut.Pair();
    s_Frame.ended = false;
    s_Frame.outcome = PairOutcome::None;
    if (s_Stats.frames++ == 0)
        m_Conn->SendReliable(MsgType::VictimPose, Encode(s_Frame));
    else
        m_Conn->SendUnreliable(MsgType::VictimPose, Encode(s_Frame));
}

void Session::BeginLocalPair(const VictimPairSender::Event& p_Begin, double p_Now) {
    m_World.HoldLocalPair(p_Begin.id);
    m_PairOutWaits = false;
    m_PairOutStats = {};
    m_PairOutStats.began = p_Now;
    m_ContactId = p_Begin.id;
    m_ContactUntil = p_Now + m_Config.victimContactHold;
    Log(LogLevel::Debug, "victim", "our pair %u with %016llx began", p_Begin.pair, static_cast<unsigned long long>(p_Begin.id));
    if (m_Role == SessionRole::Client)
        ReconcilePuppets(); // ours to run from now: no longer a puppet here
}

void Session::EndLocalPair(const VictimPairSender::Event& p_End, double p_Now, uint32_t p_TimeMs) {
    m_World.HoldLocalPair(0);
    m_PairOutWaits = false;
    m_ContactId = p_End.id;
    m_ContactUntil = p_Now + m_Config.victimContactHold;

    // A pair the partner never saw a frame of is no pair there: its outcome goes the usual way.
    const auto& s_Stats = m_PairOutStats;
    if (s_Stats.frames) {
        MsgVictimPose s_End;
        s_End.body = { m_Epoch, p_TimeMs };
        s_End.id = p_End.id;
        s_End.pair = p_End.pair;
        s_End.xf = m_PairLastXf;
        s_End.ended = true;
        s_End.outcome = p_End.outcome;
        s_End.flags = static_cast<uint8_t>(p_End.outcome == PairOutcome::Killed ? 0 :
            p_End.outcome == PairOutcome::KnockedOut ? NpcFlag_Alive | NpcFlag_Pacified : NpcFlag_Alive);
        m_Conn->SendReliable(MsgType::VictimPose, Encode(s_End));

        // The end told the outcome: the scans don't tell it again.
        if (p_End.outcome == PairOutcome::KnockedOut)
            m_KnownDown.insert(p_End.id);
        else if (p_End.outcome == PairOutcome::Killed) {
            m_DeadSince.erase(p_End.id);
            if (m_Role == SessionRole::Host)
                m_HostNpcAlive[p_End.id] = false;
            else {
                m_KillRequested.insert(p_End.id);
                m_ClientNpcAlive[p_End.id] = false;
            }
        }
    }

    char s_Waited[64] = "";
    if (p_End.waited > 0.0)
        std::snprintf(s_Waited, sizeof(s_Waited), "; it could be finished for %.2f s", p_End.waited);
    Log(LogLevel::Info, "victim", "our pair %u with %016llx ended %s (%s), %.2f s after the move let go, %.2f s in all: %u frames (%u without a pose, %u with another bone count), %zu bones%s%s",
        p_End.pair, static_cast<unsigned long long>(p_End.id),
        p_End.outcome == PairOutcome::Killed ? "killed" : p_End.outcome == PairOutcome::KnockedOut ? "knocked out" : "standing", p_End.reason,
        p_End.tail, p_Now - s_Stats.began, s_Stats.frames, s_Stats.noPose, s_Stats.otherBones, s_Stats.bones, s_Waited,
        s_Stats.frames ? "" : "; not told, the partner saw none of it");
}

MsgNpcDied Session::MakeNpcOutcome(const NpcState& p_Npc, uint32_t p_TimeMs) const {
    MsgNpcDied s_Outcome { m_Epoch, p_Npc.id, p_TimeMs };
    if (RecentPair(p_Npc.id))
        s_Outcome.placement = p_Npc.xf;
    return s_Outcome;
}

void Session::QueueNpcOutcome(const MsgNpcDied& p_Outcome, bool p_Dead, double p_Now) {
    const NpcOutcome s_Outcome { p_Outcome.timeMs, p_Now, p_Dead, p_Outcome.placement };
    if (const auto s_It = m_NpcOutcomes.find(p_Outcome.id); s_It != m_NpcOutcomes.end()) {
        if (p_Dead && !s_It->second.dead)
            s_It->second = s_Outcome;
    }
    else if (m_NpcOutcomes.size() < 4096)
        m_NpcOutcomes.emplace(p_Outcome.id, s_Outcome);
}

void Session::UpdateNpcOutcomes(double p_Now) {
    for (auto s_It = m_NpcOutcomes.begin(); s_It != m_NpcOutcomes.end();) {
        const uint64_t s_Id = s_It->first;
        auto& s_Outcome = s_It->second;
        const double s_Age = p_Now - s_Outcome.received;
        const bool s_Ready = m_RemotePlaybackTime &&
            *m_RemotePlaybackTime >= UnwrapSenderTime(s_Outcome.timeMs / 1000.0, *m_RemotePlaybackTime);
        if (p_Now < s_Outcome.retryAt || (!s_Ready && s_Age < m_Config.interpolationMax + 0.15) || s_Id == m_PairOut.Id()) {
            ++s_It;
            continue;
        }

        m_World.ClearNpcPose(s_Id);
        if (m_Puppeted.erase(s_Id))
            m_World.SetNpcPuppet(s_Id, false);
        m_Puppets.erase(s_Id);

        const bool s_Done = (!s_Outcome.dead && m_KnownDown.contains(s_Id)) ||
            m_World.ApplyNpcOutcome(s_Id, s_Outcome.dead, s_Outcome.placement);
        if (!s_Done) {
            // NPCs can activate long after the packet arrived. Keep the outcome for this scene.
            s_Outcome.retryAt = p_Now + (s_Age < 2.0 ? 0.1 : 0.5);
            ++s_It;
            continue;
        }
        if (s_Outcome.dead && m_Role == SessionRole::Client)
            m_HostDead.insert(s_Id);
        if (!s_Outcome.dead)
            m_KnownDown.insert(s_Id);

        const bool s_Dead = s_Outcome.dead;
        s_It = m_NpcOutcomes.erase(s_It);
        if (m_VictimId == s_Id)
            ResetVictim(s_Dead ? "killed, as in the partner's game" : "knocked out, as in the partner's game");
        m_NpcCacheValid = false;
    }
}

void Session::UpdateItems() {
    // Only collected while synced: the first collection then reports what our player already
    // holds, so a partner who joins late still sees those items gone.
    if (!IsSynced())
        return;

    m_ItemScratch.clear();
    m_World.CollectItemChanges(m_ItemScratch);

    for (const auto& s_Change : m_ItemScratch)
        m_Conn->SendReliable(MsgType::Item, Encode(MsgItem { m_Epoch, s_Change }));
}

void Session::UpdateBodies(double p_Now) {
    if (!IsSynced())
        return;

    PlayPeerBodies(p_Now);

    auto& [s_Changes, s_HeldBodies, s_Moving] = m_BodyUpdates;
    s_Changes.clear();
    s_HeldBodies.clear();
    s_Moving.clear();
    m_World.CollectBodyChanges(m_BodyUpdates, [&](uint64_t p_Id) {
        // A local sedative or thrown object can knock out an NPC driven by the partner.
        // The game adapter already excludes copies put down by incoming outcomes.
        return OwnerOf(p_Id) == MyOwner() || m_KnownDown.contains(p_Id) || InContact(p_Id) || m_World.KilledHere(p_Id);
    });

    const uint32_t s_TimeMs = static_cast<uint32_t>(static_cast<uint64_t>(p_Now * 1000.0));
    const auto s_SendTransition = [&](const BodyChange& p_Change, const Pose& p_Pose) {
        const uint32_t s_Sequence = ++m_NextBodySequence;
        m_Conn->SendReliable(MsgType::Body, Encode(MsgBody { m_Epoch, s_Sequence, p_Change, s_TimeMs, MsgBody::Transition, p_Pose }));
        return s_Sequence;
    };

    for (const auto& [s_Change, s_Pose] : s_Changes) {
        const uint32_t s_Sequence = s_SendTransition(s_Change, s_Pose);
        if (s_Change.Moving())
            m_SentBodyPhases.insert_or_assign(s_Change.id, s_Sequence);
        else
            m_SentBodyPhases.erase(s_Change.id);
    }

    // Independent of the avatar stream. Round-robin the budget when many ragdolls are
    // falling together. The reliable endpoint for each one is always sent above.
    if (!s_Moving.empty() && p_Now >= m_NextLooseBodySend) {
        constexpr size_t c_LooseFramesPerTick = 4;
        m_NextLooseBodySend = std::max(m_NextLooseBodySend + 1.0 / 30.0, p_Now);
        for (size_t i = 0; i < std::min(c_LooseFramesPerTick, s_Moving.size()); ++i) {
            const auto& [s_Change, s_Pose] = s_Moving[m_NextLooseBody++ % s_Moving.size()];
            auto [s_Phase, s_New] = m_SentBodyPhases.try_emplace(s_Change.id, 0);
            if (s_New)
                s_Phase->second = s_SendTransition(s_Change, s_Pose);
            m_Conn->SendUnreliable(MsgType::Body, Encode(MsgBody { m_Epoch, s_Phase->second, s_Change, s_TimeMs, MsgBody::Motion, s_Pose }));
        }
    }

    if (!m_AvatarSentThisTick)
        return;

    for (const auto& s_Held : s_HeldBodies) {
        // After reconnect we can already be in the middle of a local drag.
        auto [s_Phase, s_New] = m_SentBodyPhases.try_emplace(s_Held.id, 0);
        if (s_New)
            s_Phase->second = s_SendTransition(s_Held, {});

        MsgBody s_Frame { m_Epoch, s_Phase->second, s_Held, s_TimeMs, MsgBody::Motion };
        if (s_Held.phase == BodyPhase::Dragging) {
            // Drag heartbeat. The reliable pickup establishes the body.
            // Only the limb may become known later. Never sample a held pose.
            s_Frame.change.xf = {};
            s_Frame.change.grip = { s_Held.grip.limb };
        }
        else if (!m_World.GetLocalBodyPose(s_Held.id, m_LocalAvatarFrame, false, DragLimb::None, s_Frame.pose, s_Frame.atGrip)) {
            s_Frame.pose = {};
            s_Frame.atGrip = false;
        }
        m_Conn->SendUnreliable(MsgType::Body, Encode(s_Frame));
    }
}

void Session::ReceiveBody(const MsgBody& p_Body, double p_Now) {
    const auto& s_Change = p_Body.change;

    if (p_Body.update == MsgBody::Snapshot) {
        m_World.ApplyPeerBody(s_Change, p_Body.pose, true);
        return;
    }

    auto s_Track = m_PeerBodies.find(s_Change.id);
    if (p_Body.update == MsgBody::Motion) {
        if (s_Track == m_PeerBodies.end())
            return;

        for (auto& s_Phase : s_Track->second) {
            if (s_Phase.sequence != p_Body.sequence || s_Phase.change.phase != s_Change.phase ||
                s_Phase.change.overEdge != s_Change.overEdge || s_Phase.change.container != s_Change.container ||
                static_cast<int32_t>(p_Body.timeMs - s_Phase.timeMs) < 0)
                continue;

            s_Phase.lastMotion = p_Now;
            if (s_Change.WorldPose()) {
                s_Phase.loose.Push(p_Now, p_Body.timeMs, { s_Change, p_Body.pose });
                break;
            }

            if (s_Change.phase == BodyPhase::Dragging) {
                // Even a peer with the previous wire format cannot steer our ragdoll.
                auto pickup = s_Phase.change;
                pickup.grip = { s_Change.grip.limb };
                s_Phase.motion.Push(p_Now, p_Body.timeMs, pickup);
                break;
            }
            s_Phase.motion.Push(p_Now, p_Body.timeMs, s_Change);
            if (!p_Body.atGrip && !p_Body.pose.rotations.empty()) {
                s_Phase.poses.Push(p_Now, p_Body.timeMs, p_Body.pose);
                s_Phase.lastPose = p_Now;
            }
            break;
        }
        return;
    }

    constexpr size_t c_MaxTrackedBodies = 1024;
    if (s_Track == m_PeerBodies.end()) {
        if (m_PeerBodies.size() >= c_MaxTrackedBodies)
            return;
        s_Track = m_PeerBodies.try_emplace(s_Change.id).first;
    }

    auto& s_Phases = s_Track->second;
    if (!s_Phases.empty() && static_cast<int32_t>(p_Body.sequence - s_Phases.back().sequence) <= 0)
        return;

    if (!s_Phases.empty() && s_Phases.back().change.WorldPose() && s_Change.Loose() &&
        s_Phases.back().change.overEdge == s_Change.overEdge && !p_Body.pose.rotations.empty()) {
        // Continue interpolating to the next reliable release or landing keyframe.
        auto s_Endpoint = s_Change;
        s_Endpoint.phase = s_Phases.back().change.phase;
        s_Phases.back().loose.Push(p_Now, p_Body.timeMs, { s_Endpoint, p_Body.pose });
        s_Phases.back().lastMotion = p_Now;
    }

    constexpr size_t c_MaxQueuedPhases = 16;
    if (s_Phases.size() >= c_MaxQueuedPhases)
        s_Phases.pop_front();
    s_Phases.push_back({ s_Change, p_Body.sequence, p_Body.timeMs, p_Now, p_Now });
    auto& s_Phase = s_Phases.back();
    s_Phase.pose = p_Body.pose;
    if (s_Change.WorldPose() && s_Change.Moving()) {
        s_Phase.loose.SetHoldGap(0.18);
        if (!p_Body.pose.rotations.empty())
            s_Phase.loose.Push(p_Now, p_Body.timeMs, { s_Change, p_Body.pose });
    }
}

void Session::PlayPeerBodies(double p_Now) {
    const auto s_Due = [&](const PeerBodyPhase& p_Phase) {
        if (!m_RemotePlaybackTime && p_Phase.change.WorldPose())
            return p_Now - p_Phase.received >= m_Config.interpolationMin;
        if (p_Now - p_Phase.received >= m_Config.interpolationMax + 0.15)
            return true; // a stopped avatar stream must not block a release or hide

        return m_RemotePlaybackTime &&
            UnwrapSenderTime(p_Phase.timeMs / 1000.0, *m_RemotePlaybackTime) <= *m_RemotePlaybackTime;
    };

    for (auto s_Track = m_PeerBodies.begin(); s_Track != m_PeerBodies.end();) {
        auto& s_Phases = s_Track->second;
        while (!s_Phases.empty() && s_Due(s_Phases.front())) {
            auto& s_Phase = s_Phases.front();

            if (!s_Phase.applied) {
                m_World.ApplyPeerBody(s_Phase.change, s_Phase.pose);
                s_Phase.applied = true;
            }

            if (!s_Phase.change.Moving() || (s_Phases.size() > 1 && s_Due(s_Phases[1]))) {
                s_Phases.pop_front();
                continue;
            }

            if (s_Phase.change.WorldPose()) {
                if (p_Now - s_Phase.lastMotion <= 0.75) {
                    const auto s_Time = m_RemotePlaybackTime ? m_RemotePlaybackTime : s_Phase.loose.PlaybackTime(p_Now);
                    if (s_Time && s_Phase.loose.SampleAt(*s_Time, m_LooseBodyScratch))
                        m_World.ShowPeerWorldBody(m_LooseBodyScratch);
                }
                break;
            }

            auto s_Change = s_Phase.change;
            if (m_RemotePlaybackTime && p_Now - s_Phase.lastMotion <= 0.75 &&
                s_Phase.motion.SampleAt(*m_RemotePlaybackTime, s_Change)) {
                if (s_Change.phase == BodyPhase::Dragging) {
                    m_World.ShowPeerBody(s_Change, m_RemotePairedFrame.value_or(Transform {}), {});
                    break;
                }
                if (m_RemotePairedFrame && p_Now - s_Phase.lastPose <= 0.75 &&
                    s_Phase.poses.SampleAt(*m_RemotePlaybackTime, m_BodyAnimationScratch))
                    m_World.ShowPeerBody(s_Change, *m_RemotePairedFrame, m_BodyAnimationScratch);
                else
                    m_World.ShowPeerBody(s_Change, {}, {});
            }
            break;
        }

        if (s_Phases.empty())
            s_Track = m_PeerBodies.erase(s_Track);
        else
            ++s_Track;
    }
}

void Session::UpdateAlerts(double p_Now) {
    if (!IsSynced() || p_Now < m_NextAlertSend)
        return;

    m_NextAlertSend = p_Now + m_Config.alertInterval;
    m_AlertSend.epoch = m_Epoch;
    m_AlertSend.alerts.clear();
    m_World.CollectAlerts(m_AlertSend.alerts);
    m_Conn->SendUnreliable(MsgType::Alerts, Encode(m_AlertSend));
}

const std::vector<NpcState>& Session::Npcs() {
    if (!m_NpcCacheValid) {
        m_NpcCache.clear();
        m_World.ListNpcs(m_NpcCache);
        m_NpcCacheValid = true;
    }

    return m_NpcCache;
}

// Knocked out here by any means (a takedown, a thrown object, a sedative): the partner's copy
// goes down too. Either game announces it; the other only applies it.
static bool KnockedOut(const NpcState& p_Npc) { return p_Npc.Alive() && (p_Npc.flags & NpcFlag_Pacified) != 0; }

bool Session::MayTellDeath(uint64_t p_Id, bool p_FirstSight, double p_Now, uint8_t p_Ours, bool& p_Decided) {
    p_Decided = false;
    const double s_Since = m_DeadSince.try_emplace(p_Id, p_Now).first->second;
    const bool s_Paired = RecentPair(p_Id);
    const double s_Confirm = !s_Paired && (p_FirstSight || m_KnownDown.count(p_Id)) ? m_Config.deathConfirmDown : m_Config.deathConfirm;

    if (p_Now - s_Since < s_Confirm)
        return false;

    const bool s_Ours = OwnerOf(p_Id) == p_Ours || s_Paired;

    if (s_Ours || m_World.KilledHere(p_Id)) {
        p_Decided = true;
        m_DeadSince.erase(p_Id);
        return true;
    }

    if (p_Now - s_Since > m_Config.killEvidenceWait) {
        p_Decided = true;
        m_DeadSince.erase(p_Id);
        Log(LogLevel::Info, "npc", "%016llx reads as dead here, but the partner's game runs it and nothing killed it here: not told, their game decides",
            static_cast<unsigned long long>(p_Id));
    }

    return false;
}

void Session::UpdateNpcsHost(double p_Now) {
    if (!IsSynced())
        return;

    const auto s_Time = static_cast<uint32_t>(static_cast<uint64_t>(p_Now * 1000.0));
    const uint64_t s_LocalPair = m_PairOut.Id();
    for (const auto& s_Npc : Npcs()) {
        if (s_Npc.id == s_LocalPair)
            continue;
        const bool s_Alive = s_Npc.Alive();
        // Alive until a death is told (or settled as not ours to tell); one dead at first sight too.
        auto [s_It, s_Inserted] = m_HostNpcAlive.try_emplace(s_Npc.id, true);

        if (s_Alive) {
            s_It->second = true;
            m_DeadSince.erase(s_Npc.id);
        }
        else if (s_It->second) {
            bool s_Decided = false;

            if (MayTellDeath(s_Npc.id, s_Inserted, p_Now, NpcOwner_Host, s_Decided))
                m_Conn->SendReliable(MsgType::NpcDied, Encode(MakeNpcOutcome(s_Npc, s_Time)));

            if (s_Decided)
                s_It->second = false;
        }

        ReportNpcKnockout(s_Npc, s_Time);
    }
}

void Session::UpdateNpcsClient(float p_Dt) {
    if (!IsSynced())
        return;

    (void)p_Dt;

    const auto s_Time = static_cast<uint32_t>(static_cast<uint64_t>(m_TickNow * 1000.0));
    const uint64_t s_LocalPair = m_PairOut.Id();
    for (const auto& s_Npc : Npcs()) {
        if (s_Npc.id == s_LocalPair)
            continue;
        const bool s_Alive = s_Npc.Alive();
        const bool s_HostDead = m_HostDead.count(s_Npc.id) != 0;

        if (s_HostDead) {
            if (s_Alive && m_KillApplied.insert(s_Npc.id).second)
                m_World.KillNpc(s_Npc.id);
        }
        else {
            const auto s_Prev = m_ClientNpcAlive.find(s_Npc.id);
            const bool s_FirstSight = s_Prev == m_ClientNpcAlive.end();
            const bool s_Paired = RecentPair(s_Npc.id);

            // Killed here: ask the host, who owns NPCs, to make it official (once it is ours to
            // tell: see MayTellDeath).
            if (!s_Alive && (s_FirstSight ? s_Paired : s_Prev->second)) {
                bool s_Decided = false;

                if (MayTellDeath(s_Npc.id, s_FirstSight, m_TickNow, NpcOwner_Client, s_Decided) && m_KillRequested.insert(s_Npc.id).second)
                    m_Conn->SendReliable(MsgType::NpcKillRequest, Encode(MakeNpcOutcome(s_Npc, s_Time)));

                if (!s_Decided)
                    continue; // still alive to us until settled
            }
        }

        if (s_Alive)
            m_DeadSince.erase(s_Npc.id);

        m_ClientNpcAlive[s_Npc.id] = s_Alive;

        ReportNpcKnockout(s_Npc, s_Time);
    }
}

void Session::ReportNpcKnockout(const NpcState& p_Npc, uint32_t p_TimeMs) {
    if (!p_Npc.Alive())
        return;
    if (!KnockedOut(p_Npc)) {
        m_KnownDown.erase(p_Npc.id);
        return;
    }
    if (m_KnownDown.insert(p_Npc.id).second)
        m_Conn->SendReliable(MsgType::NpcKnockedOut, Encode(MakeNpcOutcome(p_Npc, p_TimeMs)));
}

void Session::UpdateLink(double p_Now) {
    if (!m_Conn || p_Now < m_NextLinkCheck)
        return;

    m_NextLinkCheck = p_Now + 0.5;
    const ConnectionStats s_Stats = m_Conn->Stats();

    if (s_Stats.rttMs > 0.0)
        m_MinRtt = std::min(m_MinRtt, s_Stats.rttMs);

    // Reliable messages piling up, or the round trip well above its best, for 1.5 s on end: the
    // link can't carry what we send (a mission's first moments send a burst, and a hitch delays
    // one ack: neither counts). NPC detail goes at half the rate until it has been fine for 4 s.
    const bool s_Struggling = s_Stats.reliablePending > 48 ||
        (s_Stats.rttMs > 0.0 && m_MinRtt < 1e8 && s_Stats.rttMs > m_MinRtt * 2.0 + 120.0);
    m_StruggleChecks = s_Struggling ? m_StruggleChecks + 1 : 0;

    if (m_StruggleChecks >= 3) {
        m_CongestedSeen = p_Now;

        if (!m_Congested)
            Log(LogLevel::Info, "net", "link struggling, sending less NPC detail:%s", LinkSummary().c_str());

        if (!m_Congested && IsSynced() && p_Now - m_CongestionToldAt > 60.0) {
            m_CongestionToldAt = p_Now;
            m_World.Notify("The connection is struggling: sending less NPC detail until it recovers.");
        }

        m_Congested = true;
    }
    else if (m_Congested && p_Now - m_CongestedSeen > 4.0) {
        m_Congested = false;
        Log(LogLevel::Info, "net", "link recovered:%s", LinkSummary().c_str());
    }

    if (p_Now - m_LinkBytesAt >= 1.0) {
        if (m_LinkBytesAt > 0.0)
            m_SendKbps = static_cast<double>(s_Stats.bytesSent - m_LinkBytes) * 8.0 / 1000.0 / (p_Now - m_LinkBytesAt);

        m_LinkBytes = s_Stats.bytesSent;
        m_LinkBytesAt = p_Now;
    }
}

void Session::OnLocalRestart(const std::string& p_Scene) {
    if (m_Conn && m_State == SessionState::Connected)
        m_Conn->SendReliable(MsgType::Restart, Encode(MsgRestart { p_Scene }));
}

void Session::UpdatePause() {
    if (!IsSynced())
        return;

    if (const bool s_Paused = m_World.IsLocallyPaused(); s_Paused != m_SentPause) {
        m_SentPause = s_Paused;
        m_Conn->SendReliable(MsgType::Pause, Encode(MsgPause { static_cast<uint8_t>(s_Paused ? 1 : 0) }));
    }
}

NpcOwnership Session::SampleOwner(const NpcState& p_Npc, uint8_t p_Owner, uint32_t p_Version,
    OwnerReason p_Reason, double p_Now) const {
    NpcOwnership s_Result { p_Npc.id, p_Owner, p_Version, p_Npc.xf };
    s_Result.reason = p_Reason;
    s_Result.sampleMs = static_cast<uint32_t>(static_cast<uint64_t>(p_Now * 1000.0));
    if (const auto s_Last = m_NpcSent.find(p_Npc.id); s_Last != m_NpcSent.end() && OwnerOf(p_Npc.id) == MyOwner())
        EstimateMotion(s_Result, s_Last->second.xf, p_Now - s_Last->second.time);
    if ((p_Npc.flags & NpcFlag_AnimatedRoot) && Length(p_Npc.rootOffset) <= 10.f)
        s_Result.root = Transform { p_Npc.xf.pos + p_Npc.rootOffset, p_Npc.rootRotation };
    return s_Result;
}

void Session::SendOwners(HandoffPhase p_Phase, const std::vector<NpcOwnership>& p_Entries) {
    for (size_t i = 0; i < p_Entries.size(); i += kMaxOwnershipsPerMsg) {
        MsgNpcOwners s_Msg;
        s_Msg.epoch = m_Epoch;
        s_Msg.phase = p_Phase;
        s_Msg.owners.assign(p_Entries.begin() + i, p_Entries.begin() + std::min(p_Entries.size(), i + kMaxOwnershipsPerMsg));
        m_Conn->SendReliable(MsgType::NpcOwners, Encode(s_Msg));
    }
}

bool Session::CanDirectStoryActor(uint64_t p_Id) const {
    const auto s_Active = [&](const auto& p_Claims) {
        const auto s_It = p_Claims.find(p_Id);
        return s_It != p_Claims.end() && s_It->second > m_TickNow;
    };
    return p_Id && m_Role == SessionRole::Host && IsSynced() && OwnerOf(p_Id) == NpcOwner_Host &&
        !m_Puppeted.contains(p_Id) && !InContact(p_Id) && !s_Active(m_ClientContactUntil) && !s_Active(m_ClientChasedUntil);
}

bool Session::PrepareNpc(const NpcOwnership& p_Change) {
    // The placement itself can expose native movement since the last checkpoint.
    return !InContact(p_Change.id) && m_Puppeted.contains(p_Change.id) && m_World.CanResumeNpc(p_Change.id) &&
        m_World.SetNpcTransform(p_Change.id, p_Change.xf, p_Change.root) == NpcPlacement::Applied &&
        m_World.CanResumeNpc(p_Change.id);
}

void Session::ReceiveOwners(const MsgNpcOwners& p_Message, double p_Now) {
    if (m_Role == SessionRole::Host) {
        if (p_Message.phase != HandoffPhase::Ready && p_Message.phase != HandoffPhase::Refused)
            return;
        std::vector<NpcOwnership> s_Recover;
        for (const auto& s_Reply : p_Message.owners) {
            const auto s_It = m_NpcOwner.find(s_Reply.id);
            if (s_It == m_NpcOwner.end() || !s_It->second.Matches(s_Reply))
                continue;
            auto& s_Transfer = s_It->second;
            auto& s_Offer = s_Transfer.offer;
            if (p_Message.phase == HandoffPhase::Refused) {
                // The receiver became unavailable between Ready and Commit.
                // Restore the last host seed under a fresh generation.
                if (s_Transfer.phase == NpcDriver::Phase::AwaitingSnapshot) {
                    s_Offer.owner = NpcOwner_Host;
                    s_Offer.authority = ++m_NextAuthority;
                    s_Offer.reason = OwnerReason::Recovery;
                    s_Recover.push_back(s_Offer);
                }
                s_Transfer.phase = NpcDriver::Phase::Stable;
                continue;
            }
            if (s_Transfer.expires <= p_Now || s_Offer.authority <= AuthorityOf(s_Reply.id))
                continue;
            if (s_Offer.owner == NpcOwner_Host) {
                // Only a current guest driver may supply a position.
                s_Offer.xf = s_Reply.xf;
                s_Offer.root = s_Reply.root;
                s_Offer.sampleMs = s_Reply.sampleMs;
                s_Offer.velocity = s_Reply.velocity;
                s_Offer.angularVelocity = s_Reply.angularVelocity;
            }
            s_Transfer.phase = NpcDriver::Phase::Ready;
            m_NextOwnerCheck = std::min(m_NextOwnerCheck, p_Now);
        }
        SendOwners(HandoffPhase::Commit, s_Recover);
        SetOwners(s_Recover);
        return;
    }
    if (p_Message.phase != HandoffPhase::Offer && p_Message.phase != HandoffPhase::Commit)
        return;

    std::vector<NpcOwnership> s_Ready, s_Refused, s_Changes;
    for (const auto& s_Item : p_Message.owners) {
        if (s_Item.authority <= AuthorityOf(s_Item.id))
            continue;
        if (p_Message.phase == HandoffPhase::Commit) {
            if (s_Item.owner == MyOwner() && NeedsPreparation(s_Item.reason) && !PrepareNpc(s_Item))
                s_Refused.push_back(s_Item);
            else
                s_Changes.push_back(s_Item);
            continue;
        }
        const auto& s_Npcs = Npcs();
        const auto s_Npc = std::ranges::find(s_Npcs, s_Item.id, &NpcState::id);
        if (s_Item.owner == OwnerOf(s_Item.id) || !NeedsPreparation(s_Item.reason) ||
            s_Npc == s_Npcs.end() || !s_Npc->Alive() || KnockedOut(*s_Npc) || InContact(s_Item.id) ||
            (s_Item.reason == OwnerReason::Proximity && ((s_Npc->flags & NpcFlag_StoryScene) ||
                s_Npc->tension >= m_Config.ownerBusyTension)) ||
            (s_Item.owner == MyOwner() && !PrepareNpc(s_Item))) {
            s_Refused.push_back(s_Item);
            continue;
        }
        s_Ready.push_back(s_Item.owner == MyOwner() ? s_Item :
            SampleOwner(*s_Npc, s_Item.owner, s_Item.authority, s_Item.reason, p_Now));
    }
    SendOwners(HandoffPhase::Ready, s_Ready);
    SendOwners(HandoffPhase::Refused, s_Refused);
    SetOwners(s_Changes);
}

void Session::SetOwners(const std::vector<NpcOwnership>& p_Changes) {
    m_LogCount.ownerChanges += static_cast<uint32_t>(p_Changes.size());

    if (!p_Changes.empty() && m_World.LogEnabled(LogLevel::Debug)) {
        size_t s_ToClient = 0;
        std::string s_Ids;

        for (const auto& s_Change : p_Changes) {
            s_ToClient += s_Change.owner == NpcOwner_Client ? 1 : 0;

            if (s_Ids.size() < 200) {
                char s_Id[24];
                std::snprintf(s_Id, sizeof(s_Id), " %llx%s", static_cast<unsigned long long>(s_Change.id), s_Change.owner == NpcOwner_Client ? ">c" : ">h");
                s_Ids += s_Id;
            }
        }

        Log(LogLevel::Debug, "npc", "%zu NPCs change hands (%zu to the client, %zu to the host):%s%s", p_Changes.size(), s_ToClient,
            p_Changes.size() - s_ToClient, s_Ids.c_str(), s_Ids.size() >= 200 ? " ..." : "");
    }

    for (const auto& s_Change : p_Changes) {
        const uint64_t s_Id = s_Change.id;
        if (s_Change.authority <= AuthorityOf(s_Id))
            continue;

        m_NpcOwner[s_Id].Commit(s_Change, s_Change.owner == MyOwner(), m_TickNow);
        m_World.ClearNpcPose(s_Id);
        m_Puppets.erase(s_Id);
        m_PoseSent.erase(s_Id);
        m_NpcSent.erase(s_Id);

        // Both games start from the outgoing driver's location. A player already
        // in a paired interaction keeps the game's own alignment for that action.
        const auto& s_Npcs = Npcs();
        const auto s_Npc = std::ranges::find(s_Npcs, s_Id, &NpcState::id);
        const bool s_RunningScene = s_Change.owner == MyOwner() && s_Npc != s_Npcs.end() && (s_Npc->flags & NpcFlag_StoryScene);
        const bool s_Prepared = s_Change.owner == MyOwner() && NeedsPreparation(s_Change.reason);
        if (!s_Prepared && !InContact(s_Id) && !s_RunningScene &&
            m_World.SetNpcTransform(s_Id, s_Change.xf, s_Change.root) != NpcPlacement::Applied)
            Log(LogLevel::Debug, "npc", "handoff placement blocked for %016llx", static_cast<unsigned long long>(s_Id));
        Log(LogLevel::Debug, "npc", "handoff %016llx version=%u driver=%u reason=%s sample=%u xyz=%.2f,%.2f,%.2f "
            "root=%d rootZ=%.2f speed=%.2f angular=%.2f",
            static_cast<unsigned long long>(s_Id), s_Change.authority, unsigned(s_Change.owner), OwnerReasonName(s_Change.reason),
            s_Change.sampleMs, s_Change.xf.pos.x, s_Change.xf.pos.y, s_Change.xf.pos.z, int(!!s_Change.root),
            s_Change.root ? s_Change.root->pos.z : 0.f, Length(s_Change.velocity), Length(s_Change.angularVelocity));
        if (s_Change.owner == MyOwner()) {
            m_NpcSent.emplace(s_Id, SentNpc { s_Change.xf, -100.0, 0, {}, m_NpcTick, {} });
        }
        else {
            auto& s_Puppet = m_Puppets[s_Id];
            s_Puppet.latest = { s_Change.xf, s_Change.root };
            s_Puppet.present = true;
        }
    }

    if (!p_Changes.empty())
        m_NpcCacheValid = false; // the new driver must publish the seeded location
    ReconcilePuppets();
}

bool Session::HasRemoteNpc(uint64_t p_Id) const {
    const auto s_It = m_Puppets.find(p_Id);
    return s_It != m_Puppets.end() && s_It->second.present;
}

// Replicas keep their driver during gaps in UDP. Only an explicit removal, a new
// owner, or a genuine local interaction can return the actor to this game's AI.
void Session::ReconcilePuppets() {
    const auto& s_Npcs = Npcs();
    std::unordered_set<uint64_t> s_Listed;
    s_Listed.reserve(s_Npcs.size());
    for (const auto& s_Npc : s_Npcs) {
        s_Listed.insert(s_Npc.id);
        const bool s_Want = s_Npc.Alive() && !KnockedOut(s_Npc) && OwnerOf(s_Npc.id) != MyOwner() && !InContact(s_Npc.id) &&
            HasRemoteNpc(s_Npc.id);
        const bool s_Is = m_Puppeted.count(s_Npc.id) != 0;

        if (s_Want == s_Is)
            continue;

        if (s_Want) {
            m_Puppeted.insert(s_Npc.id);
            ++m_LogCount.puppetsOn;
        }
        else {
            // Why, for the log: the partner's stream for it stopped (all else still wanted it).
            const bool s_Stale = s_Npc.Alive() && !KnockedOut(s_Npc) && OwnerOf(s_Npc.id) != MyOwner() && !InContact(s_Npc.id);
            m_LogCount.staleReleased += s_Stale ? 1 : 0;
            ++m_LogCount.puppetsOff;
            Log(LogLevel::Debug, "npc", "%016llx runs its own AI again: %s", static_cast<unsigned long long>(s_Npc.id),
                s_Stale ? "absent in the owner's game" : !s_Npc.Alive() ? "dead" : KnockedOut(s_Npc) ? "knocked out" :
                InContact(s_Npc.id) ? "our 47 is on it" : "ours to run now");
            m_Puppeted.erase(s_Npc.id);
            m_World.ClearNpcPose(s_Npc.id);
            if (const auto s_Puppet = m_Puppets.find(s_Npc.id); s_Puppet != m_Puppets.end()) {
                s_Puppet->second.posed = false;
                s_Puppet->second.lastPlacement.reset();
            }
        }

        if (s_Want)
            Log(LogLevel::Debug, "npc", "%016llx is a puppet of the partner's game now", static_cast<unsigned long long>(s_Npc.id));

        m_World.SetNpcPuppet(s_Npc.id, s_Want);
    }

    std::erase_if(m_Puppeted, [&](uint64_t p_Id) {
        if (s_Listed.contains(p_Id))
            return false;
        ++m_LogCount.puppetsOff;
        m_World.ClearNpcPose(p_Id);
        m_World.SetNpcPuppet(p_Id, false);
        return true;
    });
}

void Session::ReleasePuppets() {
    for (const uint64_t s_Id : m_Puppeted) {
        m_World.ClearNpcPose(s_Id);
        m_World.SetNpcPuppet(s_Id, false);
    }

    m_Puppeted.clear();
    m_Puppets.clear();
    m_NpcOwner.clear();
    m_Investigating.clear();
    m_ClientInvestigating.clear();
    m_ClientContactUntil.clear();
    m_ClientChasedUntil.clear();
    m_ClientStoryClaims.clear();
    m_SceneEpisodes.clear();
    m_SentStoryClaims.clear();
    m_ClaimedUntil.clear();
    m_ClaimToldUntil.clear();
    m_ContactId = 0;
    m_ContactUntil = -1.0;
    m_NpcSent.clear();
    m_PoseSent.clear();
    m_HaveRemoteAvatar = false;
    m_World.WatchNpcPoses({});
}

void Session::UpdateSharedNpcs(double p_Now) {
    if (!IsSynced())
        return;

    // Re-evaluate the same policy for new offers and for replies in flight.
    if (p_Now >= m_NextOwnerCheck) {
        m_NextOwnerCheck = p_Now + m_Config.ownerCheckInterval;
        std::erase_if(m_Investigating, [p_Now](const auto& p_Claim) { return p_Claim.second <= p_Now; });
        Transform s_Local;

        if (m_Role == SessionRole::Client) {
            for (const auto& s_Npc : Npcs()) {
                if (!(s_Npc.flags & NpcFlag_StoryScene) || !s_Npc.Alive() || KnockedOut(s_Npc))
                    continue;
                const auto s_Kind = m_World.IsLocalStoryTalkActive(s_Npc.id) ? NpcClaim_StoryTalk : NpcClaim_StoryScene;
                auto& s_Claim = m_SentStoryClaims[s_Npc.id];
                if (p_Now >= s_Claim.until || s_Claim.kind != s_Kind) {
                    m_Conn->SendReliable(MsgType::NpcClaim, Encode(MsgNpcClaim { m_Epoch, s_Npc.id, 20, s_Kind }));
                    s_Claim = { p_Now + 1.0, s_Kind };
                }
            }
            std::erase_if(m_SentStoryClaims, [p_Now](const auto& p_Claim) { return p_Claim.second.until < p_Now - 2.0; });
        }

        if (m_Role == SessionRole::Host && m_HaveRemoteAvatar && m_World.GetLocalAvatar(s_Local)) {
            const auto& s_Npcs = Npcs();
            std::vector<NpcOwnership> s_Changes, s_Offers;
            const auto s_Expired = [p_Now](const auto& p_Claim) { return p_Claim.second <= p_Now; };
            std::erase_if(m_ClientContactUntil, s_Expired);
            std::erase_if(m_ClientChasedUntil, s_Expired);
            std::erase_if(m_ClientInvestigating, s_Expired);
            std::erase_if(m_ClientStoryClaims, [p_Now](const auto& p_Claim) { return p_Claim.second.until <= p_Now; });

            for (const auto& s_Npc : s_Npcs) {
                const auto s_Id = s_Npc.id;
                auto& s_State = m_NpcOwner[s_Id];
                if (!s_Npc.Alive() || KnockedOut(s_Npc)) {
                    if (s_State.Negotiating())
                        s_State.phase = NpcDriver::Phase::Stable;
                    m_SceneEpisodes.erase(s_Id);
                    continue;
                }
                // Explicit withdrawal has no donor to negotiate with. Keep the
                // live host actor where it is and fence out the old generation.
                if (s_State.phase == NpcDriver::Phase::Absent) {
                    const auto& p = s_Npc.xf.pos;
                    if (std::abs(p.x) <= 1e5f && std::abs(p.y) <= 1e5f && std::abs(p.z) <= 1e5f &&
                        std::isfinite(Dot(s_Npc.xf.rot, s_Npc.xf.rot)) && Dot(s_Npc.xf.rot, s_Npc.xf.rot) > 1e-6f)
                        s_Changes.push_back(SampleOwner(s_Npc, NpcOwner_Host, ++m_NextAuthority, OwnerReason::Recovery, p_Now));
                    continue;
                }
                const auto s_Owner = s_State.owner;
                const auto s_Driver = m_Puppets.find(s_Id);
                const auto* s_Remote = s_Owner == NpcOwner_Client && s_Driver != m_Puppets.end() && s_Driver->second.present
                    ? &s_Driver->second.latest : nullptr;
                const auto& s_At = s_Remote ? s_Remote->xf.pos : s_Npc.xf.pos;
                const auto s_Client = m_ClientStoryClaims.find(s_Id);
                // Both games run a story scene's script, each on its own clock, so one copy
                // starts or ends before the other. A one-sided claim says who should drive only
                // while the other game's copy has not run at all: once both have, the claim
                // that is left is the same scene's tail, and the NPC stays where it is.
                const bool s_HostScene = (s_Npc.flags & NpcFlag_StoryScene) != 0;
                const bool s_ClientScene = s_Client != m_ClientStoryClaims.end();
                bool s_SceneInBoth = false;
                if (s_HostScene || s_ClientScene) {
                    auto& s_Episode = m_SceneEpisodes[s_Id];
                    s_Episode.host |= s_HostScene;
                    s_Episode.client |= s_ClientScene;
                    s_SceneInBoth = s_Episode.host && s_Episode.client;
                }
                else {
                    m_SceneEpisodes.erase(s_Id);
                }
                const NpcClaims s_Claims {
                    .hostContact = InContact(s_Id),
                    .clientContact = m_ClientContactUntil.contains(s_Id),
                    .clientChase = m_ClientChasedUntil.contains(s_Id),
                    .directed = m_World.HostDirectsStoryActor(s_Id),
                    .hostTalk = m_World.IsLocalStoryTalkActive(s_Id),
                    .clientTalk = s_Client != m_ClientStoryClaims.end() && s_Client->second.kind == NpcClaim_StoryTalk,
                    .hostScene = s_HostScene || s_SceneInBoth,
                    .clientScene = s_ClientScene || s_SceneInBoth,
                    .hostInvestigation = m_Investigating.contains(s_Id),
                    .clientInvestigation = m_ClientInvestigating.contains(s_Id),
                    .held = s_Npc.tension >= m_Config.ownerBusyTension ||
                        (s_State.changedAt >= 0 && p_Now - s_State.changedAt < m_Config.ownerHoldTime),
                    .talkTarget = m_World.IsStoryTalkTarget(s_Id)
                };
                const auto [s_Wanted, s_Reason] = ChooseNpcOwner(s_Claims, s_Owner,
                    Distance(s_Local.pos, s_At), Distance(m_RemoteAvatarLast.pos, s_At), m_Config);
                s_State.Reconsider(s_Wanted, s_Reason, p_Now);
                if (s_Wanted == s_Owner)
                    continue;

                if (!NeedsPreparation(s_Reason)) {
                    auto s_Change = SampleOwner(s_Npc, s_Wanted, ++m_NextAuthority, s_Reason, p_Now);
                    if (s_Remote) {
                        s_Change.xf = s_Remote->xf;
                        s_Change.root = s_Remote->root;
                        s_Change.sampleMs = s_Driver->second.motionTimeMs;
                    }
                    s_Changes.push_back(s_Change);
                    continue;
                }
                if (s_State.phase == NpcDriver::Phase::Stable) {
                    auto s_Offer = SampleOwner(s_Npc, s_Wanted, ++m_NextAuthority, s_Reason, p_Now);
                    s_State.Propose(s_Offer, p_Now);
                    s_Offers.push_back(s_Offer);
                    continue;
                }
                if (s_State.phase != NpcDriver::Phase::Ready)
                    continue;

                if (s_Wanted == NpcOwner_Host) {
                    // A snapshot can overtake Ready. Both timestamps are from
                    // the guest in the same generation, so keep its newer sample.
                    auto& s_Seed = s_State.offer;
                    if (s_Remote && s_Driver->second.hasMotionTime &&
                        static_cast<int32_t>(s_Driver->second.motionTimeMs - s_Seed.sampleMs) > 0) {
                        const auto s_Previous = s_Seed.xf;
                        s_Seed.xf = s_Remote->xf;
                        s_Seed.root = s_Remote->root;
                        EstimateMotion(s_Seed, s_Previous, (s_Driver->second.motionTimeMs - s_Seed.sampleMs) * .001);
                        s_Seed.sampleMs = s_Driver->second.motionTimeMs;
                    }
                    if (PrepareNpc(s_Seed))
                        s_Changes.push_back(s_Seed);
                    else
                        s_State.phase = NpcDriver::Phase::Stable;
                }
                else {
                    // Refresh at commit after re-evaluating every claim.
                    s_Changes.push_back(SampleOwner(s_Npc, s_Wanted, s_State.offer.authority, s_Reason, p_Now));
                }
            }

            {
                float s_Nearest = 1e9f;
                size_t s_Alert = 0;
                Vec3 s_Spot {};
                float s_SpotFrom = 1e9f;
                for (const auto& s_Npc : s_Npcs) {
                    s_Nearest = std::min(s_Nearest, Distance(m_RemoteAvatarLast.pos, s_Npc.xf.pos));
                    s_Alert += s_Npc.tension >= 4 ? 1 : 0;

                    // A calm NPC some way from our player, past ownerHostKeepRange (where a partner
                    // standing there would take it and those around it over): for the in-game test.
                    const float s_Want = m_Config.ownerHostKeepRange + 15.f;

                    if (const float s_D = Distance(s_Local.pos, s_Npc.xf.pos); s_Npc.Alive() && s_Npc.tension < 4 && s_D > m_Config.ownerHostKeepRange + 5.f &&
                        std::abs(s_D - s_Want) < std::abs(s_SpotFrom - s_Want)) {
                        s_Spot = s_Npc.xf.pos;
                        s_SpotFrom = s_D;
                    }
                }
                char s_Text[220];
                std::snprintf(s_Text, sizeof(s_Text), "%zu npcs, %zu alert, nearest to partner %.1f m, partner at %.1f %.1f %.1f, %zu changes, spot %.1f %.1f %.1f",
                    s_Npcs.size(), s_Alert, s_Nearest, m_RemoteAvatarLast.pos.x, m_RemoteAvatarLast.pos.y, m_RemoteAvatarLast.pos.z,
                    s_Changes.size(), s_Spot.x, s_Spot.y, s_Spot.z);
                m_OwnerCheck = s_Text;
            }

            SendOwners(HandoffPhase::Offer, s_Offers);
            SendOwners(HandoffPhase::Commit, s_Changes);

            SetOwners(s_Changes);
        }
        else
            ReconcilePuppets(); // NPCs that appeared or died since
    }

    // The NPCs we run, to the partner: those that moved, and every one now and then. Those far
    // from the partner (who only sees them from afar) a quarter as often.
    if (p_Now >= m_NextNpcSend) {
        m_NextNpcSend = std::max(m_NextNpcSend + m_Config.npcInterval * RateScale(), p_Now);

        MsgNpcSnapshot s_Snapshot;
        s_Snapshot.epoch = m_Epoch;
        s_Snapshot.tick = ++m_NpcTick;
        s_Snapshot.timeMs = static_cast<uint32_t>(static_cast<uint64_t>(p_Now * 1000.0));

        const auto s_SendChunk = [&](bool p_Reliable = false) {
            if (!s_Snapshot.npcs.empty()) {
                if (p_Reliable)
                    m_Conn->SendReliable(MsgType::NpcSnapshot, Encode(s_Snapshot));
                else
                    m_Conn->SendUnreliable(MsgType::NpcSnapshot, Encode(s_Snapshot));
                ++m_LogCount.snapshotsOut;
                m_LogCount.npcsOut += static_cast<uint32_t>(s_Snapshot.npcs.size());
            }

            s_Snapshot.npcs.clear();
        };

        for (const auto& s_Npc : Npcs()) {
            if (OwnerOf(s_Npc.id) != MyOwner())
                continue;

            const auto s_Sent = m_NpcSent.find(s_Npc.id);
            if (s_Sent != m_NpcSent.end())
                s_Sent->second.seenTick = m_NpcTick;
            if (!s_Npc.Alive() || KnockedOut(s_Npc))
                continue;

            const bool s_RefreshDue = s_Sent == m_NpcSent.end() || s_Sent->second.flags != s_Npc.flags ||
                p_Now - s_Sent->second.time >= c_NpcRefreshInterval;

            if (!s_RefreshDue && Distance(s_Sent->second.xf.pos, s_Npc.xf.pos) < c_NpcMoveThreshold &&
                AngleBetween(s_Sent->second.xf.rot, s_Npc.xf.rot) < c_NpcTurnThreshold &&
                (!(s_Npc.flags & NpcFlag_AnimatedRoot) || (AngleBetween(s_Sent->second.rootRotation, s_Npc.rootRotation) < c_NpcTurnThreshold &&
                    Distance(s_Sent->second.rootOffset, s_Npc.rootOffset) < c_NpcMoveThreshold)))
                continue;

            if (!s_RefreshDue && m_HaveRemoteAvatar && Distance(m_RemoteAvatarLast.pos, s_Npc.xf.pos) > m_Config.npcFarRange &&
                (m_NpcTick + static_cast<uint32_t>(s_Npc.id)) % 4 != 0)
                continue;

            m_NpcSent[s_Npc.id] = { s_Npc.xf, p_Now, s_Npc.flags, s_Npc.rootRotation, m_NpcTick, s_Npc.rootOffset };
            s_Snapshot.npcs.push_back(s_Npc);
            s_Snapshot.npcs.back().authority = AuthorityOf(s_Npc.id);

            if (s_Snapshot.npcs.size() == kMaxNpcsPerSnapshot)
                s_SendChunk();
        }

        s_SendChunk();

        std::erase_if(m_NpcSent, [&](const auto& p_Entry) {
            if (p_Entry.second.seenTick == m_NpcTick)
                return false;
            if (OwnerOf(p_Entry.first) == MyOwner()) {
                s_Snapshot.npcs.push_back({ .id = p_Entry.first, .flags = NpcFlag_Absent, .authority = AuthorityOf(p_Entry.first) });
                if (s_Snapshot.npcs.size() == kMaxNpcsPerSnapshot)
                    s_SendChunk(true);
            }
            m_PoseSent.erase(p_Entry.first);
            return true;
        });
        s_SendChunk(true);
    }

    // Skeleton poses of the NPCs we run that are near the partner, so they animate there too.
    // Without one a puppet walks on its own legs (the orders it had when it became a puppet):
    // standing still while placed along a path it slid, walking while held in place it walked on
    // the spot ("moonwalking"). So every NPC near the partner gets them: the nearest few every
    // round, those further every other or third, and only the bones that changed (a whole pose
    // every couple of seconds). One a little past the edge stays in a while, so an NPC there
    // doesn't flick between its pose and its own legs.
    if (p_Now >= m_NextNpcPoseSend && m_HaveRemoteAvatar) {
        m_NextNpcPoseSend = p_Now + m_Config.npcPoseInterval * RateScale();
        ++m_PoseRound;
        std::vector<std::pair<float, size_t>> s_Near;
        const std::unordered_set<uint64_t> s_Before(m_PoseIds.begin(), m_PoseIds.end());
        const auto& s_Npcs = Npcs();

        for (size_t i = 0; i < s_Npcs.size(); ++i) {
            const auto& s_Npc = s_Npcs[i];
            if (!s_Npc.Alive() || KnockedOut(s_Npc) || OwnerOf(s_Npc.id) != MyOwner())
                continue;

            const bool s_Had = s_Before.count(s_Npc.id) != 0;
            const float s_D = Distance(m_RemoteAvatarLast.pos, s_Npc.xf.pos);

            if (const auto s_State = m_NpcOwner.find(s_Npc.id); s_State != m_NpcOwner.end() && s_State->second.poseUntil > p_Now)
                s_Near.emplace_back(-1.f, i);
            else if (s_D < m_Config.npcPoseRange + (s_Had ? 5.f : 0.f))
                s_Near.emplace_back(s_Had ? std::max(0.f, s_D - 3.f) : s_D, i);
        }

        std::sort(s_Near.begin(), s_Near.end());
        const size_t s_Max = m_Congested ? std::max<size_t>(4, m_Config.npcPoseMax / 3) : m_Config.npcPoseMax;

        if (s_Near.size() > s_Max)
            s_Near.resize(s_Max);

        m_PoseIds.clear();

        for (const auto& [s_D, s_Index] : s_Near)
            m_PoseIds.push_back(s_Npcs[s_Index].id);

        m_World.WatchNpcPoses(m_PoseIds);
        m_NpcPoseSend.epoch = m_Epoch;
        m_NpcPoseSend.timeMs = static_cast<uint32_t>(static_cast<uint64_t>(p_Now * 1000.0));
        int s_FullBudget = m_Congested ? 2 : 5;

        for (size_t i = 0; i < s_Near.size(); ++i) {
            const auto [s_D, s_Index] = s_Near[i];
            const auto& s_Npc = s_Npcs[s_Index];
            const auto s_Id = s_Npc.id;
            uint32_t s_Every = s_D < m_Config.npcPoseNear && i < m_Config.npcPoseFullRate ? 1 : s_D < m_Config.npcPoseMid ? 2 : 3;

            if (m_Congested)
                s_Every *= 2;

            if ((m_PoseRound + static_cast<uint32_t>(s_Id)) % s_Every != 0)
                continue;

            if (!m_World.GetNpcPose(s_Id, s_Npc.xf, m_NpcPoseRead) || m_NpcPoseRead.rotations.empty() ||
                m_NpcPoseRead.rotations.size() > kMaxPoseBones)
                continue;

            auto& s_Last = m_PoseSent[s_Id];
            const size_t s_Count = m_NpcPoseRead.rotations.size();
            // A whole pose when the partner may not have one (new, silent a while), else now and
            // then. Only a few whole ones a round: all at once they overflowed what goes out in a
            // frame, and the same NPCs lost theirs every time. One that needs its first waits a
            // round; one due a refresh sends its changes meanwhile.
            const bool s_Needs = s_Last.keyframe.size() != s_Count || p_Now - s_Last.time > c_PoseHold * 0.5;
            const bool s_Full = (s_Needs || p_Now - s_Last.fullAt >= m_Config.npcPoseFullEvery) && s_FullBudget > 0;

            if (s_Needs && !s_Full)
                continue;

            s_FullBudget -= s_Full ? 1 : 0;

            m_NpcPoseSend.id = s_Id;
            m_NpcPoseSend.authority = AuthorityOf(s_Id);
            m_NpcPoseSend.xf = s_Npc.xf;
            m_NpcPoseSend.full = s_Full;
            m_NpcPoseSend.boneCount = static_cast<uint16_t>(s_Count);
            m_NpcPoseSend.rootPos = m_NpcPoseRead.rootPos;
            m_NpcPoseSend.pelvisPos = m_NpcPoseRead.pelvisPos;
            m_NpcPoseSend.rotations.clear();
            m_NpcPoseSend.changed.assign(s_Full ? 0 : (s_Count + 7) / 8, 0);

            if (s_Full) {
                s_Last.keyframe.resize(s_Count);
                s_Last.keyframeTimeMs = m_NpcPoseSend.timeMs;
                s_Last.fullAt = p_Now;
            }
            m_NpcPoseSend.baseTimeMs = s_Last.keyframeTimeMs;
            for (size_t b = 0; b < s_Count; ++b) {
                const Quat s_Q = m_NpcPoseRead.rotations[b];
                const uint32_t s_Packed = PackQuat(s_Q);
                if (s_Full) {
                    s_Last.keyframe[b] = s_Packed;
                    m_NpcPoseSend.rotations.push_back(s_Q);
                }
                else if (s_Packed != s_Last.keyframe[b] && std::fabs(Dot(s_Q, UnpackQuat(s_Last.keyframe[b]))) < 0.99999f) {
                    m_NpcPoseSend.changed[b / 8] |= static_cast<uint8_t>(1u << (b % 8));
                    m_NpcPoseSend.rotations.push_back(s_Q);
                }
            }

            s_Last.time = p_Now;

            const auto s_State = m_NpcOwner.find(s_Id);
            if (s_Full && s_State != m_NpcOwner.end() && s_State->second.poseUntil > p_Now) {
                s_State->second.poseUntil = 0;
                m_Conn->SendReliable(MsgType::NpcPose, Encode(m_NpcPoseSend));
            }
            else
                m_Conn->SendUnreliable(MsgType::NpcPose, Encode(m_NpcPoseSend));
            ++m_LogCount.posesOut;
            m_LogCount.posesFullOut += s_Full ? 1 : 0;
            m_LogCount.poseBonesOut += static_cast<uint32_t>(m_NpcPoseSend.rotations.size());
        }
    }

    UpdatePuppets(p_Now);
}

// Every frame: the partner's NPCs where and how they are there (a moment ago, played back smoothly).
void Session::UpdatePuppets(double p_Now) {
    if (!m_RemotePlaybackTime)
        return;

    const double s_SenderTime = *m_RemotePlaybackTime - std::max(0.0, m_Config.npcInterval - m_Config.avatarInterval);
    ++m_PuppetFrame;

    // (Every half second or so, logging or not: it also finds puppets that won't stay put.)
    if (m_PuppetFrame % 30 == 0)
        MeasurePuppetDrift();

    for (auto& [s_Id, s_Puppet] : m_Puppets) {
        // The partner's takedown victim is placed by that stream (see UpdateAvatar).
        if (!s_Puppet.present || (s_Id == m_VictimId && m_VictimShown) || !m_Puppeted.count(s_Id))
            continue;

        NpcMotion s_Motion = s_Puppet.latest;
        s_Puppet.motion.SampleAt(s_SenderTime, s_Motion);
        // Stationary actors can go two seconds between refreshes. Expire the
        // carried animation offset on the playback clock, even without a packet.
        if (s_Puppet.rootMissingSinceMs &&
            s_SenderTime - UnwrapSenderTime(*s_Puppet.rootMissingSinceMs / 1000.0, s_SenderTime) > 0.5)
            s_Motion.root.reset();

        // Distance does not stop native locomotion. A missed frame lets the local
        // path advance and can seed the next handoff with the wrong transform.
        const auto s_Result = m_World.SetNpcTransform(s_Id, s_Motion.xf, s_Motion.root);
        s_Puppet.lastPlacement = s_Result;
        if (s_Result == NpcPlacement::Applied)
            s_Puppet.placed = s_Motion.xf;
        else {
            auto& s_Count = s_Result == NpcPlacement::Protected ? m_LogCount.protectedMoves :
                s_Result == NpcPlacement::Missing ? m_LogCount.missingMoves : m_LogCount.rejectedMoves;
            if (++s_Count == 1)
                Log(LogLevel::Debug, "npc", "placement blocked for %016llx: %s", static_cast<unsigned long long>(s_Id),
                    s_Result == NpcPlacement::Protected ? "local interaction or down" :
                    s_Result == NpcPlacement::Missing ? "no spatial entity" : "position differed immediately after placement");
        }

        if (p_Now - s_Puppet.lastPose < c_PoseHold && s_Puppet.pose.SampleAt(s_SenderTime, m_NpcPoseScratch)) {
            m_World.ShowNpcPose(s_Id, m_NpcPoseScratch);
            s_Puppet.posed = true;
        }
        else if (s_Puppet.posed) {
            m_World.ClearNpcPose(s_Id);
            s_Puppet.posed = false;
        }
    }
}

// Every 10 s while together (5 s after it starts): where our game has each NPC it lists, so the
// partner's game can measure how far apart the two are (see FinishNpcCheck).
void Session::SendNpcCheck(double p_Now) {
    // The partner's last check, a part of it lost: done with what came (their positions are a
    // second old by now; any later and walking NPCs would look out of place).
    if (m_CheckIn.open && p_Now - m_CheckIn.startedAt > 1.0)
        FinishNpcCheck(p_Now);

    if (!IsSynced()) {
        m_NextNpcCheck = p_Now + 5.0;
        return;
    }

    if (p_Now < m_NextNpcCheck)
        return;

    m_NextNpcCheck = p_Now + 10.0;
    const auto& s_Npcs = Npcs();
    MsgNpcCheck s_Msg;
    s_Msg.epoch = m_Epoch;
    s_Msg.round = ++m_NpcCheckRound;
    s_Msg.total = static_cast<uint16_t>(std::min<size_t>(s_Npcs.size(), 65535));
    s_Msg.parts = static_cast<uint8_t>(std::min<size_t>((s_Npcs.size() + kMaxNpcChecksPerMsg - 1) / kMaxNpcChecksPerMsg, 255));

    if (s_Msg.parts == 0)
        s_Msg.parts = 1;

    for (size_t i = 0; i < s_Msg.parts; ++i) {
        s_Msg.part = static_cast<uint8_t>(i);
        s_Msg.npcs.clear();

        for (size_t j = i * kMaxNpcChecksPerMsg; j < std::min(s_Npcs.size(), (i + 1) * kMaxNpcChecksPerMsg); ++j) {
            const auto& s_Npc = s_Npcs[j];
            NpcCheckEntry s_Entry;
            s_Entry.id = s_Npc.id;
            s_Entry.pos = s_Npc.xf.pos;
            s_Entry.flags = static_cast<uint8_t>((s_Npc.Alive() ? NpcCheck_Alive : 0) | (KnockedOut(s_Npc) ? NpcCheck_Pacified : 0) |
                (OwnerOf(s_Npc.id) == MyOwner() ? NpcCheck_SenderRuns : 0) | (m_Puppeted.count(s_Npc.id) ? NpcCheck_Puppet : 0));
            s_Msg.npcs.push_back(s_Entry);
        }

        m_Conn->SendUnreliable(MsgType::NpcCheck, Encode(s_Msg));
    }
}

void Session::OnNpcCheck(const MsgNpcCheck& p_Msg, double p_Now) {
    // A new round: the last one is done with whatever of it arrived.
    if (m_CheckIn.open && p_Msg.round != m_CheckIn.round)
        FinishNpcCheck(p_Now);

    if (!m_CheckIn.open) {
        if (p_Msg.round == m_CheckDone)
            return; // a part of a check already done (it came late)

        m_CheckIn = {};
        m_CheckIn.open = true;
        m_CheckIn.round = p_Msg.round;
        m_CheckIn.parts = p_Msg.parts;
        m_CheckIn.startedAt = p_Now;
    }

    ++m_CheckIn.got;
    m_CheckIn.npcs.insert(m_CheckIn.npcs.end(), p_Msg.npcs.begin(), p_Msg.npcs.end());

    if (m_CheckIn.got >= m_CheckIn.parts)
        FinishNpcCheck(p_Now);
}

// The partner's positions against ours. Played-back puppets lag their owner by the playback delay
// and the trip, so a walking NPC is a few tenths of a metre apart even when all is well: 1 m is
// "the same place". Over 5 m is out of sync, and the worst are logged with what each game does
// with them, which says why.
void Session::FinishNpcCheck(double p_Now) {
    if (!m_CheckIn.open)
        return;

    m_CheckIn.open = false;
    m_CheckDone = m_CheckIn.round;
    NpcSyncReport r;
    r.at = p_Now;
    r.complete = m_CheckIn.got >= m_CheckIn.parts;

    std::unordered_map<uint64_t, const NpcState*> s_Ours;

    for (const auto& s_Npc : Npcs())
        s_Ours[s_Npc.id] = &s_Npc;

    struct Off {
        float distance;
        uint64_t id;
        std::string why;
    };
    std::vector<Off> s_Worst;
    std::unordered_set<uint64_t> s_Seen;

    for (const auto& s_Theirs : m_CheckIn.npcs) {
        s_Seen.insert(s_Theirs.id);
        const auto s_It = s_Ours.find(s_Theirs.id);

        if (s_It == s_Ours.end()) {
            ++r.onlyTheirs;
            continue;
        }

        const NpcState& s_Mine = *s_It->second;
        const bool s_TheirsUp = (s_Theirs.flags & NpcCheck_Alive) && !(s_Theirs.flags & NpcCheck_Pacified);
        const bool s_MineUp = s_Mine.Alive() && !KnockedOut(s_Mine);

        if (s_TheirsUp != s_MineUp) {
            ++r.lifeDiffers;
            continue;
        }

        ++r.compared;
        const float s_D = Distance(s_Mine.xf.pos, s_Theirs.pos);

        if (s_D < 1.f) {
            ++r.same;
            continue;
        }

        if (s_D <= 5.f)
            ++r.fewMetres;
        else
            ++r.outOfPlace;

        // Why: who runs it, and what the other game does with it.
        std::string s_Why;

        if (!s_TheirsUp)
            s_Why = "a body";
        else if (s_Theirs.flags & NpcCheck_SenderRuns)
            s_Why = std::string("partner runs it; here ") +
                (m_Puppeted.count(s_Theirs.id) ? "a puppet" : HasRemoteNpc(s_Theirs.id) ? "positions arriving, not a puppet yet" :
                                                    InContact(s_Theirs.id) ? "our 47 is on it" : "no positions, our AI runs it");
        else
            s_Why = std::string("we run it; there ") + ((s_Theirs.flags & NpcCheck_Puppet) ? "a puppet" : "not a puppet, their AI runs it");

        if (s_Mine.flags & NpcFlag_StoryScene)
            s_Why += m_World.IsLocalStoryTalkActive(s_Theirs.id) ? ", local talk" : ", local scene";
        if (const auto s_Puppet = m_Puppets.find(s_Theirs.id); s_Puppet != m_Puppets.end() && m_Puppeted.contains(s_Theirs.id)) {
            const auto& s_Copy = s_Puppet->second;
            if (s_Copy.lastPlacement == NpcPlacement::Applied) {
                char s_Detail[80];
                std::snprintf(s_Detail, sizeof(s_Detail), ", moved %.1f m since placement, last target %.1f m from peer",
                    Distance(s_Mine.xf.pos, s_Copy.placed.pos), Distance(s_Theirs.pos, s_Copy.placed.pos));
                s_Why += s_Detail;
            }
            else if (s_Copy.lastPlacement == NpcPlacement::Rejected)
                s_Why += ", placement rejected";
            else if (s_Copy.lastPlacement == NpcPlacement::Protected)
                s_Why += ", placement protected";
            else if (s_Copy.lastPlacement == NpcPlacement::Missing)
                s_Why += ", spatial missing";
            else
                s_Why += ", awaiting placement";
        }
        s_Worst.push_back({ s_D, s_Theirs.id, s_Why });
    }

    for (const auto& [s_Id, s_Npc] : s_Ours)
        r.onlyOurs += s_Seen.count(s_Id) ? 0 : 1;

    std::sort(s_Worst.begin(), s_Worst.end(), [](const Off& a, const Off& b) { return a.distance > b.distance; });

    for (size_t i = 0; i < std::min<size_t>(s_Worst.size(), 6); ++i) {
        char s_Line[224];
        std::snprintf(s_Line, sizeof(s_Line), "%s%016llx %.1f m (%s)", i ? "; " : "", static_cast<unsigned long long>(s_Worst[i].id),
            s_Worst[i].distance, s_Worst[i].why.c_str());
        r.worst += s_Line;
    }

    m_LastCheck = r;
    const LogLevel s_Level = r.outOfPlace > 0 ? LogLevel::Info : LogLevel::Debug;
    Log(s_Level, "check",
        "sync check: %zu NPCs in both games: %zu in the same place, %zu 1-5 m apart, %zu over 5 m; %zu only in the partner's game, "
        "%zu only in ours, %zu alive in one and down in the other%s%s%s",
        r.compared, r.same, r.fewMetres, r.outOfPlace, r.onlyTheirs, r.onlyOurs, r.lifeDiffers, r.complete ? "" : " (part of the check was lost)",
        r.worst.empty() ? "" : ". Worst: ", r.worst.c_str());

    // The whole list, for chasing one NPC (trace only: a few hundred lines).
    if (m_World.LogEnabled(LogLevel::Trace))
        for (const auto& s_Off : s_Worst)
            Log(LogLevel::Trace, "check", "%016llx %.2f m apart (%s)", static_cast<unsigned long long>(s_Off.id), s_Off.distance, s_Off.why.c_str());
}

// How far each puppet got from where we last put it, in this tick's NPC list (taken before this
// frame's placing). The game keeps a puppet's legs going on its last orders: this says how much.
void Session::MeasurePuppetDrift() {
    for (const auto& s_Npc : Npcs()) {
        const auto s_It = m_Puppets.find(s_Npc.id);

        if (s_It == m_Puppets.end() || s_It->second.lastPlacement != NpcPlacement::Applied || !m_Puppeted.count(s_Npc.id))
            continue;

        const float s_Drift = Distance(s_Npc.xf.pos, s_It->second.placed.pos);
        m_LogCount.driftSum += s_Drift;
        ++m_LogCount.driftCount;
        if (s_Drift > m_LogCount.driftMax) {
            m_LogCount.driftMax = s_Drift;
            m_LogCount.driftId = s_Npc.id;
        }

    }
}

std::string Session::LinkSummary() const {
    if (!m_Conn)
        return {};

    const ConnectionStats s_Stats = m_Conn->Stats();
    char s_Text[256];
    std::snprintf(s_Text, sizeof(s_Text), " (rtt %.0f ms, loss %.1f%%, jitter %.0f ms, %llu packets out, %llu in, %llu resent, %zu waiting for an ack%s%s)",
        s_Stats.rttMs, s_Stats.lossPercent, s_Stats.jitterMs, static_cast<unsigned long long>(s_Stats.packetsSent),
        static_cast<unsigned long long>(s_Stats.packetsReceived), static_cast<unsigned long long>(s_Stats.resends), s_Stats.reliablePending,
        s_Stats.packetsForeign ? (", " + std::to_string(s_Stats.packetsForeign) + " from another game at that address").c_str() : "",
        m_ConnectedAt >= 0.0 ? (", connected " + std::to_string(static_cast<int>(m_TickNow - m_ConnectedAt)) + " s").c_str() : "");
    return s_Text;
}

// Every 10 s while connected: the link, and how NPC sharing is doing. The first thing to read in
// a bug report about lag, NPCs out of place or sliding.
void Session::LogStats(double p_Now) {
    if (p_Now < m_NextStatsLog || !m_Conn)
        return;

    const double s_Span = m_LastStatsAt >= 0.0 ? std::max(0.5, p_Now - m_LastStatsAt) : 10.0;
    m_NextStatsLog = p_Now + 10.0;
    m_LastStatsAt = p_Now;
    const ConnectionStats s_Stats = m_Conn->Stats();
    const double s_InKbps = s_Stats.bytesReceived >= m_StatsBytesIn ? (s_Stats.bytesReceived - m_StatsBytesIn) * 8.0 / 1000.0 / s_Span : 0.0;
    const double s_OutKbps = s_Stats.bytesSent >= m_StatsBytesOut ? (s_Stats.bytesSent - m_StatsBytesOut) * 8.0 / 1000.0 / s_Span : 0.0;
    m_StatsBytesIn = s_Stats.bytesReceived;
    m_StatsBytesOut = s_Stats.bytesSent;
    const LogCounters c = m_LogCount;
    m_LogCount = {};

    if (!m_World.LogEnabled(LogLevel::Info))
        return;

    size_t s_Listed = 0, s_Ours = 0, s_Waiting = 0;

    if (IsSynced()) {
        for (const auto& s_Npc : Npcs()) {
            ++s_Listed;

            if (!s_Npc.Alive() || KnockedOut(s_Npc))
                continue;

            if (OwnerOf(s_Npc.id) == MyOwner())
                ++s_Ours;
            else if (!HasRemoteNpc(s_Npc.id))
                ++s_Waiting;
        }
    }

    size_t s_Posed = 0;

    for (const auto& [s_Id, s_Puppet] : m_Puppets)
        if (m_Puppeted.count(s_Id))
            s_Posed += s_Puppet.posed ? 1 : 0;

    Log(LogLevel::Info, "stats",
        "%s | link rtt %.0f ms (best %.0f), ping %.0f ms, loss %.1f%%, jitter %.0f ms, out %.0f kbps, in %.0f kbps, %zu unacked, %llu held a frame, %llu dropped, %llu came late%s"
        " | npcs %zu listed, %zu ours, %zu puppets, %zu theirs without data"
        " | sent %.1f snapshots/s (%.0f npcs/s), %.1f poses/s (%.1f whole, %.0f bones each), %zu posed"
        " | got %.1f snapshots/s (%.0f npcs/s), %.1f poses/s, %u waiting for a whole one, %zu puppets posed"
        " | %u changed hands, puppets +%u -%u (%u absent at owner, %u hit by our 47) | puppet drift avg %.2f m, max %.2f m"
        " | playback delay npcs %.0f ms, partner %.0f ms | worst drift %016llx, placements protected %u missing %u rejected %u",
        IsSynced() ? "together" : "connected, not together", s_Stats.rttMs, m_MinRtt < 1e8 ? m_MinRtt : 0.0, s_Stats.pingMs, s_Stats.lossPercent,
        s_Stats.jitterMs, s_OutKbps, s_InKbps, s_Stats.reliablePending, static_cast<unsigned long long>(s_Stats.unreliableDeferred),
        static_cast<unsigned long long>(s_Stats.unreliableDropped), static_cast<unsigned long long>(s_Stats.unreliableLate),
        m_Congested ? ", struggling" : "",
        s_Listed, s_Ours, m_Puppeted.size(), s_Waiting,
        c.snapshotsOut / s_Span, c.npcsOut / s_Span, c.posesOut / s_Span, c.posesFullOut / s_Span,
        c.posesOut ? static_cast<double>(c.poseBonesOut) / c.posesOut : 0.0, m_PoseIds.size(),
        c.snapshotsIn / s_Span, c.npcsIn / s_Span, c.posesIn / s_Span, c.posesWaiting, s_Posed,
        c.ownerChanges, c.puppetsOn, c.puppetsOff, c.staleReleased, c.claims,
        c.driftCount ? c.driftSum / c.driftCount : 0.0, c.driftMax,
        (m_RemoteAvatar.Delay() + std::max(0.0, m_Config.npcInterval - m_Config.avatarInterval)) * 1000.0, m_RemoteAvatar.Delay() * 1000.0,
        static_cast<unsigned long long>(c.driftId), c.protectedMoves, c.missingMoves, c.rejectedMoves);
}

} // namespace coop
