/// @file    ManagedServiceSelectorsTests.cpp
/// @brief   selector の宣言表 (ManagedServiceSelectors.inl) が、移行前の手書きの判定と同じ結果を返すことを確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 移行前は IsComponentServiceRead の switch と RunComponentServices の scope 判定が「読み取りか」「Play 中だけか」を別々に持っていた。
/// @note 下の LegacyIsRead / LegacyWriteScope は、その移行前の判定を写した照合用の控えで、本番コードからは使わない。
/// @note 全サービスを宣言表へ移し終えたら、この控えは役目を終えるので削除してよい (FixList A5・B4)。
#include <Engine/Scene/Scripting/Script.hpp>
#include <TestKit/TestKit.hpp>
#include "../../../../../Engine/src/Scene/Managed/Services/Audio/ManagedServiceAudio.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedServiceSelectors.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/Physics/ManagedRagdollTransfers.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/Rendering/ManagedRenderTransfers.hpp"

#include <cstdint>
#include <iterator>
#include <set>
#include <span>
#include <utility>

namespace fbzz::tests {
namespace {

using scene::ManagedBridgeOp;
using namespace scene::managed_detail;

/// @brief 宣言表へ移したサービス (RunComponentServices が扱う 11 サービス)。
constexpr ManagedBridgeOp MIGRATED_SERVICES[] = {
    ManagedBridgeOp::SERVICE_MOTION_WARP, ManagedBridgeOp::SERVICE_IK, ManagedBridgeOp::SERVICE_RAGDOLL,
    ManagedBridgeOp::SERVICE_SPRING_BONE, ManagedBridgeOp::SERVICE_UI_ANIMATOR, ManagedBridgeOp::SERVICE_PATROL,
    ManagedBridgeOp::SERVICE_SPLINE_FOLLOWER, ManagedBridgeOp::SERVICE_CAMERA_SHAKE, ManagedBridgeOp::SERVICE_VIRTUAL_CAMERA,
    ManagedBridgeOp::SERVICE_AUDIO_MIXER_SEND, ManagedBridgeOp::SERVICE_FLOW_FIELD,
};

/// @brief 宣言表へ移した描画 Component のうち、selector が偶数なら読み取り・奇数なら書き込みの規則だったサービス。
constexpr ManagedBridgeOp MIGRATED_RENDER_SERVICES[] = {
    ManagedBridgeOp::SERVICE_SPRITE, ManagedBridgeOp::SERVICE_SORTING_GROUP,
};

/// @brief 宣言表へ移した描画 Component のうち、読み取りかどうかが番号の偶奇では決まらなかったサービス (RunRenderComponentServices が扱う)。
constexpr ManagedBridgeOp MIGRATED_IRREGULAR_RENDER_SERVICES[] = {
    ManagedBridgeOp::SERVICE_LINE, ManagedBridgeOp::SERVICE_TRAIL, ManagedBridgeOp::SERVICE_MESH_TRAIL,
    ManagedBridgeOp::SERVICE_MESH, ManagedBridgeOp::SERVICE_SKINNED_MESH, ManagedBridgeOp::SERVICE_INSTANCES,
};

/// @brief 宣言表へ移したサービスのうち、受け取り口 (ManagedScriptNativeDispatch) が Play 中以外の呼び出しを全て拒否する範囲 (SERVICE_ANIMATOR〜SERVICE_CHARACTER)。
constexpr ManagedBridgeOp MIGRATED_PLAY_DISPATCH_SERVICES[] = {
    ManagedBridgeOp::SERVICE_UI, ManagedBridgeOp::SERVICE_AUDIO, ManagedBridgeOp::SERVICE_CAMERA, ManagedBridgeOp::SERVICE_NAVIGATION,
    ManagedBridgeOp::SERVICE_ANIMATOR,
};

/// @brief 受け取り口が Play 中以外を拒否する範囲のうち、書き込みが固定更新の中だけに限られるサービス (CharacterController)。
constexpr ManagedBridgeOp MIGRATED_FIXED_UPDATE_DISPATCH_SERVICES[] = {
    ManagedBridgeOp::SERVICE_CHARACTER,
};

/// @brief 宣言表へ移したサービスのうち、受け取り口の Play 限定の範囲の外にあり、サービス自身が実行条件を判定していたもの。
constexpr ManagedBridgeOp MIGRATED_RUNTIME_SERVICES[] = {
    ManagedBridgeOp::SERVICE_CURSOR, ManagedBridgeOp::SERVICE_APPLICATION, ManagedBridgeOp::SERVICE_DISPLAY,
};

/// @brief 宣言表へ移したサービスのうち、入口が個別に「読み取りか」「Play 中か」を判定していたサービス (Scene・Save・Config・Sequence・Joint・Assets)。
constexpr ManagedBridgeOp MIGRATED_PERSISTENCE_SERVICES[] = {
    ManagedBridgeOp::SERVICE_SCENE, ManagedBridgeOp::SERVICE_SAVE, ManagedBridgeOp::SERVICE_CONFIG,
    ManagedBridgeOp::SERVICE_SEQUENCE, ManagedBridgeOp::SERVICE_JOINT, ManagedBridgeOp::SERVICE_ASSETS,
};

/// @brief 移行前の IsComponentServiceRead をそのまま写した控え。
bool LegacyIsRead(ManagedBridgeOp operation, uint32_t selector)
{
    switch (operation) {
    case ManagedBridgeOp::SERVICE_MOTION_WARP:
        return selector == 0 || (selector >= 2 && selector <= 4) || selector == 12 || selector == 13;
    case ManagedBridgeOp::SERVICE_IK:
        return selector == 0 || selector == 2 || selector == 3 || selector == 5 || selector == 10 || selector == 12;
    case ManagedBridgeOp::SERVICE_RAGDOLL:
        return selector == 0 || (selector >= 2 && selector <= 12) || selector == 50 || selector == 56 || selector == 61
            || selector == 62 || selector == 65 || selector == 66;
    case ManagedBridgeOp::SERVICE_SPRING_BONE:
        return selector == 0 || selector == 3 || selector == 4 || selector == 6;
    case ManagedBridgeOp::SERVICE_UI_ANIMATOR:
        return selector == 0 || selector == 2;
    case ManagedBridgeOp::SERVICE_PATROL:
        return selector == 0 || selector == 2 || selector == 3 || selector == 4 || selector == 6 || selector == 12;
    case ManagedBridgeOp::SERVICE_SPLINE_FOLLOWER:
        return selector == 0 || selector == 2 || selector == 3 || selector == 5 || selector == 9 || selector == 11
            || selector == 13 || selector == 15;
    case ManagedBridgeOp::SERVICE_CAMERA_SHAKE:
        return selector == 0 || selector == 2 || selector == 3 || selector == 7 || selector == 8;
    case ManagedBridgeOp::SERVICE_VIRTUAL_CAMERA:
        return selector == 0 || selector == 2 || selector == 3 || selector == 5 || selector == 7;
    case ManagedBridgeOp::SERVICE_AUDIO_MIXER_SEND:
        return selector == 0 || selector == 2 || selector == 3;
    case ManagedBridgeOp::SERVICE_FLOW_FIELD:
        return selector % 2 == 0 && selector <= 16;
    default:
        return false;
    }
}

/// @brief 移行前に C# の facade が `readOnly: true` で呼んでいた selector を写した控え (SERVICE_ANIMATOR〜SERVICE_CHARACTER の範囲)。
/// @note C++ の各 case も `MatchesServiceArguments(..., 1u, ...)` か `request.flags != 1u` で読み取りだけを受けていた。
bool LegacyPlayDispatchIsRead(ManagedBridgeOp operation, uint32_t selector)
{
    switch (operation) {
    case ManagedBridgeOp::SERVICE_UI:
        return selector <= 16 || selector == 29 || selector == 31 || selector == 34 || selector == 36 || selector == 38
            || selector == 41 || selector == 42 || (selector >= 44 && selector <= 46) || selector == 48 || selector == 53
            || (selector >= 55 && selector <= 61) || selector == 63 || selector == 64 || (selector >= 73 && selector <= 76)
            || selector == 78;
    case ManagedBridgeOp::SERVICE_AUDIO:
        return (selector >= 4 && selector <= 11) || selector == 27 || (selector >= 29 && selector <= 31) || selector == 45
            || selector == 46 || selector == 48 || selector == 50 || selector == 52 || selector == 54;
    case ManagedBridgeOp::SERVICE_CAMERA:
        return selector >= 7 && selector <= 20;
    case ManagedBridgeOp::SERVICE_NAVIGATION:
        return selector == 7 || (selector >= 9 && selector <= 15) || selector == 17 || (selector >= 19 && selector <= 21)
            || selector == 23 || selector == 25 || selector == 26;
    case ManagedBridgeOp::SERVICE_CHARACTER:
        return (selector >= 6 && selector <= 10) || selector == 15;
    case ManagedBridgeOp::SERVICE_ANIMATOR:
        return selector == 1 || selector == 3 || selector == 5 || (selector >= 7 && selector <= 24) || selector == 30
            || selector == 31 || selector == 32 || selector == 35 || selector == 38 || selector == 39 || selector == 41
            || selector == 43 || selector == 45;
    default:
        return false;
    }
}

/// @brief 移行前に、Play 限定の範囲の外にある 3 つのサービスが「読み取りか」を判定していた規則を写した控え。
/// @note Application は `read != (index != 4)`、Cursor は `read != (index >= 3)`、Display は `read != (index <= 5)` で判定し、C# の Display は解像度一覧の問い合わせ (selector 9) を読み取りで呼んでいた。
bool LegacyRuntimeIsRead(ManagedBridgeOp operation, uint32_t selector)
{
    switch (operation) {
    case ManagedBridgeOp::SERVICE_APPLICATION:
        return selector != 4;
    case ManagedBridgeOp::SERVICE_CURSOR:
        return selector >= 3;
    case ManagedBridgeOp::SERVICE_DISPLAY:
        return selector <= 5 || selector == 9;
    default:
        return false;
    }
}

/// @brief 移行前の ManagedServiceAudio / ManagedServicesBridge が、AudioSourceComponent を必要とする selector を番号の範囲で書いていた規則を写した控え。
bool LegacyUsesAudioSource(uint32_t selector)
{
    return selector <= 10 || selector == 12 || (selector >= 14 && selector <= 19) || (selector >= 23 && selector <= 25)
        || (selector >= 35 && selector <= 38);
}

/// @brief 移行前の RunRenderComponentServices が、読み取りの要求かどうかを selector ごとに判定していた規則を写した控え。
/// @note 各サービスの switch は `case 0: case 1: Bool(..., read, request.index == 0, ...)` のように読み取りの番号を書いていた。
bool LegacyRenderIsRead(ManagedBridgeOp operation, uint32_t selector)
{
    switch (operation) {
    case ManagedBridgeOp::SERVICE_LINE:
        return (selector <= 26 && selector % 2 == 0) || selector == 15 || selector == 54;
    case ManagedBridgeOp::SERVICE_TRAIL:
        return (selector <= 24 && selector % 2 == 0) || selector == 27 || selector == 29;
    case ManagedBridgeOp::SERVICE_MESH_TRAIL:
        return (selector <= 12 && selector % 2 == 0) || selector == 16;
    case ManagedBridgeOp::SERVICE_MESH:
        return selector == 0 || selector == 2 || selector == 7 || selector == 8 || selector == 55 || selector == 56;
    case ManagedBridgeOp::SERVICE_SKINNED_MESH:
        return selector == 0 || selector == 2;
    case ManagedBridgeOp::SERVICE_INSTANCES:
        return selector == 0 || selector == 2 || selector == 4 || selector == 5;
    default:
        return false;
    }
}

/// @brief 移行前の RunRenderComponentServices が WRITE に課していた実行条件を写した控え。
/// @note Trail と MeshTrail は書き込み全体を `!read && !play` で INVALID_SCOPE にし、Instances は selector 7〜10 だけ `!play` で拒否していた。
ManagedSelectorScope LegacyRenderWriteScope(ManagedBridgeOp operation, uint32_t selector)
{
    if (operation == ManagedBridgeOp::SERVICE_TRAIL || operation == ManagedBridgeOp::SERVICE_MESH_TRAIL) {
        return ManagedSelectorScope::PLAY;
    }
    if (operation == ManagedBridgeOp::SERVICE_INSTANCES && selector >= 7 && selector <= 10) {
        return ManagedSelectorScope::PLAY;
    }
    return ManagedSelectorScope::ANY;
}

/// @brief 移行前の RunComponentServices が WRITE に課していた実行条件を写した控え。
ManagedSelectorScope LegacyWriteScope(ManagedBridgeOp operation)
{
    if (operation == ManagedBridgeOp::SERVICE_RAGDOLL) {
        return ManagedSelectorScope::PLAY_FIXED;
    }
    const bool editVisual = operation == ManagedBridgeOp::SERVICE_UI_ANIMATOR || operation == ManagedBridgeOp::SERVICE_FLOW_FIELD
        || operation == ManagedBridgeOp::SERVICE_VIRTUAL_CAMERA;
    return editVisual ? ManagedSelectorScope::ANY : ManagedSelectorScope::PLAY;
}

/// @brief 宣言表へ移した Light・Particle・Material・Terrain・Water・VFX・Render。受け取り口の Play 限定の範囲の外にあり、各サービスが読み取りか・実行条件を判定していた。
constexpr ManagedBridgeOp MIGRATED_GROUP_B_SERVICES[] = {
    ManagedBridgeOp::SERVICE_LIGHT, ManagedBridgeOp::SERVICE_PARTICLE, ManagedBridgeOp::SERVICE_MATERIAL,
    ManagedBridgeOp::SERVICE_TERRAIN, ManagedBridgeOp::SERVICE_WATER, ManagedBridgeOp::SERVICE_VFX,
    ManagedBridgeOp::SERVICE_RENDER,
};

/// @brief 移行前に Light・Particle・Material・Terrain・Water・VFX・Render の C++ が selector ごとに判定していた「読み取りか」を写した控え。
/// @note Particle は 0〜12 を ManagedRuntimeServices (0〜5 が読み取り)、13 以降を IsParticleServiceRead (奇数・一部の偶数) が判定していた。
/// @note Render の 35・36 は読み取りの判定の前に分岐する書き込みだった。
bool LegacyGroupBIsRead(ManagedBridgeOp operation, uint32_t selector)
{
    switch (operation) {
    case ManagedBridgeOp::SERVICE_LIGHT:
        return selector <= 6;
    case ManagedBridgeOp::SERVICE_PARTICLE:
        if (selector <= 12) {
            return selector <= 5;
        }
        if (selector <= 49) {
            return (selector & 1U) != 0;
        }
        if (selector == 51 || (selector >= 52 && selector <= 66 && !(selector & 1U))) {
            return true;
        }
        return selector >= 68 && selector <= 72;
    case ManagedBridgeOp::SERVICE_MATERIAL:
        return selector == 0 || selector == 1 || selector == 3 || selector == 5
            || (selector >= 6 && selector <= 20 && !(selector & 1U)) || selector == 25 || selector == 27
            || selector == 29 || selector == 37 || selector == 39 || selector == 41;
    case ManagedBridgeOp::SERVICE_TERRAIN:
        return selector == 0 || (selector >= 2 && selector <= 8) || selector == 10 || selector == 11
            || selector == 13 || selector == 16 || selector == 17;
    case ManagedBridgeOp::SERVICE_WATER:
        return selector == 0 || selector == 2 || selector == 4 || selector == 6 || selector == 8
            || selector == 9 || selector == 10;
    case ManagedBridgeOp::SERVICE_VFX:
        return selector == 0 || selector == 2 || (selector >= 4 && selector <= 6);
    case ManagedBridgeOp::SERVICE_RENDER:
        return selector <= 34 && (selector == 0 || (selector & 1U) != 0 || selector == 8);
    default:
        return false;
    }
}

/// @brief 移行前に Light・Particle・Material・Terrain・Water・VFX・Render の書き込みに課していた実行条件を写した控え。
/// @note Particle は書き込み全てが `!Script::IsInPlayMode()` で INVALID_SCOPE、Material は 42 (Runtime texture の割り当て) だけ ManagedAssetServices が Play 中に限っていた。
/// @note Terrain は 9・14 が `!fixedUpdate || !Script::IsInPlayMode()`、Water は 11〜13 と VFX は 7 以降が `!Script::IsInPlayMode()`、Render は書き込み全てが Play 中の設定の写しだけを対象にしていた。
ManagedSelectorScope LegacyGroupBWriteScope(ManagedBridgeOp operation, uint32_t selector)
{
    switch (operation) {
    case ManagedBridgeOp::SERVICE_PARTICLE:
    case ManagedBridgeOp::SERVICE_RENDER:
        return ManagedSelectorScope::PLAY;
    case ManagedBridgeOp::SERVICE_MATERIAL:
        return selector == 42 ? ManagedSelectorScope::PLAY : ManagedSelectorScope::ANY;
    case ManagedBridgeOp::SERVICE_TERRAIN:
        return selector == 9 || selector == 14 ? ManagedSelectorScope::PLAY_FIXED : ManagedSelectorScope::ANY;
    case ManagedBridgeOp::SERVICE_WATER:
        return selector >= 11 ? ManagedSelectorScope::PLAY : ManagedSelectorScope::ANY;
    case ManagedBridgeOp::SERVICE_VFX:
        return selector >= 7 ? ManagedSelectorScope::PLAY : ManagedSelectorScope::ANY;
    default:
        return ManagedSelectorScope::ANY;
    }
}

/// @brief 移行前の C++ ハンドラーが、Scene・Save・Config・Sequence・Joint・Assets で「読み取りか」を判定していた規則を写した控え。
/// @note Scene は `read != (index == 0)` と 2・3 の読み取り、Save と Config は `expectedRead`、Sequence は `index == 0 || index == 2 || 4〜7`、Joint は `expectedRead`、Assets は `flags == (index == 1 || index == 6)` と 15 の読み取りだった。
bool LegacyPersistenceIsRead(ManagedBridgeOp operation, uint32_t selector)
{
    switch (operation) {
    case ManagedBridgeOp::SERVICE_SCENE:
        return selector == 0 || selector == 2 || selector == 3;
    case ManagedBridgeOp::SERVICE_SAVE:
    case ManagedBridgeOp::SERVICE_CONFIG:
        return selector == 0 || selector == 2 || selector == 3 || (selector >= 8 && selector <= 20 && selector % 2 == 0) || selector == 27;
    case ManagedBridgeOp::SERVICE_SEQUENCE:
        return selector == 0 || selector == 2 || (selector >= 4 && selector <= 7);
    case ManagedBridgeOp::SERVICE_JOINT:
        return selector == 0 || selector == 1 || (selector >= 3 && selector <= 6);
    case ManagedBridgeOp::SERVICE_ASSETS:
        return selector == 1 || selector == 6 || selector == 15;
    default:
        return false;
    }
}

/// @brief 移行前の C++ ハンドラーが、Scene・Save・Config・Sequence・Joint・Assets の書き込みに課していた実行条件を写した控え。
/// @note Scene の読み込み・Save・Config・Assets は書き込みが Play 中だけ、Sequence は selector 8〜12 だけ Play 中、Joint は固定更新の中だけだった。
ManagedSelectorScope LegacyPersistenceWriteScope(ManagedBridgeOp operation, uint32_t selector)
{
    switch (operation) {
    case ManagedBridgeOp::SERVICE_SEQUENCE:
        return selector >= 8 && selector <= 12 ? ManagedSelectorScope::PLAY : ManagedSelectorScope::ANY;
    case ManagedBridgeOp::SERVICE_JOINT:
        return ManagedSelectorScope::PLAY_FIXED;
    default:
        return ManagedSelectorScope::PLAY;
    }
}

/// @brief サービスが宣言する selector の一覧を返す。宣言が無ければ空。
std::span<const ManagedSelectorInfo> FindTable(ManagedBridgeOp operation)
{
    for (const ManagedServiceSelectorTable& table : GetManagedServiceSelectorTables()) {
        if (table.op == operation) {
            return table.selectors;
        }
    }
    return {};
}

/// @brief 検査する selector の上限 (宣言表の最大の番号 68 を十分に超える)。
constexpr uint32_t SELECTOR_LIMIT = 128;

/// ABI の番号は変えない。名前を付けた後も、代表的な番号が移行前と同じであることを固定する。
static_assert(SelectorNumber(MotionWarpSelector::WARP_TO_POSE) == 6);
static_assert(SelectorNumber(IKSolverSelector::SET_FOOT_SETTINGS) == 11);
static_assert(SelectorNumber(RagdollSelector::SET_SIMULATION) == 67);
static_assert(SelectorNumber(RagdollSelector::APPLY_DRIVE_PROFILE) == 68);
static_assert(SelectorNumber(RagdollSelector::BEGIN_ROOT_TRANSFER) == 40);
static_assert(SelectorNumber(RagdollSelector::ABORT_ROOT_TRANSFER) == 43);
static_assert(SelectorNumber(SpringBoneSelector::RESET_ALL) == 13);
static_assert(SelectorNumber(UIAnimatorSelector::STOP_CHANNEL) == 11);
static_assert(SelectorNumber(NavMeshPatrolSelector::GET_WAYPOINT) == 12);
static_assert(SelectorNumber(SplineFollowerSelector::BIND_SPLINE) == 16);
static_assert(SelectorNumber(CameraShakeSelector::GET_SEED) == 8);
static_assert(SelectorNumber(VirtualCameraSelector::SET_FIELD_OF_VIEW) == 6);
static_assert(SelectorNumber(AudioMixerSendSelector::SET_SEND) == 4);
static_assert(SelectorNumber(FlowFieldSelector::GET_FORCE_COUNT) == 16);
static_assert(SelectorNumber(LineRendererSelector::GET_POSITION_PAGE) == 54);
static_assert(SelectorNumber(LineRendererSelector::BEGIN_POSITION_TRANSFER) == 50);
static_assert(SelectorNumber(TrailRendererSelector::SET_UV) == 30);
static_assert(SelectorNumber(MeshTrailSelector::TRY_SET_SHARED_MATERIAL) == 17);
static_assert(SelectorNumber(MeshRendererSelector::APPEND_VERTEX_PAGE) == 51);
static_assert(SelectorNumber(MeshRendererSelector::GET_INDEX_PAGE) == 56);
static_assert(SelectorNumber(SkinnedMeshRendererSelector::TRY_SET_MODEL) == 5);
static_assert(SelectorNumber(InstancedMeshSelector::ADD) == 10);
static_assert(SelectorNumber(UISelector::WAS_CLICKED) == 0);
static_assert(SelectorNumber(UISelector::SET_CANVAS_SORT_ORDER) == 21);
static_assert(SelectorNumber(UISelector::SET_CANVAS_SURFACE_OFFSET) == 79);
static_assert(SelectorNumber(SceneSelector::TRY_GET_TERRAIN_CEILING_AT) == 3);
static_assert(SelectorNumber(SaveSelector::BEGIN_DOCUMENT_TRANSFER) == 26);
static_assert(SelectorNumber(ConfigSelector::GET_DOCUMENT) == 27);
static_assert(SelectorNumber(SequencePlayerSelector::CLEAR_BINDINGS) == 14);
static_assert(SelectorNumber(JointSelector::SET_DISTANCE) == 18);
static_assert(SelectorNumber(JointSelector::COMMIT_CHAIN) == 22);
static_assert(SelectorNumber(AssetsSelector::CREATE_TEXTURE) == 10);
static_assert(SelectorNumber(AssetsSelector::RELEASE_TEXTURE) == 16);
static_assert(SelectorNumber(AnimatorSelector::GET_CURRENT_BLEND_WEIGHTS) == 24);
static_assert(SelectorNumber(AnimatorSelector::SET_UPDATE_LOD) == 50);
static_assert(SelectorNumber(AudioSelector::PLAY_PATH) == 12);
static_assert(SelectorNumber(AudioSelector::UPDATE_LOOP) == 42);
static_assert(SelectorNumber(AudioSelector::GET_PRIORITY) == 46);
static_assert(SelectorNumber(AudioSelector::FADE_LOW_PASS_TO) == 56);
static_assert(SelectorNumber(CameraSelector::TRY_VIEWPORT_TO_WORLD_POINT) == 20);
static_assert(SelectorNumber(NavMeshAgentSelector::WARP) == 4);
static_assert(SelectorNumber(NavMeshAgentSelector::GET_DETECTED_TARGET) == 26);
static_assert(SelectorNumber(CharacterControllerSelector::SET_ENABLED) == 14);
static_assert(SelectorNumber(CharacterControllerSelector::REGISTER_GROUND_CONTACT) == 16);
static_assert(SelectorNumber(CursorSelector::IS_REQUEST_ACTIVE) == 3);
static_assert(SelectorNumber(CursorSelector::GET_WINDOW_ACTIVE) == 11);
static_assert(SelectorNumber(ApplicationSelector::QUIT) == 4);
static_assert(SelectorNumber(ApplicationSelector::GET_IS_DEVELOPMENT_BUILD) == 6);
static_assert(SelectorNumber(DisplaySelector::TRY_SET_RESOLUTION) == 7);
static_assert(SelectorNumber(DisplaySelector::GET_RESOLUTIONS) == 9);
static_assert(SelectorNumber(LightSelector::SET_ENABLED) == 12);
static_assert(SelectorNumber(ParticleSelector::BURST) == 8);
static_assert(SelectorNumber(ParticleSelector::GET_EMIT_POSITION) == 13);
static_assert(SelectorNumber(ParticleSelector::SET_NOISE) == 63);
static_assert(SelectorNumber(ParticleSelector::TRY_SET_MATERIAL) == 73);
static_assert(SelectorNumber(MaterialSelector::TRY_GET_MATRIX) == 29);
static_assert(SelectorNumber(MaterialSelector::SET_BLEND_MODE) == 36);
static_assert(SelectorNumber(MaterialSelector::TRY_SET_RUNTIME_TEXTURE) == 42);
static_assert(SelectorNumber(TerrainSelector::SET_HOLE_CELL) == 14);
static_assert(SelectorNumber(TerrainSelector::TRY_SAMPLE_CEILING_WORLD) == 17);
static_assert(SelectorNumber(WaterSelector::EMIT_INTERACTION) == 13);
static_assert(SelectorNumber(VFXSelector::TRIGGER) == 11);
static_assert(SelectorNumber(RenderSelector::SET_CONTACT_SHADOW) == 34);
static_assert(SelectorNumber(RenderSelector::CLEAR_CUSTOM_POST_PROCESS_PARAMETER) == 36);

} // namespace

/// @brief 宣言表の「読み取りか」が、移行前の IsComponentServiceRead と宣言済みの全 selector で一致する。
TEST(ManagedServiceSelectorsTest, DeclaredAccessMatchesLegacyReadTable)
{
    for (const ManagedBridgeOp operation : MIGRATED_SERVICES) {
        for (uint32_t selector = 0; selector < SELECTOR_LIMIT; ++selector) {
            const ManagedSelectorInfo* info = FindManagedSelector(operation, selector);
            if (!info) {
                continue;
            }
            const bool declaredRead = info->access == ManagedSelectorAccess::READ;
            EXPECT_EQ(declaredRead, LegacyIsRead(operation, selector))
                << "op=" << static_cast<uint32_t>(operation) << " selector=" << selector;
        }
    }
}

/// @brief 移行前に読み取りと判定された selector は、欠番を除いて全て宣言されている。
/// @note 欠番は FlowField の 14 (操作が無い番号) と、VirtualCamera の 7 (BlendInTime を削除した旧 GET_BLEND_IN_TIME)。
TEST(ManagedServiceSelectorsTest, EveryLegacyReadSelectorIsDeclaredExceptRetiredNumbers)
{
    std::set<std::pair<uint32_t, uint32_t>> missing;
    for (const ManagedBridgeOp operation : MIGRATED_SERVICES) {
        for (uint32_t selector = 0; selector < SELECTOR_LIMIT; ++selector) {
            if (LegacyIsRead(operation, selector) && !FindManagedSelector(operation, selector)) {
                missing.insert({static_cast<uint32_t>(operation), selector});
            }
        }
    }
    const std::set<std::pair<uint32_t, uint32_t>> expected{
        {static_cast<uint32_t>(ManagedBridgeOp::SERVICE_VIRTUAL_CAMERA), 7},
        {static_cast<uint32_t>(ManagedBridgeOp::SERVICE_FLOW_FIELD), 14},
    };
    EXPECT_EQ(missing, expected);
}

/// @brief 宣言表の実行条件が、移行前の scope 判定 (Ragdoll は固定更新、UI Animator・FlowField・VirtualCamera は編集中も可、他は Play 中) と一致する。
TEST(ManagedServiceSelectorsTest, DeclaredScopeMatchesLegacyScopeRules)
{
    for (const ManagedBridgeOp operation : MIGRATED_SERVICES) {
        for (const ManagedSelectorInfo& info : FindTable(operation)) {
            const ManagedSelectorScope expected = info.access == ManagedSelectorAccess::READ ? ManagedSelectorScope::ANY : LegacyWriteScope(operation);
            EXPECT_EQ(info.scope, expected) << "op=" << static_cast<uint32_t>(operation) << " selector=" << info.value;
        }
    }
}

/// @brief 同じサービスの中で番号が重複せず、移行したサービスの表が全て揃っている。
TEST(ManagedServiceSelectorsTest, TablesCoverMigratedServicesWithUniqueNumbers)
{
    const auto tables = GetManagedServiceSelectorTables();
    EXPECT_EQ(tables.size(), std::size(MIGRATED_GROUP_B_SERVICES) + std::size(MIGRATED_SERVICES) + std::size(MIGRATED_RENDER_SERVICES) + std::size(MIGRATED_IRREGULAR_RENDER_SERVICES)
        + std::size(MIGRATED_PLAY_DISPATCH_SERVICES) + std::size(MIGRATED_FIXED_UPDATE_DISPATCH_SERVICES) + std::size(MIGRATED_RUNTIME_SERVICES)
        + std::size(MIGRATED_PERSISTENCE_SERVICES));
    for (const ManagedServiceSelectorTable& table : tables) {
        std::set<uint32_t> numbers;
        for (const ManagedSelectorInfo& info : table.selectors) {
            EXPECT_TRUE(numbers.insert(info.value).second) << "duplicate selector " << info.value;
        }
        EXPECT_FALSE(numbers.empty());
    }
    for (const ManagedBridgeOp operation : MIGRATED_SERVICES) {
        EXPECT_FALSE(FindTable(operation).empty()) << "missing table for op=" << static_cast<uint32_t>(operation);
    }
    for (const ManagedBridgeOp operation : MIGRATED_RENDER_SERVICES) {
        EXPECT_FALSE(FindTable(operation).empty()) << "missing table for op=" << static_cast<uint32_t>(operation);
    }
    for (const ManagedBridgeOp operation : MIGRATED_IRREGULAR_RENDER_SERVICES) {
        EXPECT_FALSE(FindTable(operation).empty()) << "missing table for op=" << static_cast<uint32_t>(operation);
    }
    for (const ManagedBridgeOp operation : MIGRATED_PLAY_DISPATCH_SERVICES) {
        EXPECT_FALSE(FindTable(operation).empty()) << "missing table for op=" << static_cast<uint32_t>(operation);
    }
    for (const ManagedBridgeOp operation : MIGRATED_FIXED_UPDATE_DISPATCH_SERVICES) {
        EXPECT_FALSE(FindTable(operation).empty()) << "missing table for op=" << static_cast<uint32_t>(operation);
    }
    for (const ManagedBridgeOp operation : MIGRATED_RUNTIME_SERVICES) {
        EXPECT_FALSE(FindTable(operation).empty()) << "missing table for op=" << static_cast<uint32_t>(operation);
    }
    for (const ManagedBridgeOp operation : MIGRATED_GROUP_B_SERVICES) {
        EXPECT_FALSE(FindTable(operation).empty()) << "missing table for op=" << static_cast<uint32_t>(operation);
    }
    for (const ManagedBridgeOp operation : MIGRATED_PERSISTENCE_SERVICES) {
        EXPECT_FALSE(FindTable(operation).empty()) << "missing table for op=" << static_cast<uint32_t>(operation);
    }
}

/// @brief 描画 Component の宣言が移行前の規則と一致する。
/// @note 移行前は selector が偶数なら読み取り・奇数なら書き込みで、書き込みに Play 限定の条件は無かった (Sprite / SortingGroup)。
TEST(ManagedServiceSelectorsTest, RenderComponentDeclarationsMatchLegacyParityRule)
{
    for (const ManagedBridgeOp operation : MIGRATED_RENDER_SERVICES) {
        const auto table = FindTable(operation);
        ASSERT_FALSE(table.empty());
        for (const ManagedSelectorInfo& info : table) {
            const bool legacyRead = info.value % 2 == 0;
            EXPECT_EQ(info.access == ManagedSelectorAccess::READ, legacyRead) << "selector " << info.value;
            EXPECT_EQ(info.scope, ManagedSelectorScope::ANY) << "selector " << info.value;
        }
    }
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_SPRITE).size(), 26u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_SORTING_GROUP).size(), 6u);
}

/// @brief 線・Trail・MeshTrail・Mesh・SkinnedMesh・Instances の「読み取りか」が、移行前の switch と宣言済みの全 selector で一致し、宣言の件数も移行前の case の数と合う。
TEST(ManagedServiceSelectorsTest, RenderServiceAccessMatchesLegacySwitches)
{
    for (const ManagedBridgeOp operation : MIGRATED_IRREGULAR_RENDER_SERVICES) {
        ASSERT_FALSE(FindTable(operation).empty()) << "op=" << static_cast<uint32_t>(operation);
        for (const ManagedSelectorInfo& info : FindTable(operation)) {
            EXPECT_EQ(info.access == ManagedSelectorAccess::READ, LegacyRenderIsRead(operation, info.value))
                << "op=" << static_cast<uint32_t>(operation) << " selector=" << info.value;
        }
    }
    // 移行前の switch に case があった番号の数 (Line は 0〜30 と転送・読み出しの 50〜54、Mesh は 0〜11 の 10 件と転送・読み出しの 50〜56)。
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_LINE).size(), 36u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_TRAIL).size(), 31u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_MESH_TRAIL).size(), 18u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_MESH).size(), 17u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_SKINNED_MESH).size(), 5u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_INSTANCES).size(), 11u);
}

/// @brief 書き込みの実行条件が移行前と一致する。Trail と MeshTrail は書き込みが全て Play 中だけ、Instances は selector 7〜10 だけ Play 中だけ、他は編集中も可。
TEST(ManagedServiceSelectorsTest, RenderServiceScopeMatchesLegacyPlayChecks)
{
    for (const ManagedBridgeOp operation : MIGRATED_IRREGULAR_RENDER_SERVICES) {
        for (const ManagedSelectorInfo& info : FindTable(operation)) {
            const ManagedSelectorScope expected = info.access == ManagedSelectorAccess::READ
                ? ManagedSelectorScope::ANY : LegacyRenderWriteScope(operation, info.value);
            EXPECT_EQ(info.scope, expected) << "op=" << static_cast<uint32_t>(operation) << " selector=" << info.value;
        }
    }
}

/// @brief Play 中以外を受け取り口が拒否するサービスの宣言が移行前と一致する。読み取りかは facade が渡していた値と同じで、書き込みの実行条件は Play 中。
TEST(ManagedServiceSelectorsTest, PlayDispatchServicesMatchLegacyAccessAndPlayScope)
{
    for (const ManagedBridgeOp operation : MIGRATED_PLAY_DISPATCH_SERVICES) {
        ASSERT_FALSE(FindTable(operation).empty()) << "op=" << static_cast<uint32_t>(operation);
        for (const ManagedSelectorInfo& info : FindTable(operation)) {
            const bool declaredRead = info.access == ManagedSelectorAccess::READ;
            EXPECT_EQ(declaredRead, LegacyPlayDispatchIsRead(operation, info.value))
                << "op=" << static_cast<uint32_t>(operation) << " selector=" << info.value;
            EXPECT_EQ(info.scope, declaredRead ? ManagedSelectorScope::ANY : ManagedSelectorScope::PLAY)
                << "op=" << static_cast<uint32_t>(operation) << " selector=" << info.value;
        }
    }
    // UI は 0〜79 の 80 件が連続している。
    const auto ui = FindTable(ManagedBridgeOp::SERVICE_UI);
    ASSERT_EQ(ui.size(), 80u);
    for (uint32_t selector = 0; selector < ui.size(); ++selector) {
        EXPECT_NE(FindManagedSelector(ManagedBridgeOp::SERVICE_UI, selector), nullptr) << "selector=" << selector;
    }
}

/// @brief Audio・Camera・NavMeshAgent・CharacterController の宣言の件数と、番号の連続が移行前の switch と一致する。
/// @note 移行前の switch は Audio が 0〜56、Camera が 0〜20、NavMeshAgent が 0〜26、CharacterController が 0〜16 の番号を持っていた。
TEST(ManagedServiceSelectorsTest, PlayDispatchServicesDeclareEveryLegacyNumber)
{
    const std::pair<ManagedBridgeOp, size_t> expected[] = {
        {ManagedBridgeOp::SERVICE_AUDIO, 57}, {ManagedBridgeOp::SERVICE_CAMERA, 21},
        {ManagedBridgeOp::SERVICE_NAVIGATION, 27}, {ManagedBridgeOp::SERVICE_CHARACTER, 17},
    };
    for (const auto& [operation, count] : expected) {
        ASSERT_EQ(FindTable(operation).size(), count) << "op=" << static_cast<uint32_t>(operation);
        for (uint32_t selector = 0; selector < count; ++selector) {
            EXPECT_NE(FindManagedSelector(operation, selector), nullptr)
                << "op=" << static_cast<uint32_t>(operation) << " selector=" << selector;
        }
    }
}

/// @brief CharacterController の宣言が移行前と一致する。読み取りは編集中も可、状態を変える selector は固定更新の中だけ。
/// @note 接地の登録 (16) だけは、固定更新に加えて物理の接触通知の中でも呼べたため、表には Play 中だけと宣言し、残りの条件は RunManagedCharacterService が見る。
TEST(ManagedServiceSelectorsTest, CharacterControllerDeclarationMatchesLegacyAccessAndFixedUpdateScope)
{
    for (const ManagedBridgeOp operation : MIGRATED_FIXED_UPDATE_DISPATCH_SERVICES) {
        for (const ManagedSelectorInfo& info : FindTable(operation)) {
            const bool declaredRead = info.access == ManagedSelectorAccess::READ;
            EXPECT_EQ(declaredRead, LegacyPlayDispatchIsRead(operation, info.value)) << "selector=" << info.value;
            ManagedSelectorScope expected = ManagedSelectorScope::PLAY_FIXED;
            if (declaredRead) {
                expected = ManagedSelectorScope::ANY;
            } else if (info.value == SelectorNumber(CharacterControllerSelector::REGISTER_GROUND_CONTACT)) {
                expected = ManagedSelectorScope::PLAY;
            }
            EXPECT_EQ(info.scope, expected) << "selector=" << info.value;
        }
    }
}

/// @brief Cursor・Application・Display の「読み取りか」が移行前の判定と一致し、書き込みの実行条件は Play 中、読み取りは編集中も可になる。
/// @note Cursor の 3 (要求が有効か) は読み取りだが、移行前から Play 中でなければ INVALID_SCOPE になる。この条件は表では表せず、ManagedRuntimeServices が個別に判定する。
TEST(ManagedServiceSelectorsTest, RuntimeServicesMatchLegacyAccessAndPlayScope)
{
    for (const ManagedBridgeOp operation : MIGRATED_RUNTIME_SERVICES) {
        ASSERT_FALSE(FindTable(operation).empty()) << "op=" << static_cast<uint32_t>(operation);
        for (const ManagedSelectorInfo& info : FindTable(operation)) {
            const bool declaredRead = info.access == ManagedSelectorAccess::READ;
            EXPECT_EQ(declaredRead, LegacyRuntimeIsRead(operation, info.value))
                << "op=" << static_cast<uint32_t>(operation) << " selector=" << info.value;
            EXPECT_EQ(info.scope, declaredRead ? ManagedSelectorScope::ANY : ManagedSelectorScope::PLAY)
                << "op=" << static_cast<uint32_t>(operation) << " selector=" << info.value;
        }
    }
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_CURSOR).size(), 12u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_APPLICATION).size(), 7u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_DISPLAY).size(), 10u);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_APPLICATION, 7), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_CURSOR, 12), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_DISPLAY, 10), nullptr);
}

/// @brief AudioSourceComponent を必要とする selector の範囲が、移行前に番号の範囲で書いていた規則と一致する。
TEST(ManagedServiceSelectorsTest, AudioSourceSelectorsMatchLegacyRanges)
{
    for (uint32_t selector = 0; selector < SELECTOR_LIMIT; ++selector) {
        EXPECT_EQ(IsAudioSourceSelector(selector), LegacyUsesAudioSource(selector)) << "selector=" << selector;
    }
}

/// @brief 線の点列転送 (50〜53) と手続き Mesh の転送 (50〜54) だけが ManagedRenderTransfers の担当になる。
/// @note 移行前の振り分けは `LINE かつ 50〜53`、`MESH かつ 50〜54` だった。LINE の 54 (点のページの読み出し) と MESH の 55・56 (頂点・添字のページの読み出し) は読み取りで、担当にならない。
TEST(ManagedServiceSelectorsTest, RenderTransferSelectorsAreRoutedToRenderTransfers)
{
    scene::ManagedBridgeRequest request;
    for (const ManagedBridgeOp operation : MIGRATED_IRREGULAR_RENDER_SERVICES) {
        request.op = operation;
        for (uint32_t selector = 0; selector < SELECTOR_LIMIT; ++selector) {
            request.index = selector;
            const bool legacyTransfer = (operation == ManagedBridgeOp::SERVICE_LINE && selector >= 50 && selector <= 53)
                || (operation == ManagedBridgeOp::SERVICE_MESH && selector >= 50 && selector <= 54);
            EXPECT_EQ(ManagedRenderTransfers::Handles(request), legacyTransfer)
                << "op=" << static_cast<uint32_t>(operation) << " selector=" << selector;
        }
    }
}

/// @brief 宣言の無い selector・宣言表に無いサービスは nullptr になる。
TEST(ManagedServiceSelectorsTest, UndeclaredSelectorsAreNotFound)
{
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_MOTION_WARP, 14), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_RAGDOLL, 37), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_FLOW_FIELD, 14), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_ANIMATOR, 51), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_ASSETS, 7), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_SAVE, 28), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_LINE, 31), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_SKINNED_MESH, 6), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_AUDIO, 57), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_CAMERA, 21), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_NAVIGATION, 27), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_CHARACTER, 17), nullptr);
}

/// @brief ANY は常に、PLAY は Play 中だけ、PLAY_FIXED は Play 中の固定更新だけ許す。
TEST(ManagedServiceSelectorsTest, ScopeAllowsOnlyDeclaredPhases)
{
    const bool previous = scene::Script::IsInPlayMode();
    scene::Script::SetInPlayMode(false);
    EXPECT_TRUE(IsManagedSelectorScopeAllowed(ManagedSelectorScope::ANY, false));
    EXPECT_FALSE(IsManagedSelectorScopeAllowed(ManagedSelectorScope::PLAY, true));
    EXPECT_FALSE(IsManagedSelectorScopeAllowed(ManagedSelectorScope::PLAY_FIXED, true));
    scene::Script::SetInPlayMode(true);
    EXPECT_TRUE(IsManagedSelectorScopeAllowed(ManagedSelectorScope::ANY, false));
    EXPECT_TRUE(IsManagedSelectorScopeAllowed(ManagedSelectorScope::PLAY, false));
    EXPECT_FALSE(IsManagedSelectorScopeAllowed(ManagedSelectorScope::PLAY_FIXED, false));
    EXPECT_TRUE(IsManagedSelectorScopeAllowed(ManagedSelectorScope::PLAY_FIXED, true));
    scene::Script::SetInPlayMode(previous);
}

/// @brief Ragdoll の骨名転送 (40〜43) だけが ManagedRagdollTransfers の担当になる。
TEST(ManagedServiceSelectorsTest, RagdollRootTransferSelectorsAreRoutedToTransfers)
{
    scene::ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::SERVICE_RAGDOLL;
    for (uint32_t selector = 0; selector < SELECTOR_LIMIT; ++selector) {
        request.index = selector;
        const bool transfer = selector >= 40 && selector <= 43;
        EXPECT_EQ(ManagedRagdollTransfers::Handles(request), transfer) << "selector=" << selector;
    }
    request.op = ManagedBridgeOp::SERVICE_IK;
    request.index = SelectorNumber(RagdollSelector::BEGIN_ROOT_TRANSFER);
    EXPECT_FALSE(ManagedRagdollTransfers::Handles(request));
}

/// @brief Light・Particle・Material・Terrain・Water・VFX・Render の「読み取りか」が、移行前の判定と宣言済みの全 selector で一致し、宣言の件数も移行前に case があった番号の数と合う。
TEST(ManagedServiceSelectorsTest, GroupBServiceAccessMatchesLegacyRules)
{
    for (const ManagedBridgeOp operation : MIGRATED_GROUP_B_SERVICES) {
        ASSERT_FALSE(FindTable(operation).empty()) << "op=" << static_cast<uint32_t>(operation);
        for (const ManagedSelectorInfo& info : FindTable(operation)) {
            EXPECT_EQ(info.access == ManagedSelectorAccess::READ, LegacyGroupBIsRead(operation, info.value))
                << "op=" << static_cast<uint32_t>(operation) << " selector=" << info.value;
        }
    }
    // 移行前に読み取りだった番号は全て宣言されている。
    for (const ManagedBridgeOp operation : MIGRATED_GROUP_B_SERVICES) {
        for (uint32_t selector = 0; selector < SELECTOR_LIMIT; ++selector) {
            if (LegacyGroupBIsRead(operation, selector)) {
                EXPECT_NE(FindManagedSelector(operation, selector), nullptr)
                    << "op=" << static_cast<uint32_t>(operation) << " selector=" << selector;
            }
        }
    }
    // 移行前の switch に case があった番号の数。Particle は 0〜73、Material は 0〜29 と 36〜41 に Runtime texture の 42、Render は 0〜34 に 35・36。
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_LIGHT).size(), 13u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_PARTICLE).size(), 74u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_MATERIAL).size(), 37u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_TERRAIN).size(), 18u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_WATER).size(), 14u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_VFX).size(), 12u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_RENDER).size(), 37u);
}

/// @brief 書き込みの実行条件が移行前と一致する。読み取りは ANY。
TEST(ManagedServiceSelectorsTest, GroupBServiceScopeMatchesLegacyPlayChecks)
{
    for (const ManagedBridgeOp operation : MIGRATED_GROUP_B_SERVICES) {
        for (const ManagedSelectorInfo& info : FindTable(operation)) {
            const ManagedSelectorScope expected = info.access == ManagedSelectorAccess::READ
                ? ManagedSelectorScope::ANY : LegacyGroupBWriteScope(operation, info.value);
            EXPECT_EQ(info.scope, expected) << "op=" << static_cast<uint32_t>(operation) << " selector=" << info.value;
        }
    }
}

/// @brief Material の転送 (30〜35) と範囲外の番号は宣言しない。35 は読み取り・書き込みの両方の flags で呼ばれ、どちらにも決められない。
TEST(ManagedServiceSelectorsTest, GroupBUndeclaredSelectorsAreNotFound)
{
    for (uint32_t selector = 30; selector <= 35; ++selector) {
        EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_MATERIAL, selector), nullptr) << "selector=" << selector;
    }
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_MATERIAL, 43), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_LIGHT, 13), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_PARTICLE, 74), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_TERRAIN, 18), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_WATER, 14), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_VFX, 12), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_RENDER, 37), nullptr);
}

/// @brief Scene・Save・Config・Sequence・Joint・Assets の「読み取りか」が、移行前の入口の判定と宣言済みの全 selector で一致し、書き込みの実行条件も移行前と一致する。
TEST(ManagedServiceSelectorsTest, PersistenceServicesMatchLegacyAccessAndScope)
{
    for (const ManagedBridgeOp operation : MIGRATED_PERSISTENCE_SERVICES) {
        ASSERT_FALSE(FindTable(operation).empty()) << "op=" << static_cast<uint32_t>(operation);
        for (const ManagedSelectorInfo& info : FindTable(operation)) {
            const bool declaredRead = info.access == ManagedSelectorAccess::READ;
            EXPECT_EQ(declaredRead, LegacyPersistenceIsRead(operation, info.value))
                << "op=" << static_cast<uint32_t>(operation) << " selector=" << info.value;
            const ManagedSelectorScope expected = declaredRead ? ManagedSelectorScope::ANY : LegacyPersistenceWriteScope(operation, info.value);
            EXPECT_EQ(info.scope, expected) << "op=" << static_cast<uint32_t>(operation) << " selector=" << info.value;
        }
        for (uint32_t selector = 0; selector < SELECTOR_LIMIT; ++selector) {
            if (LegacyPersistenceIsRead(operation, selector)) {
                EXPECT_NE(FindManagedSelector(operation, selector), nullptr)
                    << "op=" << static_cast<uint32_t>(operation) << " selector=" << selector;
            }
        }
    }
}

/// @brief 宣言の件数が、移行前に各入口が受け付けていた selector の数と合う。
/// @note Save と Config は 0〜27 の 28 件 (転送の 22〜26 を含む)、Assets は 0〜6 と 10〜16 の 14 件、Joint は 0〜18 と鎖の転送 19〜22 の 23 件、Sequence は 0〜14 の 15 件。
TEST(ManagedServiceSelectorsTest, PersistenceServiceSelectorCountsMatchLegacyCases)
{
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_SCENE).size(), 4u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_SAVE).size(), 28u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_CONFIG).size(), 28u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_SEQUENCE).size(), 15u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_JOINT).size(), 23u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_ASSETS).size(), 14u);
    EXPECT_EQ(FindTable(ManagedBridgeOp::SERVICE_ANIMATOR).size(), 51u);
}

/// @brief Save と Config は同じ selector を同じ属性で宣言する。C++ の入口・転送と C# の facade が、Save 側の名前を共有して使うための前提。
TEST(ManagedServiceSelectorsTest, SaveAndConfigDeclareIdenticalSelectors)
{
    const auto save = FindTable(ManagedBridgeOp::SERVICE_SAVE);
    const auto config = FindTable(ManagedBridgeOp::SERVICE_CONFIG);
    ASSERT_EQ(save.size(), config.size());
    for (size_t index = 0; index < save.size(); ++index) {
        EXPECT_EQ(save[index].value, config[index].value) << "index=" << index;
        EXPECT_EQ(save[index].access, config[index].access) << "selector=" << save[index].value;
        EXPECT_EQ(save[index].scope, config[index].scope) << "selector=" << save[index].value;
    }
}

/// @brief Animator の宣言は 0〜50 の 51 件が連続している (移行前の ManagedAnimatorMethod と同じ番号)。読み取りの区別と Play 中だけの実行条件は PlayDispatchServicesMatchLegacyAccessAndPlayScope が照合する。
TEST(ManagedServiceSelectorsTest, AnimatorSelectorsAreContiguous)
{
    const auto animator = FindTable(ManagedBridgeOp::SERVICE_ANIMATOR);
    ASSERT_EQ(animator.size(), 51u);
    for (uint32_t selector = 0; selector < animator.size(); ++selector) {
        EXPECT_NE(FindManagedSelector(ManagedBridgeOp::SERVICE_ANIMATOR, selector), nullptr) << "selector=" << selector;
    }
}

} // namespace fbzz::tests
