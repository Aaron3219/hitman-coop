#pragma once

#include <cstdint>
#include <array>
#include <optional>
#include <vector>

#include "coop/Math.h"
#include "coop/BodyHandling.h"

// Copies skeleton poses between characters, so the partner's stand-in moves exactly like the
// partner's 47: walking, running, crouching, subduing, killing, climbing, anything.
//
// Every character's animation network (ZMorphemeEntity) is an IBoneAnimator, and they all share
// one function table. Its second entry computes the frame's pose into an output buffer: bone
// array at +0x08, bone count at +0x10, 32 bytes per bone (rotation quaternion, then position;
// parent-relative). This replaces that table entry with a wrapper that runs the game's own
// function and then either copies the result out (for the local 47) or overwrites it (for the
// stand-in). Poses are computed on the game's worker threads, hence the lock.
namespace PoseHook {
struct Bone {
    float rot[4];
    float pos[4];
};

// Patches the function table found on this animator interface (an IBoneAnimator* of any
// character). Safe to call repeatedly; false if the table couldn't be patched.
bool Install(void* p_AnyMorphemeAnimator);
void Uninstall();
bool Installed();

// Which animators to read from and write to (IBoneAnimator interface pointers), or nullptr.
// When the final animator has the same rig, it applies the stand-in's mapped pose.
// Source channel 0 is the local 47, channel 1 the NPC he is taking down.
void SetSource(void* p_Animator, size_t p_Channel = 0);
void SetVictimSource(void* p_Inner, void* p_Final);
void SetTarget(void* p_Animator);
void SetFinalTarget(void* p_Animator);

// The source's latest pose. False if none has been captured since the last call.
bool TakeSourcePose(std::vector<Bone>& p_Out, size_t p_Channel = 0);
// Samples the pose and its animation transform together, then converts the root to p_Frame.
bool SourcePoseInFrame(const coop::Transform& p_Frame, std::vector<Bone>& p_Out, size_t p_Channel = 0,
    std::optional<coop::Vec3>* p_Grip = nullptr);
// Our 47's victim (see SetVictimSource), from one animator only, so a pair's poses all have one
// bone count: the final (outer) one, which has the paired animation and is what gets drawn, or the
// inner Morpheme one where the outer can't be hooked.
bool VictimPoseInFrame(const coop::Transform& p_Frame, std::vector<Bone>& p_Out, bool p_Final);
// The pose the target is given every frame until cleared. Bones beyond the target's count are
// ignored; translations are only applied to bone 0 and 1 (root and pelvis) unless p_AllPositions,
// so the stand-in keeps its own limb lengths.
void SetTargetPose(const std::vector<Bone>& p_Pose, bool p_AllPositions);
void ClearTargetPose();
// The target's own pose (as its animation made it, before ours), from its last update.
bool TargetNativePose(std::vector<Bone>& p_Out);
// Only these bones of the target pose are used (empty: all). For a skeleton that only partly fits.
void SetTargetMask(const std::vector<uint8_t>& p_Mask);
// Target bone i copies source bone p_Map[i] (-1: keeps its own). Empty: the same index.
void SetTargetMap(const std::vector<int32_t>& p_Map);

// Extra targets (the partner's takedown victims, their NPCs near us): each animator is given its
// pose every frame until cleared. False when all slots are in use. With a frame (a pin) and a pose
// for another skeleton only the root is placed, unless p_FullOnly: then nothing is (a victim's
// pose is all of it or none of it).
bool SetPoseFor(void* p_Animator, const std::vector<Bone>& p_Pose, const coop::Transform* p_Frame = nullptr, bool p_FullOnly = false);
void ClearPoseFor(void* p_Animator);
// What became of an extra target's pose in its animator's updates, since it was set up or last read.
struct ExtraCounts {
    uint32_t applied = 0;     // updates given the whole pose
    uint32_t otherBones = 0;  // the pose was for another bone count (only its root placed, or nothing when full-only)
    uint32_t pinFailed = 0;   // its world matrix couldn't be used, nothing applied
    uint32_t nativeBones = 0; // the animator's own bone count, last seen

    ExtraCounts& operator+=(const ExtraCounts& p_Other) {
        applied += p_Other.applied;
        otherBones += p_Other.otherBones;
        pinFailed += p_Other.pinFailed;
        nativeBones = p_Other.nativeBones ? p_Other.nativeBones : nativeBones;
        return *this;
    }
};
ExtraCounts TakeExtraCounts(void* p_Animator);
// Animators whose own pose is recorded (our NPCs near the partner, sent to them), and the latest.
void SetWatched(const std::vector<void*>& p_Animators);
bool WatchedPose(void* p_Animator, const coop::Transform& p_Frame, std::vector<Bone>& p_Out);
// The outer animator publishes the blended result, including ragdoll and paired animation.
// The Morpheme hook alone sees the pose before those systems have run.
void* BodyAnimator(const void* p_Character);
void WatchAvatar(void* p_Animator);
void WatchBody(void* p_Animator);
void AdvanceFrame();
void SetGripRig(const std::vector<int16_t>& p_Parents, std::array<int32_t, 2> p_Hands);
bool BodyPose(void* p_Animator, const coop::Transform& p_Frame, bool p_HaveGrip,
    std::vector<Bone>& p_Out, bool& p_AtGrip);
// Local ragdolls are sampled independently of 47, including while they are being let go.
void WatchLooseBodies(std::vector<void*>& p_Animators);
bool TakeLooseBodyPose(void* p_Animator, const coop::Vec3& p_Near, uint64_t& p_LastCapture, std::vector<Bone>& p_Out);
// Copy the evaluated local pose. With no expected count, copy the complete rig
// only if it fits p_Copy. Otherwise require a match and copy the requested prefix.
size_t LinkedBodyPose(const void* p_Geometry, size_t p_Count, Bone* p_Out, size_t p_Copy) noexcept;
// A world hip is resolved against the actual model frame in the final
// pose job. Only loose bodies accept a local pose for the drag handoff.
enum class BodyPoseMode { Root, FadingRoot, Loose, Container };
void SetBodyPose(void* p_Animator, const std::optional<coop::Transform>& p_Frame, const std::vector<Bone>& p_Pose,
    BodyPoseMode p_Mode = BodyPoseMode::Root, std::optional<coop::BodyPlacement> p_Placement = {},
    const coop::Pose* p_From = nullptr);
std::optional<coop::BodyPlacement> TakeEvaluatedPlacement(void* p_Animator);
void ClearBodyPose(void* p_Animator);
void ClearBodyPoses();
// Capture the visible root cheaply for actors outside the full-pose budget.
void SetRootSources(const std::vector<void*>& p_Animators);
std::optional<coop::Quat> WorldRootRotation(void* p_Animator, const coop::Transform& p_Frame, void* p_Fallback = nullptr);
// Diagnostics: an extra target's own first bones (before ours) and its bone count.
    uint32_t NativePoseOf(void* p_Animator, std::vector<Bone>& p_Out);
    void ClearExtraPoses();

// World pins. A character the partner's game runs (a puppet) is put where the partner's game has
// it every frame, but its own movement code still runs here on its last orders and turns or
// shifts the body afterwards: players saw NPCs walk north facing south. A pin says where the
// skeleton must stand in the world (rot: x y z w, pos: x y z); the hook then moves the root bone
// by whatever the character's own transform is off, so it is drawn exactly there, posed by the
// partner or by its own animation.
struct Pin {
    void* animator;
    float rot[4];
    float pos[3];
    std::optional<coop::Quat> worldRotation;
    std::optional<coop::Vec3> worldPosition;
    bool rotationOnly = false;
};
// All pins at once, every frame (sorted in place; the vector is left holding the old pins).
void SetPins(std::vector<Pin>& p_Pins);
void ClearPin(void* p_Animator);
void SetPinsOn(bool p_On);
bool PinsOn();
struct PinStats {
    uint32_t pinned = 0;    // characters pinned right now
    int layout = 0;         // the engine's world matrix: 0 not seen yet, 1: 4x4, 2: 4x3
    uint32_t corrected = 0; // pose updates since the last call where the skeleton had to be moved
    uint32_t aligned = 0;   // ... where it stood right already
    uint32_t unusable = 0;  // ... where the world matrix wasn't one (nothing moved)
    float maxAngle = 0.f;   // the largest turn corrected, degrees
    uint32_t angles[5] {};  // corrections by angle: <10, 10-45, 45-80, 80-100, 100+ degrees
};
PinStats TakePinStats();

// Diagnostics for the test channel.
uint32_t SourceBoneCount();
uint32_t TargetBoneCount();
// The stand-in's pose as drawn this frame (each bone relative to its parent, the partner's turns on
// the stand-in's own bone lengths) and the world matrix it was drawn with (rows: x, y, z axes,
// position; row vectors). For the partner's silhouette in Instinct. False until one was seen.
bool TargetWorldPose(std::vector<Bone>& p_Bones, float p_Rows[4][3]);
uint64_t Calls();
uint64_t TargetCalls();
}
