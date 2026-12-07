/// @file    RayExtractionPayloadTests.cpp
/// @brief   Engine の抽出拡張の登録簿が、光源・エフェクトの RT 入力をペイロードへ載せる経路を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include "../../../Fixtures/RayTracingRenderExtensions.hpp"
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Rendering/Extension/IRenderExtractionExtension.hpp>
#include <Engine/Rendering/Extension/RenderExtensionRegistry.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Frame/RenderData/EffectRenderInputs.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <memory>
#include <string_view>
#include <vector>

namespace fbzz::tests {
namespace {
constexpr std::string_view PROBE_EXTENSION = "ExtractionProbe";

/// @brief 呼ばれた順と、自分のペイロードへ載せた値を確かめるための抽出拡張。
class ProbeExtractionExtension final : public scene::IRenderExtractionExtension {
public:
    [[nodiscard]] std::string_view Name() const override { return PROBE_EXTENSION; }

    void ExtractLights(const scene::ExtractionExtensionContext& context, renderer::RenderExtensionPayloads& payloads) const override
    {
        payloads.Set(PROBE_EXTENSION, context.experimentalFeaturesEnabled ? 1 : 0);
    }
};

class RayExtractionPayloadTest : public testkit::EngineFixture {
protected:
    scene::ExtractionExtensionContext Context(bool enabled)
    {
        return scene::ExtractionExtensionContext{m_scene, nullptr, &m_settings, enabled, Time::frameCount};
    }

    scene::Scene m_scene; ///< 抽出元の空のシーン。
    renderer::RenderSettings m_settings; ///< 抽出に渡す既定の描画設定。
};

/// @brief 実験機能を許可したときだけ、光源の RT 入力がペイロードへ載る。
TEST_F(RayExtractionPayloadTest, LightExtractionWritesPayloadOnlyWhenExperimentalFeaturesAreEnabled)
{
    renderer::RenderLightingInput disabled;
    scene::RenderExtensionRegistry::Instance().ExtractLights(Context(false), disabled.extensionPayloads);
    EXPECT_TRUE(disabled.extensionPayloads.Empty());
    EXPECT_TRUE(renderer::RayLightingOf(disabled).lights.empty());
    EXPECT_FALSE(renderer::RayLightingOf(disabled).complete);

    renderer::RenderLightingInput enabled;
    scene::RenderExtensionRegistry::Instance().ExtractLights(Context(true), enabled.extensionPayloads);
    EXPECT_NE(enabled.extensionPayloads.Find<renderer::RayLightingPayload>(renderer::RAY_TRACING_EXTENSION_ID), nullptr);
    EXPECT_TRUE(renderer::RayLightingOf(enabled).complete);
}

/// @brief 実験機能を許可したときだけ、エフェクトの RT 入力がペイロードへ載る。
TEST_F(RayExtractionPayloadTest, EffectExtractionWritesPayloadOnlyWhenExperimentalFeaturesAreEnabled)
{
    renderer::EffectRenderInputs extracted;
    renderer::EffectRenderInputs disabled;
    scene::RenderExtensionRegistry::Instance().ExtractEffects(Context(false), extracted, disabled.extensionPayloads);
    EXPECT_TRUE(disabled.extensionPayloads.Empty());
    EXPECT_TRUE(renderer::RayUnsupportedEffectsOf(disabled).empty());

    renderer::EffectRenderInputs enabled;
    scene::RenderExtensionRegistry::Instance().ExtractEffects(Context(true), extracted, enabled.extensionPayloads);
    EXPECT_NE(enabled.extensionPayloads.Find<renderer::RayEffectPayload>(renderer::RAY_TRACING_EXTENSION_ID), nullptr);
    EXPECT_TRUE(renderer::RayUnsupportedEffectsOf(enabled).empty());
}

/// @brief 拡張を 1 つも登録しなければ、許可があってもペイロードは空のまま。
TEST_F(RayExtractionPayloadTest, ExtractionWritesNothingWithoutRegisteredExtensions)
{
    const scene::ScopedRenderExtensions none{std::vector<scene::RenderExtensionSet>{}};
    renderer::RenderLightingInput lighting;
    scene::RenderExtensionRegistry::Instance().ExtractLights(Context(true), lighting.extensionPayloads);
    renderer::EffectRenderInputs effects;
    scene::RenderExtensionRegistry::Instance().ExtractEffects(Context(true), effects, effects.extensionPayloads);
    EXPECT_TRUE(lighting.extensionPayloads.Empty());
    EXPECT_TRUE(effects.extensionPayloads.Empty());
}

/// @brief 登録簿は、登録された拡張の抽出フックを呼び、各拡張は自分の ID の枠へだけ書く。
TEST_F(RayExtractionPayloadTest, RegistryDispatchesToRegisteredExtensionsUnderTheirOwnIds)
{
    const scene::ScopedRenderExtensions probeOnly{std::vector<scene::RenderExtensionSet>{
        scene::RenderExtensionSet{nullptr, std::make_shared<ProbeExtractionExtension>()}}};
    renderer::RenderLightingInput lighting;
    scene::RenderExtensionRegistry::Instance().ExtractLights(Context(true), lighting.extensionPayloads);
    ASSERT_NE(lighting.extensionPayloads.Find<int>(PROBE_EXTENSION), nullptr);
    EXPECT_EQ(*lighting.extensionPayloads.Find<int>(PROBE_EXTENSION), 1);
    EXPECT_EQ(lighting.extensionPayloads.Find<renderer::RayLightingPayload>(renderer::RAY_TRACING_EXTENSION_ID), nullptr);
    EXPECT_TRUE(renderer::RayLightingOf(lighting).lights.empty());

    // 既定の何もしないフックは、触らない入力の箱を変えない。
    renderer::EffectRenderInputs effects;
    renderer::EffectRenderInputs extracted;
    scene::RenderExtensionRegistry::Instance().ExtractEffects(Context(true), extracted, effects.extensionPayloads);
    EXPECT_TRUE(effects.extensionPayloads.Empty());
}
} // namespace
} // namespace fbzz::tests
