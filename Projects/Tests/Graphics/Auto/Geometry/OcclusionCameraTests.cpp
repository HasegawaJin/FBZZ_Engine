/// @file    OcclusionCameraTests.cpp
/// @brief   検証用の別カメラ (Scene View の Game Camera Culling) で、遮蔽と視錐台の判定がそのカメラの行列を使うことを GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <string_view>
#include <vector>

namespace fbzz::tests {
namespace {
namespace r = renderer;

/// @brief 遮蔽物の役割 (MESH_FORWARD) を宣言する、名前 "ForwardOpaque" のパス。遮蔽の準備は名前ではなく役割で遮蔽物を決める。
class ForwardOccluderRolePass final : public r::IRenderPass {
public:
    static constexpr std::string_view SOURCE = "OccluderSource"; ///< このパスが書き、観測パスが読む資源の名前。

    std::string_view Name() const override { return r::passname::FORWARD_OPAQUE; }
    r::OcclusionDepthRole GetOcclusionDepthRole() const override { return r::OcclusionDepthRole::MESH_FORWARD; }
    void Setup(r::PassBuilder& builder, const r::RenderViewInputs&) const override { builder.Write(SOURCE); }
    void Execute(r::PassResources&, const r::RenderViewInputs&, r::RenderPassOutputs&) override {}
};

/// @brief 2 つの行列の全要素が一致することを確かめる。
void ExpectSameMatrix(const math::Matrix4& actual, const math::Matrix4& expected)
{
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            EXPECT_FLOAT_EQ(actual.m[row][column], expected.m[row][column]) << row << "," << column;
        }
    }
}

/// @brief 2 つの錐台の 6 平面が一致することを確かめる。
void ExpectSameFrustum(const math::Frustum& actual, const math::Frustum& expected)
{
    for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
        const auto a = actual.GetPlane(index);
        const auto b = expected.GetPlane(index);
        EXPECT_FLOAT_EQ(a.normal.x, b.normal.x) << index;
        EXPECT_FLOAT_EQ(a.normal.y, b.normal.y) << index;
        EXPECT_FLOAT_EQ(a.normal.z, b.normal.z) << index;
        EXPECT_FLOAT_EQ(a.distance, b.distance) << index;
    }
}

/// @brief 遮蔽を描くカメラと判定するカメラが別のビューを、偽の描画器で組み立てる土台。
/// @note ゲームカメラは原点から +Z を向き、z = 10 の立方体が z = 20 の目標を隠す。描くカメラは横上方から見下ろすので、目標は隠れない。
class OcclusionCameraTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_gameCamera.m_position = {};
        m_gameCamera.LookAt({0, 0, 1});
        m_gameCamera.m_projection = r::ProjectionMode::Orthographic;
        m_gameCamera.m_orthoHeight = 7.2f;
        m_gameCamera.m_aspect = 128.0f / 72.0f;
        m_gameCamera.m_near = 0.1f;
        m_gameCamera.m_far = 100;
        m_sceneCamera.m_position = {30, 30, 15};
        m_sceneCamera.LookAt({0, 0, 15});
        m_sceneCamera.m_projection = r::ProjectionMode::Perspective;
        m_sceneCamera.m_fovY = 60;
        m_sceneCamera.m_aspect = 128.0f / 72.0f;
        m_sceneCamera.m_near = 0.1f;
        m_sceneCamera.m_far = 200;
    }

    /// @brief 閉じた立方体の遮蔽物 (添字 0) と、その奥の小さな目標 (添字 1) を持つ描画入力を作る。
    /// @note 目標はインデックスを持たないので遮蔽物にはならず、判定される側だけになる。
    std::shared_ptr<r::RenderInputs> Scene()
    {
        std::array<r::Vertex, 8> vertices{};
        const std::array<math::Vector3, 8> positions{{
            {-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
            {-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}
        }};
        for (size_t index = 0; index < vertices.size(); ++index) {
            vertices[index].position = positions[index];
        }
        const uint32_t indices[]{0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7,
            0, 4, 7, 0, 7, 3, 1, 2, 6, 1, 6, 5, 0, 1, 5, 0, 5, 4, 3, 7, 6, 3, 6, 2};
        const auto vertexBuffer = m_resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
        const auto indexBuffer = m_resources.Buffers().CreateIndex(indices, 36);
        const auto shader = m_resources.Shaders().Load("OcclusionCameraFixture.hlsl");
        auto snapshot = std::make_shared<r::RenderInputs>();
        snapshot->sceneGeneration = 1;
        snapshot->snapshotSerial = 1;
        for (uint32_t index = 0; index < 2; ++index) {
            const bool occluder = index == 0;
            r::RenderObject object;
            object.colorEligible = true;
            object.firstItem = index;
            object.itemCount = 1;
            object.boundsCenter = {0, 0, occluder ? 10.0f : 20.0f};
            object.boundsRadius = occluder ? std::sqrt(3.0f) : 0.01f;
            object.world.m[2][3] = object.boundsCenter.z;
            snapshot->geometry.EditObjects().push_back(object);
            r::RenderMeshItem item;
            item.EditGeometry().objectIndex = index;
            item.EditGeometry().vertexBuffer = vertexBuffer;
            item.EditGeometry().indexBuffer = indexBuffer;
            item.EditGeometry().indexCount = occluder ? 36u : 0u;
            item.EditGeometry().vertexCount = 8;
            item.EditGeometry().occluderRadius = occluder ? 1.0f : 0.0f;
            item.material.valid = true;
            item.material.shader = shader;
            item.material.shaderCapabilities.vertex = r::ShaderVertexContract::STANDARD_SURFACE;
            item.material.shaderCapabilities.surface = r::ShaderSurfaceContract::STANDARD_PBR;
            item.material.shaderCapabilities.opacity = r::ShaderOpacityContract::OPAQUE_OUTPUT;
            item.material.shaderCapabilities.variants = r::ShaderVariantSet::STANDARD_SURFACE;
            const float alpha = 1;
            std::memcpy(item.material.gbufferParams.data() + 12, &alpha, sizeof(alpha));
            snapshot->items.push_back(item);
        }
        return snapshot;
    }

    /// @brief ビューの入力に、描画入力・遮蔽器・解像度・TAA ジッター・検証用の別カメラを入れる。
    /// @param[in,out] context 組み立てるビューの入力。描くカメラは m_sceneCamera。
    /// @param[in] snapshot 描画入力。
    /// @param[in] culler このビューの遮蔽器。
    /// @param[in] verification true なら遮蔽と視錐台をゲームカメラ (m_gameCamera) で判定する。
    void Configure(r::RenderViewInputs& context, const std::shared_ptr<r::RenderInputs>& snapshot, r::OcclusionCuller& culler,
        bool verification)
    {
        context.renderInputs = snapshot;
        context.occlusionCuller = &culler;
        context.occlusionCullingEnabled = true;
        context.frustumCullingEnabled = false;
        context.width = 128;
        context.height = 72;
        context.taaJitterNdcX = JITTER_X;
        context.taaJitterNdcY = JITTER_Y;
        context.occlusionCamera = verification ? &m_gameCamera : nullptr;
    }

    static constexpr float JITTER_X = 0.01f; ///< 描くカメラの TAA ジッター [NDC]。別カメラには掛からないことを確かめる。
    static constexpr float JITTER_Y = -0.01f; ///< 同じく Y 方向 [NDC]。
    testkit::ResourceTrackingRenderer m_device; ///< GPU を作らない描画器。
    r::ResourceManager m_resources{m_device}; ///< 偽の描画器の上の資源の管理器。
    r::RenderSettings m_settings; ///< 既定の描画設定 (CPU 描画・Forward)。
    r::Camera m_gameCamera; ///< 遮蔽と視錐台を判定する検証用のカメラ。
    r::Camera m_sceneCamera; ///< ビューを描くカメラ。
};

/// @brief 検証用の別カメラがあるビューの CPU 遮蔽深度は、描くカメラでなくそのカメラから作られる。
TEST_F(OcclusionCameraTest, CpuOcclusionDepthIsBuiltFromTheVerificationCamera)
{
    const auto snapshot = Scene();
    const auto& target = snapshot->Objects()[1];
    for (const bool verification : {true, false}) {
        SCOPED_TRACE(verification);
        r::OcclusionCuller culler;
        r::RenderViewInputs context{{}, {m_device, m_resources, m_sceneCamera, m_settings, {}, UINT32_MAX}};
        Configure(context, snapshot, culler, verification);

        r::PrepareViewOcclusion(context);

        // ゲームカメラから見ると立方体の陰になり、描くカメラから見ると隠れない。
        ASSERT_TRUE(r::IsViewOcclusionCurrent(r::ViewVisibility{context}));
        EXPECT_EQ(r::IsViewOccluded(r::ViewVisibility{context}, target.boundsCenter, target.boundsRadius), verification);
        // インスタンスの GPU 判定へ渡す CPU 深度の行にも、深度を作ったカメラのビュー行列が入る。
        std::vector<math::Vector4> rows(r::OcclusionCuller::kGpuRows);
        culler.CopyGpuRows(rows);
        const auto view = (verification ? m_gameCamera : m_sceneCamera).GetViewMatrix();
        for (int row = 0; row < 4; ++row) {
            EXPECT_FLOAT_EQ(rows[row].x, view.m[row][0]) << row;
            EXPECT_FLOAT_EQ(rows[row].y, view.m[row][1]) << row;
            EXPECT_FLOAT_EQ(rows[row].z, view.m[row][2]) << row;
            EXPECT_FLOAT_EQ(rows[row].w, view.m[row][3]) << row;
        }
    }
}

/// @brief Hi-Z を読む判定の行列と視錐台の判定の錐台は、検証用の別カメラのもの。別カメラが無ければ描くカメラ (ジッター込み) のもの。
TEST_F(OcclusionCameraTest, HiZProjectionAndCullingFrustumFollowTheVerificationCamera)
{
    const auto snapshot = Scene();
    r::OcclusionCuller culler;
    r::RenderViewInputs context{{}, {m_device, m_resources, m_sceneCamera, m_settings, {}, UINT32_MAX}};
    Configure(context, snapshot, culler, false);
    const auto sceneFrustum = math::Frustum::FromViewProjection(m_sceneCamera.GetGpuViewProjection());
    const auto gameFrustum = math::Frustum::FromViewProjection(m_gameCamera.GetGpuViewProjection());

    // 別カメラなし: 描くカメラの TAA ジッター込みの行列 (遮蔽深度を描いた行列) と、描くカメラの錐台。
    ExpectSameMatrix(r::OcclusionViewProjection(r::ViewVisibility{context}),
        r::MakeCameraFrameCB(m_sceneCamera, JITTER_X, JITTER_Y).viewProjection);
    ExpectSameFrustum(r::ViewCullingFrustum(r::ViewVisibility{context}), sceneFrustum);

    // 別カメラあり: そのカメラのジッターなしの行列と、そのカメラの錐台。ビューに錐台が無ければ別カメラの行列から作る。
    context.occlusionCamera = &m_gameCamera;
    ExpectSameMatrix(r::OcclusionViewProjection(r::ViewVisibility{context}), r::MakeCameraFrameCB(m_gameCamera, 0.0f, 0.0f).viewProjection);
    ExpectSameFrustum(r::ViewCullingFrustum(r::ViewVisibility{context}), gameFrustum);

    // ビューに錐台があれば、RenderSystem が別カメラから作ったその錐台を使う。
    r::Camera other = m_gameCamera;
    other.m_position = {5, 0, 0};
    const auto otherFrustum = math::Frustum::FromViewProjection(other.GetGpuViewProjection());
    context.cameraFrustum = &otherFrustum;
    ExpectSameFrustum(r::ViewCullingFrustum(r::ViewVisibility{context}), otherFrustum);
}

/// @brief 計画を省略したフレームでも、遮蔽の準備は毎フレームそのときの別カメラで作り直される。
TEST_F(OcclusionCameraTest, ReusedPlansStillPrepareOcclusionFromTheCurrentVerificationCamera)
{
    const auto snapshot = Scene();
    const auto& target = snapshot->Objects()[1];
    r::OcclusionCuller culler;
    r::RenderViewInputs context{{}, {m_device, m_resources, m_sceneCamera, m_settings, {}, UINT32_MAX}};
    Configure(context, snapshot, culler, false);
    r::RenderPassOutputs outputs;
    const std::array<float, 4> payload{};
    const auto buffer = m_resources.Buffers().CreateVertex(payload.data(), sizeof(payload), sizeof(float));
    ASSERT_TRUE(buffer.IsValid());
    constexpr std::string_view OUTPUT = "ObserverOutput";
    r::RenderPipeline pipeline;
    const bool frames[]{true, true, false, false, true};
    for (size_t frame = 0; frame < std::size(frames); ++frame) {
        SCOPED_TRACE(frame);
        // 毎フレーム同じ申告で組み直す。2 フレーム目以降は申告が同じなので計画は省略される。
        pipeline.BeginBuild();
        r::RenderGraphResourceDesc desc;
        desc.kind = r::RenderGraphResourceKind::Buffer;
        desc.external = true;
        desc.transient = false;
        desc.byteSize = sizeof(payload);
        desc.stride = sizeof(float);
        pipeline.DeclareBuffer(ForwardOccluderRolePass::SOURCE, buffer, desc);
        pipeline.DeclareBuffer(OUTPUT, buffer, desc);
        pipeline.SetOutputs({OUTPUT});
        pipeline.AddPass<ForwardOccluderRolePass>();
        int observerRuns = 0;
        bool occluded = false;
        pipeline.AddRawPass("OcclusionObserver", {ForwardOccluderRolePass::SOURCE}, {OUTPUT}, [&] {
            ++observerRuns;
            occluded = r::IsViewOccluded(r::ViewVisibility{context}, target.boundsCenter, target.boundsRadius);
        }, false);
        context.occlusionCamera = frames[frame] ? &m_gameCamera : nullptr;

        ASSERT_TRUE(pipeline.Execute(context, outputs));

        EXPECT_EQ(observerRuns, 1);
        EXPECT_EQ(occluded, frames[frame]);
        EXPECT_TRUE(pipeline.LastReport().culledPasses.empty());
    }
}

} // namespace
} // namespace fbzz::tests
