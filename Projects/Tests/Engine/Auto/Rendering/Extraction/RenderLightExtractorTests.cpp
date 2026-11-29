/// @file    RenderLightExtractorTests.cpp
/// @brief   ライト抽出のワールド値、無効階層、影と Cookie の対応を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Rendering/Extraction/Lighting/RenderLightExtractor.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Graphics/Renderer/View/Lighting/ColorTemperature.hpp>

namespace fbzz::tests {
namespace {
class RenderLightExtractorTest : public testkit::EngineFixture {};

/// @brief Deferred のステンシル点光源は直接光を保ち、同じ光源のキューブ影を重ねない。
TEST_F(RenderLightExtractorTest, StencilPointLightKeepsItsIdentityOutsideShadowAtlas)
{
    scene::Scene source;
    auto& owner = source.CreateGameObject("Eclipse");
    auto& light = owner.AddComponent<scene::LightComponent>();
    light.type = scene::LightComponent::Type::Point;
    light.shadowMode = scene::LightComponent::ShadowMode::STENCIL_VOLUME;
    light.shadowStrength = 0.75f;
    owner.transform.worldPosition = {2, 3, 4};
    renderer::RenderSettings settings;
    settings.pipeline = renderer::RenderingPipeline::Deferred;
    renderer::Camera camera;
    const auto input = scene::ExtractRenderLights(source, camera, settings, 1024);
    ASSERT_EQ(input.punctualLights.size(), 1u);
    EXPECT_EQ(input.punctualShadowViewCount, 0);
    EXPECT_EQ(input.punctualLights.front().shadowIndex, renderer::STENCIL_SHADOW_INDEX);
    EXPECT_EQ(input.legacyShadowSlots[0], renderer::STENCIL_SHADOW_INDEX);
    EXPECT_FLOAT_EQ(input.stencilLight.w, 0.75f);
    EXPECT_VEC3_NEAR(input.punctualLights.front().position, (math::Vector3{2, 3, 4}), testkit::kTolerance);

    settings.shadowEnabled = false;
    const auto disabled = scene::ExtractRenderLights(source, camera, settings, 1024);
    EXPECT_FLOAT_EQ(disabled.stencilLight.w, 0.0f);
    EXPECT_EQ(disabled.punctualLights.front().shadowIndex, -1);
}

/// @brief Copies world position and temperature without keeping component references.
TEST_F(RenderLightExtractorTest, CopiesWorldPositionAndTemperatureWithoutKeepingComponentReferences)
{
    scene::Scene source;
    auto& go = source.CreateGameObject("Point");
    auto& light = go.AddComponent<scene::LightComponent>();
    light.type = scene::LightComponent::Type::Point;
    light.useColorTemperature = true;
    light.colorTemperature = 2700;
    light.castShadows = false;
    go.transform.worldPosition = {10, 2, -3};
    renderer::Camera camera;
    renderer::RenderSettings settings;
    const auto input = scene::ExtractRenderLights(source, camera, settings, 1024);
    ASSERT_EQ(input.punctualLights.size(), 1u);
    light.intensity = 99;
    go.transform.worldPosition = {};
    EXPECT_FLOAT_EQ(input.punctualLights[0].intensity, 3);
    EXPECT_VEC3_NEAR(input.punctualLights[0].position, (math::Vector3{10, 2, -3}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(input.punctualLights[0].color, renderer::ColorFromTemperature(2700), testkit::kTolerance);
    EXPECT_EQ(input.punctualLights[0].shadowIndex, -1);
    EXPECT_EQ(input.legacyShadowSlots[0], -1);
}

/// @brief Disabled light and inactive parent do not contribute.
TEST_F(RenderLightExtractorTest, DisabledLightAndInactiveParentDoNotContribute)
{
    scene::Scene source;
    auto& parent = source.CreateGameObject("Parent");
    auto& go = source.CreateGameObject("Point");
    go.SetParent(parent);
    auto& light = go.AddComponent<scene::LightComponent>();
    light.type = scene::LightComponent::Type::Point;
    renderer::Camera camera;
    renderer::RenderSettings settings;
    parent.SetActive(false);
    EXPECT_TRUE(scene::ExtractRenderLights(source, camera, settings, 1024).punctualLights.empty());
    parent.SetActive(true);
    light.enabled = false;
    EXPECT_TRUE(scene::ExtractRenderLights(source, camera, settings, 1024).punctualLights.empty());
}

/// @brief Spot shadow and cookie slots match legacy and structured inputs.
TEST_F(RenderLightExtractorTest, SpotShadowAndCookieSlotsMatchLegacyAndStructuredInputs)
{
    scene::Scene source;
    auto& go = source.CreateGameObject("Spot");
    auto& light = go.AddComponent<scene::LightComponent>();
    light.type = scene::LightComponent::Type::Spot;
    light.cookiePath = "cookie.png";
    renderer::Camera camera;
    renderer::RenderSettings settings;
    const auto input = scene::ExtractRenderLights(source, camera, settings, 1024);
    ASSERT_EQ(input.punctualLights.size(), 1u);
    EXPECT_EQ(input.punctualShadowViewCount, 1);
    EXPECT_EQ(input.lightCookieViewCount, 1);
    EXPECT_EQ(input.legacyShadowSlots[8], input.punctualLights[0].shadowIndex);
    EXPECT_EQ(input.legacyCookieSlots[8], input.punctualLights[0].cookieIndex);
    EXPECT_EQ(input.lightCookieViews[0].sourcePath, "cookie.png");
}

/// @brief Punctual shadow fades without dropping the light.
TEST_F(RenderLightExtractorTest, PunctualShadowFadesWithoutDroppingTheLight)
{
    scene::Scene source;
    auto& light = source.CreateGameObject("Spot").AddComponent<scene::LightComponent>();
    light.type = scene::LightComponent::Type::Spot;
    light.range = 10.0f;
    light.shadowStrength = 0.8f;
    renderer::Camera camera;
    renderer::RenderSettings settings;
    settings.shadow.punctualShadowDistance = 50.0f;
    camera.m_position = {0, 0, -55};
    const auto fading = scene::ExtractRenderLights(source, camera, settings, 1024);
    ASSERT_EQ(fading.punctualLights.size(), 1u);
    ASSERT_EQ(fading.punctualShadowViewCount, 1);
    EXPECT_FLOAT_EQ(fading.punctualShadowViews[0].shadowStrength, 0.4f);

    camera.m_position.z = -60.0f;
    const auto outside = scene::ExtractRenderLights(source, camera, settings, 1024);
    ASSERT_EQ(outside.punctualLights.size(), 1u);
    EXPECT_EQ(outside.punctualShadowViewCount, 0);
    EXPECT_EQ(outside.punctualLights[0].shadowIndex, -1);
    EXPECT_FLOAT_EQ(outside.punctualLights[0].intensity, fading.punctualLights[0].intensity);
}

}
}
