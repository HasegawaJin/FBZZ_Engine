/// @file    RenderEffectExtractionTests.cpp
/// @brief   デカール・ビーム・カスタムポスト処理の描画入力を抽出境界で検証する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Scene/Components/Rendering/DecalComponent.hpp>
#include <Engine/Scene/Components/VFX/TrailComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderCustomPostExtractor.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderDecalExtractor.hpp>
#include <Engine/Rendering/Passes/RenderPassContext.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderTrailExtractor.hpp>
#include <Graphics/RenderData/RenderInputs.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>

namespace fbzz::tests {
namespace {

class RenderEffectExtractionTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        m_previousTime = Time::time;
        m_previousDeltaTime = Time::deltaTime;
        Time::time = 1.0f;
        Time::deltaTime = 0.25f;
    }

    void TearDown() override
    {
        Time::time = m_previousTime;
        Time::deltaTime = m_previousDeltaTime;
        EngineFixture::TearDown();
    }

    renderer::EffectRenderInputs Extract(void (*extractor)(scene::RenderPassContext&, renderer::EffectRenderInputs&))
    {
        renderer::Camera camera;
        scene::RenderPassContext context(m_scene, m_device, m_resources, camera, m_settings, {}, UINT32_MAX, m_handles);
        renderer::EffectRenderInputs output;
        extractor(context, output);
        return output;
    }

    testkit::ResourceTrackingRenderer m_device;
    renderer::ResourceManager m_resources{m_device};
    scene::Scene m_scene;
    renderer::RenderSettings m_settings;
    renderer::RenderPassHandles m_handles;
    float m_previousTime = 0.0f;
    float m_previousDeltaTime = 0.0f;
};

/// @brief コンポーネントを後付けしても、有効なデカールをシーンの所有順に抽出する。
TEST_F(RenderEffectExtractionTest, DecalsFollowSceneOrderAcrossInactiveAndExpiredOwners)
{
    auto& first = m_scene.CreateGameObject("First");
    auto& inactive = m_scene.CreateGameObject("Inactive");
    auto& expired = m_scene.CreateGameObject("Expired");
    auto& last = m_scene.CreateGameObject("Last");

    last.AddComponent<scene::DecalComponent>().sortOrder = 20;
    expired.AddComponent<scene::DecalComponent>().lifetime = 0.0f;
    inactive.AddComponent<scene::DecalComponent>();
    inactive.SetActive(false);
    first.AddComponent<scene::DecalComponent>().sortOrder = 10;

    const auto output = Extract(scene::CollectDecalInputs);
    ASSERT_EQ(output.decals.size(), 2u);
    EXPECT_EQ(output.decals[0].sortOrder, 10);
    EXPECT_EQ(output.decals[1].sortOrder, 20);
}

/// @brief 同じフレームでは全ビューが同じデカールのコマとフェード値を受け取る。
TEST_F(RenderEffectExtractionTest, DecalAgeAndAtlasFrameAdvanceOncePerFrame)
{
    auto& decal = m_scene.CreateGameObject("Decal").AddComponent<scene::DecalComponent>();
    decal.lifetime = 0.5f;
    decal.fadeTime = 0.25f;
    decal.opacity = 0.5f;
    decal.albedoColor[3] = 0.5f;
    decal.frameCount = 4;
    decal.framesPerRow = 2;
    decal.frameRate = 4.0f;

    const auto firstView = Extract(scene::CollectDecalInputs);
    const auto secondView = Extract(scene::CollectDecalInputs);
    ASSERT_EQ(firstView.decals.size(), 1u);
    ASSERT_EQ(secondView.decals.size(), 1u);
    EXPECT_FLOAT_EQ(firstView.decals[0].projection.alpha, 0.25f);
    EXPECT_FLOAT_EQ(firstView.decals[0].projection.frameIndex, 1.0f);
    EXPECT_FLOAT_EQ(secondView.decals[0].projection.alpha, firstView.decals[0].projection.alpha);
    EXPECT_FLOAT_EQ(secondView.decals[0].projection.frameIndex, firstView.decals[0].projection.frameIndex);

    m_resources.AdvanceFrame();
    EXPECT_TRUE(Extract(scene::CollectDecalInputs).decals.empty());
}

/// @brief 同一フレームの別ビューはビームの点列を再採取しない。
TEST_F(RenderEffectExtractionTest, BeamSamplesWorldPositionsOncePerFrame)
{
    auto& owner = m_scene.CreateGameObject("Beam");
    owner.transform.worldPosition = {2.0f, 0.0f, 0.0f};
    owner.transform.worldScale = {2.0f, 1.0f, 1.0f};
    auto& trail = owner.AddComponent<scene::TrailComponent>();
    trail.beamMode = true;
    trail.beamPoints = {{1.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}};

    const auto firstView = Extract(scene::CollectTrailInputs);
    trail.beamPoints[1].x = 3.0f;
    const auto secondView = Extract(scene::CollectTrailInputs);
    m_resources.AdvanceFrame();
    const auto nextFrame = Extract(scene::CollectTrailInputs);

    ASSERT_EQ(firstView.trails.size(), 1u);
    ASSERT_EQ(secondView.trails.size(), 1u);
    ASSERT_EQ(nextFrame.trails.size(), 1u);
    ASSERT_EQ(firstView.trails[0].points.size(), 2u);
    ASSERT_EQ(secondView.trails[0].points.size(), 2u);
    ASSERT_EQ(nextFrame.trails[0].points.size(), 2u);
    EXPECT_VEC3_NEAR(firstView.trails[0].points.front().position, (math::Vector3{4.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(secondView.trails[0].points.back().position, (math::Vector3{6.0f, 0.0f, 0.0f}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(nextFrame.trails[0].points.back().position, (math::Vector3{8.0f, 0.0f, 0.0f}), testkit::kTolerance);
}

/// @brief カスタム効果を無効にしても、後続のシェーダーと合成設定は同じスロットに残る。
TEST_F(RenderEffectExtractionTest, CustomPostKeepsEnabledEffectsAtTheirConfiguredSlots)
{
    const auto skipped = m_resources.LoadShader("SkippedPost.hlsl");
    const auto fallback = m_resources.LoadShader("FallbackPost.hlsl");
    ASSERT_TRUE(skipped.IsValid());
    ASSERT_TRUE(fallback.IsValid());
    m_handles.customPostProcessShaders = {skipped, fallback};
    auto& effects = m_settings.postProcess.customEffects;
    effects.resize(2);
    effects[1].enabled = true;
    effects[1].blendMode = renderer::BlendMode::ALPHA_BLEND;

    const auto output = Extract(scene::CollectCustomPostInputs);
    ASSERT_EQ(output.customPost.size(), 2u);
    EXPECT_FALSE(output.customPost[0].IsValid());
    EXPECT_EQ(output.customPost[1].shader, fallback);
    EXPECT_EQ(output.customPost[1].blendMode, renderer::BlendMode::ALPHA_BLEND);
    EXPECT_FALSE(output.customPost[1].paramsBuffer.IsValid());
}

} /// @note namespace
} /// @note namespace fbzz::tests
