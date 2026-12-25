/// @file    InstanceShaderRecoveryTests.cpp
/// @brief   常駐シェーダーを読み込めない配置物が 1 個ずつの描画へ落ち、読めるようになったら 1 回の描画へ戻ることを、偽の描画器で検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Culling/RenderCullingView.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/RenderInstanceInput.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <array>
#include <cstdint>
#include <memory>

namespace fbzz::tests {
namespace {
namespace r = renderer;

constexpr int PLACEMENTS = 40; ///< カメラに映る配置の数。1 個ずつ描くと、この数だけ描画が出る。
constexpr const char* RESIDENT_SHADER = "Assets/Shaders/Pipeline/Deferred/GBufferResident.hlsl"; ///< G-buffer の常駐描画に使うシェーダー。
constexpr const char* MATERIAL_SHADER = "InstanceShaderRecoveryFixture.hlsl"; ///< 配置物の材質のシェーダー。常駐描画には使わない。

/// @brief 正射影のカメラの正面に並べた配置物を、偽の描画器で G-buffer へ描く土台。
class InstanceShaderRecoveryTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_device.m_supportStructuredRegions = true;
        m_settings.geometry.gpuInstancing = true;
        m_settings.geometry.bulkInstanceGpuCulling = false;
        m_camera.m_position = {0, 0, -10};
        m_camera.LookAt({0, 0, 0});
        m_camera.m_projection = r::ProjectionMode::Orthographic;
        m_camera.m_orthoHeight = 10;
        m_camera.m_aspect = 1;
        m_camera.m_near = 0.1f;
        m_camera.m_far = 100;
        m_scene = MakeScene();
    }

    /// @brief 資源フレームを 1 つ進めて配置物を描き、カメラ視点の描画数を返す。
    int DrawFrame()
    {
        m_resources.Lifetime().AdvanceFrame();
        r::RenderViewInputs context{{}, {m_device, m_resources, m_camera, m_settings, {}, UINT32_MAX}};
        context.viewResources = &m_viewResources;
        context.renderInputs = m_scene;
        context.width = 128;
        context.height = 128;
        context.isDeferred = true;
        context.frustumCullingEnabled = true;
        context.cullingView = r::MakeRenderCullingView(m_camera, nullptr, 0.0f, 0.0f);
        r::RenderPassOutputs outputs;
        r::ExecuteInstanceGBuffer(r::GeometryDrawParts{r::PartReader{context}}, outputs);
        return outputs.stats.drawCalls;
    }

    testkit::ResourceTrackingRenderer m_device; ///< GPU を作らない描画器。
    r::ResourceManager m_resources{m_device}; ///< 偽の描画器の上の資源の管理器。
    r::RenderSettings m_settings; ///< 描画設定。CPU で選んだ配置をインスタンス描画する。
    r::RenderViewResources m_viewResources; ///< ビューごとの資源。
    r::Camera m_camera; ///< 原点を正面から見る正射影のカメラ。映る範囲は x, y とも -5..5。
    std::shared_ptr<r::RenderInputs> m_scene; ///< 全部が画面に映る配置物 1 セット。

private:
    /// @brief G-buffer へ描ける標準の材質 (標準 PBR・アルファクリップ) を持つ三角形 1 枚の部品を、画面の中へ PLACEMENTS 個並べる。
    std::shared_ptr<r::RenderInputs> MakeScene()
    {
        auto data = std::make_shared<r::InstanceSetData>();
        for (uint32_t index = 0; index < PLACEMENTS; ++index) {
            const math::Vector3 position{static_cast<float>(index % 8) - 3.5f, static_cast<float>(index / 8) - 2.0f, 0.0f};
            data->placements.push_back({index + 1, position, {0, 0, 0}, {1, 1, 1}, true});
        }
        const std::array<r::Vertex, 3> vertices{};
        const std::array<uint32_t, 3> indices{0, 1, 2};
        r::RenderMeshItem mesh;
        mesh.EditGeometry().vertexBuffer = m_resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
        mesh.EditGeometry().indexBuffer = m_resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
        mesh.EditGeometry().vertexCount = static_cast<uint32_t>(vertices.size());
        mesh.EditGeometry().indexCount = static_cast<uint32_t>(indices.size());
        mesh.material.valid = true;
        mesh.material.shader = m_resources.Shaders().Load(MATERIAL_SHADER);
        mesh.material.capabilities.gbufferEquivalentShader = true;
        mesh.material.shaderCapabilities.vertex = r::ShaderVertexContract::STANDARD_SURFACE;
        mesh.material.shaderCapabilities.surface = r::ShaderSurfaceContract::STANDARD_PBR;
        mesh.material.shaderCapabilities.opacity = r::ShaderOpacityContract::ALPHA_CLIP;
        mesh.material.shaderCapabilities.variants = r::ShaderVariantSet::STANDARD_SURFACE;

        r::RenderInstanceInput input;
        input.identity = {1, 1};
        input.localBoundsRadius = 0.2f;
        input.lodCount = 1;
        input.data = data;
        input.parts.push_back({mesh, 0});
        auto scene = std::make_shared<r::RenderInputs>();
        scene->sceneGeneration = 1;
        scene->snapshotSerial = 1;
        scene->EditView().instances.push_back(std::move(input));
        return scene;
    }
};
} // namespace

/// @brief 読み込めなかった常駐シェーダーは、原因が無くなれば数秒のうちに読み直し、配置の数だけ出ていた描画が 1 回へ戻る。
/// @note 読み直さないと、起動のときに 1 度失敗しただけで、エディターを閉じるまで配置の数だけ描画が出続ける。
TEST_F(InstanceShaderRecoveryTest, PlacementsReturnToOneDrawOnceTheShaderLoads)
{
    m_device.m_failShader = RESIDENT_SHADER;
    ASSERT_EQ(DrawFrame(), PLACEMENTS) << "常駐シェーダーが無いのに、インスタンス描画になった";
    m_device.m_failShader.clear();

    constexpr int FRAMES_TO_RECOVER = 120;
    int draws = PLACEMENTS;
    for (int frame = 0; frame < FRAMES_TO_RECOVER && draws != 1; ++frame) {
        draws = DrawFrame();
    }
    EXPECT_EQ(draws, 1) << "読めるようになった常駐シェーダーを使っていない";
}

/// @brief シェーダーのホットリロードが成功したら、待たずに次のフレームで読み直す。
TEST_F(InstanceShaderRecoveryTest, HotReloadRetriesOnTheNextFrame)
{
    m_device.m_failShader = RESIDENT_SHADER;
    ASSERT_EQ(DrawFrame(), PLACEMENTS);
    m_device.m_failShader.clear();
    const auto version = m_resources.Shaders().Version();
    m_resources.Shaders().Reload(MATERIAL_SHADER);
    ASSERT_NE(m_resources.Shaders().Version(), version);

    EXPECT_EQ(DrawFrame(), 1);
}

/// @brief 壊れたままのシェーダーは、間隔を延ばしながら試す。毎フレーム変換し直して描画を止め続けない。
TEST_F(InstanceShaderRecoveryTest, BrokenShaderIsRetriedAtGrowingIntervals)
{
    m_device.m_failShader = RESIDENT_SHADER;
    ASSERT_EQ(DrawFrame(), PLACEMENTS);
    const size_t created = m_device.m_shadersCreated;

    constexpr int FRAMES = 1000;
    for (int frame = 0; frame < FRAMES; ++frame) {
        ASSERT_EQ(DrawFrame(), PLACEMENTS);
    }
    const size_t retries = m_device.m_shadersCreated - created;
    EXPECT_GE(retries, 2u);
    EXPECT_LE(retries, 6u);
}

/// @brief 全部読み込めているあいだは、シェーダーを作り直さない。
TEST_F(InstanceShaderRecoveryTest, LoadedShadersAreNotCreatedAgain)
{
    ASSERT_EQ(DrawFrame(), 1);
    const size_t created = m_device.m_shadersCreated;
    for (int frame = 0; frame < 200; ++frame) {
        ASSERT_EQ(DrawFrame(), 1);
    }
    EXPECT_EQ(m_device.m_shadersCreated, created);
}
} // namespace fbzz::tests
