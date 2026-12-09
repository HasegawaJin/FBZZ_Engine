/// @file    RayExtensionStateTests.cpp
/// @brief   拡張ごとの型消去された状態の置き場 (RenderExtensionState) と、RT のペイロードの出し入れを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Graphics/Frame/Resources/RenderExtensionState.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionId.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/Frame/RenderData/EffectRenderInputs.hpp>
#include <Graphics/RHI/Materials/RenderMaterial.hpp>
#include <Graphics/Frame/View/Lighting/RenderEnvironment.hpp>
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <string_view>

namespace fbzz::tests {
namespace {
constexpr std::string_view FIRST_EXTENSION = "TestFirst";
constexpr std::string_view SECOND_EXTENSION = "TestSecond";

/// @brief BeginFrame を持つ状態。呼ばれた回数を数える。
struct CountingState {
    int value = 0; ///< 拡張が入れた値。
    int beginFrameCount = 0; ///< BeginFrame が呼ばれた回数。
    void BeginFrame() { ++beginFrameCount; }
};

/// @brief 通知の関数を何も持たない状態。
struct PlainState {
    int value = 0; ///< 拡張が入れた値。
};

class RayExtensionStateTest : public testkit::Fixture {};

/// @brief 同じ ID と型は同じ状態を返し、ID または型が違えば別の状態になる。
TEST_F(RayExtensionStateTest, GetOrCreateReturnsStableStatePerIdAndType)
{
    renderer::RenderExtensionState state;
    EXPECT_TRUE(state.Empty());
    auto& first = state.GetOrCreate<PlainState>(FIRST_EXTENSION);
    first.value = 7;
    EXPECT_FALSE(state.Empty());
    EXPECT_EQ(&state.GetOrCreate<PlainState>(FIRST_EXTENSION), &first);
    EXPECT_EQ(state.GetOrCreate<PlainState>(FIRST_EXTENSION).value, 7);
    auto& other = state.GetOrCreate<PlainState>(SECOND_EXTENSION);
    EXPECT_NE(&other, &first);
    EXPECT_EQ(other.value, 0);
    auto& differentType = state.GetOrCreate<CountingState>(FIRST_EXTENSION);
    EXPECT_EQ(differentType.value, 0);
    EXPECT_EQ(state.GetOrCreate<PlainState>(FIRST_EXTENSION).value, 7);
}

/// @brief 状態を増やしても、すでに返した参照は動かない。
TEST_F(RayExtensionStateTest, GetOrCreateKeepsEarlierReferencesAfterGrowth)
{
    renderer::RenderExtensionState state;
    auto& first = state.GetOrCreate<PlainState>(FIRST_EXTENSION);
    first.value = 3;
    for (int i = 0; i < 32; ++i) {
        (void)state.GetOrCreate<PlainState>(std::string_view(i % 2 ? "A" : "B")).value;
        (void)state.GetOrCreate<CountingState>(FIRST_EXTENSION);
    }
    EXPECT_EQ(&state.GetOrCreate<PlainState>(FIRST_EXTENSION), &first);
    EXPECT_EQ(first.value, 3);
}

/// @brief Find は作らない。無い ID と型違いには nullptr を返す。
TEST_F(RayExtensionStateTest, FindReturnsNullForUnknownIdOrType)
{
    renderer::RenderExtensionState state;
    EXPECT_EQ(state.Find<PlainState>(FIRST_EXTENSION), nullptr);
    EXPECT_TRUE(state.Empty());
    auto& created = state.GetOrCreate<PlainState>(FIRST_EXTENSION);
    EXPECT_EQ(state.Find<PlainState>(FIRST_EXTENSION), &created);
    EXPECT_EQ(state.Find<PlainState>(SECOND_EXTENSION), nullptr);
    EXPECT_EQ(state.Find<CountingState>(FIRST_EXTENSION), nullptr);
    const renderer::RenderExtensionState& readOnly = state;
    EXPECT_EQ(readOnly.Find<PlainState>(FIRST_EXTENSION), &created);
}

/// @brief BeginFrame は持っている状態にだけ届き、持たない状態は何もしない。
TEST_F(RayExtensionStateTest, BeginFrameReachesOnlyStatesThatDeclareIt)
{
    renderer::RenderExtensionState state;
    auto& counting = state.GetOrCreate<CountingState>(FIRST_EXTENSION);
    auto& plain = state.GetOrCreate<PlainState>(SECOND_EXTENSION);
    plain.value = 5;
    state.BeginFrame();
    state.BeginFrame();
    EXPECT_EQ(counting.beginFrameCount, 2);
    EXPECT_EQ(plain.value, 5);
}

/// @brief RT のビュー状態は ID の枠に載り、BeginFrame で前フレームの判定だけが戻る。
TEST_F(RayExtensionStateTest, RayTracingViewStateIsKeyedByExtensionIdAndResetsPerFrameFlags)
{
    renderer::RenderExtensionState state;
    EXPECT_EQ(state.Find<renderer::RayTracingViewState>(renderer::RAY_TRACING_EXTENSION_ID), nullptr);
    auto& view = state.GetOrCreate<renderer::RayTracingViewState>(renderer::RAY_TRACING_EXTENSION_ID);
    view.reflectionCovered = true;
    view.pathCovered = true;
    view.pathPrepared = true;
    view.path.dispatchSucceeded = true;
    view.path.historyBuffer = {9, 1, 1};
    state.BeginFrame();
    EXPECT_FALSE(view.reflectionCovered);
    EXPECT_FALSE(view.pathCovered);
    EXPECT_FALSE(view.pathPrepared);
    EXPECT_FALSE(view.path.dispatchSucceeded);
    EXPECT_TRUE(view.path.historyBuffer.IsValid());
    EXPECT_EQ(state.Find<renderer::RayTracingViewState>(renderer::RAY_TRACING_EXTENSION_ID), &view);
}

/// @brief 共有の RT 状態も同じ枠で別の型として持てる。
TEST_F(RayExtensionStateTest, RayTracingSharedStateCoexistsWithViewStateUnderTheSameId)
{
    renderer::RenderExtensionState state;
    auto& view = state.GetOrCreate<renderer::RayTracingViewState>(renderer::RAY_TRACING_EXTENSION_ID);
    auto& shared = state.GetOrCreate<renderer::RayTracingSharedState>(renderer::RAY_TRACING_EXTENSION_ID);
    EXPECT_NE(static_cast<void*>(&view), static_cast<void*>(&shared));
    EXPECT_FALSE(shared.pathShader.IsValid());
    EXPECT_NE(state.Find<renderer::RayTracingSharedState>(renderer::RAY_TRACING_EXTENSION_ID), nullptr);
}

/// @brief 抽出していない入力の読み出しは、既定値を返し、箱を作らない。
TEST_F(RayExtensionStateTest, PayloadReadsReturnDefaultsWhenNothingWasExtracted)
{
    const renderer::RenderMaterial material;
    const renderer::RenderLightingInput lighting{};
    const renderer::RenderEnvironmentInput environment;
    const renderer::EffectRenderInputs effects;
    EXPECT_FALSE(renderer::RayMaterialOf(material).capabilities.staticGeometry);
    EXPECT_TRUE(renderer::RayLightingOf(lighting).lights.empty());
    EXPECT_FALSE(renderer::RayLightingOf(lighting).complete);
    EXPECT_FALSE(renderer::RayEnvironmentOf(environment).requested);
    EXPECT_TRUE(renderer::RayUnsupportedEffectsOf(effects).empty());
    EXPECT_TRUE(material.extensionPayloads.Empty());
    EXPECT_TRUE(lighting.extensionPayloads.Empty());
    EXPECT_TRUE(environment.extensionPayloads.Empty());
    EXPECT_TRUE(effects.extensionPayloads.Empty());
}

/// @brief Edit で書いた値を Of で読め、同じ箱への Edit は同じ実体を返す。
TEST_F(RayExtensionStateTest, PayloadEditThenReadRoundTrips)
{
    renderer::RenderMaterial material;
    renderer::EditRayMaterial(material).capabilities = {true, renderer::RayOpacity::ALPHA_TEST};
    renderer::EditRayMaterial(material).surface.roughness = 0.25f;
    EXPECT_EQ(&renderer::EditRayMaterial(material), &renderer::EditRayMaterial(material));
    EXPECT_TRUE(renderer::RayMaterialOf(material).capabilities.staticGeometry);
    EXPECT_EQ(renderer::RayMaterialOf(material).capabilities.opacity, renderer::RayOpacity::ALPHA_TEST);
    EXPECT_FLOAT_EQ(renderer::RayMaterialOf(material).surface.roughness, 0.25f);

    renderer::RenderLightingInput lighting;
    renderer::EditRayLighting(lighting).complete = true;
    renderer::EditRayLighting(lighting).lights.resize(2);
    EXPECT_TRUE(renderer::RayLightingOf(lighting).complete);
    EXPECT_EQ(renderer::RayLightingOf(lighting).lights.size(), 2u);

    renderer::RenderEnvironmentInput environment;
    renderer::EditRayEnvironment(environment).requested = true;
    EXPECT_TRUE(renderer::RayEnvironmentOf(environment).requested);

    renderer::EffectRenderInputs effects;
    renderer::EditRayEffects(effects).unsupportedEffects.push_back(
        {4, 5, 1u << 3, renderer::RenderRayUnsupportedEffect::FIBER});
    ASSERT_EQ(renderer::RayUnsupportedEffectsOf(effects).size(), 1u);
    EXPECT_EQ(renderer::RayUnsupportedEffectsOf(effects)[0].sourceIndex, 4u);
    EXPECT_EQ(renderer::RayUnsupportedEffectsOf(effects)[0].kind, renderer::RenderRayUnsupportedEffect::FIBER);
}

/// @brief ペイロードは入力のコピーに付いて行き、コピー元とは独立する。
TEST_F(RayExtensionStateTest, PayloadsTravelWithCopiesAndStayIndependent)
{
    renderer::RenderMaterial original;
    renderer::EditRayMaterial(original).surface.roughness = 0.5f;
    renderer::RenderMaterial copy = original;
    renderer::EditRayMaterial(copy).surface.roughness = 0.75f;
    EXPECT_FLOAT_EQ(renderer::RayMaterialOf(original).surface.roughness, 0.5f);
    EXPECT_FLOAT_EQ(renderer::RayMaterialOf(copy).surface.roughness, 0.75f);
}

/// @brief 同じ箱に別の拡張 ID があっても、RT の読み出しは自分の ID だけを見る。
TEST_F(RayExtensionStateTest, PayloadReadsIgnoreOtherExtensionIds)
{
    renderer::RenderLightingInput lighting;
    lighting.extensionPayloads.Set(FIRST_EXTENSION, 42);
    EXPECT_TRUE(renderer::RayLightingOf(lighting).lights.empty());
    renderer::EditRayLighting(lighting).complete = true;
    ASSERT_NE(lighting.extensionPayloads.Find<int>(FIRST_EXTENSION), nullptr);
    EXPECT_EQ(*lighting.extensionPayloads.Find<int>(FIRST_EXTENSION), 42);
    EXPECT_TRUE(renderer::RayLightingOf(lighting).complete);
}
} // namespace
} // namespace fbzz::tests
