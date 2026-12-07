/// @file    ManagedServiceSelectorsTests.cpp
/// @brief   selector の宣言表 (ManagedServiceSelectors.inl) が、移行前の手書きの判定と同じ結果を返すことを確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 移行前は IsComponentServiceRead の switch と RunComponentServices の scope 判定が「読み取りか」「Play 中だけか」を別々に持っていた。
/// @note 下の LegacyIsRead / LegacyWriteScope は、その移行前の判定を写した照合用の控えで、本番コードからは使わない。
/// @note 全サービスを宣言表へ移し終えたら、この控えは役目を終えるので削除してよい (FixList A5・B4)。
#include <Engine/Scene/Scripting/Script.hpp>
#include <TestKit/TestKit.hpp>
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedServiceSelectors.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/Physics/ManagedComponentTransfers.hpp"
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
    ManagedBridgeOp::SERVICE_UI,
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
    default:
        return false;
    }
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
static_assert(SelectorNumber(VirtualCameraSelector::SET_BLEND_IN_TIME) == 8);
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

/// @brief 移行前に読み取りと判定された selector は、FlowField の 14 (操作が無い番号) を除いて全て宣言されている。
TEST(ManagedServiceSelectorsTest, EveryLegacyReadSelectorIsDeclaredExceptTheUnusedFlowFieldNumber)
{
    std::set<std::pair<uint32_t, uint32_t>> missing;
    for (const ManagedBridgeOp operation : MIGRATED_SERVICES) {
        for (uint32_t selector = 0; selector < SELECTOR_LIMIT; ++selector) {
            if (LegacyIsRead(operation, selector) && !FindManagedSelector(operation, selector)) {
                missing.insert({static_cast<uint32_t>(operation), selector});
            }
        }
    }
    const std::set<std::pair<uint32_t, uint32_t>> expected{{static_cast<uint32_t>(ManagedBridgeOp::SERVICE_FLOW_FIELD), 14}};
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
    EXPECT_EQ(tables.size(), std::size(MIGRATED_SERVICES) + std::size(MIGRATED_RENDER_SERVICES) + std::size(MIGRATED_IRREGULAR_RENDER_SERVICES)
        + std::size(MIGRATED_PLAY_DISPATCH_SERVICES));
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
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_ANIMATOR, 0), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_LINE, 31), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_SKINNED_MESH, 6), nullptr);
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

/// @brief Ragdoll の骨名転送 (40〜43) だけが ManagedComponentTransfers の担当になる。
TEST(ManagedServiceSelectorsTest, RagdollRootTransferSelectorsAreRoutedToTransfers)
{
    scene::ManagedBridgeRequest request;
    request.op = ManagedBridgeOp::SERVICE_RAGDOLL;
    for (uint32_t selector = 0; selector < SELECTOR_LIMIT; ++selector) {
        request.index = selector;
        const bool transfer = selector >= 40 && selector <= 43;
        EXPECT_EQ(ManagedComponentTransfers::Handles(request), transfer) << "selector=" << selector;
    }
    request.op = ManagedBridgeOp::SERVICE_IK;
    request.index = SelectorNumber(RagdollSelector::BEGIN_ROOT_TRANSFER);
    EXPECT_FALSE(ManagedComponentTransfers::Handles(request));
}

} // namespace fbzz::tests
