/// @file    SceneSkyLightTests.cpp
/// @brief   空から焼いた環境光を、空を持つシーンだけが使うことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-25
///
/// @note 焼いたキューブは全シーンの共有で、直前に描いたシーンの空が残る。
/// @note 空を持たないシーンがそれを読むと、同じシーンの明るさが、開く順番で変わってしまう。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include "Rendering/RenderViewEnvironment.hpp"
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/EnvironmentResources.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::tests {
namespace {

/// @brief 直前のシーンの空が焼かれて残っている状態で、次のシーンの環境光を準備する。
class SceneSkyLightTest : public testkit::EngineFixture {
protected:
    /// @brief ビューが照明に使うことになった、拡散と鏡面のキューブ。
    struct ViewLight {
        renderer::ResourceHandle<renderer::TextureTag> irradiance; ///< 拡散光のキューブ。使わないなら無効。
        renderer::ResourceHandle<renderer::TextureTag> prefilter; ///< 鏡面反射のキューブ。使わないなら無効。
    };

    void SetUp() override
    {
        testkit::EngineFixture::SetUp();
        m_shared.skyIrradiance = {1, 1};
        m_shared.skyPrefilter = {2, 1};
    }

    /// @brief 空に連動する環境光を設定したシーンの、1 ビュー分の環境を準備する。
    /// @param[in] mask カメラが映すレイヤー。
    ViewLight Prepare(LayerMask mask = Layer::Everything)
    {
        scene::RenderViewInputs context(m_scene, {m_device, m_resources, m_camera, m_settings, {}, mask});
        context.environmentResources = &m_shared;
        renderer::RenderViewResources view;
        scene::render_view_detail::PrepareViewEnvironment(context, view, scene::IblSource::DynamicSky, 0.0f, 0.0f);
        return {context.iblIrradiance, context.iblPrefilter};
    }

    void ExpectSharedSky(const ViewLight& light) const
    {
        EXPECT_EQ(light.irradiance, m_shared.skyIrradiance);
        EXPECT_EQ(light.prefilter, m_shared.skyPrefilter);
    }

    static void ExpectNoSky(const ViewLight& light)
    {
        EXPECT_FALSE(light.irradiance.IsValid());
        EXPECT_FALSE(light.prefilter.IsValid());
    }

    testkit::ResourceTrackingRenderer m_device; ///< GPU を使わない描画器。
    renderer::ResourceManager m_resources{m_device}; ///< 描画器の資源管理。
    renderer::Camera m_camera; ///< ビューのカメラ。既定の位置と向き。
    renderer::RenderSettings m_settings; ///< 描画の設定。既定は照明あり。
    renderer::EnvironmentResources m_shared; ///< 全シーンが共有する、空から焼いた結果。直前のシーンの空が入っている。
    scene::Scene m_scene; ///< 次に開いたシーン。
};

/// @brief 空を持たないシーンは、直前のシーンの空を使わない。焼いた結果は、同じ空のシーンへ戻るときのために残す。
TEST_F(SceneSkyLightTest, SceneWithoutSkyIgnoresTheSkyOfThePreviousScene)
{
    ExpectNoSky(Prepare());
    EXPECT_TRUE(m_shared.HasBakedTextures());
}

/// @brief 空を持つシーンは、焼いた空で照らす。
TEST_F(SceneSkyLightTest, SceneWithSkyUsesTheBakedSky)
{
    m_scene.CreateGameObject("Sky").AddComponent<scene::SkyRenderer>();
    ExpectSharedSky(Prepare());
}

/// @brief 切ってある空と、非表示の GameObject の空は、空が無いのと同じに扱う。
TEST_F(SceneSkyLightTest, DisabledOrInactiveSkyCountsAsNoSky)
{
    auto& disabled = m_scene.CreateGameObject("Disabled sky");
    disabled.AddComponent<scene::SkyRenderer>().enabled = false;
    auto& inactive = m_scene.CreateGameObject("Inactive sky");
    inactive.AddComponent<scene::SkyRenderer>();
    inactive.SetActive(false);
    ExpectNoSky(Prepare());

    inactive.SetActive(true);
    ExpectSharedSky(Prepare());
}

/// @brief 空のレイヤーを映さないカメラも、シーンに空があれば同じ環境光で照らす。
TEST_F(SceneSkyLightTest, CameraThatSkipsTheSkyLayerKeepsTheSceneLight)
{
    constexpr int SKY_LAYER = 3;
    auto& sky = m_scene.CreateGameObject("Sky");
    sky.AddComponent<scene::SkyRenderer>();
    sky.layer = SKY_LAYER;
    ExpectSharedSky(Prepare(Layer::Everything & ~Layer::Mask(SKY_LAYER)));
}

} // namespace
} // namespace fbzz::tests
