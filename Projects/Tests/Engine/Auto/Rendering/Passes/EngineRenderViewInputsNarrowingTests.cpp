/// @file    EngineRenderViewInputsNarrowingTests.cpp
/// @brief   Engine の scene::RenderViewInputs が IRenderer 全体を保持せず、狭い窓口だけを持つことをコンパイル時に固定する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
///
/// @note Graphics 側の RenderViewInputsNarrowingTests は基底 (renderer::RenderViewInputs) を検査する。ここは Engine の派生型を検査する。
/// @note フレーム制御・GPU 計測・準備済みスキニングの backend 照合が要る組み立て側は、IRenderer& を引数で別に受け取る。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Engine/Rendering/Passes/RenderPassWith.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Engine/Rendering/Passes/SceneViewState.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/IRenderContext.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/IRendererInfo.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <cstddef>
#include <cstring>
#include <type_traits>
#include <vector>

namespace {

namespace tk = fbzz::testkit;
namespace sc = fbzz::scene;
namespace r = fbzz::renderer;

/// @brief メンバー device を持つ型だけ true。
template <typename T>
concept HasDeviceMember = requires(T& value) { value.device; };
/// @brief メンバー renderer を持つ型だけ true。
template <typename T>
concept HasRendererMember = requires(T& value) { value.renderer; };
/// @brief メンバーを IRenderer& へ変換して取り出せる型だけ true (名前に依らない検査)。
template <typename T>
concept CanBindWholeRenderer = requires(T& value) { { value.commands } -> std::convertible_to<r::IRenderer&>; };

static_assert(!HasDeviceMember<sc::RenderViewInputs>, "scene::RenderViewInputs must not hold the whole IRenderer");
static_assert(!HasRendererMember<sc::RenderViewInputs>, "scene::RenderViewInputs must not hold the whole IRenderer");
static_assert(!CanBindWholeRenderer<sc::RenderViewInputs>, "commands is the narrow IRenderContext");
static_assert(std::is_same_v<decltype(sc::RenderViewInputs::commands), r::IRenderContext&>);
static_assert(std::is_same_v<decltype(sc::RenderViewInputs::info), const r::IRendererInfo&>);

/// @brief Scene 側の 5 つの入力 (SceneViewState) と Graphics の部品を読む見本のパス。IsEnabled は Inputs から決める。
class SceneProbePass final : public sc::RenderPassWith<SceneProbePass> {
public:
    /// @brief 有効判定と記録が読む部品。
    struct Inputs {
        const r::ViewCore& core; ///< 共通部分。
        const sc::SceneViewState& view; ///< Scene 側の入力。
        const r::RenderViewLayout& layout; ///< Graphics の基底型の部品。
    };
    std::string_view Name() const override { return "SceneProbe"; }
    void Setup(r::PassBuilder& /*builder*/) const {}
    bool IsEnabled(const Inputs& in) const { return in.view.debugView.showGrid; }
    void Run(r::PassResources& /*resources*/, const Inputs& in, r::RenderPassOutputs& /*out*/)
    {
        m_viewSeen = &in.view;
        m_layoutSeen = &in.layout;
        m_coreLayoutSeen = &in.core.Layout();
    }

    const sc::SceneViewState* m_viewSeen = nullptr; ///< Run が受け取った SceneViewState の指す先。
    const r::RenderViewLayout* m_layoutSeen = nullptr; ///< Run が受け取った配置の指す先。
    const r::RenderViewLayout* m_coreLayoutSeen = nullptr; ///< ViewCore から引いた配置の指す先。
};

/// @brief Scene 側の入力を Plan に置く見本 (frameCount を含まない値だけを Plan に置く)。
class ScenePlannedPass final : public sc::RenderPassWith<ScenePlannedPass> {
public:
    /// @brief 計画が読む部品。
    struct Plan {
        const r::RenderViewLayout& layout; ///< Graphics の基底型の部品。
    };
    std::string_view Name() const override { return "ScenePlanned"; }
    bool IsEnabled(const Plan& plan) const { return plan.layout.width > 0; }
    void Setup(r::PassBuilder& /*builder*/, const Plan& /*plan*/) const {}
    void Run(r::PassResources& /*resources*/, r::RenderPassOutputs& /*out*/) {}
};

static_assert(r::pass_part_detail::IsInputBase<sc::SceneViewState, sc::RenderViewInputs>,
    "SceneViewState は Engine の入力の基底型なので、Graphics は派生側を知らずに部品として取り出せる");
static_assert(r::pass_part_detail::IsInputBase<r::RenderViewLayout, sc::RenderViewInputs>, "Graphics の基底型も Engine の入力から取り出せる");
static_assert(!r::pass_part_detail::IsInputBase<r::RenderViewInputs, sc::RenderViewInputs>, "入力全体は部品にできない");
static_assert(!r::pass_part_detail::IsInputBase<r::RenderPassBinding, sc::RenderViewInputs>, "settings と handles を含む束は部品にできない");
static_assert(!r::pass_part_detail::IsInputBase<sc::SceneViewState, r::RenderViewInputs>, "Graphics の入力は Engine の部品を持たない (向きは Engine → Graphics だけ)");
static_assert(std::is_base_of_v<sc::SceneViewState, sc::RenderViewInputs>);

TEST(EngineRenderViewInputsNarrowing, ScenePassReadsSceneViewStateAndGraphicsPartsFromOneContext) {
    tk::ResourceTrackingRenderer device;
    r::ResourceManager resources(device);
    sc::Scene scene;
    r::Camera camera;
    r::RenderSettings settings;
    sc::RenderViewInputs context(scene, {device, resources, camera, settings, {}, ~0u});
    context.frameCount = 42;
    context.debugView.showGrid = true;
    SceneProbePass pass;
    sc::IRenderPass& base = pass;
    r::PassResources access = context.Res();
    r::RenderPassOutputs outputs;
    EXPECT_FALSE(base.HasPlanSnapshot()) << "Plan が無いパスは計画を省かない";
    EXPECT_TRUE(base.IsEnabled(context));
    base.Execute(access, context, outputs);
    const sc::SceneViewState& state = context;
    EXPECT_EQ(pass.m_viewSeen, &state) << "SceneViewState は入力の基底の部分オブジェクトを指す (コピーではない)";
    EXPECT_EQ(&pass.m_viewSeen->scene, &scene);
    EXPECT_EQ(pass.m_viewSeen->frameCount, 42u);
    EXPECT_EQ(pass.m_layoutSeen, &static_cast<const r::RenderViewLayout&>(context));
    EXPECT_EQ(pass.m_coreLayoutSeen, pass.m_layoutSeen);
    context.debugView.showGrid = false;
    EXPECT_FALSE(base.IsEnabled(context)) << "診断表示のスイッチは IsEnabled が毎回読む";
}

TEST(EngineRenderViewInputsNarrowing, ScenePassPlanSnapshotIsWrittenFromTheSceneContext) {
    tk::ResourceTrackingRenderer device;
    r::ResourceManager resources(device);
    sc::Scene scene;
    r::Camera camera;
    r::RenderSettings settings;
    sc::RenderViewInputs context(scene, {device, resources, camera, settings, {}, ~0u});
    ScenePlannedPass pass;
    const sc::IRenderPass& base = pass;
    ASSERT_TRUE(base.HasPlanSnapshot());
    const size_t needed = base.WritePlanSnapshot(context, {});
    EXPECT_EQ(needed, sizeof(r::RenderViewLayout)) << "Plan の部品の大きさの合計";
    std::vector<std::byte> before(needed);
    std::vector<std::byte> after(needed);
    EXPECT_EQ(base.WritePlanSnapshot(context, before), needed);
    context.width = 640;
    EXPECT_EQ(base.WritePlanSnapshot(context, after), needed);
    EXPECT_NE(std::memcmp(before.data(), after.data(), needed), 0) << "部品の値が変われば計画のバイト列も変わる";
}

TEST(EngineRenderViewInputsNarrowing, GraphEntryUsesTheSceneInputsBoundAtRegistration) {
    tk::ResourceTrackingRenderer device;
    r::ResourceManager resources(device);
    sc::Scene scene;
    r::Camera camera;
    r::RenderSettings settings;
    sc::RenderViewInputs bound(scene, {device, resources, camera, settings, {}, ~0u});
    bound.debugView.showGrid = true;
    const r::RenderViewInputs graphInputs{{}, {device, resources, camera, settings, {}, ~0u}};
    SceneProbePass pass;
    static_cast<sc::IRenderPass&>(pass).BindScene(bound);
    r::IRenderPass& graphPass = pass;
    r::PassResources access = bound.Res();
    r::RenderPassOutputs outputs;
    EXPECT_TRUE(graphPass.IsEnabled(graphInputs)) << "描画グラフが渡す入力ではなく、結び付けた Scene の入力で決まる";
    graphPass.Execute(access, graphInputs, outputs);
    EXPECT_EQ(pass.m_viewSeen, &static_cast<const sc::SceneViewState&>(bound));
}

TEST(EngineRenderViewInputsNarrowing, NarrowHandlesPointAtTheConstructedDevice) {
    tk::ResourceTrackingRenderer device;
    r::ResourceManager resources(device);
    sc::Scene scene;
    r::Camera camera;
    r::RenderSettings settings;
    sc::RenderViewInputs context(scene, {device, resources, camera, settings, {}, ~0u});
    EXPECT_EQ(static_cast<const void*>(&context.commands), static_cast<const void*>(static_cast<r::IRenderContext*>(&device)));
    EXPECT_EQ(static_cast<const void*>(&context.info), static_cast<const void*>(static_cast<const r::IRendererInfo*>(&device)));
}

}
