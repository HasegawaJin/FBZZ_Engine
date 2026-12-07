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

/// @brief 宣言表へ移した描画 Component のサービス (RunRenderComponentServices が扱う)。
constexpr ManagedBridgeOp MIGRATED_RENDER_SERVICES[] = {
    ManagedBridgeOp::SERVICE_SPRITE, ManagedBridgeOp::SERVICE_SORTING_GROUP,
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
    EXPECT_EQ(tables.size(), std::size(MIGRATED_SERVICES) + std::size(MIGRATED_RENDER_SERVICES));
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

/// @brief 宣言の無い selector・宣言表に無いサービスは nullptr になる。
TEST(ManagedServiceSelectorsTest, UndeclaredSelectorsAreNotFound)
{
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_MOTION_WARP, 14), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_RAGDOLL, 37), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_FLOW_FIELD, 14), nullptr);
    EXPECT_EQ(FindManagedSelector(ManagedBridgeOp::SERVICE_LINE, 0), nullptr);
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
