/// @file    RenderLightExtractorTests.cpp
/// @brief   ライト抽出のワールド値、無効階層、影と Cookie の対応を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Rendering/Extraction/Lighting/RenderLightExtractor.hpp>
#include <Engine/Rendering/Extraction/Lighting/SceneLightmapInputs.hpp>
#include <Engine/Asset/Model/LightmapBaker.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Graphics/Frame/View/Lighting/ColorTemperature.hpp>
#include <Graphics/Frame/View/Camera.hpp>

namespace fbzz::tests {
namespace {
class RenderLightExtractorTest : public testkit::EngineFixture {};

/// @brief シーンの正規化による照射方向の丸めは許し、光量と位置の編集で失効する。
TEST_F(RenderLightExtractorTest, DirectLightmapAcceptsSceneRoundTripButRejectsLightEdits)
{
    asset::LightmapLight baked{};
    baked.spot = true;
    baked.position = {11.18f, 10.49f, 37.06967f};
    baked.direction = {-0.7165452f, -0.6723220f, 0.1858660f};
    baked.color = {0.96f, 0.98f, 1.0f};
    baked.intensity = 335.0f;
    const auto signature = scene::LightmapLightSignature(baked);

    auto reloaded = baked;
    reloaded.direction = {-0.7165451f, -0.6723219f, 0.1858666f};
    EXPECT_TRUE(scene::MatchesLightmapLightSource(reloaded, baked.position, baked.direction, signature));
    auto displaced = reloaded;
    displaced.position.x += 0.01f;
    EXPECT_FALSE(scene::MatchesLightmapLightSource(displaced, baked.position, baked.direction, signature));
    reloaded.intensity += 1.0f;
    EXPECT_FALSE(scene::MatchesLightmapLightSource(reloaded, baked.position, baked.direction, signature));
}

/// @brief UV2 の同じ面でも、遮られたライトの入射照度だけを減らす。
TEST_F(RenderLightExtractorTest, DirectLightmapBakesEachLightWithItsOwnStaticVisibility)
{
    const std::array<asset::LightmapVertex, 4> surface{{
        {{-1, 0, -1}, {0, 1, 0}, {0.125f, 0.125f}},
        {{ 1, 0, -1}, {0, 1, 0}, {0.875f, 0.125f}},
        {{ 1, 0,  1}, {0, 1, 0}, {0.875f, 0.875f}},
        {{-1, 0,  1}, {0, 1, 0}, {0.125f, 0.875f}},
    }};
    const std::array<uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
    std::array<asset::LightmapLight, 2> lights{};
    lights[0].position = {-1, 3, 0};
    lights[0].color = {1, 0, 0};
    lights[0].intensity = 100;
    lights[0].range = 10;
    lights[0].shadowStrength = 1;
    lights[1] = lights[0];
    lights[1].position = {1, 3, 0};
    lights[1].color = {0, 1, 0};
    lights[1].spot = true;
    lights[1].direction = {0, -1, 0};
    lights[1].innerCos = 0.8f;
    lights[1].outerCos = 0.6f;
    const std::array blocker{
        asset::LightmapTriangle{{math::Vector3{-2, 1.5f, -2}, math::Vector3{0, 1.5f, -2}, math::Vector3{0, 1.5f, 2}}},
        asset::LightmapTriangle{{math::Vector3{-2, 1.5f, -2}, math::Vector3{0, 1.5f, 2}, math::Vector3{-2, 1.5f, 2}}},
    };

    const auto clear = asset::BakeDirectLightmap({surface, indices, lights, {}, 16, 1});
    const auto shaded = asset::BakeDirectLightmap({surface, indices, lights, blocker, 16, 1});
    ASSERT_EQ(clear.status, asset::LightmapBakeStatus::COMPLETE);
    ASSERT_EQ(shaded.status, asset::LightmapBakeStatus::COMPLETE);
    ASSERT_EQ(shaded.layers.size(), 2u);
    constexpr size_t centre = 8 * 16 + 8;
    EXPECT_GT(clear.layers[0][centre].x, 1.0f);
    EXPECT_FLOAT_EQ(shaded.layers[0][centre].x, 0.0f);
    EXPECT_FLOAT_EQ(shaded.layers[1][centre].y, clear.layers[1][centre].y);
    EXPECT_GT(shaded.layers[1][centre].y, 1.0f);
    EXPECT_EQ(shaded.layers[1][1 * 16 + 8], shaded.layers[1][2 * 16 + 8]);

    const std::array<uint32_t, 6> overlapping{0, 1, 2, 2, 1, 0};
    EXPECT_EQ(asset::BakeDirectLightmap({surface, overlapping, lights, {}, 16, 1}).status,
        asset::LightmapBakeStatus::OVERLAPPING_UV2);

    const auto cancelled = asset::BakeDirectLightmap({surface, indices, lights, {}, 16, 1},
        [](float) { return false; });
    EXPECT_EQ(cancelled.status, asset::LightmapBakeStatus::CANCELLED);
    EXPECT_TRUE(cancelled.layers.empty());
}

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
    settings.plan.pipeline = renderer::RenderingPipeline::Deferred;
    renderer::Camera camera;
    const auto input = scene::ExtractRenderLights(source, camera, settings, 1024);
    ASSERT_EQ(input.punctualLights.size(), 1u);
    EXPECT_EQ(input.punctualShadowViewCount, 0);
    EXPECT_EQ(input.punctualLights.front().shadowIndex, renderer::STENCIL_SHADOW_INDEX);
    EXPECT_EQ(input.legacyShadowSlots[0], renderer::STENCIL_SHADOW_INDEX);
    EXPECT_FLOAT_EQ(input.stencilLight.w, 0.75f);
    EXPECT_VEC3_NEAR(input.punctualLights.front().position, (math::Vector3{2, 3, 4}), testkit::kTolerance);

    settings.shadow.enabled = false;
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

/// @brief 個別の影距離を使う Spot だけをフェードし、隣のライトと直接光には同じ制限を掛けない。
TEST_F(RenderLightExtractorTest, PunctualShadowDistanceLimitsOnlyTheAuthoredLight)
{
    scene::Scene source;
    auto& limited = source.CreateGameObject("Near shadow").AddComponent<scene::LightComponent>();
    limited.type = scene::LightComponent::Type::Spot;
    limited.range = 10.0f;
    limited.intensity = 20.0f;
    limited.shadowStrength = 0.8f;
    limited.shadowDistance = 10.0f;
    auto& inherited = source.CreateGameObject("Default shadow").AddComponent<scene::LightComponent>();
    inherited.type = scene::LightComponent::Type::Spot;
    inherited.range = 10.0f;
    inherited.intensity = 40.0f;

    renderer::Camera camera;
    renderer::RenderSettings settings;
    settings.shadow.punctualShadowDistance = 50.0f;
    camera.m_position.z = -19.0f;
    const auto fading = scene::ExtractRenderLights(source, camera, settings, 1024);
    ASSERT_EQ(fading.punctualLights.size(), 2u);
    ASSERT_EQ(fading.punctualShadowViewCount, 2);
    const auto limitedSlot = fading.punctualLights[0].shadowIndex;
    const auto inheritedSlot = fading.punctualLights[1].shadowIndex;
    ASSERT_GE(limitedSlot, 0);
    ASSERT_GE(inheritedSlot, 0);
    EXPECT_FLOAT_EQ(fading.punctualShadowViews[limitedSlot].shadowStrength, 0.4f);
    EXPECT_FLOAT_EQ(fading.punctualShadowViews[inheritedSlot].shadowStrength, 1.0f);

    camera.m_position.z = -23.0f;
    const auto beyond = scene::ExtractRenderLights(source, camera, settings, 1024);
    ASSERT_EQ(beyond.punctualLights.size(), 2u);
    EXPECT_EQ(beyond.punctualShadowViewCount, 1);
    EXPECT_EQ(beyond.punctualLights[0].shadowIndex, -1);
    EXPECT_EQ(beyond.punctualLights[1].shadowIndex, 0);
    EXPECT_FLOAT_EQ(beyond.punctualLights[0].intensity, 20.0f);
    EXPECT_FLOAT_EQ(beyond.punctualLights[1].intensity, 40.0f);
}

/// @brief 静的深度キャッシュは明示した Spot のタイルにだけ適用する。
TEST_F(RenderLightExtractorTest, StaticShadowCacheIsOptInForSpotLights)
{
    scene::Scene source;
    auto& spot = source.CreateGameObject("Cached spot").AddComponent<scene::LightComponent>();
    spot.type = scene::LightComponent::Type::Spot;
    spot.shadowMode = scene::LightComponent::ShadowMode::CACHED_STATIC;

    renderer::Camera camera;
    renderer::RenderSettings settings;
    const auto cachedSpot = scene::ExtractRenderLights(source, camera, settings, 1024);
    ASSERT_EQ(cachedSpot.punctualShadowViewCount, 1);
    EXPECT_TRUE(cachedSpot.punctualShadowViews[0].cacheStaticDepth);

    spot.shadowMode = scene::LightComponent::ShadowMode::REALTIME;
    const auto liveSpot = scene::ExtractRenderLights(source, camera, settings, 1024);
    ASSERT_EQ(liveSpot.punctualShadowViewCount, 1);
    EXPECT_FALSE(liveSpot.punctualShadowViews[0].cacheStaticDepth);

    spot.type = scene::LightComponent::Type::Point;
    spot.shadowMode = scene::LightComponent::ShadowMode::CACHED_STATIC;
    const auto point = scene::ExtractRenderLights(source, camera, settings, 1024);
    ASSERT_GT(point.punctualShadowViewCount, 0);
    for (int index = 0; index < point.punctualShadowViewCount; ++index) {
        EXPECT_FALSE(point.punctualShadowViews[index].cacheStaticDepth);
    }
}

/// @brief 近い順番が逆転しても、両方の固定 Spot は以前の深度タイルを使う。
TEST_F(RenderLightExtractorTest, CachedSpotsKeepPhysicalTilesWhenCameraOrderChanges)
{
    scene::Scene source;
    auto& firstOwner = source.CreateGameObject("First cached spot");
    auto& first = firstOwner.AddComponent<scene::LightComponent>();
    first.type = scene::LightComponent::Type::Spot;
    first.shadowMode = scene::LightComponent::ShadowMode::CACHED_STATIC;
    firstOwner.transform.SetWorldPosition({-12.0f, firstOwner.transform.worldPosition.y, firstOwner.transform.worldPosition.z});
    auto& secondOwner = source.CreateGameObject("Second cached spot");
    auto& second = secondOwner.AddComponent<scene::LightComponent>();
    second.type = scene::LightComponent::Type::Spot;
    second.shadowMode = scene::LightComponent::ShadowMode::CACHED_STATIC;
    secondOwner.transform.SetWorldPosition({12.0f, secondOwner.transform.worldPosition.y, secondOwner.transform.worldPosition.z});
    renderer::Camera camera;
    renderer::RenderSettings settings;
    renderer::PunctualShadowTileHistory history;

    camera.m_position.x = -10.0f;
    const auto before = scene::ExtractRenderLights(source, camera, settings, 1024, false, scene::PunctualShadowOptions{true, &history});
    camera.m_position.x = 10.0f;
    const auto after = scene::ExtractRenderLights(source, camera, settings, 1024, false, scene::PunctualShadowOptions{true, &history});

    ASSERT_EQ(before.punctualShadowViewCount, 2);
    ASSERT_EQ(after.punctualShadowViewCount, 2);
    ASSERT_EQ(before.punctualLights.size(), 2u);
    ASSERT_EQ(after.punctualLights.size(), 2u);
    for (size_t index = 0; index < before.punctualLights.size(); ++index) {
        const auto original = before.punctualLights[index].shadowIndex;
        const auto current = after.punctualLights[index].shadowIndex;
        ASSERT_GE(original, 0);
        ASSERT_GE(current, 0);
        EXPECT_NE(original, current);
        EXPECT_EQ(before.punctualShadowViews[original].viewportX, after.punctualShadowViews[current].viewportX);
        EXPECT_EQ(before.punctualShadowViews[original].viewportY, after.punctualShadowViews[current].viewportY);
    }
}

}
}
