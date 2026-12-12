/// @file    RenderPipelinePlanSkipTests.cpp
/// @brief   RenderPipeline が計画 (IsEnabled / Setup) を省略する条件と、省略の効果の測定を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-11
///
/// @note 省略するのは «パスの型・並び・Plan のバイト列・パス上書き・GPU 遮蔽の可否» がすべて前フレームと同じときだけ。
/// @note パスは毎フレーム作り直されるので、呼ばれた回数は翻訳単位の外ではなくこのファイルの配列に数える。
/// @note 測定は FBZZ_PROFILE_SCOPE が残す CPU 時間を Profiler から読む。テスト専用の公開関数やスイッチは使わない。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "../../../../Graphics/src/Features/PostProcess/PostProcessGraphPasses.hpp"
#include "../../Fixtures/EmptyOwnerFixture.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace r = fbzz::renderer;
namespace tk = fbzz::testkit;

constexpr int MAX_PASSES = 32; ///< 見本のパスの最大数。

std::array<int, MAX_PASSES> g_isEnabledCalls{}; ///< パスごとの IsEnabled が呼ばれた回数。
std::array<int, MAX_PASSES> g_setupCalls{}; ///< パスごとの Setup が呼ばれた回数。
std::array<int, MAX_PASSES> g_runCalls{}; ///< パスごとの Run が呼ばれた回数。

/// @brief 番号 n のパスが書く資源の名前。申告の文字列の長さが実物に近くなるよう、小さい文字列の上限を超える長さにする。
const std::string& ResourceName(int n)
{
    static const auto names = [] {
        std::array<std::string, MAX_PASSES> result;
        for (int i = 0; i < MAX_PASSES; ++i) {
            result[static_cast<size_t>(i)] = "PlanSkipTestResource_" + std::to_string(i);
        }
        return result;
    }();
    return names[static_cast<size_t>(n)];
}

/// @brief 番号 n のパスの名前。
const std::string& PassName(int n)
{
    static const auto names = [] {
        std::array<std::string, MAX_PASSES> result;
        for (int i = 0; i < MAX_PASSES; ++i) {
            result[static_cast<size_t>(i)] = "PlanSkipTestPass_" + std::to_string(i);
        }
        return result;
    }();
    return names[static_cast<size_t>(n)];
}

/// @brief 実物のパスに近い申告 (前のパスの出力を読み、自分の出力を書く) を作る。
void DeclareFor(int n, r::PassBuilder& builder)
{
    if (n > 0) {
        builder.Read(ResourceName(n - 1));
        builder.Read(ResourceName(n - 1), r::RenderResourceAccessPurpose::SHADER_READ);
    }
    builder.Write(ResourceName(n));
}

/// @brief Plan を持つ見本のパス。Plan は layout だけなので、解像度が変わらない限り計画を省略できる。
template<int N>
class PlannedPass final : public r::RenderPassWith<PlannedPass<N>> {
public:
    /// @brief 計画が読む部品。
    struct Plan {
        const r::RenderViewLayout& layout; ///< 解像度などの配置。
    };

    std::string_view Name() const override { return PassName(N); }
    bool AllowCulling() const override { return false; }
    bool IsEnabled(const Plan& plan) const
    {
        ++g_isEnabledCalls[N];
        return plan.layout.width > 0;
    }
    void Setup(r::PassBuilder& builder, const Plan& /*plan*/) const
    {
        ++g_setupCalls[N];
        DeclareFor(N, builder);
    }
    void Run(r::PassResources& /*resources*/, r::RenderPassOutputs& /*out*/) { ++g_runCalls[N]; }
};

/// @brief Plan を持たない従来の形の見本のパス (計画を省略できない)。PlannedPass と申告・計画の中身は同じ。
template<int N>
class LegacyPass final : public r::IRenderPass {
public:
    std::string_view Name() const override { return PassName(N); }
    bool AllowCulling() const override { return false; }
    bool IsEnabled(const r::RenderViewInputs& ctx) const override
    {
        ++g_isEnabledCalls[N];
        return static_cast<const r::RenderViewLayout&>(ctx).width > 0;
    }
    void Setup(r::PassBuilder& builder, const r::RenderViewInputs& /*ctx*/) const override
    {
        ++g_setupCalls[N];
        DeclareFor(N, builder);
    }
    void Execute(r::PassResources& /*resources*/, const r::RenderViewInputs& /*ctx*/, r::RenderPassOutputs& /*out*/) override
    {
        ++g_runCalls[N];
    }
};

/// @brief パスを PASS_COUNT 個登録する (添字の列を展開する)。
template<template<int> class PassT, size_t... I>
void AddPasses(r::RenderPipeline& pipeline, std::index_sequence<I...>)
{
    (pipeline.AddPass<PassT<static_cast<int>(I)>>(), ...);
}

/// @brief 描画器・資源管理・入力・パイプラインを 1 組そろえる土台。
class RenderPipelinePlanSkipTest : public ::testing::Test {
protected:
    RenderPipelinePlanSkipTest()
        : resources(device), context{{}, {device, resources, camera, settings, {}, ~0u}}
    {
        g_isEnabledCalls.fill(0);
        g_setupCalls.fill(0);
        g_runCalls.fill(0);
        context.width = 16;
    }

    /// @brief パス 0 とパス 1 をこの順に登録して 1 フレーム実行する。
    bool FrameZeroOne()
    {
        pipeline.BeginBuild();
        pipeline.AddPass<PlannedPass<0>>();
        pipeline.AddPass<PlannedPass<1>>();
        return pipeline.Execute(context, outputs);
    }

    /// @brief パス 1 とパス 0 をこの順に登録して 1 フレーム実行する。
    bool FrameOneZero()
    {
        pipeline.BeginBuild();
        pipeline.AddPass<PlannedPass<1>>();
        pipeline.AddPass<PlannedPass<0>>();
        return pipeline.Execute(context, outputs);
    }

    tk::ResourceTrackingRenderer device; ///< 偽の描画器。
    r::ResourceManager resources; ///< 資源管理。
    r::Camera camera; ///< 入力が借りるカメラ。
    r::RenderSettings settings; ///< 入力が借りる設定。
    r::RenderViewInputs context; ///< 検証に使う入力。
    r::RenderPassOutputs outputs; ///< Run の書き込み先。
    r::RenderPipeline pipeline; ///< 検証するパイプライン (フレームをまたいで使う)。
};

TEST_F(RenderPipelinePlanSkipTest, SameInputsDoNotCallIsEnabledOrSetup)
{
    // 同じなら呼ばない。
    for (int frame = 0; frame < 3; ++frame) {
        ASSERT_TRUE(FrameZeroOne());
    }
    for (int n = 0; n < 2; ++n) {
        EXPECT_EQ(g_isEnabledCalls[n], 1) << "最初のフレームだけ IsEnabled を呼ぶ: pass " << n;
        EXPECT_EQ(g_setupCalls[n], 1) << "最初のフレームだけ Setup を呼ぶ: pass " << n;
        EXPECT_EQ(g_runCalls[n], 3) << "記録 (Run) は省略しない: pass " << n;
    }
}

TEST_F(RenderPipelinePlanSkipTest, ChangedPartCallsAgainOnlyForPassesThatReadIt)
{
    // 部品が変われば呼ぶ。
    ASSERT_TRUE(FrameZeroOne());
    context.width = 32;
    ASSERT_TRUE(FrameZeroOne());
    for (int n = 0; n < 2; ++n) {
        EXPECT_EQ(g_isEnabledCalls[n], 2) << "layout が変わったので呼び直す: pass " << n;
        EXPECT_EQ(g_setupCalls[n], 2);
    }
    ASSERT_TRUE(FrameZeroOne());
    EXPECT_EQ(g_setupCalls[0], 2) << "値が落ち着けばまた省略する";
}

TEST_F(RenderPipelinePlanSkipTest, ChangedOrderCallsAgain)
{
    // 並びが変われば呼ぶ。
    ASSERT_TRUE(FrameZeroOne());
    ASSERT_TRUE(FrameZeroOne());
    EXPECT_EQ(g_setupCalls[0], 1);
    ASSERT_TRUE(FrameOneZero());
    for (int n = 0; n < 2; ++n) {
        EXPECT_EQ(g_isEnabledCalls[n], 2) << "同じ位置に別のパスが来たので呼び直す: pass " << n;
        EXPECT_EQ(g_setupCalls[n], 2);
    }
    ASSERT_TRUE(FrameOneZero());
    EXPECT_EQ(g_setupCalls[0], 2) << "並びが落ち着けばまた省略する";
}

TEST_F(RenderPipelinePlanSkipTest, ChangedOverrideCallsAgain)
{
    // 上書きが変われば呼ぶ。
    ASSERT_TRUE(FrameZeroOne());
    ASSERT_TRUE(FrameZeroOne());
    EXPECT_EQ(g_setupCalls[1], 1);

    r::RenderPassOverride keep;
    keep.name = PassName(1);
    keep.extraReads = { ResourceName(0) };
    pipeline.SetPassOverrides({ keep });
    ASSERT_TRUE(FrameZeroOne());
    EXPECT_EQ(g_setupCalls[1], 2) << "上書きが付いたパスは呼び直す";
    EXPECT_EQ(g_setupCalls[0], 1) << "上書きの付かないパスは省略したまま";

    ASSERT_TRUE(FrameZeroOne());
    EXPECT_EQ(g_setupCalls[1], 2) << "同じ上書きが続く間は省略する";

    keep.enabled = false;
    pipeline.SetPassOverrides({ keep });
    const int runsBefore = g_runCalls[1];
    ASSERT_TRUE(FrameZeroOne());
    EXPECT_EQ(g_isEnabledCalls[1], 3) << "無効化へ変わったので呼び直す";
    EXPECT_EQ(g_runCalls[1], runsBefore) << "上書きで無効にしたパスは実行しない";

    pipeline.SetPassOverrides({});
    ASSERT_TRUE(FrameZeroOne());
    EXPECT_EQ(g_setupCalls[1], 3) << "上書きを外したので呼び直す";
    EXPECT_EQ(g_runCalls[1], runsBefore + 1);
}

TEST_F(RenderPipelinePlanSkipTest, PassWithoutPlanIsNeverSkipped)
{
    // 従来の形のパス (Plan 無し) は、毎フレーム呼ぶ。
    for (int frame = 0; frame < 3; ++frame) {
        pipeline.BeginBuild();
        pipeline.AddPass<LegacyPass<0>>();
        ASSERT_TRUE(pipeline.Execute(context, outputs));
    }
    EXPECT_EQ(g_isEnabledCalls[0], 3);
    EXPECT_EQ(g_setupCalls[0], 3);
}

/// @brief パスの申告を、グラフを通さず 1 回作って返す。
std::vector<r::RenderResourceAccess> DeclareOnce(const r::IRenderPass& pass, const r::RenderViewInputs& context)
{
    r::PassBuilder builder;
    pass.Setup(builder, context);
    return builder.Accesses();
}

/// @brief 申告に、資源 name を usage で使う項目があるか。
bool Declares(const std::vector<r::RenderResourceAccess>& accesses, std::string_view name, r::RenderResourceUsage usage)
{
    return std::any_of(accesses.begin(), accesses.end(),
        [&](const r::RenderResourceAccess& access) { return access.name == name && access.usage == usage; });
}

TEST_F(RenderPipelinePlanSkipTest, CustomEffectPassesHaveNoPlanAndDeclareFromCurrentInputs)
{
    // カスタム効果のパスは Plan を持たない。申告がパス自身の引数 (効果の添字・読む・書く論理名) と、
    // Plan に置けない設定の節 (vector を持つ PostProcessSettings) を読むので、計画を省くと古い申告が残りうるため。
    fbzz::renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(resources);
    fbzz::renderer_test::AcquireEmptyOwner<r::PostProcessResources>(resources);
    settings.postProcess.customEffects.push_back({});
    const r::CustomHdrPass hdr{"CustomSceneHDR0", 0};
    const r::CustomPostProcessPass ldr{"CustomPostProcess0", 0,
        r::CustomPostProcessPass::Link{r::resname::LDR, r::resname::CUSTOM_POST_TARGETS[0], 0}};
    const r::IRenderPass& hdrPass = hdr;
    const r::IRenderPass& ldrPass = ldr;
    EXPECT_FALSE(hdrPass.HasPlanSnapshot()) << "計画を省かず、毎フレーム IsEnabled と Setup を呼ぶ";
    EXPECT_FALSE(ldrPass.HasPlanSnapshot());

    // HDR の効果は HDR を読み書きし、作業用の 2 枚を書くと申告する。物体マスクは、描くビューになったときだけ読む。
    auto accesses = DeclareOnce(hdrPass, context);
    EXPECT_TRUE(Declares(accesses, r::resname::HDR, r::RenderResourceUsage::Read));
    EXPECT_TRUE(Declares(accesses, r::resname::HDR, r::RenderResourceUsage::Write));
    EXPECT_TRUE(Declares(accesses, r::resname::CUSTOM_POST_TARGETS[1], r::RenderResourceUsage::Write));
    EXPECT_FALSE(Declares(accesses, r::resname::OBJECT_MASK, r::RenderResourceUsage::Read));
    context.objectMaskEnabled = true;
    EXPECT_TRUE(Declares(DeclareOnce(hdrPass, context), r::resname::OBJECT_MASK, r::RenderResourceUsage::Read))
        << "同じパスでも、入力が変われば申告も変わる";

    // LDR の効果は引数の入出力を申告し、深度を使うと設定した効果だけが HDR の深度を読む。
    accesses = DeclareOnce(ldrPass, context);
    EXPECT_TRUE(Declares(accesses, r::resname::LDR, r::RenderResourceUsage::Read));
    EXPECT_TRUE(Declares(accesses, r::resname::CUSTOM_POST_TARGETS[0], r::RenderResourceUsage::Write));
    EXPECT_FALSE(Declares(accesses, r::resname::HDR, r::RenderResourceUsage::Read));
    settings.postProcess.customEffects[0].inputs = r::CUSTOM_PASS_INPUT_SCENE_DEPTH;
    EXPECT_TRUE(Declares(DeclareOnce(ldrPass, context), r::resname::HDR, r::RenderResourceUsage::Read));
}

/// @brief 申告を、名前・使い方・目的の組の並びにする (順序も比べるため)。
std::vector<std::tuple<std::string, r::RenderResourceUsage, r::RenderResourceAccessPurpose>> AccessRows(
    const std::vector<r::RenderResourceAccess>& accesses)
{
    std::vector<std::tuple<std::string, r::RenderResourceUsage, r::RenderResourceAccessPurpose>> rows;
    for (const auto& access : accesses) {
        rows.emplace_back(access.name, access.usage, access.purpose);
    }
    return rows;
}

TEST_F(RenderPipelinePlanSkipTest, SelectionOutlinePassHasNoPlanAndDeclaresItsChainPosition)
{
    // 選択の輪郭は Plan を持たない。読む先・書く先はパス自身の引数で、TAA・カスタム効果・FXAA の有無により
    // 同じ位置・同じ名前のまま変わるので、計画を省くと古い申告が残りうるため。
    const r::SelectionOutlinePass viaFxaa{r::resname::LDR, r::resname::OUTLINE};
    const r::SelectionOutlinePass toOutput{r::resname::CUSTOM_POST_TARGETS[1], r::resname::OUTPUT};
    const r::IRenderPass& viaFxaaPass = viaFxaa;
    EXPECT_FALSE(viaFxaaPass.HasPlanSnapshot()) << "計画を省かず、毎フレーム Setup を呼ぶ";

    // 申告の中身と並びは、ラムダで登録していたとき (LambdaPass) と同じ。
    using U = r::RenderResourceUsage;
    using P = r::RenderResourceAccessPurpose;
    const auto expected = [](std::string_view input, std::string_view output) {
        return std::vector<std::tuple<std::string, U, P>>{
            {std::string(input), U::Read, P::UNSPECIFIED},
            {std::string(r::resname::SELECTION_MASK), U::Read, P::UNSPECIFIED},
            {std::string(r::resname::HDR), U::Read, P::UNSPECIFIED},
            {r::BlackboardResourceName(r::bbkey::POST_PROCESS_INPUT.name), U::Read, P::OPTIONAL_READ},
            {r::BlackboardResourceName(r::bbkey::FXAA_INPUT.name), U::Write, P::UNSPECIFIED},
            {std::string(output), U::Write, P::UNSPECIFIED}};
    };
    EXPECT_EQ(AccessRows(DeclareOnce(viaFxaaPass, context)), expected(r::resname::LDR, r::resname::OUTLINE));
    EXPECT_EQ(AccessRows(DeclareOnce(toOutput, context)), expected(r::resname::CUSTOM_POST_TARGETS[1], r::resname::OUTPUT))
        << "チェーンの位置 (引数) が変われば申告も変わる";
}

/// @brief 直近フレームの計測区間 name の合計 [ms]。
double SumMs(const char* name)
{
    double total = 0.0;
    for (const auto& record : fbzz::profiler::Profiler::GetLastFrameRecords()) {
        if (std::strcmp(record.name, name) == 0) {
            total += record.elapsedMs;
        }
    }
    return total;
}

/// @brief PassT を PASS_COUNT 個並べたパイプラインで FRAMES フレーム回し、計画の段階の平均時間を {収集, 指紋} [ms] で返す。
template<template<int> class PassT>
std::pair<double, double> MeasurePlanning(RenderPipelinePlanSkipTest& /*fixture*/, r::RenderPipeline& pipeline,
                                          r::RenderViewInputs& context, r::RenderPassOutputs& outputs,
                                          int frames, bool& allExecuted)
{
    double collect = 0.0;
    double fingerprint = 0.0;
    for (int frame = 0; frame < frames; ++frame) {
        pipeline.BeginBuild();
        AddPasses<PassT>(pipeline, std::make_index_sequence<24>{});
        fbzz::profiler::Profiler::BeginFrame();
        allExecuted = pipeline.Execute(context, outputs) && allExecuted;
        fbzz::profiler::Profiler::EndFrame();
        if (frame == 0) {
            continue; // 最初のフレームは計画を作り直すので平均に入れない。
        }
        collect += SumMs("RenderPipeline::CollectEnabledSetups");
        fingerprint += SumMs("RenderPipeline::ComputeGraphFingerprint");
    }
    const double divisor = static_cast<double>(frames - 1);
    return { collect / divisor, fingerprint / divisor };
}

TEST_F(RenderPipelinePlanSkipTest, MeasurePlanningCostWithAndWithoutSkipping)
{
    // 24 パスの定常フレームで、計画の段階 (CollectEnabledSetups + ComputeGraphFingerprint) の CPU 時間を、
    // 計画を省略できるパス (PlannedPass) と省略できない従来の形 (LegacyPass) で比べて、数字をログへ出す。
    // 時間はマシンで揺れるので、数字そのものは検証しない。省略できていること (呼び出し回数) だけを検証する。
    constexpr int FRAMES = 201;
    const bool wasEnabled = fbzz::profiler::Profiler::IsEnabled();
    fbzz::profiler::Profiler::SetEnabled(true);
    bool allExecuted = true;

    const auto planned = MeasurePlanning<PlannedPass>(*this, pipeline, context, outputs, FRAMES, allExecuted);
    const int plannedSetups = g_setupCalls[0];
    g_setupCalls.fill(0);

    r::RenderPipeline legacyPipeline;
    const auto legacy = MeasurePlanning<LegacyPass>(*this, legacyPipeline, context, outputs, FRAMES, allExecuted);
    const int legacySetups = g_setupCalls[0];

    fbzz::profiler::Profiler::SetEnabled(wasEnabled);
    ASSERT_TRUE(allExecuted);
    EXPECT_EQ(plannedSetups, 1) << "省略できるパスは最初のフレームだけ Setup を呼ぶ";
    EXPECT_EQ(legacySetups, FRAMES) << "従来の形のパスは毎フレーム Setup を呼ぶ";

    const double plannedTotal = planned.first + planned.second;
    const double legacyTotal = legacy.first + legacy.second;
    std::printf("[PlanSkipMeasure] passes=24 frames=%d (per-frame average, first frame excluded)\n", FRAMES);
    std::printf("[PlanSkipMeasure] skippable: collect=%.4f ms fingerprint=%.4f ms total=%.4f ms\n",
                planned.first, planned.second, plannedTotal);
    std::printf("[PlanSkipMeasure] legacy   : collect=%.4f ms fingerprint=%.4f ms total=%.4f ms\n",
                legacy.first, legacy.second, legacyTotal);
    if (plannedTotal > 0.0) {
        std::printf("[PlanSkipMeasure] legacy / skippable = %.2fx\n", legacyTotal / plannedTotal);
    }
    RecordProperty("PlanningMsSkippable", std::to_string(plannedTotal));
    RecordProperty("PlanningMsLegacy", std::to_string(legacyTotal));
}

}
