/// @file    DirectionalShadowBakeOwnerTests.cpp
/// @brief   静的影ベイクの snapshot が持ち主に置かれ、取り消し・再要求・リセットで古いものが使われないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Lighting/DirectionalShadowBakeSystem.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include "../../../../../Engine/src/Rendering/Extraction/Lighting/RenderDirectionalShadowBake.hpp"
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <filesystem>
#include <memory>

namespace fbzz::tests {
namespace {

using Status = scene::DirectionalShadowBakeStatus;

class DirectionalShadowBakeOwnerTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        auto& object = m_scene.CreateGameObject("Sun");
        m_light = object.GetID();
        auto& light = object.AddComponent<scene::LightComponent>();
        light.type = scene::LightComponent::Type::Directional;
        light.castShadows = true;
        light.shadowStrength = 1.0f;
        light.shadowMode = scene::LightComponent::ShadowMode::AUTO_BAKE;
        light.shadowBakeDayDirection = {0.0f, -1.0f, 0.0f};
        light.shadowBakeEveningDirection = {1.0f, -0.5f, 0.0f};
        m_settings.shadow.enabled = true;
    }

    void TearDown() override
    {
        scene::CancelDirectionalShadowBake(m_scene);
        EngineFixture::TearDown();
    }

    /// @brief Game View の抽出が snapshot を渡す場面を再現する。
    void CaptureSnapshot()
    {
        renderer::Camera camera;
        scene::RenderViewInputs context(m_scene, {m_device, m_resources, camera, m_settings, {}, UINT32_MAX, m_handles});
        context.renderInputs = std::make_shared<const renderer::RenderInputs>();
        context.frameCount = m_frame;
        renderer::ShadowBounds bounds;
        bounds.radius = 10.0f;
        bounds.valid = true;
        scene::PrepareDirectionalShadowBakeForRender(context, m_light, bounds, {0.0f, -1.0f, 0.0f}, 0.0f, {});
    }

    void Process()
    {
        scene::ProcessDirectionalShadowBake(m_scene, m_device, m_resources, m_settings, ++m_frame);
    }

    testkit::ResourceTrackingRenderer m_device; ///< 描画を記録するだけのテスト用デバイス。
    renderer::ResourceManager m_resources{m_device}; ///< 持ち主を置く ResourceManager。
    scene::Scene m_scene; ///< 方向ライトを持つ Scene。
    renderer::RenderSettings m_settings; ///< 影を有効にした描画設定。
    renderer::RenderPassHandles m_handles; ///< 文脈へ渡すパスのハンドル。
    scene::EntityID m_light = scene::EntityID::INVALID; ///< 方向ライトの Entity。
    uint64_t m_frame = 10; ///< 現在のフレーム番号。
};

/// @brief 要求を取り消して出し直したとき、前の要求の snapshot は使われず、新しい要求の snapshot だけが使われる。
TEST_F(DirectionalShadowBakeOwnerTest, CancelledRequestSnapshotIsNotUsedByNextRequest)
{
    ASSERT_EQ(scene::RequestDirectionalShadowBake(m_scene, "cache", m_frame), Status::PENDING);
    CaptureSnapshot();
    scene::CancelDirectionalShadowBake(m_scene);
    EXPECT_EQ(scene::GetDirectionalShadowBakeStatus(m_scene), Status::NOT_REQUIRED);

    ASSERT_EQ(scene::RequestDirectionalShadowBake(m_scene, "cache", m_frame), Status::PENDING);
    Process();
    // 古い snapshot を使うと、空の入力から内容署名が作れず UNAVAILABLE になる。待ち続けるのが正しい。
    EXPECT_EQ(scene::GetDirectionalShadowBakeStatus(m_scene), Status::PENDING);

    CaptureSnapshot();
    Process();
    // 新しい要求の snapshot は取り込まれ、使われる (空の入力なのでベイクは成立せず UNAVAILABLE)。
    EXPECT_EQ(scene::GetDirectionalShadowBakeStatus(m_scene), Status::UNAVAILABLE);
}

/// @brief ResourceManager のリセットで snapshot は持ち主のフックが捨て、再取得されるまで使われない。
TEST_F(DirectionalShadowBakeOwnerTest, ResourceResetDropsSnapshotUntilItIsCapturedAgain)
{
    ASSERT_EQ(scene::RequestDirectionalShadowBake(m_scene, "cache", m_frame), Status::PENDING);
    CaptureSnapshot();
    m_resources.Lifetime().Reset();
    Process();
    EXPECT_EQ(scene::GetDirectionalShadowBakeStatus(m_scene), Status::PENDING);

    CaptureSnapshot();
    Process();
    EXPECT_EQ(scene::GetDirectionalShadowBakeStatus(m_scene), Status::UNAVAILABLE);
}

/// @brief snapshot は取り込んだ ResourceManager の持ち主にあり、別の Manager の Process では見えない。
TEST_F(DirectionalShadowBakeOwnerTest, SnapshotIsInvisibleToAnotherResourceManager)
{
    ASSERT_EQ(scene::RequestDirectionalShadowBake(m_scene, "cache", m_frame), Status::PENDING);
    CaptureSnapshot();
    renderer::ResourceManager other(m_device);
    scene::ProcessDirectionalShadowBake(m_scene, m_device, other, m_settings, ++m_frame);
    EXPECT_EQ(scene::GetDirectionalShadowBakeStatus(m_scene), Status::PENDING);
}

} // namespace
} // namespace fbzz::tests
