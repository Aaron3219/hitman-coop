#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "Bytes.h"
#include "Catalogue.h"
#include "MissionAct.h"
#include "StateStream.h"
#include "Math.h"

namespace coop {

// Bump on any wire format change. Peers with different values refuse to connect.
// 2: clients only follow the host within the same location, and report their own scene.
// 9: chat, marks, loading notices, knock-outs, compact NPC snapshots.
// 10: player status (alerts, menus, mission stats), mark kinds, what a loading partner loads.
// 11: the host's mod version in Welcome, a player's colour and "away" in their status.
// 16: NPC poses carry only the bones that changed (MsgNpcPose); item and body rest places.
// 19: 0.15.0 (Steam addresses, NPC ownership ranges, deaths told by the game that killed): 0.14.0 can't
//     join it (it would share NPCs by other rules), and updates itself.
// 22: body handling has its own ordered state and position stream.
// 23: the host restores mission state when the peer becomes ready.
// 29: the joining player can identify a previous connection after restarting.
// 30: a fresh connection ID accompanies each session packet.
// 31: visible equipment is sampled with the avatar and carries the model's relative transform.
// 32: body transitions and skeleton samples play on the avatar's timeline.
// 35: animated roots in world space, and held body poses relative to the avatar's grip.
// 38: paired victim poses use the victim's own frame and have an explicit end.
// 39: each pair is numbered, and its end carries the outcome (no separate knock-out or death
//     message for a paired victim).
// 40: container animations identify the prop and retain the stored world-space pose.
// 41: container poses can carry measured world-space hip, chest and head positions.
// 42: drag motion identifies the constrained limb and its world rotation.
// 43: measured torso joints during native dragging and world-space release.
// 44: paired hand-space contact and body root for dragging.
// 45: the story and body-sync branches used different formats under this number.
// 46: name-based conversations and shared NPC authority with local dragging,
//     release poses and support for the extended drag contact format.
// 47: host grants Talk To activations and publishes mission controller state.
// 48 to 53: mission sync, behind switches: the host's values and answered actions
//     (docs/sync-design.md; 50 was another branch's).
// 54: the guest offers the host what only its own game changed.
constexpr uint32_t kProtocolVersion = 54;
constexpr size_t kReconnectKeyLength = 32;

constexpr uint16_t kDefaultPort = 47047;
constexpr size_t kMaxPacketSize = 1200;
constexpr size_t kMaxMessageSize = 1160; // full drag pose, torso measurements, hand-space contact and target
constexpr size_t kMaxStringLen = 512;
constexpr size_t kMaxBricks = 64;
constexpr size_t kMaxEventJson = 900;
constexpr uint16_t kMaxNpcsPerSnapshot = 32;
constexpr uint16_t kMaxAlerts = 160;
// 4 bytes a bone; HITMAN's human rig has 231.
constexpr uint16_t kMaxPoseBones = 256;

enum class MsgType : uint8_t {
    Hello = 1,
    Welcome,
    Reject,
    Disconnect,
    SceneInfo,
    SceneReady,
    AvatarState,
    Outfit,
    NpcSnapshot,
    NpcDied,
    NpcKillRequest,
    MissionEvent,
    Pose,
    VictimPose,
    Item,
    Alerts,
    Skeleton,
    NpcOwners,
    NpcPose,
    Pause,
    Restart,
    Chat,
    Mark,
    Busy,
    NpcKnockedOut,
    PlayerState,
    NpcCheck,
    NpcClaim,
    Body,
    WorldStateEvent,
    CatalogueDigest,
    MissionState,
    MissionCheckpoint,
    MissionRequest,
    MissionAnswer,
    MissionOffer,
    Count,
};

// Messages that can change the mission in the game that gets them: its script, its items, who is
// alive. The guest's own changes are kept until the host has applied those the guest had sent
// (StateStream.h). Presentation and driving (poses, outfits, claims) are not among them. Only reliable
// ones count: a takedown's first frame and its end, which tells the outcome, not the frames between.
constexpr bool ChangesMission(MsgType p_Type) {
    switch (p_Type) {
    case MsgType::MissionEvent:
    case MsgType::MissionRequest:
    case MsgType::MissionOffer:
    case MsgType::Item:
    case MsgType::Body:
    case MsgType::NpcKillRequest:
    case MsgType::NpcKnockedOut:
    case MsgType::VictimPose:
    case MsgType::NpcDied: return true;
    default: return false;
    }
}

const char* MsgTypeName(MsgType p_Type);

struct SceneDesc {
    std::string scene;
    std::vector<std::string> bricks;
    std::string codename;

    // The same scene with the same mission bricks, in any order. The bricks each game picks for its
    // own PC (see IsMachineBrick) are left out: two PCs often don't agree on them.
    bool SameAs(const SceneDesc& p_Other) const;
    bool Empty() const { return scene.empty(); }

    // A brick the game adds for this PC, not for the mission: the simulation quality ones some
    // missions have (New York, Whittleton Creek, Miami...), chosen by the CPU's core count:
    // "intel_6core_skunk.brick", "scenario_flamingo_intel_8cores.brick".
    static bool IsMachineBrick(const std::string& p_Brick);
    // The same scene, its bricks apart by a difficulty's ("difficulty_hard_vermont_skunk.brick").
    bool DiffersInDifficulty(const SceneDesc& p_Other) const;
    // The mission bricks: lowercase and sorted, machine bricks left out.
    std::vector<std::string> MissionBricks() const;

    // The mission's location folder, lowercase: "paris" for ".../scenes/missions/paris/...".
    // Empty when the scene isn't under scenes/missions/.
    std::string Location() const;

    // Both scenes are at the same, known location. Every mission at a location comes with that
    // location, so a player who could start one mission there owns the others too.
    bool SameLocationAs(const SceneDesc& p_Other) const;
};

// "Sapienza" for "coastaltown"; falls back to the folder name.
std::string LocationDisplayName(const std::string& p_Location);

struct OutfitDesc {
    std::string repositoryId; // GUID string of the global outfit kit
    int32_t charset = 0;
    int32_t variation = 0;

    bool operator==(const OutfitDesc& p_Other) const {
        return repositoryId == p_Other.repositoryId && charset == p_Other.charset && variation == p_Other.variation;
    }

    bool operator!=(const OutfitDesc& p_Other) const { return !(*this == p_Other); }
};

enum NpcFlags : uint8_t {
    NpcFlag_Alive = 1 << 0,
    NpcFlag_Pacified = 1 << 1,
    NpcFlag_StoryScene = 1 << 2,
    NpcFlag_Absent = 1 << 3,
    NpcFlag_AnimatedRoot = 1 << 4,
};

struct NpcState {
    uint64_t id = 0; // entity id from the scene template, identical on both machines for the same scene
    Transform xf;
    uint8_t flags = 0;
    uint8_t tension = 0; // its own alert level (EGameTension) in the lister's game; not sent
    uint32_t authority = 0;
    Quat rootRotation; // world-space rotation of the evaluated skeleton root

    bool Alive() const { return (flags & NpcFlag_Alive) != 0; }
};

struct MsgHello {
    uint32_t protocol = kProtocolVersion;
    std::string modVersion;
    std::string gameVersion;
    std::string playerName;
    std::string reconnectKey;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

struct MsgWelcome {
    std::string hostName;
    std::string gameVersion;
    std::string modVersion;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

struct MsgReject {
    std::string reason;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

struct MsgSceneInfo {
    uint32_t epoch = 0;
    SceneDesc scene;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

enum NpcClaimKind : uint8_t { NpcClaim_Contact = 0, NpcClaim_StoryScene = 1, NpcClaim_StoryTalk = 2 };

// Client to host: this game is running a reaction or an authored story scene for the actor.
struct MsgNpcClaim {
    uint32_t epoch = 0;
    uint64_t id = 0;
    // How long the claim is for, in tenths of a second (a hit: 3 s; an NPC looking into a noise
    // its game heard: the length of an investigation).
    uint16_t tenths = 30;
    uint8_t kind = NpcClaim_Contact;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

struct MsgSceneReady {
    uint32_t epoch = 0;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

enum EquipmentSlot : size_t {
    Equipment_RightHand, Equipment_LeftHand, Equipment_FreeBone, Equipment_Back, Equipment_Rifle, Equipment_Count
};

struct EquipmentItem {
    uint64_t id = 0;
    std::string repositoryId;
    Transform relative; // the displayed model relative to the avatar root
    bool attachmentPivot = false;
};

using Equipment = std::array<EquipmentItem, Equipment_Count>;

struct MsgAvatarState {
    uint32_t epoch = 0;
    uint32_t timeMs = 0; // sender clock
    Transform xf;
    Equipment equipment;
    std::optional<Transform> animatedRoot; // the visible root in world space, sampled with xf
    std::optional<Vec3> gripOffset;        // grip in animatedRoot's space

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

MsgAvatarState Lerp(const MsgAvatarState& p_From, const MsgAvatarState& p_To, float p_T);

// The sender's 47's skeleton pose, sent unreliably at the avatar rate.
struct MsgPose {
    uint32_t epoch = 0;
    uint32_t timeMs = 0; // sender clock, same as MsgAvatarState
    Pose pose;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

// How a paired move left its victim, as the game that ran the move settled it.
enum class PairOutcome : uint8_t { None, KnockedOut, Killed };

// An NPC in a paired animation (a takedown, a choke, a fight), streamed by the game whose 47 holds
// it. The pose root is relative to its own world placement. Each pair has its own number; its end
// is sent reliably once the outcome is settled, with where the NPC was let go.
struct MsgVictimPose {
    MsgPose body; // epoch, sender time and the NPC's pose (empty: placement only, hold the last pose)
    uint64_t id = 0;
    uint16_t pair = 0; // the sender's pair number, increasing
    Transform xf;
    uint8_t flags = 0; // NpcFlag_* as the sender sees the NPC
    bool ended = false; // playback applies the outcome and lets the actor go at this sender time
    PairOutcome outcome = PairOutcome::None; // only with ended

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

// An NPC's skeleton pose, from the game that runs it, for its puppet in the other game. Most of
// a walking NPC's 231 bones (face, fingers) hardly move, so a delta describes the bones that
// differ from a named full pose. Each delta can be decoded independently of other deltas.
// Changes for a full pose the receiver hasn't got are dropped
// until the next full one (sent every couple of seconds, and whenever an NPC is new to the sender).
struct MsgNpcPose {
    uint32_t epoch = 0;
    uint32_t timeMs = 0;
    uint64_t id = 0;
    uint32_t authority = 0;
    uint32_t baseTimeMs = 0;
    Transform xf; // the actor frame used to encode this pose's root
    bool full = true;
    uint16_t boneCount = 0;         // the whole skeleton's
    Vec3 rootPos, pelvisPos;        // sent to the millimetre
    std::vector<uint8_t> changed;   // !full: one bit a bone, (boneCount + 7) / 8 bytes
    std::vector<Quat> rotations;    // full: every bone; else the changed ones, in bone order

    // Lays this over p_Base (the receiver's last full pose of this NPC). False if it can't be.
    bool ApplyTo(Pose& p_Base) const;
    bool DecodeAgainst(const Pose& p_Keyframe, uint32_t p_KeyframeTimeMs, Pose& p_Out) const;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

struct MsgOutfit {
    OutfitDesc outfit;
    uint32_t epoch = 0;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

struct MsgNpcSnapshot {
    uint32_t epoch = 0;
    uint32_t tick = 0;
    uint32_t timeMs = 0; // sender clock, for playing it back smoothly
    std::vector<NpcState> npcs;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

struct MsgNpcDied {
    uint32_t epoch = 0;
    uint64_t id = 0;
    uint32_t timeMs = 0;
    std::optional<Transform> placement; // supplied for a paired takedown

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

enum ItemFlags : uint8_t {
    ItemFlag_Taken = 1 << 0, // in someone's hands or pockets, so gone from the world
    // Not an item but a door (id: its scene key), opened or closed by that player.
    ItemFlag_Door = 1 << 1,
    ItemFlag_DoorOpen = 1 << 2,
    ItemFlag_DoorFromFront = 1 << 3, // the player was on the door's +Y side
    // At rest: the receiver holds its copy there a while against its own physics.
    ItemFlag_Rest = 1 << 6,
};

// An item from the scene (same entity id on both machines) that a player took, or put back into
// the world (dropped, placed, thrown: then sent again as it moves, until it settles).
struct ItemChange {
    uint64_t id = 0;
    uint8_t flags = 0;
    Transform xf;
    std::string repositoryId; // an item from a loadout or NPC inventory, recreated on demand

    bool Taken() const { return (flags & ItemFlag_Taken) != 0; }
};

struct MsgItem {
    uint32_t epoch = 0;
    ItemChange change;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

enum class BodyPhase : uint8_t {
    Dragging,
    Dumping,
    Released,
    Settled,
    Hidden,
    NaturalRest, // where the NPC fell, before either player handled it
    Count,
};

// Named contacts, never a rig/physics index from the other machine.
enum class DragLimb : uint8_t { None, LeftHand, RightHand, LeftFoot, RightFoot, Head, Count };

struct DragGrip {
    DragLimb limb = DragLimb::None;
    Quat rotation;
    std::optional<BodyJoints> joints {}; // world space, sampled with the contact
};

struct BodyChange {
    uint64_t id = 0;
    BodyPhase phase = BodyPhase::NaturalRest;
    Transform xf;
    bool dead = false;
    uint64_t container = 0; // destination while dumping, occupied slot only when hidden
    bool overEdge = false;  // ledge/rail disposal, through the landing
    bool closing = false;   // the lid starts closing before the dump animation ends
    DragGrip grip {};       // dragging motion only, independent of the optional pose

    friend BodyChange Lerp(const BodyChange& a, const BodyChange& b, float t) {
        auto result = t < 1.f ? a : b;
        result.xf = coop::Lerp(a.xf, b.xf, t);
        if (a.grip.limb == b.grip.limb)
            result.grip.rotation = Nlerp(a.grip.rotation, b.grip.rotation, t);
        if (t > 0.f && t < 1.f) {
            if (a.grip.limb == b.grip.limb && a.grip.joints && b.grip.joints)
                result.grip.joints = Lerp(*a.grip.joints, *b.grip.joints, t);
            else
                result.grip.joints.reset();
        }
        return result;
    }

    bool Held() const { return phase == BodyPhase::Dragging || phase == BodyPhase::Dumping; }
    bool Loose() const { return !Held() && phase != BodyPhase::Hidden; }
    bool Moving() const { return Held() || phase == BodyPhase::Released; }
    bool Stored() const { return phase == BodyPhase::Hidden && container; }
    bool CanMeasurePose() const { return container || (!overEdge && (phase == BodyPhase::Released || phase == BodyPhase::Settled)); }
    bool WorldPose() const { return Loose() || Stored() || (phase == BodyPhase::Dumping && (overEdge || container)); }
};

// The actor transform is for physics placement. The evaluated root's position and
// rotation are absolute, even when the actor's origin is still back at the ledge.
struct BodyFrame {
    BodyChange change;
    Pose pose;

    friend BodyFrame Lerp(const BodyFrame& a, const BodyFrame& b, float t) {
        if (a.pose.rotations.size() != b.pose.rotations.size())
            return t < 0.5f ? a : b;
        auto s_Change = t < 1.f ? a.change : b.change;
        s_Change.xf = coop::Lerp(a.change.xf, b.change.xf, t);
        return { s_Change, coop::Lerp(a.pose, b.pose, t) };
    }
};

struct MsgBody {
    uint32_t epoch = 0;
    uint32_t sequence = 0; // each motion frame names its reliable phase transition
    BodyChange change;
    uint32_t timeMs = 0;
    enum Update : uint8_t { Transition, Motion, Snapshot } update = Transition;
    Pose pose; // world root for WorldPose(), hand-local with dragContact, otherwise avatar or grip
    bool atGrip = false; // held motion: relative to the grip when set, or 47's animated root

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

// An NPC that is alert in the sender's game, by its own doing there: how alert (EGameTension,
// above ambient). The receiver keeps its copy at least that alert.
struct NpcAlert {
    uint64_t id = 0;
    uint8_t tension = 0;
};

// Every NPC alert in the sender's game, a few times a second (unreliable: the next one replaces it).
struct MsgAlerts {
    uint32_t epoch = 0;
    std::vector<NpcAlert> alerts;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

// The sender's 47's skeleton: each bone's parent (-1 for the root), the layout its poses are in.
// It changes with some outfits, so it is sent again whenever it does (reliable).
struct MsgSkeleton {
    std::vector<int16_t> parents;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

// Shared NPCs: each one is run by one player's game, its owner (whoever is nearer, decided by the
// host), and played as a puppet in the other's.
enum NpcOwner : uint8_t {
    NpcOwner_Host = 0,
    NpcOwner_Client = 1,
};

struct NpcOwnership {
    uint64_t id = 0;
    uint8_t owner = NpcOwner_Host;
    uint32_t authority = 0;
    Transform xf; // the outgoing driver's last position and rotation
};

constexpr size_t kMaxOwnershipsPerMsg = 36;

// Host -> client: owners that changed (an NPC not listed yet is the host's). Reliable.
// Every 10 s, where the sender's game has each NPC it lists (those it runs and those it plays as
// the receiver's puppets), so the receiver can measure how far apart the two games are. Only
// logged and shown (CO-OP > Diagnostics); unreliable, in parts of kMaxNpcChecksPerMsg.
constexpr size_t kMaxNpcChecksPerMsg = 48;
enum NpcCheckFlags : uint8_t {
    NpcCheck_Alive = 1 << 0,
    NpcCheck_Pacified = 1 << 1,
    NpcCheck_SenderRuns = 1 << 2,  // the sender's game runs it (its AI); else it's the receiver's
    NpcCheck_Puppet = 1 << 3,      // the sender plays it from the receiver's stream now
};
struct NpcCheckEntry {
    uint64_t id = 0;
    Vec3 pos;
    uint8_t flags = 0;
};
struct MsgNpcCheck {
    uint32_t epoch = 0;
    uint16_t round = 0;  // which check this part belongs to
    uint8_t part = 0;
    uint8_t parts = 1;
    uint16_t total = 0;  // NPCs in the whole check
    std::vector<NpcCheckEntry> npcs;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

struct MsgNpcOwners {
    uint32_t epoch = 0;
    std::vector<NpcOwnership> owners;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

// The sender's player has a pause menu open (1) or closed it (0). Reliable.
struct MsgPause {
    uint8_t paused = 0;

    void Write(ByteWriter& w) const { w.U8(paused); }
    bool Read(ByteReader& r) { return r.U8(paused) && paused <= 1; }
};

// The sender restarted this mission (the scene); the receiver restarts it too. Reliable.
struct MsgRestart {
    std::string scene;

    void Write(ByteWriter& w) const { w.Str(scene); }
    bool Read(ByteReader& r) { return r.Str(scene, 256); }
};

// A line of chat (or a quick message) from the sender's player. Reliable.
constexpr size_t kMaxChatLen = 160;

// Mission sync (docs/sync-design.md, 4.1 and 4.6). How a sync run begins: the guest says what it has
// switched on, with its catalogue's digest per brick, and the host answers with its own. A brick is
// synced only where both digests are the same; without bricks where there is nothing to sync.
constexpr size_t kMaxDigestsPerMsg = 64;
enum CatalogueFlags : uint8_t {
    CatalogueFlag_Shadow = 1,   // this game's switch for comparing values: the guest's asks the host for them
    CatalogueFlag_Listener = 2, // the test bot, which has every switch on for whatever the game wants: as
                                // the guest it has no catalogue of its own and takes every brick
    CatalogueFlag_Full = 4,     // this game's mission sync switch is on: both must be, to apply
    CatalogueFlag_Acts = 8,     // and its switch for acts as requests (docs/sync-design.md, 4.5)
};

struct MsgCatalogueDigest {
    uint32_t epoch = 0;
    uint32_t run = 0;   // the guest's count of its runs in this session; the host's answer repeats it
    uint8_t flags = 0;
    uint8_t part = 0;
    uint8_t parts = 1;
    std::vector<catalogue::BrickDigest> bricks;

    void Write(ByteWriter& w) const {
        w.U32(epoch);
        w.U32(run);
        w.U8(flags);
        w.U8(part);
        w.U8(parts);
        const size_t n = std::min(bricks.size(), kMaxDigestsPerMsg);
        w.U8(static_cast<uint8_t>(n));
        for (size_t i = 0; i < n; ++i) {
            w.U64(bricks[i].brick);
            w.U64(bricks[i].digest);
        }
    }
    bool Read(ByteReader& r) {
        uint8_t n = 0;
        if (!r.U32(epoch) || !r.U32(run) || !r.U8(flags) || !r.U8(part) || !r.U8(parts) || !r.U8(n))
            return false;
        if (n > kMaxDigestsPerMsg || parts == 0 || part >= parts)
            return r.Fail();
        bricks.resize(n);
        for (auto& b : bricks)
            if (!r.U64(b.brick) || !r.U64(b.digest))
                return false;
        return true;
    }
};

// The host's values of shared keys: a part of the snapshot, or what changed. Reliable, in order.
constexpr size_t kMaxValuesPerMsg = 80;

struct MsgMissionState {
    uint32_t epoch = 0;
    uint8_t snapshot = 0; // 1: a part of the snapshot at the start of a sync run; 2: its last part
    uint32_t guestApplied = 0; // how many of the guest's messages (ChangesMission) the host had applied
    std::vector<std::pair<uint64_t, state::Value>> values;

    void Write(ByteWriter& w) const {
        w.U32(epoch);
        w.U8(snapshot);
        w.U32(guestApplied);
        const size_t n = std::min(values.size(), kMaxValuesPerMsg);
        w.U8(static_cast<uint8_t>(n));
        for (size_t i = 0; i < n; ++i) {
            const auto& [k, v] = values[i];
            w.U64(k);
            w.U8(static_cast<uint8_t>(v.kind));
            w.I32(static_cast<int32_t>(v.i));
        }
    }
    bool Read(ByteReader& r) {
        uint8_t n = 0;
        if (!r.U32(epoch) || !r.U8(snapshot) || !r.U32(guestApplied) || !r.U8(n))
            return false;
        if (n > kMaxValuesPerMsg || snapshot > 2)
            return r.Fail();
        values.resize(n);
        for (auto& [k, v] : values) {
            uint8_t kind = 0;
            if (!r.U64(k) || !r.U8(kind))
                return false;
            int32_t i = 0;
            if (kind > static_cast<uint8_t>(state::Value::Kind::Int))
                return r.Fail();
            if (!r.I32(i))
                return false;
            v = { static_cast<state::Value::Kind>(kind), i };
        }
        return true;
    }
};

// Host to guest, every half second after that tick's values (docs/sync-design.md, 4.6).
struct MsgMissionCheckpoint {
    uint32_t epoch = 0;
    uint32_t guestApplied = 0; // as in MsgMissionState

    void Write(ByteWriter& w) const { w.U32(epoch); w.U32(guestApplied); }
    bool Read(ByteReader& r) { return r.U32(epoch) && r.U32(guestApplied); }
};

// Guest to host: an act of the guest's player, held in its game until the host answers (4.5).
struct MsgMissionRequest {
    uint32_t epoch = 0;
    uint32_t id = 0;      // the guest's number for it
    uint64_t key = 0;
    uint32_t pin = 0;
    uint8_t kind = 0;     // what the pin carries (the mod's script sync)
    uint32_t bits = 0;

    void Write(ByteWriter& w) const { w.U32(epoch); w.U32(id); w.U64(key); w.U32(pin); w.U8(kind); w.U32(bits); }
    bool Read(ByteReader& r) {
        return r.U32(epoch) && r.U32(id) && r.U64(key) && r.U32(pin) && r.U8(kind) && r.U32(bits);
    }
};

// Host to guest: exactly one for every request.
struct MsgMissionAnswer {
    uint32_t epoch = 0;
    uint32_t id = 0;     // the request it answers
    uint8_t verdict = 0; // ActVerdict: Done, Impossible, Busy or AlreadySo

    void Write(ByteWriter& w) const { w.U32(epoch); w.U32(id); w.U8(verdict); }
    bool Read(ByteReader& r) {
        return r.U32(epoch) && r.U32(id) && r.U8(verdict) && (verdict <= static_cast<uint8_t>(ActVerdict::AlreadySo) || r.Fail());
    }
};

// Guest to host: values its own game changed and no message told of (docs/sync-design.md, 4.6). The host
// takes each only while it holds the base. No answer: its values and the next checkpoint say it.
constexpr size_t kMaxOffersPerMsg = 32;

struct MsgMissionOffer {
    uint32_t epoch = 0;
    std::vector<state::Offer> offers;

    void Write(ByteWriter& w) const {
        w.U32(epoch);
        const size_t n = std::min(offers.size(), kMaxOffersPerMsg);
        w.U8(static_cast<uint8_t>(n));
        for (size_t i = 0; i < n; ++i) {
            w.U64(offers[i].key);
            w.U8(static_cast<uint8_t>(offers[i].value.kind));
            w.I32(static_cast<int32_t>(offers[i].value.i));
            w.I32(static_cast<int32_t>(offers[i].base.i));
        }
    }
    bool Read(ByteReader& r) {
        uint8_t n = 0;
        if (!r.U32(epoch) || !r.U8(n))
            return false;
        if (n > kMaxOffersPerMsg)
            return r.Fail();
        offers.resize(n);
        for (auto& o : offers) {
            uint8_t kind = 0;
            int32_t value = 0, base = 0;
            if (!r.U64(o.key) || !r.U8(kind))
                return false;
            if (kind > static_cast<uint8_t>(state::Value::Kind::Int))
                return r.Fail();
            if (!r.I32(value) || !r.I32(base))
                return false;
            o.value = { static_cast<state::Value::Kind>(kind), value };
            o.base = { o.value.kind, base };
        }
        return true;
    }
};

struct MsgChat {
    uint8_t quick = 0; // 1: one of the quick messages (shown highlighted)
    std::string text;

    void Write(ByteWriter& w) const { w.U8(quick); w.Str(text); }
    bool Read(ByteReader& r) { return r.U8(quick) && quick <= 1 && r.Str(text, kMaxChatLen); }
};

// The sender's player marked an NPC (by id) or, with id 0, a place, for the receiver to see. Reliable.
enum MarkKind : uint8_t {
    MarkKind_Normal = 0,
    MarkKind_Danger = 1, // "watch out" (marked twice in a row)
    MarkKind_Remove = 2, // the sender took their mark back
};

struct MsgMark {
    uint32_t epoch = 0;
    uint64_t id = 0;
    Vec3 pos;
    uint8_t kind = MarkKind_Normal;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

// The sender's game is about to stall (loading or clearing a mission) for up to that many seconds,
// so the receiver waits that long before calling it timed out; 0: busy no more. Reliable, flushed
// at once. With the loading stage it is at (LoadStage_*) and the scene it loads, if it knows.
enum LoadStage : uint8_t {
    LoadStage_None = 0,
    LoadStage_Clearing,
    LoadStage_Loading,
    LoadStage_Preparing,
    LoadStage_Activating,
    LoadStage_Starting,
    LoadStage_Count,
};

const char* LoadStageName(uint8_t p_Stage);

struct MsgBusy {
    uint16_t seconds = 0;
    uint8_t stage = LoadStage_None;
    std::string scene;

    void Write(ByteWriter& w) const { w.U16(seconds); w.U8(stage); w.Str(scene); }
    bool Read(ByteReader& r) { return r.U16(seconds) && seconds <= 600 && r.U8(stage) && stage < LoadStage_Count && r.Str(scene, 256); }
};

// What the sender's player is up to, and their mission so far: their part of the co-op HUD, the
// team's Silent Assassin watch and the debrief. Unreliable, a few times a second.
enum PlayerFlags : uint8_t {
    PlayerFlag_Trespassing = 1 << 0,
    PlayerFlag_EvidenceGone = 1 << 1, // camera footage of them destroyed or erased
    PlayerFlag_Away = 1 << 2,         // their game isn't the window in front (they tabbed out)
};

// The NPCs' alert level around the player, as the game names it ("Ambient", "AlertedLow", ...).
enum Threat : uint8_t {
    Threat_Calm = 0,
    Threat_AlertedLow,
    Threat_AlertedHigh,
    Threat_Hunted,
    Threat_Arrest,
    Threat_Combat,
    Threat_Count,
};

struct PlayerStats {
    uint16_t kills = 0;          // everyone they killed (targets too)
    uint16_t targets = 0;
    uint16_t knockouts = 0;
    uint16_t nonTargetKills = 0;
    uint16_t spotted = 0;        // times an NPC spotted them
    uint16_t bodiesFound = 0;
    uint16_t recorded = 0;       // times a security camera caught them
    uint16_t challenges = 0;

    bool operator==(const PlayerStats&) const = default;
};

struct MsgPlayerState {
    uint8_t flags = 0;
    uint8_t threat = Threat_Calm;
    uint8_t menu = 0;            // the game menu they have open (EGameUIMenu + 1), 0: none
    uint32_t colour = 0;         // the colour they picked for themselves (0xRRGGBB), 0: the default
    PlayerStats stats;

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
    bool operator==(const MsgPlayerState&) const = default;
};

struct MsgMissionEvent {
    std::string name;
    std::string json;
    uint32_t epoch = 0; // 0 for notifications, otherwise the mission run the event mutates

    void Write(ByteWriter& w) const;
    bool Read(ByteReader& r);
};

// Quaternion components quantized to int16, renormalized on read.
void WriteTransform(ByteWriter& w, const Transform& p_Xf);
bool ReadTransform(ByteReader& r, Transform& p_Xf);

// Decode a message payload into T. Fails on trailing garbage too.
template <class T>
bool Decode(const std::vector<uint8_t>& p_Payload, T& p_Out) {
    ByteReader s_Reader(p_Payload);
    return p_Out.Read(s_Reader) && s_Reader.AtEnd();
}

template <class T>
std::vector<uint8_t> Encode(const T& p_Msg) {
    ByteWriter s_Writer;
    p_Msg.Write(s_Writer);
    return std::move(s_Writer.Data());
}

} // namespace coop
