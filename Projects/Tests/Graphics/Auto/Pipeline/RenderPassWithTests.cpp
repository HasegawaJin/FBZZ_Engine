/// @file    RenderPassWithTests.cpp
/// @brief   RenderPassWith が Plan / Inputs へ正しい部品を詰め、計画の中身をバイト列へ写せることを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 部品でない型・trivially copyable でない Plan・ViewCore を含む Plan・RenderPassBinding は、static_assert でコンパイルが止まる。
/// @note 止まること自体はここでは確かめられない (コンパイルできなくなる) ので、受け入れ側の型の判定 (IsInputBase など) だけを確かめる。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <memory>
#include <cstddef>
#include <cstring>
#include <type_traits>
#include <vector>

namespace {

namespace r = fbzz::renderer;
namespace tk = fbzz::testkit;

/// @brief 資源の持ち主の見本。作成・解放は何もしない。
struct FakeOwner final : r::IGpuResourceOwner {
    int value = 7; ///< 持ち主が引けたことを確かめる印。
    void CreateResources(r::ResourceManager& /*resources*/) override {}
    void ReleaseResources(r::ResourceManager& /*resources*/) override {}
};

/// @brief 別の持ち主 (型ごとの番号が FakeOwner と別になることを確かめる)。
struct OtherOwner final : r::IGpuResourceOwner {
    void CreateResources(r::ResourceManager& /*resources*/) override {}
    void ReleaseResources(r::ResourceManager& /*resources*/) override {}
};

/// @brief Plan・Inputs・IsEnabled・Setup・Run をすべて持つ見本のパス。
class FullPass final : public r::RenderPassWith<FullPass> {
public:
    /// @brief 計画が読む部品。
    struct Plan {
        const r::RenderViewLayout& layout; ///< 解像度などの配置。
        const r::RenderWaterState& water; ///< 水の計画状態。
    };
    /// @brief 記録が読む部品。
    struct Inputs {
        const r::ViewCore& core; ///< 共通部分。
        const r::RenderViewLayout& layout; ///< 配置 (基底型)。
        const FakeOwner& owner; ///< 資源の持ち主。
    };

    std::string_view Name() const override { return "FullPass"; }
    bool IsEnabled(const Plan& plan) const
    {
        m_planLayoutSeen = &plan.layout;
        m_planWaterSeen = &plan.water;
        return plan.layout.width > 0;
    }
    void Setup(r::PassBuilder& /*builder*/, const Plan& /*plan*/) const { ++m_setupCalls; }
    void Run(r::PassResources& /*resources*/, const Inputs& in, r::RenderPassOutputs& /*out*/)
    {
        m_inputsLayoutSeen = &in.layout;
        m_ownerSeen = &in.owner;
        m_coreLayoutSeen = &in.core.Layout();
    }

    mutable const r::RenderViewLayout* m_planLayoutSeen = nullptr; ///< IsEnabled が受け取った Plan の layout の指す先。
    mutable const r::RenderWaterState* m_planWaterSeen = nullptr; ///< IsEnabled が受け取った Plan の water の指す先。
    mutable int m_setupCalls = 0; ///< Setup が呼ばれた回数。
    const r::RenderViewLayout* m_inputsLayoutSeen = nullptr; ///< Run が受け取った Inputs の layout の指す先。
    const FakeOwner* m_ownerSeen = nullptr; ///< Run が受け取った持ち主。
    const r::RenderViewLayout* m_coreLayoutSeen = nullptr; ///< ViewCore から引いた layout の指す先。
};

/// @brief Plan も IsEnabled も Inputs も持たないパスの見本。
class BarePass final : public r::RenderPassWith<BarePass> {
public:
    std::string_view Name() const override { return "BarePass"; }
    void Setup(r::PassBuilder& /*builder*/) const { ++m_setupCalls; }
    void Run(r::PassResources& /*resources*/, r::RenderPassOutputs& /*out*/) { ++m_runCalls; }

    mutable int m_setupCalls = 0; ///< Setup が呼ばれた回数。
    int m_runCalls = 0; ///< Run が呼ばれた回数。
};

/// @brief Plan を持つが、部品が 0 個のパスの見本 (計画は常に同じ)。
class EmptyPlanPass final : public r::RenderPassWith<EmptyPlanPass> {
public:
    struct Plan {};
    std::string_view Name() const override { return "EmptyPlanPass"; }
    void Setup(r::PassBuilder& /*builder*/, const Plan& /*plan*/) const {}
    void Run(r::PassResources& /*resources*/, r::RenderPassOutputs& /*out*/) {}
};

/// @brief Plan を持たず、IsEnabled を Inputs から決めるパスの見本 (計画は省けない)。
class InputsEnabledPass final : public r::RenderPassWith<InputsEnabledPass> {
public:
    /// @brief 有効判定と記録が読む部品。
    struct Inputs {
        const r::RenderViewLayout& layout; ///< 解像度などの配置。
    };
    std::string_view Name() const override { return "InputsEnabledPass"; }
    void Setup(r::PassBuilder& /*builder*/) const {}
    bool IsEnabled(const Inputs& in) const { return in.layout.width > 0; }
    void Run(r::PassResources& /*resources*/, const Inputs& /*in*/, r::RenderPassOutputs& /*out*/) { ++m_runCalls; }

    int m_runCalls = 0; ///< Run が呼ばれた回数。
};

static_assert(std::is_trivially_copyable_v<r::RenderViewLayout>, "Plan に置く部品の見本は trivially copyable");
static_assert(std::is_trivially_copyable_v<r::RenderWaterState>, "Plan に置く部品の見本は trivially copyable");

/// @note 部品として取り出せる型と、取り出せない型の判定。
static_assert(r::pass_part_detail::IsInputBase<r::RenderViewLayout, r::RenderViewInputs>);
static_assert(r::pass_part_detail::IsInputBase<r::RenderWaterState, r::RenderViewInputs>);
static_assert(!r::pass_part_detail::IsInputBase<r::RenderViewInputs, r::RenderViewInputs>, "入力全体は部品にできない");
static_assert(!r::pass_part_detail::IsInputBase<r::RenderPassBinding, r::RenderViewInputs>, "settings と handles を含む束は部品にできない");
static_assert(!r::pass_part_detail::IsInputBase<FakeOwner, r::RenderViewInputs>);
static_assert(r::RenderSettingsSections::HAS<r::ShadowSettings>, "設定の節の一覧に載る型は、部品として取り出せる");
static_assert(r::RenderSettingsSections::HAS<r::GTAOSettings>);
static_assert(!r::RenderSettingsSections::HAS<FakeOwner>, "節でない型は取り出せない");
static_assert(r::pass_part_detail::HasViewResource<r::RenderViewResources, r::RenderViewInputs>, "入力は viewResources への経路を持つ");
static_assert(!r::pass_part_detail::HasViewResource<FakeOwner, r::RenderViewInputs>, "ビューごとの資源でない型は取り出せない");

/// @note メンバー数の数え方。
static_assert(r::pass_part_detail::CountPartMembers<FullPass::Plan>() == 2);
static_assert(r::pass_part_detail::CountPartMembers<FullPass::Inputs>() == 3);
static_assert(r::pass_part_detail::CountPartMembers<EmptyPlanPass::Plan>() == 0);

/// @brief 描画器・資源管理・入力を 1 組そろえる土台。
class RenderPassWithTest : public ::testing::Test {
protected:
    RenderPassWithTest()
        : resources(device), context{{}, {device, resources, camera, settings, {}, ~0u}}
    {
        context.width = 16;
    }

    tk::ResourceTrackingRenderer device; ///< 偽の描画器。
    r::ResourceManager resources; ///< 持ち主の登録先。
    r::Camera camera; ///< 入力が借りるカメラ。
    r::RenderSettings settings; ///< 入力が借りる設定。
    r::RenderViewInputs context; ///< 検証に使う入力。
    r::RenderPassOutputs outputs; ///< Run の書き込み先。
};

TEST_F(RenderPassWithTest, ViewResourcesAreAvailableBeforeLightingAndCustomPostExtraction)
{
    auto view = std::make_unique<r::RenderViewResources>();
    r::PrepareViewPassContext(context, *view);

    EXPECT_EQ(context.viewResources, view.get());
    EXPECT_EQ(&r::ReadPart<r::RenderViewResources>(context), view.get());
}

TEST_F(RenderPassWithTest, PlanAndInputsPointAtTheSubobjectsOfTheContext)
{
    FullPass pass;
    r::IRenderPass& base = pass;
    r::PassResources access = context.Res();

    EXPECT_TRUE(base.IsEnabled(context));
    r::PassBuilder builder;
    base.Setup(builder, context);
    base.Execute(access, context, outputs);

    const r::RenderViewLayout* layout = &static_cast<const r::RenderViewLayout&>(context);
    const r::RenderWaterState* water = &static_cast<const r::RenderWaterState&>(context);
    EXPECT_EQ(pass.m_planLayoutSeen, layout) << "Plan の基底型は入力の部分オブジェクトを指す (コピーではない)";
    EXPECT_EQ(pass.m_planWaterSeen, water);
    EXPECT_EQ(pass.m_inputsLayoutSeen, layout);
    EXPECT_EQ(pass.m_coreLayoutSeen, layout) << "ViewCore も同じ部分オブジェクトを返す";
    EXPECT_EQ(pass.m_setupCalls, 1);
}

TEST_F(RenderPassWithTest, PlanlessPassDecidesEnabledFromItsInputsEveryFrame)
{
    InputsEnabledPass pass;
    const r::IRenderPass& base = pass;
    EXPECT_FALSE(base.HasPlanSnapshot()) << "Plan が無いパスは計画を省かない";
    context.width = 16;
    EXPECT_TRUE(base.IsEnabled(context));
    context.width = 0;
    EXPECT_FALSE(base.IsEnabled(context)) << "Inputs の部品の値が変われば有効判定も変わる";
}

TEST_F(RenderPassWithTest, OwnerPartIsTheOneRegisteredInTheResourceManager)
{
    FakeOwner& registered = resources.Lifetime().AcquireOwnedSystem<FakeOwner>();
    FullPass pass;
    r::PassResources access = context.Res();
    pass.Execute(access, context, outputs);
    EXPECT_EQ(pass.m_ownerSeen, &registered) << "持ち主は登録簿の同じ実体を指す";
    EXPECT_EQ(pass.m_ownerSeen->value, 7);
}

TEST_F(RenderPassWithTest, OwnedSystemSlotsAreStablePerTypeAndDistinctBetweenTypes)
{
    const size_t fakeSlot = r::OwnedSystemSlot<FakeOwner>();
    const size_t otherSlot = r::OwnedSystemSlot<OtherOwner>();
    EXPECT_NE(fakeSlot, otherSlot);
    EXPECT_EQ(fakeSlot, r::OwnedSystemSlot<FakeOwner>()) << "同じ型は何度引いても同じ番号";
    EXPECT_EQ(resources.Lifetime().TryGetOwnedSystem<FakeOwner>(), nullptr) << "未作成なら作らず null";
    FakeOwner& acquired = resources.Lifetime().AcquireOwnedSystem<FakeOwner>();
    EXPECT_EQ(&acquired, &resources.Lifetime().AcquireOwnedSystem<FakeOwner>()) << "2 回目は同じ実体を返す";
    EXPECT_EQ(resources.Lifetime().TryGetOwnedSystem<FakeOwner>(), &acquired);
    EXPECT_EQ(resources.Lifetime().TryGetOwnedSystem<OtherOwner>(), nullptr) << "別の型の持ち主は作られない";
}

TEST_F(RenderPassWithTest, SettingsSectionAndViewResourcePartsAreResolvedByType)
{
    struct SettingsPlan {
        const r::ShadowSettings& shadow; ///< 設定の節。
    };
    struct ViewPlan {
        const r::RenderViewResources& view; ///< ビューごとの資源。
    };
    const r::ViewCore core{context};
    r::pass_part_detail::NoSnapshot none;

    const SettingsPlan settingsPlan = r::MakeParts<SettingsPlan>(context, core, none);
    EXPECT_EQ(&settingsPlan.shadow, &settings.shadow) << "設定の節は RenderSettings の同じ実体を指す";
    EXPECT_EQ(&r::ReadPart<r::ShadowSettings>(context), &settings.shadow) << "ReadPart も同じ経路";

    r::RenderViewResources view;
    context.viewResources = &view;
    const ViewPlan viewPlan = r::MakeParts<ViewPlan>(context, core, none);
    EXPECT_EQ(&viewPlan.view, &view) << "ビューごとの資源は ctx.viewResources の指す先";
    EXPECT_EQ(&r::ReadPart<r::RenderViewResources>(context), &view);
    EXPECT_EQ(&r::WritePart<r::RenderViewResources>(context), &view);
}

TEST_F(RenderPassWithTest, PlanSnapshotChangesOnlyWhenAPartValueChanges)
{
    FullPass pass;
    const r::IRenderPass& base = pass;
    ASSERT_TRUE(base.HasPlanSnapshot());

    const size_t needed = base.WritePlanSnapshot(context, {});
    EXPECT_EQ(needed, sizeof(r::RenderViewLayout) + sizeof(r::RenderWaterState)) << "Plan の部品の大きさの合計";

    std::vector<std::byte> first(needed);
    std::vector<std::byte> second(needed);
    EXPECT_EQ(base.WritePlanSnapshot(context, first), needed);
    EXPECT_EQ(base.WritePlanSnapshot(context, second), needed);
    EXPECT_EQ(std::memcmp(first.data(), second.data(), needed), 0) << "値が変わらなければ同じバイト列";

    context.width = 32;
    std::vector<std::byte> afterLayout(needed);
    base.WritePlanSnapshot(context, afterLayout);
    EXPECT_NE(std::memcmp(first.data(), afterLayout.data(), needed), 0) << "layout の値が変わればバイト列も変わる";

    context.width = 16;
    context.waterMediumPlanned = true;
    std::vector<std::byte> afterWater(needed);
    base.WritePlanSnapshot(context, afterWater);
    EXPECT_NE(std::memcmp(first.data(), afterWater.data(), needed), 0) << "water の値が変わればバイト列も変わる";
}

TEST_F(RenderPassWithTest, PlanSnapshotReportsRequiredSizeWhenBufferIsTooSmall)
{
    FullPass pass;
    const r::IRenderPass& base = pass;
    std::vector<std::byte> small(sizeof(r::RenderViewLayout));
    const size_t needed = base.WritePlanSnapshot(context, small);
    EXPECT_GT(needed, small.size()) << "足りないときは、必要な大きさを返す (書き切れていない)";
}

TEST_F(RenderPassWithTest, PassWithoutPlanCannotSkipPlanning)
{
    BarePass pass;
    r::IRenderPass& base = pass;
    r::PassBuilder builder;
    r::PassResources access = context.Res();

    EXPECT_FALSE(base.HasPlanSnapshot()) << "Plan が無いパスは省略できない";
    EXPECT_EQ(base.WritePlanSnapshot(context, {}), 0u);
    EXPECT_TRUE(base.IsEnabled(context)) << "IsEnabled を書かないパスは常に載る";
    base.Setup(builder, context);
    base.Execute(access, context, outputs);
    EXPECT_EQ(pass.m_setupCalls, 1);
    EXPECT_EQ(pass.m_runCalls, 1);
}

TEST_F(RenderPassWithTest, EmptyPlanIsSkippableAndHasNoBytes)
{
    EmptyPlanPass pass;
    const r::IRenderPass& base = pass;
    EXPECT_TRUE(base.HasPlanSnapshot()) << "部品が 0 個の Plan は、常に同じなので省略できる";
    EXPECT_EQ(base.WritePlanSnapshot(context, {}), 0u);
}

}
