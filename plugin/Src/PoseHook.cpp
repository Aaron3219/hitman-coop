#include "PoseHook.h"
#include "CrashGuards.h"
#include <unordered_map>

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <utility>
#include <mutex>
#include <shared_mutex>

#include <DirectXMath.h>

namespace {
// The pose update entry's arguments: (this, input pose, output pose, world matrix, then up to
// three more that are passed through untouched).
using UpdateFn = void (*)(void*, void*, uint8_t*, const void*, uint64_t, uint64_t, uint64_t);

constexpr size_t c_UpdateSlot = 1;

struct PoseSample {
    std::vector<PoseHook::Bone> bones;
    float world[16] {};
    uint64_t capturedAt = 0;
    uint64_t frame = 0;
    bool final = false;
};

std::mutex g_Mutex;
void** g_Table = nullptr;
UpdateFn g_Original = nullptr;

void** g_BodyTable = nullptr;
UpdateFn g_BodyOriginal = nullptr;
std::mutex g_BodyMutex;
std::atomic<void*> g_BodySource { nullptr };
std::atomic<void*> g_AvatarAnimator { nullptr };
std::atomic<void*> g_FinalTarget { nullptr };
std::atomic<uint64_t> g_FinalTargetFrame { 0 };
std::atomic<uint64_t> g_Frame { 1 };
std::array<PoseSample, 2> g_AvatarSamples;
std::array<PoseSample, 2> g_BodySamples;
std::unordered_map<void*, PoseSample> g_LooseBodySamples;
std::vector<int32_t> g_GripParents;
std::array<int32_t, 2> g_Hands { -1, -1 };
std::atomic<int> g_BodyWorldLayout { 0 };
struct BodyPlayback {
    std::vector<PoseHook::Bone> bones;
    std::optional<coop::Transform> frame;
    PoseHook::BodyPoseMode mode = PoseHook::BodyPoseMode::Root;
    std::optional<coop::DragRelease> release;
    std::optional<coop::BodyPlacement> requested, evaluated;
    uint64_t releasedAt = 0;
};
constexpr uint64_t c_ReleaseBlendMs = 180;
std::unordered_map<void*, BodyPlayback> g_BodyPlayback;
// Most pose jobs are for living NPCs, even when the scene contains replicated bodies.
// Skip the body mutex on those jobs unless their animator hashes to a watched bucket.
std::array<std::atomic<uint32_t>, 256> g_BodyBuckets {};

std::atomic<uint32_t>& BodyBucket(void* p_Animator) {
    const auto s_Address = reinterpret_cast<uintptr_t>(p_Animator);
    return g_BodyBuckets[((s_Address >> 5) ^ (s_Address >> 13)) % g_BodyBuckets.size()];
}

constexpr size_t c_Channels = 2;
// A captured pose older than this is stale: its animator has stopped updating (or was swapped).
constexpr uint64_t c_SampleMaxAgeMs = 150;
// A world matrix counts as the character's only within this many metres (squared) of it.
constexpr float c_NearSquared = 6.f * 6.f;
constexpr size_t c_Extras = 64;  // the partner's victim and their NPCs near us (puppets)
constexpr size_t c_Watched = 40; // our NPCs near the partner, whose poses we send (Session's npcPoseMax and some)

std::atomic<void*> g_Sources[c_Channels] {};
std::atomic<void*> g_FinalVictimSource { nullptr };
PoseSample g_FinalVictimPose;
std::atomic<void*> g_Target { nullptr };
std::atomic<void*> g_Extras[c_Extras] {};
std::vector<PoseHook::Bone> g_ExtraPoses[c_Extras];
std::optional<PoseHook::Pin> g_ExtraPins[c_Extras];
std::vector<PoseHook::Bone> g_ExtraNative[c_Extras]; // the target's own first bones, before ours
uint32_t g_ExtraNativeCount[c_Extras] {};
bool g_ExtraFullOnly[c_Extras] {};          // every bone or nothing (the partner's victim)
PoseHook::ExtraCounts g_ExtraCounts[c_Extras]; // since the slot was set up or last read
std::atomic<void*> g_Watched[c_Watched] {};
PoseSample g_WatchedPoses[c_Watched];
std::atomic<uint64_t> g_Calls { 0 };
std::atomic<uint64_t> g_TargetCalls { 0 }; // the target's own pose updates (is it still animating?)
std::atomic<uint32_t> g_SourceCount { 0 };
std::atomic<uint32_t> g_TargetCount { 0 };

PoseSample g_SourcePoses[c_Channels];
bool g_SourceFresh[c_Channels] {};
std::vector<PoseHook::Bone> g_TargetPose;
bool g_HasTargetPose = false;
bool g_AllPositions = false;
std::vector<PoseHook::Bone> g_TargetNative; // the target's own pose, before ours
std::vector<uint8_t> g_TargetMask;          // bones of ours to use (empty: all)
std::vector<int32_t> g_TargetMap; // per target bone, the source bone it copies (-1: its own; empty: same index)

// World pins (see PoseHook.h): where each pinned character's skeleton must be, sorted by animator.
std::shared_mutex g_PinMutex;
std::vector<PoseHook::Pin> g_Pins;
std::atomic<uint32_t> g_PinCount { 0 };
std::atomic<bool> g_PinsOn { true };
std::atomic<int> g_PinLayout { 0 }; // the world matrix argument: 0 not known yet, 1: 4x4 floats, 2: 4x3 floats
std::atomic<uint32_t> g_PinCorrected { 0 }, g_PinAligned { 0 }, g_PinUnusable { 0 };
std::atomic<uint32_t> g_PinMaxAngle { 0 }; // hundredths of a degree, since the stats were last read
std::atomic<uint32_t> g_PinAngles[5] {};     // corrections by angle: <10, 10-45, 45-80, 80-100, 100+ degrees

struct AnimatedRoot {
    PoseHook::Bone root;
    float world[16];
    uint64_t capturedAt = 0;
    bool final = false;
};
std::mutex g_RootMutex;
std::unordered_map<void*, AnimatedRoot> g_RootSources;
std::atomic<bool> g_ReadRoots { false };

// Writes p_Rot over p_Bone's rotation, on the same side of the 4D sphere as the rotation already
// there. q and -q are the same rotation, but the engine blends with the bone's own value, and our
// sign-normalised copies (smallest-three packing) flipped an NPC upside down.
void WriteRotation(PoseHook::Bone& p_Bone, const float* p_Rot) {
    const float s_Dot = p_Bone.rot[0] * p_Rot[0] + p_Bone.rot[1] * p_Rot[1] + p_Bone.rot[2] * p_Rot[2] + p_Bone.rot[3] * p_Rot[3];
    const float s_Sign = s_Dot < 0.f ? -1.f : 1.f;

    for (int i = 0; i < 4; ++i)
        p_Bone.rot[i] = p_Rot[i] * s_Sign;
}

bool FindPin(void* p_Animator, PoseHook::Pin& p_Out) {
    std::shared_lock s_Lock(g_PinMutex);
    const auto s_It = std::lower_bound(g_Pins.begin(), g_Pins.end(), p_Animator,
        [](const PoseHook::Pin& p_Pin, void* p_Key) { return p_Pin.animator < p_Key; });

    if (s_It == g_Pins.end() || s_It->animator != p_Animator)
        return false;

    p_Out = *s_It;
    return true;
}

// The first 16 floats at the world matrix argument, under SEH (it is the engine's pointer).
bool PeekWorld(const void* p_World, float* p_Out) noexcept {
    __try {
        std::memcpy(p_Out, p_World, 16 * sizeof(float));
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Three unit axes at right angles and a finite position: a character's world matrix.
bool Rigid(const float p_Rows[4][3]) {
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 3; ++k)
            if (!std::isfinite(p_Rows[i][k]) || std::fabs(p_Rows[i][k]) > 1e6f)
                return false;

    const auto s_Dot = [&](int a, int b) { return p_Rows[a][0] * p_Rows[b][0] + p_Rows[a][1] * p_Rows[b][1] + p_Rows[a][2] * p_Rows[b][2]; };

    for (int i = 0; i < 3; ++i)
        if (std::fabs(s_Dot(i, i) - 1.f) > 0.05f)
            return false;

    const float s_Det = p_Rows[0][0] * (p_Rows[1][1] * p_Rows[2][2] - p_Rows[1][2] * p_Rows[2][1]) -
        p_Rows[0][1] * (p_Rows[1][0] * p_Rows[2][2] - p_Rows[1][2] * p_Rows[2][0]) +
        p_Rows[0][2] * (p_Rows[1][0] * p_Rows[2][1] - p_Rows[1][1] * p_Rows[2][0]);
    return std::fabs(s_Det - 1.f) < 0.1f && std::fabs(s_Dot(0, 1)) < 0.05f &&
        std::fabs(s_Dot(0, 2)) < 0.05f && std::fabs(s_Dot(1, 2)) < 0.05f;
}

// The world matrix argument as rows (x, y, z axes, position), in the layout it has. Which layout
// that is is found from the data itself, once, and kept: only a matrix that is rigid and within a
// few metres of where the character was put counts, so a build that passes something else here
// never moves a bone.
bool WorldRows(const float* p_Raw, const float* p_Near, float p_Rows[4][3], bool p_CheckLocation,
    std::atomic<int>& p_Layout = g_PinLayout) {
    const auto s_Try = [&](int p_Layout, bool p_RequireNear) {
        const int s_Stride = p_Layout == 1 ? 4 : 3;

        for (int i = 0; i < 4; ++i)
            for (int k = 0; k < 3; ++k)
                p_Rows[i][k] = p_Raw[i * s_Stride + k];

        if (p_Layout == 1 && (std::fabs(p_Raw[3]) > 0.01f || std::fabs(p_Raw[7]) > 0.01f || std::fabs(p_Raw[11]) > 0.01f))
            return false;

        const float s_X = p_Rows[3][0] - p_Near[0], s_Y = p_Rows[3][1] - p_Near[1], s_Z = p_Rows[3][2] - p_Near[2];
        return Rigid(p_Rows) && (!p_RequireNear || s_X * s_X + s_Y * s_Y + s_Z * s_Z < c_NearSquared);
    };

    if (const int s_Known = p_Layout.load(std::memory_order_relaxed))
        return s_Try(s_Known, p_CheckLocation);

    for (const int s_Layout : { 1, 2 }) {
        if (s_Try(s_Layout, true)) {
            p_Layout.store(s_Layout, std::memory_order_relaxed);
            return true;
        }
    }

    return false;
}

DirectX::XMMATRIX WorldMatrix(const float p_Rows[4][3]) {
    return DirectX::XMMatrixSet(p_Rows[0][0], p_Rows[0][1], p_Rows[0][2], 0.f, p_Rows[1][0], p_Rows[1][1], p_Rows[1][2], 0.f,
        p_Rows[2][0], p_Rows[2][1], p_Rows[2][2], 0.f, p_Rows[3][0], p_Rows[3][1], p_Rows[3][2], 1.f);
}

void CapturePose(PoseSample& p_Sample, const PoseHook::Bone* p_Bones, uint32_t p_Count, const void* p_World, bool p_Final = false) {
    p_Sample.bones.assign(p_Bones, p_Bones + p_Count);
    p_Sample.capturedAt = p_World && PeekWorld(p_World, p_Sample.world) ? GetTickCount64() : 0;
    p_Sample.final = p_Final;
}

void CaptureAttachmentPose(std::array<PoseSample, 2>& p_Samples, const PoseHook::Bone* p_Bones, uint32_t p_Count,
    const void* p_World, bool p_Final) {
    const uint64_t s_Frame = g_Frame.load(std::memory_order_relaxed);
    auto& s_Latest = p_Samples.front();
    if (s_Latest.frame == s_Frame && s_Latest.capturedAt && s_Latest.final && !p_Final)
        return;
    float s_World[16];
    if (!p_World || !PeekWorld(p_World, s_World))
        return;
    if (s_Latest.frame != s_Frame)
        std::swap(p_Samples[0], p_Samples[1]);
    s_Latest.bones.assign(p_Bones, p_Bones + p_Count);
    std::memcpy(s_Latest.world, s_World, sizeof(s_World));
    s_Latest.capturedAt = GetTickCount64();
    s_Latest.frame = s_Frame;
    s_Latest.final = p_Final;
}

bool SampleWorldRoot(const PoseSample& p_Sample, const coop::Vec3& p_Near, coop::Transform& p_Out, bool p_CheckLocation = true) {
    using namespace DirectX;
    if (p_Sample.bones.size() < 2 || !p_Sample.capturedAt || GetTickCount64() - p_Sample.capturedAt > c_SampleMaxAgeMs)
        return false;

    const float s_Pos[] { p_Near.x, p_Near.y, p_Near.z };
    float s_Rows[4][3];
    if (!WorldRows(p_Sample.world, s_Pos, s_Rows, p_CheckLocation, p_Sample.final ? g_BodyWorldLayout : g_PinLayout))
        return false;

    const auto& s_Root = p_Sample.bones.front();
    const auto s_Bone = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(s_Root.rot));
    const float s_Length = XMVectorGetX(XMVector4LengthSq(s_Bone));
    if (!std::isfinite(s_Length) || s_Length < 0.1f || !std::isfinite(s_Root.pos[0]) ||
        !std::isfinite(s_Root.pos[1]) || !std::isfinite(s_Root.pos[2]))
        return false;

    XMMATRIX s_From = XMMatrixRotationQuaternion(XMQuaternionNormalize(s_Bone));
    s_From.r[3] = XMVectorSet(s_Root.pos[0], s_Root.pos[1], s_Root.pos[2], 1.f);
    const XMMATRIX s_WorldRoot = s_From * WorldMatrix(s_Rows);
    XMFLOAT4 s_WorldRotation;
    XMStoreFloat4(&s_WorldRotation, XMQuaternionNormalize(XMQuaternionRotationMatrix(s_WorldRoot)));
    p_Out = { { XMVectorGetX(s_WorldRoot.r[3]), XMVectorGetY(s_WorldRoot.r[3]), XMVectorGetZ(s_WorldRoot.r[3]) },
        { s_WorldRotation.x, s_WorldRotation.y, s_WorldRotation.z, s_WorldRotation.w } };
    return true;
}

void RootInFrame(const coop::Transform& p_Root, const coop::Transform& p_Frame, PoseHook::Bone& p_Out) {
    const auto s_Inverse = coop::Conjugate(p_Frame.rot);
    const auto s_Rot = coop::Normalize(coop::Multiply(s_Inverse, p_Root.rot));
    const auto s_At = coop::Rotate(s_Inverse, p_Root.pos - p_Frame.pos);
    const float s_New[] { s_Rot.x, s_Rot.y, s_Rot.z, s_Rot.w };
    WriteRotation(p_Out, s_New);
    p_Out.pos[0] = s_At.x;
    p_Out.pos[1] = s_At.y;
    p_Out.pos[2] = s_At.z;
}

bool PoseInFrame(const PoseSample& p_Sample, const coop::Transform& p_Frame, std::vector<PoseHook::Bone>& p_Out) {
    coop::Transform s_Root;
    if (!SampleWorldRoot(p_Sample, p_Frame.pos, s_Root))
        return false;
    p_Out = p_Sample.bones;
    RootInFrame(s_Root, p_Frame, p_Out.front());
    return true;
}

// Walking the parent chain gives the joint position in the evaluated root's space.
std::optional<coop::Vec3> BoneOffset(const PoseSample& p_Sample, const std::vector<int32_t>& p_Parents, int32_t p_Bone) {
    if (p_Sample.bones.size() != p_Parents.size() || p_Bone <= 0 || static_cast<size_t>(p_Bone) >= p_Parents.size())
        return std::nullopt;
    coop::Vec3 s_At {};
    for (int32_t i = p_Bone; i > 0;) {
        const auto& s_Bone = p_Sample.bones[i];
        const coop::Quat s_Rotation { s_Bone.rot[0], s_Bone.rot[1], s_Bone.rot[2], s_Bone.rot[3] };
        const float s_Length = coop::Dot(s_Rotation, s_Rotation);
        const int32_t s_Parent = p_Parents[i];
        if (s_Parent < 0 || s_Parent >= i || !std::isfinite(s_Length) || s_Length < 0.1f)
            return std::nullopt;
        s_At = coop::Rotate(coop::Conjugate(coop::Normalize(s_Rotation)), s_At) + coop::Vec3 { s_Bone.pos[0], s_Bone.pos[1], s_Bone.pos[2] };
        i = s_Parent;
    }
    return coop::Length(s_At) <= 3.f ? std::optional(s_At) : std::nullopt;
}

std::optional<coop::Vec3> GripOffset(const PoseSample& p_Avatar) {
    const auto s_Left = BoneOffset(p_Avatar, g_GripParents, g_Hands[0]);
    const auto s_Right = BoneOffset(p_Avatar, g_GripParents, g_Hands[1]);
    return s_Left && s_Right ? std::optional((*s_Left + *s_Right) * 0.5f) : std::nullopt;
}

void CaptureRoot(void* p_Animator, const PoseHook::Bone& p_Root, const void* p_World, bool p_Final) {
    if (!p_World || !g_ReadRoots.load(std::memory_order_relaxed))
        return;
    std::unique_lock s_Lock(g_RootMutex, std::try_to_lock);
    if (!s_Lock)
        return;
    const auto s_It = g_RootSources.find(p_Animator);
    if (s_It == g_RootSources.end() || !PeekWorld(p_World, s_It->second.world))
        return;
    s_It->second.root = p_Root;
    s_It->second.capturedAt = GetTickCount64();
    s_It->second.final = p_Final;
}

template<size_t N>
int PoseSlot(void* p_Animator, const std::atomic<void*> (&p_Slots)[N]) {
    for (size_t i = 0; i < N; ++i)
        if (p_Animator == p_Slots[i].load(std::memory_order_relaxed))
            return static_cast<int>(i);
    return -1;
}

bool ApplyPin(PoseHook::Bone& p_Root, const PoseHook::Pin& p_Pin, const void* p_World,
    std::atomic<int>& p_Layout = g_PinLayout, bool p_Exact = false);

PoseHook::Pin MakePin(void* p_Animator, const coop::Transform& p_Frame) {
    return { p_Animator, { p_Frame.rot.x, p_Frame.rot.y, p_Frame.rot.z, p_Frame.rot.w },
        { p_Frame.pos.x, p_Frame.pos.y, p_Frame.pos.z }, {} };
}

void ApplyExtraPose(void* p_Animator, int p_Slot, PoseHook::Bone* p_Bones, uint32_t p_Count, const void* p_World,
    std::atomic<int>& p_Layout, bool& p_Pinned) {
    if (p_Slot < 0 || p_Animator != g_Extras[p_Slot])
        return;
    if (!g_ExtraNativeCount[p_Slot] || g_ExtraPoses[p_Slot].empty())
        g_ExtraNative[p_Slot].assign(p_Bones, p_Bones + p_Count);
    g_ExtraNativeCount[p_Slot] = p_Count;

    const auto& s_Pose = g_ExtraPoses[p_Slot];
    const auto& s_Pin = g_ExtraPins[p_Slot];
    auto& s_Counts = g_ExtraCounts[p_Slot];
    s_Counts.nativeBones = p_Count;
    if (s_Pose.empty())
        return;
    // A pose for another skeleton (the character's other animator): a pinned slot still gets its
    // placement from the root; a full-only one is left to its own animation.
    const bool s_Whole = s_Pose.size() == p_Count;
    if (!s_Whole) {
        ++s_Counts.otherBones;
        if (!s_Pin || g_ExtraFullOnly[p_Slot])
            return;
    }
    auto s_Root = s_Pose.front();
    if (s_Pin) {
        if (!ApplyPin(s_Root, *s_Pin, p_World, p_Layout)) {
            ++s_Counts.pinFailed;
            return;
        }
        p_Pinned = false;
    }
    s_Counts.applied += s_Whole ? 1 : 0;
    const uint32_t s_Copy = s_Pose.size() == p_Count ? p_Count : 1;
    for (uint32_t i = 0; i < s_Copy; ++i) {
        const auto& s_From = i == 0 ? s_Root : s_Pose[i];
        WriteRotation(p_Bones[i], s_From.rot);
        if (i < 2)
            std::memcpy(p_Bones[i].pos, s_From.pos, sizeof(p_Bones[i].pos));
    }
}

// Moves the root bone so the skeleton stands where the pin says, whatever the character's own
// transform is this frame: root' = root * wanted * actual^-1 (row vectors, as the engine's).
bool ApplyPin(PoseHook::Bone& p_Root, const PoseHook::Pin& p_Pin, const void* p_World,
    std::atomic<int>& p_Layout, bool p_Exact) {
    using namespace DirectX;
    float s_Raw[16];
    float s_Rows[4][3];

    if (!p_World || !PeekWorld(p_World, s_Raw) || !WorldRows(s_Raw, p_Pin.pos, s_Rows, false, p_Layout)) {
        g_PinUnusable.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    const XMMATRIX s_Actual = WorldMatrix(s_Rows);
    XMMATRIX s_Wanted = XMMatrixRotationQuaternion(XMQuaternionNormalize(XMVectorSet(p_Pin.rot[0], p_Pin.rot[1], p_Pin.rot[2], p_Pin.rot[3])));
    s_Wanted.r[3] = XMVectorSet(p_Pin.pos[0], p_Pin.pos[1], p_Pin.pos[2], 1.f);
    XMVECTOR s_Det;
    const XMMATRIX s_ToLocal = XMMatrixInverse(&s_Det, s_Actual);
    const XMMATRIX s_Fix = s_Wanted * s_ToLocal;

    // How far off the character's own transform is: nothing to do when it is where it should be.
    const XMVECTOR s_FixRot = XMQuaternionNormalize(XMQuaternionRotationMatrix(s_Fix));
    const float s_Angle = 2.f * std::acos(std::min(1.f, std::fabs(XMVectorGetW(s_FixRot))));
    const float s_Off = XMVectorGetX(XMVector3Length(s_Fix.r[3]));

    if (!std::isfinite(s_Angle) || !std::isfinite(s_Off)) {
        g_PinUnusable.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const bool s_Aligned = s_Angle < 0.004f && s_Off < 0.004f;
    if (s_Aligned && !p_Exact && !p_Pin.worldRotation && !p_Pin.worldPosition) {
        g_PinAligned.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    XMMATRIX s_Bone = XMMatrixRotationQuaternion(XMQuaternionNormalize(XMVectorSet(p_Root.rot[0], p_Root.rot[1], p_Root.rot[2], p_Root.rot[3])));
    s_Bone.r[3] = XMVectorSet(p_Root.pos[0], p_Root.pos[1], p_Root.pos[2], 1.f);
    XMMATRIX s_Draw = s_Bone * s_Wanted;
    if (p_Pin.worldRotation) {
        const auto& s_Root = *p_Pin.worldRotation;
        const auto s_Translation = s_Draw.r[3];
        s_Draw = XMMatrixRotationQuaternion(XMQuaternionNormalize(XMVectorSet(s_Root.x, s_Root.y, s_Root.z, s_Root.w)));
        s_Draw.r[3] = s_Translation;
    }
    if (p_Pin.worldPosition) {
        const auto& s_Root = *p_Pin.worldPosition;
        s_Draw.r[3] = XMVectorSet(s_Root.x, s_Root.y, s_Root.z, 1.f);
    }
    const XMMATRIX s_New = s_Draw * s_ToLocal;
    XMFLOAT4 s_Rot;
    XMStoreFloat4(&s_Rot, XMQuaternionNormalize(XMQuaternionRotationMatrix(s_New)));
    const float s_Q[4] = { s_Rot.x, s_Rot.y, s_Rot.z, s_Rot.w };
    WriteRotation(p_Root, s_Q);
    p_Root.pos[0] = XMVectorGetX(s_New.r[3]);
    p_Root.pos[1] = XMVectorGetY(s_New.r[3]);
    p_Root.pos[2] = XMVectorGetZ(s_New.r[3]);
    if (s_Aligned) {
        g_PinAligned.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    g_PinCorrected.fetch_add(1, std::memory_order_relaxed);

    const float s_Degrees = s_Angle * 57.29578f;
    g_PinAngles[s_Degrees < 10.f ? 0 : s_Degrees < 45.f ? 1 : s_Degrees < 80.f ? 2 : s_Degrees < 100.f ? 3 : 4].fetch_add(1, std::memory_order_relaxed);
    const uint32_t s_Hundredths = static_cast<uint32_t>(s_Angle * 5729.578f);
    uint32_t s_Max = g_PinMaxAngle.load(std::memory_order_relaxed);

    while (s_Hundredths > s_Max && !g_PinMaxAngle.compare_exchange_weak(s_Max, s_Hundredths, std::memory_order_relaxed)) {}
    return true;
}

bool ReadablePose(const uint8_t* p_Out, PoseHook::Bone*& p_Bones, uint32_t& p_Count) {
    if (!p_Out)
        return false;

    std::memcpy(&p_Bones, p_Out + 0x08, sizeof(p_Bones));
    std::memcpy(&p_Count, p_Out + 0x10, sizeof(p_Count));
    return p_Bones && p_Count > 0 && p_Count < 1024;
}

void CaptureTarget(const PoseHook::Bone* p_Bones, uint32_t p_Count, const void* p_World, std::atomic<int>& p_Layout);

void ApplyTargetPose(PoseHook::Bone* p_Bones, uint32_t p_Count, const void* p_World, const PoseHook::Pin* p_Pin,
    std::atomic<int>& p_Layout, bool p_CopyPose = true) {
    if (p_CopyPose && g_HasTargetPose) {
        const uint32_t s_Copy = g_TargetMap.empty() ? std::min<uint32_t>(p_Count, static_cast<uint32_t>(g_TargetPose.size()))
                                                    : std::min<uint32_t>(p_Count, static_cast<uint32_t>(g_TargetMap.size()));
        for (uint32_t i = 0; i < s_Copy; ++i) {
            if (i < g_TargetMask.size() && !g_TargetMask[i])
                continue;
            const int32_t s_From = g_TargetMap.empty() ? static_cast<int32_t>(i) : g_TargetMap[i];
            if (s_From < 0 || static_cast<size_t>(s_From) >= g_TargetPose.size())
                continue;
            const auto& s_Source = g_TargetPose[s_From];
            WriteRotation(p_Bones[i], s_Source.rot);
            if (g_AllPositions || i < 2)
                std::memcpy(p_Bones[i].pos, s_Source.pos, sizeof(p_Bones[i].pos));
        }
    }
    if (p_Pin)
        ApplyPin(p_Bones[0], *p_Pin, p_World, p_Layout);
    CaptureTarget(p_Bones, p_Count, p_World, p_Layout);
}

void UpdateBody(void* p_This, void* p_In, uint8_t* p_Out, const void* p_World, uint64_t p_A5, uint64_t p_A6, uint64_t p_A7) {
    g_BodyOriginal(p_This, p_In, p_Out, p_World, p_A5, p_A6, p_A7);

    const int s_Watched = PoseSlot(p_This, g_Watched);
    const int s_Extra = PoseSlot(p_This, g_Extras);
    const bool s_SourceVictim = p_This == g_FinalVictimSource.load(std::memory_order_relaxed);
    const bool s_FinalTarget = p_This == g_FinalTarget.load(std::memory_order_relaxed);
    const bool s_BodyOrAvatar = p_This == g_BodySource.load(std::memory_order_relaxed) ||
        p_This == g_AvatarAnimator.load(std::memory_order_relaxed) || BodyBucket(p_This).load(std::memory_order_relaxed) != 0;
    PoseHook::Pin s_Pin;
    bool s_Pinned = g_PinCount.load(std::memory_order_relaxed) && g_PinsOn.load(std::memory_order_relaxed) && FindPin(p_This, s_Pin);
    if (!s_BodyOrAvatar && !s_FinalTarget && !s_SourceVictim && s_Watched < 0 && s_Extra < 0 && !s_Pinned && !g_ReadRoots.load(std::memory_order_relaxed))
        return;

    PoseHook::Bone* s_Bones = nullptr;
    uint32_t s_Count = 0;
    if (!ReadablePose(p_Out, s_Bones, s_Count) || s_Count < 2)
        return;

    if (s_FinalTarget) {
        std::lock_guard s_Lock(g_Mutex);
        if (p_This == g_FinalTarget) {
            g_FinalTargetFrame = g_Frame.load(std::memory_order_relaxed);
            ApplyTargetPose(s_Bones, s_Count, p_World, s_Pinned ? &s_Pin : nullptr, g_BodyWorldLayout, s_Count == g_TargetCount);
        }
        return;
    }

    CaptureRoot(p_This, s_Bones[0], p_World, true);
    if (s_SourceVictim || s_Watched >= 0 || s_Extra >= 0) {
        std::lock_guard s_Lock(g_Mutex);
        if (s_SourceVictim && p_This == g_FinalVictimSource)
            CapturePose(g_FinalVictimPose, s_Bones, s_Count, p_World, true);
        if (s_Watched >= 0 && p_This == g_Watched[s_Watched])
            CapturePose(g_WatchedPoses[s_Watched], s_Bones, s_Count, p_World, true);
        ApplyExtraPose(p_This, s_Extra, s_Bones, s_Count, p_World, g_BodyWorldLayout, s_Pinned);
    }
    if (s_Pinned)
        ApplyPin(s_Bones[0], s_Pin, p_World, g_BodyWorldLayout);
    if (!s_BodyOrAvatar)
        return;

    std::lock_guard s_Lock(g_BodyMutex);
    if (p_This == g_AvatarAnimator)
        CaptureAttachmentPose(g_AvatarSamples, s_Bones, s_Count, p_World, true);
    if (p_This == g_BodySource)
        CaptureAttachmentPose(g_BodySamples, s_Bones, s_Count, p_World, true);

    if (const auto s_Source = g_LooseBodySamples.find(p_This); s_Source != g_LooseBodySamples.end() &&
        GetTickCount64() - s_Source->second.capturedAt >= 32)
        CapturePose(s_Source->second, s_Bones, s_Count, p_World, true);

    const auto s_Playback = g_BodyPlayback.find(p_This);
    if (s_Playback == g_BodyPlayback.end())
        return;

    auto& s_Body = s_Playback->second;
    float s_Weight = 1.f;
    if (s_Body.releasedAt) {
        s_Weight -= static_cast<float>(GetTickCount64() - s_Body.releasedAt) / static_cast<float>(c_ReleaseBlendMs);
        if (s_Weight <= 0.f) {
            g_BodyPlayback.erase(s_Playback);
            BodyBucket(p_This).fetch_sub(1, std::memory_order_relaxed);
            return;
        }
    }
    if (s_Count != s_Body.bones.size())
        return;

    // The local ragdoll still supplies the physics and its own bounds. Replace the evaluated
    // skeleton in the frame it is rendered in, including the offset from its local ragdoll.
    auto s_Root = s_Body.bones.front();
    auto s_Hip = s_Body.bones[1];
    float s_Progress = 1.f;
    if (s_Body.frame && (s_Body.mode == PoseHook::BodyPoseMode::Loose || s_Body.requested)) {
        auto hip = *s_Body.frame;
        if (s_Body.release) {
            s_Progress = s_Body.release->Weight(GetTickCount64());
            if (s_Progress < 1.f)
                hip = coop::Lerp(s_Body.release->hip, hip, s_Progress);
            else
                s_Body.release.reset();
        }
        // The model frame may change between the game thread and this
        // job (drag -> dump, or a new slot). Convert the measured hip at
        // draw time. ApplyPin returns an active rotation, bone 1 is passive.
        PoseHook::Bone local { { 0.f, 0.f, 0.f, 1.f }, {} };
        if (ApplyPin(local, MakePin(p_This, hip), p_World, g_BodyWorldLayout, true)) {
            for (int j = 0; j < 3; ++j) {
                s_Hip.pos[j] = local.pos[j];
                s_Hip.rot[j] = -local.rot[j];
            }
            s_Hip.rot[3] = local.rot[3];
        }
        else if (s_Body.mode == PoseHook::BodyPoseMode::Loose)
            return; // let the native pose stand if this job has no world frame
    }
    else if (s_Body.frame && !ApplyPin(s_Root, MakePin(p_This, *s_Body.frame), p_World, g_BodyWorldLayout, true))
        return;

    for (uint32_t i = 0; i < s_Count; ++i) {
        const auto& s_From = i == 0 ? s_Root : i == 1 ? s_Hip : s_Body.bones[i];
        auto& s_To = s_Bones[i];
        if (i >= 2 && s_Body.release) {
            const auto& q = s_From.rot;
            const auto r = coop::Nlerp(s_Body.release->rotations[i], { q[0], q[1], q[2], q[3] }, s_Progress);
            const float components[] { r.x, r.y, r.z, r.w };
            WriteRotation(s_To, components);
        }
        else if (s_Weight < 1.f) {
            const auto s_Rot = coop::Nlerp({ s_To.rot[0], s_To.rot[1], s_To.rot[2], s_To.rot[3] },
                { s_From.rot[0], s_From.rot[1], s_From.rot[2], s_From.rot[3] }, s_Weight);
            const float s_Components[] { s_Rot.x, s_Rot.y, s_Rot.z, s_Rot.w };
            WriteRotation(s_To, s_Components);
        }
        else
            WriteRotation(s_To, s_From.rot);

        if (i < 2)
            for (int j = 0; j < 3; ++j)
                s_To.pos[j] = s_Weight == 1.f ? s_From.pos[j] : std::lerp(s_To.pos[j], s_From.pos[j], s_Weight);
    }
    s_Body.evaluated = s_Body.requested;
}

void Update(void* p_This, void* p_In, uint8_t* p_Out, const void* p_World, uint64_t p_A5, uint64_t p_A6, uint64_t p_A7) {
    g_Original(p_This, p_In, p_Out, p_World, p_A5, p_A6, p_A7);
    g_Calls.fetch_add(1, std::memory_order_relaxed);

    const int s_Source = PoseSlot(p_This, g_Sources);
    const int s_Extra = PoseSlot(p_This, g_Extras);
    const bool s_IsTarget = p_This == g_Target.load(std::memory_order_relaxed);
    const int s_Watched = PoseSlot(p_This, g_Watched);

    PoseHook::Pin s_Pin;
    bool s_Pinned = g_PinCount.load(std::memory_order_relaxed) && g_PinsOn.load(std::memory_order_relaxed) &&
        FindPin(p_This, s_Pin);
    const bool s_ReadRoots = g_ReadRoots.load(std::memory_order_relaxed);

    if (s_Source < 0 && s_Extra < 0 && !s_IsTarget && s_Watched < 0 && !s_Pinned && !s_ReadRoots)
        return;

    PoseHook::Bone* s_Bones = nullptr;
    uint32_t s_Count = 0;

    if (!ReadablePose(p_Out, s_Bones, s_Count))
        return;

    CaptureRoot(p_This, s_Bones[0], p_World, false);

    if (s_Source < 0 && s_Extra < 0 && !s_IsTarget && s_Watched < 0 && !s_Pinned)
        return;

    // Pinned and nothing else: its own animation, stood where the pin says. No shared state. Only a
    // pinned animator: the partner's stand-in (the target, never pinned) came here too in 0.14.0 and
    // left before the partner's pose was written, so the partner glided about in one standing pose.
    if (s_Pinned && !s_IsTarget && s_Source < 0 && s_Extra < 0 && s_Watched < 0) {
        ApplyPin(s_Bones[0], s_Pin, p_World);
        return;
    }

    std::lock_guard s_Lock(g_Mutex);

    if (s_Watched >= 0 && p_This == g_Watched[s_Watched])
        CapturePose(g_WatchedPoses[s_Watched], s_Bones, s_Count, p_World);

    if (s_Source >= 0 && p_This == g_Sources[s_Source]) {
        if (s_Source == 0)
            g_SourceCount = s_Count;

        CapturePose(g_SourcePoses[s_Source], s_Bones, s_Count, p_World);
        g_SourceFresh[s_Source] = true;
        if (s_Source == 0) {
            std::lock_guard s_BodyLock(g_BodyMutex);
            CaptureAttachmentPose(g_AvatarSamples, s_Bones, s_Count, p_World, false);
        }
    }

    ApplyExtraPose(p_This, s_Extra, s_Bones, s_Count, p_World, g_PinLayout, s_Pinned);

    // After the partner's pose is in: the whole skeleton as it stands in the partner's game.
    if (s_Pinned && !s_IsTarget)
        ApplyPin(s_Bones[0], s_Pin, p_World);

    if (s_IsTarget) {
        g_TargetCalls.fetch_add(1, std::memory_order_relaxed);
        g_TargetCount = s_Count;
        g_TargetNative.assign(s_Bones, s_Bones + s_Count);
        const uint64_t s_LastFinal = g_FinalTargetFrame.load(std::memory_order_relaxed);
        const bool s_FinalEvaluating = s_LastFinal && g_Frame.load(std::memory_order_relaxed) - s_LastFinal <= 1;
        // Absolute root coordinates can be applied at either stage, even when both run.
        const bool s_PinHere = s_Pinned && (!s_FinalEvaluating || (s_Pin.worldRotation && s_Pin.worldPosition));
        ApplyTargetPose(s_Bones, s_Count, p_World, s_PinHere ? &s_Pin : nullptr, g_PinLayout);
    }
}

// The stand-in's final pose and world matrix, kept for TargetWorldPose (under g_Mutex).
std::vector<PoseHook::Bone> g_TargetFinal;
float g_TargetRows[4][3] {};
bool g_TargetRowsOk = false;

void CaptureTarget(const PoseHook::Bone* p_Bones, uint32_t p_Count, const void* p_World, std::atomic<int>& p_Layout) {
    g_TargetFinal.assign(p_Bones, p_Bones + p_Count);
    float s_Raw[16];
    g_TargetRowsOk = false;

    if (!p_World || !PeekWorld(p_World, s_Raw))
        return;

    int s_Layout = p_Layout.load(std::memory_order_relaxed);

    if (!s_Layout)
        s_Layout = std::fabs(s_Raw[3]) < 0.01f && std::fabs(s_Raw[7]) < 0.01f && std::fabs(s_Raw[11]) < 0.01f ? 1 : 2;

    const int s_Stride = s_Layout == 1 ? 4 : 3;

    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 3; ++k)
            g_TargetRows[i][k] = s_Raw[i * s_Stride + k];

    g_TargetRowsOk = Rigid(g_TargetRows);
}

bool Patch(void** p_Slot, void* p_Value) {
    DWORD s_Old = 0;

    if (!VirtualProtect(p_Slot, sizeof(void*), PAGE_READWRITE, &s_Old))
        return false;

    InterlockedExchangePointer(p_Slot, p_Value);
    VirtualProtect(p_Slot, sizeof(void*), s_Old, &s_Old);
    return true;
}

void** BodyAnimatorTable(const void* p_Character, uint32_t p_Offset, void*& p_Animator) noexcept {
    __try {
        auto* s_CharacterAnimator = *reinterpret_cast<uint8_t* const*>(static_cast<const uint8_t*>(p_Character) + p_Offset);
        if (!s_CharacterAnimator)
            return nullptr;

        p_Animator = s_CharacterAnimator + 0x18; // ZHM5Animator's IBoneAnimator subobject
        return *static_cast<void***>(p_Animator);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
}

void* PoseHook::BodyAnimator(const void* p_Character) {
    if (!p_Character)
        return nullptr;

    // ActivateRagdoll calls ZHM5Animator through this field before it activates the
    // character's ragdoll handler. Verify the animator's final-pose entry before patching it.
    static const auto s_Character = CrashGuards::FindAll(
        "48 8B 8D ?? ?? ?? ?? 48 89 BC 24 ?? ?? ?? ?? 33 FF 48 89 BD 30 01 00 00 "
        "48 89 BD 20 01 00 00 48 89 BD 28 01 00 00 48 8B 01 FF 90 A0 00 00 00 48 8B 4D 68");
    static const auto s_Update = CrashGuards::FindAll(
        "4D 85 C0 0F 84 ?? ?? ?? ?? 4C 8B DC 55 56 41 55 41 56 49 8D 6B A8 48 81 EC ?? ?? ?? ?? "
        "48 8D 41 E8 4D 8B F0 48 89 44 24 ?? 4C 8B EA 48 8B 41 50 48 8B F1 48 89 41 70");
    if (s_Character.size() != 1 || s_Update.size() != 1)
        return nullptr;

    uint32_t s_Offset = 0;
    std::memcpy(&s_Offset, reinterpret_cast<const void*>(s_Character.front() + 3), sizeof(s_Offset));
    if (s_Offset < 0x58 || s_Offset >= 0x2e0 || s_Offset % alignof(void*) != 0)
        return nullptr;

    void* s_Animator = nullptr;
    void** s_Table = BodyAnimatorTable(p_Character, s_Offset, s_Animator);
    if (!s_Table)
        return nullptr;
    if (g_BodyTable)
        return s_Table == g_BodyTable ? s_Animator : nullptr;

    // Check the table address before reading a slot from an engine pointer.
    MEMORY_BASIC_INFORMATION s_Info {};
    if (!VirtualQuery(s_Table, &s_Info, sizeof(s_Info)) || s_Info.State != MEM_COMMIT ||
        s_Info.Protect != PAGE_READONLY || s_Info.AllocationBase != GetModuleHandleW(nullptr) ||
        reinterpret_cast<uintptr_t>(s_Table + c_UpdateSlot + 1) >
            reinterpret_cast<uintptr_t>(s_Info.BaseAddress) + s_Info.RegionSize ||
        s_Table[c_UpdateSlot] != reinterpret_cast<void*>(s_Update.front()))
        return nullptr;

    g_BodyOriginal = reinterpret_cast<UpdateFn>(s_Update.front());
    if (!Patch(&s_Table[c_UpdateSlot], reinterpret_cast<void*>(&UpdateBody)))
        return nullptr;
    g_BodyTable = s_Table;
    return s_Animator;
}

void PoseHook::WatchBody(void* p_Animator) {
    if (p_Animator == g_BodySource)
        return;
    std::lock_guard s_Lock(g_BodyMutex);
    g_BodySource = p_Animator;
    for (auto& s_Sample : g_BodySamples)
        s_Sample.capturedAt = 0;
}

void PoseHook::WatchAvatar(void* p_Animator) {
    if (p_Animator == g_AvatarAnimator)
        return;
    std::lock_guard s_Lock(g_BodyMutex);
    g_AvatarAnimator = p_Animator;
    for (auto& s_Sample : g_AvatarSamples)
        s_Sample.capturedAt = 0;
}

void PoseHook::AdvanceFrame() {
    g_Frame.fetch_add(1, std::memory_order_relaxed);
}

void PoseHook::SetGripRig(const std::vector<int16_t>& p_Parents, std::array<int32_t, 2> p_Hands) {
    std::lock_guard s_Lock(g_BodyMutex);
    g_GripParents.assign(p_Parents.begin(), p_Parents.end());
    g_Hands = p_Hands;
    for (auto& s_Hand : g_Hands)
        if (s_Hand <= 0 || static_cast<size_t>(s_Hand) >= g_GripParents.size())
            s_Hand = -1;
}

bool PoseHook::BodyPose(void* p_Animator, const coop::Transform& p_Frame, bool p_HaveGrip,
    std::vector<Bone>& p_Out, bool& p_AtGrip) {
    std::lock_guard s_Lock(g_BodyMutex);
    if (!p_Animator || g_BodySource != p_Animator)
        return false;

    for (const auto& s_Body : g_BodySamples) {
        for (const auto& s_Avatar : g_AvatarSamples) {
            coop::Transform s_Attachment;
            if (s_Body.frame != s_Avatar.frame || !SampleWorldRoot(s_Avatar, p_Frame.pos, s_Attachment))
                continue;
            const auto s_Grip = p_HaveGrip ? GripOffset(s_Avatar) : std::nullopt;
            if (s_Grip)
                s_Attachment.pos = s_Attachment.pos + coop::Rotate(s_Attachment.rot, *s_Grip);
            if (PoseInFrame(s_Body, s_Attachment, p_Out)) {
                p_AtGrip = s_Grip.has_value();
                return true;
            }
        }
    }
    return false;
}

void PoseHook::WatchLooseBodies(std::vector<void*>& p_Animators) {
    const std::less<void*> s_Less;
    std::sort(p_Animators.begin(), p_Animators.end(), s_Less);
    std::lock_guard s_Lock(g_BodyMutex);
    std::erase_if(g_LooseBodySamples, [&](const auto& p_Entry) {
        if (std::binary_search(p_Animators.begin(), p_Animators.end(), p_Entry.first, s_Less))
            return false;
        BodyBucket(p_Entry.first).fetch_sub(1, std::memory_order_relaxed);
        return true;
    });
    for (void* s_Animator : p_Animators)
        if (g_LooseBodySamples.try_emplace(s_Animator).second)
            BodyBucket(s_Animator).fetch_add(1, std::memory_order_relaxed);
}

bool PoseHook::TakeLooseBodyPose(void* p_Animator, const coop::Vec3& p_Near, uint64_t& p_LastCapture, std::vector<Bone>& p_Out) {
    std::lock_guard s_Lock(g_BodyMutex);
    const auto s_Sample = g_LooseBodySamples.find(p_Animator);
    coop::Transform s_Root;
    if (s_Sample == g_LooseBodySamples.end() || s_Sample->second.capturedAt <= p_LastCapture ||
        !SampleWorldRoot(s_Sample->second, p_Near, s_Root, false))
        return false;
    p_LastCapture = s_Sample->second.capturedAt;
    p_Out = s_Sample->second.bones;
    RootInFrame(s_Root, {}, p_Out.front());
    return true;
}

size_t PoseHook::LinkedBodyPose(const void* p_Geometry, size_t p_Count, Bone* p_Out, size_t p_Copy) noexcept {
    if (!p_Geometry || !p_Out || p_Copy < 2 || (p_Count && p_Copy > p_Count) || p_Count >= 1024)
        return 0;
    // ZGetHeroBonePositionEntity uses ZLinkedEntity's indexed bone lookup
    // (slot 126). Verify its ready bit and pose field before reading either.
    constexpr uint8_t c_Lookup[] { 0xF6, 0x81, 0x14, 0x03, 0, 0, 1, 0x74, 0x2B,
        0x4C, 0x8B, 0x89, 0x28, 0x02, 0, 0, 0x4D, 0x85, 0xC9 };
    __try {
        const auto* s_Mesh = static_cast<const uint8_t*>(p_Geometry);
        const auto* s_Table = *reinterpret_cast<const uint8_t* const* const*>(s_Mesh);
        if (!s_Table || !s_Table[126] || std::memcmp(s_Table[126] + 0x19, c_Lookup, sizeof(c_Lookup)) ||
            !(s_Mesh[0x314] & 1))
            return 0;
        const auto* s_Pose = *reinterpret_cast<const uint8_t* const*>(s_Mesh + 0x228);
        Bone* s_Bones = nullptr;
        uint32_t s_Count = 0;
        if (!ReadablePose(s_Pose, s_Bones, s_Count) || s_Count < 2 || (p_Count ? s_Count != p_Count : s_Count > p_Copy))
            return 0;
        const auto s_Copy = p_Count ? p_Copy : s_Count;
        std::memcpy(p_Out, s_Bones, s_Copy * sizeof(Bone));
        return s_Copy;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

std::optional<coop::BodyPlacement> PoseHook::TakeEvaluatedPlacement(void* p_Animator) {
    std::lock_guard s_Lock(g_BodyMutex);
    auto s_It = g_BodyPlayback.find(p_Animator);
    if (s_It == g_BodyPlayback.end())
        return {};
    return std::exchange(s_It->second.evaluated, std::nullopt);
}

void PoseHook::SetBodyPose(void* p_Animator, const std::optional<coop::Transform>& p_Frame, const std::vector<Bone>& p_Pose,
    BodyPoseMode p_Mode, std::optional<coop::BodyPlacement> p_Placement, const coop::Pose* p_From) {
    if (!p_Animator || p_Pose.size() < 2)
        return;

    std::lock_guard s_Lock(g_BodyMutex);
    const uint64_t s_Now = GetTickCount64();
    std::erase_if(g_BodyPlayback, [&](const auto& p_Entry) {
        if (!p_Entry.second.releasedAt || s_Now - p_Entry.second.releasedAt < c_ReleaseBlendMs)
            return false;
        BodyBucket(p_Entry.first).fetch_sub(1, std::memory_order_relaxed);
        return true;
    });
    auto [s_Entry, s_New] = g_BodyPlayback.try_emplace(p_Animator);
    if (s_New)
        BodyBucket(p_Animator).fetch_add(1, std::memory_order_relaxed);
    auto& s_Body = s_Entry->second;
    s_Body.bones = p_Pose;
    s_Body.requested = p_Placement;
    if (!p_Placement)
        s_Body.evaluated.reset();
    s_Body.frame = p_Frame;
    s_Body.mode = p_Mode;
    s_Body.releasedAt = p_Mode == BodyPoseMode::FadingRoot ? s_Now : 0;
    if (p_Mode != BodyPoseMode::Loose || !p_Frame ||
        (s_Body.release && s_Body.release->rotations.size() != p_Pose.size()))
        s_Body.release.reset();
    else if (p_From && p_From->rotations.size() == p_Pose.size())
        s_Body.release = coop::DragRelease { coop::BodyWorldHip(*p_From), p_From->rotations, s_Now };
}

void PoseHook::ClearBodyPose(void* p_Animator) {
    std::lock_guard s_Lock(g_BodyMutex);
    if (g_BodyPlayback.erase(p_Animator))
        BodyBucket(p_Animator).fetch_sub(1, std::memory_order_relaxed);
}

void PoseHook::ClearBodyPoses() {
    std::lock_guard s_Lock(g_BodyMutex);
    g_AvatarAnimator = nullptr;
    g_BodySource = nullptr;
    for (auto& s_Sample : g_AvatarSamples)
        s_Sample.capturedAt = 0;
    for (auto& s_Sample : g_BodySamples)
        s_Sample.capturedAt = 0;
    g_LooseBodySamples.clear();
    g_BodyPlayback.clear();
    for (auto& s_Count : g_BodyBuckets)
        s_Count.store(0, std::memory_order_relaxed);
}

bool PoseHook::Install(void* p_AnyMorphemeAnimator) {
    std::lock_guard s_Lock(g_Mutex);

    if (g_Table)
        return true;

    if (!p_AnyMorphemeAnimator)
        return false;

    void** s_Table = *static_cast<void***>(p_AnyMorphemeAnimator);

    if (!s_Table || s_Table[c_UpdateSlot] == reinterpret_cast<void*>(&Update))
        return false;

    g_Original = reinterpret_cast<UpdateFn>(s_Table[c_UpdateSlot]);

    if (!Patch(&s_Table[c_UpdateSlot], reinterpret_cast<void*>(&Update)))
        return false;

    g_Table = s_Table;
    return true;
}

void PoseHook::Uninstall() {
    std::lock_guard s_Lock(g_Mutex);

    if (g_Table && g_Original)
        Patch(&g_Table[c_UpdateSlot], reinterpret_cast<void*>(g_Original));

    ClearBodyPoses();
    if (g_BodyTable && g_BodyOriginal)
        Patch(&g_BodyTable[c_UpdateSlot], reinterpret_cast<void*>(g_BodyOriginal));
    g_BodyTable = nullptr;
    g_BodyWorldLayout = 0;

    g_Table = nullptr;

    for (auto& s_Source : g_Sources)
        s_Source = nullptr;

    for (auto& s_Extra : g_Extras)
        s_Extra = nullptr;

    for (auto& s_Watched : g_Watched)
        s_Watched = nullptr;

    g_Target = nullptr;
    g_FinalTarget = nullptr;
    g_FinalTargetFrame = 0;
    g_FinalVictimSource = nullptr;
    g_FinalVictimPose.capturedAt = 0;
    g_HasTargetPose = false;
}

bool PoseHook::Installed() {
    return g_Table != nullptr;
}

void PoseHook::SetSource(void* p_Animator, size_t p_Channel) {
    if (p_Channel >= c_Channels || g_Sources[p_Channel] == p_Animator)
        return;
    std::lock_guard s_Lock(g_Mutex);
    g_Sources[p_Channel] = p_Animator;
    g_SourceFresh[p_Channel] = false;
    g_SourcePoses[p_Channel].capturedAt = 0;
    if (p_Channel == 0)
        g_SourceCount = 0;
}

void PoseHook::SetTarget(void* p_Animator) {
    g_Target = p_Animator;
}

void PoseHook::SetVictimSource(void* p_Inner, void* p_Final) {
    if (p_Inner == g_Sources[1] && p_Final == g_FinalVictimSource)
        return;
    std::lock_guard s_Lock(g_Mutex);
    g_Sources[1] = p_Inner;
    g_FinalVictimSource = p_Final;
    g_SourcePoses[1].capturedAt = 0;
    g_FinalVictimPose.capturedAt = 0;
}

void PoseHook::SetFinalTarget(void* p_Animator) {
    if (p_Animator == g_FinalTarget)
        return;
    std::lock_guard s_Lock(g_Mutex);
    g_FinalTargetFrame = 0;
    g_FinalTarget = p_Animator;
}

bool PoseHook::TakeSourcePose(std::vector<Bone>& p_Out, size_t p_Channel) {
    std::lock_guard s_Lock(g_Mutex);

    if (p_Channel >= c_Channels || !g_SourceFresh[p_Channel])
        return false;

    p_Out = g_SourcePoses[p_Channel].bones;
    g_SourceFresh[p_Channel] = false;
    return true;
}

bool PoseHook::SourcePoseInFrame(const coop::Transform& p_Frame, std::vector<Bone>& p_Out, size_t p_Channel,
    std::optional<coop::Vec3>* p_Grip) {
    if (p_Channel >= c_Channels)
        return false;
    if (p_Grip)
        p_Grip->reset();
    std::optional<coop::Transform> s_FinalRoot;
    if (p_Channel == 0) {
        std::lock_guard s_Lock(g_BodyMutex);
        const auto& s_Sample = g_AvatarSamples.front();
        if (s_Sample.bones.size() == g_SourceCount && PoseInFrame(s_Sample, p_Frame, p_Out)) {
            if (p_Grip)
                *p_Grip = GripOffset(s_Sample);
            return true;
        }
        coop::Transform s_Root;
        if (s_Sample.final && SampleWorldRoot(s_Sample, p_Frame.pos, s_Root))
            s_FinalRoot = s_Root;
    }
    std::lock_guard s_Lock(g_Mutex);
    if (!PoseInFrame(g_SourcePoses[p_Channel], p_Frame, p_Out))
        return false;
    if (s_FinalRoot)
        RootInFrame(*s_FinalRoot, p_Frame, p_Out.front());
    return true;
}

bool PoseHook::VictimPoseInFrame(const coop::Transform& p_Frame, std::vector<Bone>& p_Out, bool p_Final) {
    std::lock_guard s_Lock(g_Mutex);
    return PoseInFrame(p_Final ? g_FinalVictimPose : g_SourcePoses[1], p_Frame, p_Out);
}

bool PoseHook::SetPoseFor(void* p_Animator, const std::vector<Bone>& p_Pose, const coop::Transform* p_Frame, bool p_FullOnly) {
    if (!p_Animator)
        return false;

    std::lock_guard s_Lock(g_Mutex);
    std::optional<Pin> s_Pin;
    if (p_Frame)
        s_Pin = MakePin(p_Animator, *p_Frame);
    int s_Free = -1;

    for (size_t i = 0; i < c_Extras; ++i) {
        if (g_Extras[i] == p_Animator) {
            g_ExtraPoses[i] = p_Pose;
            g_ExtraPins[i] = s_Pin;
            g_ExtraFullOnly[i] = p_FullOnly;
            return true;
        }

        if (!g_Extras[i] && s_Free < 0)
            s_Free = static_cast<int>(i);
    }

    if (s_Free < 0)
        return false;

    g_ExtraPoses[s_Free] = p_Pose;
    g_ExtraPins[s_Free] = s_Pin;
    g_ExtraNative[s_Free].clear();
    g_ExtraNativeCount[s_Free] = 0;
    g_ExtraFullOnly[s_Free] = p_FullOnly;
    g_ExtraCounts[s_Free] = {};
    g_Extras[s_Free] = p_Animator;
    return true;
}

void PoseHook::ClearPoseFor(void* p_Animator) {
    std::lock_guard s_Lock(g_Mutex);

    for (auto& s_Extra : g_Extras)
        if (s_Extra == p_Animator)
            s_Extra = nullptr;
}

void PoseHook::SetWatched(const std::vector<void*>& p_Animators) {
    std::lock_guard s_Lock(g_Mutex);

    // Each keeps its slot, and the pose recorded there, while it stays watched. The list comes
    // sorted by distance, and slots were given out in that order: every time two NPCs swapped
    // places, all after them moved slot, their poses were dropped as stale and not sent that round
    // (an NPC walking towards the partner kept losing its pose, and walked on its own legs there).
    for (size_t i = 0; i < c_Watched; ++i) {
        if (g_Watched[i] && std::find(p_Animators.begin(), p_Animators.end(), g_Watched[i].load()) == p_Animators.end()) {
            g_Watched[i] = nullptr;
            g_WatchedPoses[i].capturedAt = 0;
        }
    }

    for (void* s_Want : p_Animators) {
        if (!s_Want)
            continue;

        int s_Free = -1;
        bool s_Have = false;

        for (size_t i = 0; i < c_Watched && !s_Have; ++i) {
            if (g_Watched[i] == s_Want)
                s_Have = true;
            else if (!g_Watched[i] && s_Free < 0)
                s_Free = static_cast<int>(i);
        }

        if (!s_Have && s_Free >= 0) {
            g_WatchedPoses[s_Free].capturedAt = 0;
            g_Watched[s_Free] = s_Want;
        }
    }
}

bool PoseHook::WatchedPose(void* p_Animator, const coop::Transform& p_Frame, std::vector<Bone>& p_Out) {
    std::lock_guard s_Lock(g_Mutex);

    for (size_t i = 0; i < c_Watched; ++i) {
        if (p_Animator && g_Watched[i] == p_Animator)
            return PoseInFrame(g_WatchedPoses[i], p_Frame, p_Out);
    }

    return false;
}

void PoseHook::ClearExtraPoses() {
    std::lock_guard s_Lock(g_Mutex);

    for (auto& s_Extra : g_Extras)
        s_Extra = nullptr;
}

void PoseHook::SetTargetPose(const std::vector<Bone>& p_Pose, bool p_AllPositions) {
    std::lock_guard s_Lock(g_Mutex);
    g_TargetPose = p_Pose;
    g_AllPositions = p_AllPositions;
    g_HasTargetPose = !p_Pose.empty();
}

bool PoseHook::TargetNativePose(std::vector<Bone>& p_Out) {
    std::lock_guard s_Lock(g_Mutex);
    p_Out = g_TargetNative;
    return !p_Out.empty();
}

void PoseHook::SetTargetMap(const std::vector<int32_t>& p_Map) {
    std::lock_guard s_Lock(g_Mutex);
    g_TargetMap = p_Map;
}

void PoseHook::SetTargetMask(const std::vector<uint8_t>& p_Mask) {
    std::lock_guard s_Lock(g_Mutex);
    g_TargetMask = p_Mask;
}

void PoseHook::ClearTargetPose() {
    std::lock_guard s_Lock(g_Mutex);
    g_HasTargetPose = false;
}

void PoseHook::SetRootSources(const std::vector<void*>& p_Animators) {
    std::lock_guard s_Lock(g_RootMutex);
    std::unordered_map<void*, AnimatedRoot> s_Keep;
    s_Keep.reserve(p_Animators.size());
    for (void* s_Animator : p_Animators) {
        if (const auto s_Old = g_RootSources.find(s_Animator); s_Old != g_RootSources.end())
            s_Keep.try_emplace(s_Animator, s_Old->second);
        else
            s_Keep.try_emplace(s_Animator);
    }
    g_RootSources.swap(s_Keep);
    g_ReadRoots.store(!g_RootSources.empty(), std::memory_order_relaxed);
}

std::optional<coop::Transform> PoseHook::WorldRoot(void* p_Animator, const coop::Transform& p_Frame, void* p_Fallback) {
    std::array<AnimatedRoot, 2> s_Samples {};
    {
        std::lock_guard s_Lock(g_RootMutex);
        if (const auto s_It = g_RootSources.find(p_Animator); s_It != g_RootSources.end())
            s_Samples[0] = s_It->second;
        if (p_Fallback && p_Fallback != p_Animator)
            if (const auto s_It = g_RootSources.find(p_Fallback); s_It != g_RootSources.end())
                s_Samples[1] = s_It->second;
    }

    using namespace DirectX;
    if (s_Samples[1].capturedAt > s_Samples[0].capturedAt + 50)
        std::swap(s_Samples[0], s_Samples[1]);
    const uint64_t s_Now = GetTickCount64();
    const float s_Pos[] { p_Frame.pos.x, p_Frame.pos.y, p_Frame.pos.z };
    for (const auto& s_Root : s_Samples) {
        float s_Rows[4][3];
        if (!s_Root.capturedAt || s_Now - s_Root.capturedAt > c_SampleMaxAgeMs ||
            !WorldRows(s_Root.world, s_Pos, s_Rows, true, s_Root.final ? g_BodyWorldLayout : g_PinLayout))
            continue;

        const auto s_Bone = XMLoadFloat4(reinterpret_cast<const XMFLOAT4*>(s_Root.root.rot));
        const float s_Length = XMVectorGetX(XMVector4LengthSq(s_Bone));
        if (!std::isfinite(s_Length) || s_Length < 0.1f)
            continue;
        const auto s_World = WorldMatrix(s_Rows);
        const auto& s_Local = s_Root.root.pos;
        const auto s_Visible = XMVector3TransformCoord(XMVectorSet(s_Local[0], s_Local[1], s_Local[2], 1.f), s_World);
        const coop::Vec3 s_Position { XMVectorGetX(s_Visible), XMVectorGetY(s_Visible), XMVectorGetZ(s_Visible) };
        if (!(coop::Distance(s_Position, p_Frame.pos) < 9.99f))
            continue;
        const auto s_Animated = XMQuaternionRotationMatrix(s_World);
        XMFLOAT4 s_Result;
        XMStoreFloat4(&s_Result, XMQuaternionNormalize(XMQuaternionMultiply(s_Bone, s_Animated)));
        return coop::Transform { s_Position, { s_Result.x, s_Result.y, s_Result.z, s_Result.w } };
    }
    return std::nullopt;
}

void PoseHook::SetPins(std::vector<Pin>& p_Pins) {
    std::sort(p_Pins.begin(), p_Pins.end(), [](const Pin& a, const Pin& b) { return a.animator < b.animator; });
    std::unique_lock s_Lock(g_PinMutex);
    g_Pins.swap(p_Pins);
    g_PinCount.store(static_cast<uint32_t>(g_Pins.size()), std::memory_order_relaxed);
}

void PoseHook::ClearPin(void* p_Animator) {
    if (!p_Animator)
        return;
    std::unique_lock s_Lock(g_PinMutex);
    std::erase_if(g_Pins, [p_Animator](const Pin& p_Pin) { return p_Pin.animator == p_Animator; });
    g_PinCount.store(static_cast<uint32_t>(g_Pins.size()), std::memory_order_relaxed);
}

void PoseHook::SetPinsOn(bool p_On) {
    g_PinsOn = p_On;
}

bool PoseHook::PinsOn() {
    return g_PinsOn;
}

PoseHook::PinStats PoseHook::TakePinStats() {
    PinStats s_Stats;
    s_Stats.pinned = g_PinCount.load();
    s_Stats.layout = g_PinLayout.load();
    s_Stats.corrected = g_PinCorrected.exchange(0);
    s_Stats.aligned = g_PinAligned.exchange(0);
    s_Stats.unusable = g_PinUnusable.exchange(0);
    s_Stats.maxAngle = static_cast<float>(g_PinMaxAngle.exchange(0)) / 100.f;

    for (int i = 0; i < 5; ++i)
        s_Stats.angles[i] = g_PinAngles[i].exchange(0);
    return s_Stats;
}

uint32_t PoseHook::SourceBoneCount() {
    return g_SourceCount;
}

uint32_t PoseHook::TargetBoneCount() {
    return g_TargetCount;
}

uint64_t PoseHook::Calls() {
    return g_Calls;
}

uint64_t PoseHook::TargetCalls() {
    return g_TargetCalls;
}

PoseHook::ExtraCounts PoseHook::TakeExtraCounts(void* p_Animator) {
    std::lock_guard s_Lock(g_Mutex);

    for (size_t i = 0; i < c_Extras; ++i)
        if (p_Animator && g_Extras[i] == p_Animator)
            return std::exchange(g_ExtraCounts[i], { .nativeBones = g_ExtraCounts[i].nativeBones });

    return {};
}

uint32_t PoseHook::NativePoseOf(void* p_Animator, std::vector<Bone>& p_Out) {
    std::lock_guard s_Lock(g_Mutex);

    for (size_t i = 0; i < c_Extras; ++i) {
        if (g_Extras[i] == p_Animator) {
            p_Out = g_ExtraNative[i];
            return g_ExtraNativeCount[i];
        }
    }

    return 0;
}

bool PoseHook::TargetWorldPose(std::vector<Bone>& p_Bones, float p_Rows[4][3]) {
    std::lock_guard s_Lock(g_Mutex);

    if (g_TargetFinal.empty() || !g_TargetRowsOk)
        return false;

    p_Bones = g_TargetFinal;
    std::memcpy(p_Rows, g_TargetRows, sizeof(g_TargetRows));
    return true;
}
