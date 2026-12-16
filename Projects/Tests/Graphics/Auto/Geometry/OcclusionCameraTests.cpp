/// @file    OcclusionCameraTests.cpp
/// @brief   判定ビュー (RenderCullingView) の契約を GPU なしで検証する。通常のビューは描くカメラ、Game Camera Culling は検証用の別カメラで、見えるかの判定がすべて判定ビューの値を使うこと。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Features/Geometry/MeshOcclusionResources.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Frame/Culling/OcclusionCuller.hpp>
#include <Graphics/Frame/Culling/RenderCullingView.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/RenderInstanceInput.hpp>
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
    static constexpr r::GraphBufferId SOURCE{"OccluderSource"}; ///< このパスが書き、観測パスが読む資源。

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

/// @brief 平面の並び (xyz = 法線、w = 距離) が錐台の 6 平面と一致することを確かめる。
/// @param[in] planes 先頭から 6 平面ぶんの float (24 個) を持つ列。
/// @param[in] expected 期待する錐台。
void ExpectSamePlanes(const float* planes, const math::Frustum& expected)
{
    for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
        const auto plane = expected.GetPlane(index);
        EXPECT_FLOAT_EQ(planes[index * 4 + 0], plane.normal.x) << index;
        EXPECT_FLOAT_EQ(planes[index * 4 + 1], plane.normal.y) << index;
        EXPECT_FLOAT_EQ(planes[index * 4 + 2], plane.normal.z) << index;
        EXPECT_FLOAT_EQ(planes[index * 4 + 3], plane.distance) << index;
    }
}

/// @brief 2 つの錐台の 6 平面が一致することを確かめる。
void ExpectSameFrustum(const math::Frustum& actual, const math::Frustum& expected)
{
    std::array<float, math::Frustum::PLANE_COUNT * 4> planes{};
    for (int index = 0; index < math::Frustum::PLANE_COUNT; ++index) {
        const auto plane = actual.GetPlane(index);
        planes[index * 4 + 0] = plane.normal.x;
        planes[index * 4 + 1] = plane.normal.y;
        planes[index * 4 + 2] = plane.normal.z;
        planes[index * 4 + 3] = plane.distance;
    }
    ExpectSamePlanes(planes.data(), expected);
}

/// @brief 標準 PBR・不透明の材質を項目に入れる。遮蔽物・メッシュレット・インスタンスの候補になる最小の材質。
void SetOpaqueStandardMaterial(r::RenderMeshItem& item, r::ResourceHandle<r::ShaderTag> shader)
{
    item.material.valid = true;
    item.material.shader = shader;
    item.material.capabilities.gbufferEquivalentShader = true;
    item.material.shaderCapabilities.vertex = r::ShaderVertexContract::STANDARD_SURFACE;
    item.material.shaderCapabilities.surface = r::ShaderSurfaceContract::STANDARD_PBR;
    item.material.shaderCapabilities.opacity = r::ShaderOpacityContract::OPAQUE_OUTPUT;
    item.material.shaderCapabilities.variants = r::ShaderVariantSet::STANDARD_SURFACE;
    const float alpha = 1;
    std::memcpy(item.material.gbufferParams.data() + 12, &alpha, sizeof(alpha));
}

/// @brief 判定のカメラと描くカメラが別のビューを、偽の描画器で組み立てる土台。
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
            SetOpaqueStandardMaterial(item, shader);
            snapshot->items.push_back(item);
        }
        return snapshot;
    }

    /// @brief ビューの入力に、描画入力・遮蔽器・解像度・TAA ジッターを入れ、判定ビューを組み立てる。
    /// @param[in,out] context 組み立てるビューの入力。描くカメラは m_sceneCamera。
    /// @param[in] snapshot 描画入力。
    /// @param[in] culler このビューの遮蔽器。
    /// @param[in] verification true なら見えるかをゲームカメラ (m_gameCamera) で判定する。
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
        context.cullingView = r::MakeRenderCullingView(m_sceneCamera, verification ? &m_gameCamera : nullptr, JITTER_X, JITTER_Y);
    }

    /// @brief 偽の描画器が記録した定数バッファの中身。
    const std::vector<uint8_t>& ConstantBytes(r::ResourceHandle<r::ConstantBufferTag> handle)
    {
        return m_device.m_constantBytes.at(m_resources.Get(handle));
    }

    static constexpr float JITTER_X = 0.01f; ///< 描くカメラの TAA ジッター [NDC]。別カメラには掛からないことを確かめる。
    static constexpr float JITTER_Y = -0.01f; ///< 同じく Y 方向 [NDC]。
    testkit::ResourceTrackingRenderer m_device; ///< GPU を作らない描画器。
    r::ResourceManager m_resources{m_device}; ///< 偽の描画器の上の資源の管理器。
    r::RenderSettings m_settings; ///< 既定の描画設定 (CPU 描画・Forward)。
    r::Camera m_gameCamera; ///< 見えるかを判定する検証用のカメラ。
    r::Camera m_sceneCamera; ///< ビューを描くカメラ。
};

/// @brief 通常のビューの判定ビューは、描くカメラ (TAA ジッター込み) と一致する。
TEST_F(OcclusionCameraTest, NormalViewMatchesTheDrawingCamera)
{
    const auto view = r::MakeRenderCullingView(m_sceneCamera, nullptr, JITTER_X, JITTER_Y);

    EXPECT_EQ(view.camera, &m_sceneCamera);
    EXPECT_FLOAT_EQ(view.jitterNdcX, JITTER_X);
    EXPECT_FLOAT_EQ(view.jitterNdcY, JITTER_Y);
    // 遮蔽深度と Hi-Z を作る行列は、描画の b0 と同じジッター込みの行列。
    ExpectSameMatrix(view.viewProjection, r::MakeCameraFrameCB(m_sceneCamera, JITTER_X, JITTER_Y).viewProjection);
    ExpectSameMatrix(r::MakeCullingFrameCB(view).viewProjection, view.viewProjection);
    // 錐台は、RenderSystem が以前から作っていたジッターなしの錐台。
    ASSERT_TRUE(view.frustum.has_value());
    ExpectSameFrustum(*view.frustum, math::Frustum::FromViewProjection(m_sceneCamera.GetGpuViewProjection()));
    EXPECT_FLOAT_EQ(view.position.x, m_sceneCamera.m_position.x);
    EXPECT_FLOAT_EQ(view.position.y, m_sceneCamera.m_position.y);
    EXPECT_FLOAT_EQ(view.position.z, m_sceneCamera.m_position.z);
    const auto forward = m_sceneCamera.GetForward();
    EXPECT_FLOAT_EQ(view.forward.x, forward.x);
    EXPECT_FLOAT_EQ(view.forward.y, forward.y);
    EXPECT_FLOAT_EQ(view.forward.z, forward.z);
    EXPECT_FLOAT_EQ(view.nearPlane, m_sceneCamera.m_near);
    EXPECT_FLOAT_EQ(view.projectionScaleY, std::abs(m_sceneCamera.GetProjectionMatrix().m[1][1]));
    EXPECT_FALSE(view.orthographic);
    EXPECT_TRUE(view.terrainOccluders);
}

/// @brief 別カメラの判定ビューは、そのカメラのジッターなしの値で、地形を遮蔽物に載せない。
TEST_F(OcclusionCameraTest, SeparateCameraViewUsesTheVerificationCameraWithoutJitter)
{
    const auto view = r::MakeRenderCullingView(m_sceneCamera, &m_gameCamera, JITTER_X, JITTER_Y);

    EXPECT_EQ(view.camera, &m_gameCamera);
    EXPECT_EQ(view.jitterNdcX, 0.0f);
    EXPECT_EQ(view.jitterNdcY, 0.0f);
    ExpectSameMatrix(view.viewProjection, r::MakeCameraFrameCB(m_gameCamera, 0.0f, 0.0f).viewProjection);
    ExpectSameMatrix(r::MakeCullingFrameCB(view).viewProjection, view.viewProjection);
    ASSERT_TRUE(view.frustum.has_value());
    ExpectSameFrustum(*view.frustum, math::Frustum::FromViewProjection(m_gameCamera.GetGpuViewProjection()));
    EXPECT_FLOAT_EQ(view.position.z, m_gameCamera.m_position.z);
    EXPECT_FLOAT_EQ(view.forward.z, m_gameCamera.GetForward().z);
    EXPECT_FLOAT_EQ(view.nearPlane, m_gameCamera.m_near);
    EXPECT_TRUE(view.orthographic);
    EXPECT_FALSE(view.terrainOccluders);
}

/// @brief CPU 遮蔽深度と、インスタンスの GPU 判定へ渡す CPU 深度の行は、判定ビューのカメラから作られる。
TEST_F(OcclusionCameraTest, CpuOcclusionDepthIsBuiltFromTheCullingView)
{
    const auto snapshot = Scene();
    const auto& target = snapshot->Objects()[1];
    for (const bool verification : {true, false}) {
        SCOPED_TRACE(verification);
        r::OcclusionCuller culler;
        r::RenderViewInputs context{{}, {m_device, m_resources, m_sceneCamera, m_settings, {}, UINT32_MAX}};
        Configure(context, snapshot, culler, verification);

        r::PrepareViewOcclusion(r::ViewVisibility{context}, context);

        // ゲームカメラから見ると立方体の陰になり、描くカメラから見ると隠れない。
        ASSERT_TRUE(r::IsViewOcclusionCurrent(r::ViewVisibility{context}));
        EXPECT_EQ(r::IsViewOccluded(r::ViewVisibility{context}, target.boundsCenter, target.boundsRadius), verification);
        std::vector<math::Vector4> rows(r::OcclusionCuller::kGpuRows);
        culler.CopyGpuRows(rows);
        const auto viewMatrix = context.cullingView.camera->GetViewMatrix();
        for (int row = 0; row < 4; ++row) {
            EXPECT_FLOAT_EQ(rows[row].x, viewMatrix.m[row][0]) << row;
            EXPECT_FLOAT_EQ(rows[row].y, viewMatrix.m[row][1]) << row;
            EXPECT_FLOAT_EQ(rows[row].z, viewMatrix.m[row][2]) << row;
            EXPECT_FLOAT_EQ(rows[row].w, viewMatrix.m[row][3]) << row;
        }
    }
}

/// @brief 判定ビューを組み立てていないビューは、どのカメラで深度を作るか決まらないので遮蔽を準備しない。
TEST_F(OcclusionCameraTest, UnassembledViewDoesNotPrepareOcclusion)
{
    const auto snapshot = Scene();
    r::OcclusionCuller culler;
    r::RenderViewInputs context{{}, {m_device, m_resources, m_sceneCamera, m_settings, {}, UINT32_MAX}};
    Configure(context, snapshot, culler, false);
    context.cullingView = {};

    r::PrepareViewOcclusion(r::ViewVisibility{context}, context);

    EXPECT_FALSE(r::IsViewOcclusionCurrent(r::ViewVisibility{context}));
}

/// @brief 通常メッシュの GPU 遮蔽判定の定数 (投影の行列と錐台の平面) は、判定ビューの値。
TEST_F(OcclusionCameraTest, GpuMeshCullConstantsUseTheCullingView)
{
    const auto snapshot = Scene();
    std::vector<float> depths(16, 0.0f);
    const r::GpuHiZ hierarchy{m_resources.Buffers().CreateStructured(depths.data(), 16, sizeof(float)), 128, 72, true};
    for (const bool verification : {true, false}) {
        SCOPED_TRACE(verification);
        r::OcclusionCuller culler;
        r::RenderViewInputs context{{}, {m_device, m_resources, m_sceneCamera, m_settings, {}, UINT32_MAX}};
        Configure(context, snapshot, culler, verification);
        context.frustumCullingEnabled = true;
        context.gpuFrustumCulling = true;
        r::PrepareViewOcclusion(r::ViewVisibility{context}, context);
        ASSERT_TRUE(r::IsViewOcclusionCurrent(r::ViewVisibility{context}));

        // 偽の描画器は Dispatch を受け付けないが、ビューの定数は Dispatch の前に書かれるので記録に残る。
        r::CullOccludedMeshes(r::ViewVisibility{context}, hierarchy);

        const auto& occlusion = m_resources.Lifetime().AcquireOwnedSystem<r::MeshOcclusionResources>();
        const auto& bytes = ConstantBytes(occlusion.meshOcclusionViewCB);
        ASSERT_GE(bytes.size(), sizeof(r::MeshOcclusionView));
        r::MeshOcclusionView recorded;
        std::memcpy(&recorded, bytes.data(), sizeof(recorded));
        ExpectSameMatrix(recorded.viewProjection, context.cullingView.viewProjection);
        ExpectSamePlanes(&recorded.planes[0].x, *context.cullingView.frustum);
        EXPECT_NE(recorded.flags & r::MESH_CULL_FRUSTUM, 0u);
    }
}

/// @brief メッシュレットの定数は、視錐台の平面と Hi-Z の投影の行列を判定ビューの行列から作る (描画の b0 と別に持つ)。
TEST_F(OcclusionCameraTest, MeshletConstantsUseTheCullingMatrix)
{
    // 8192 三角形の格子 (メッシュレット経路に載る最小の大きさ)。
    constexpr uint32_t GRID = 65;
    std::vector<r::Vertex> vertices(GRID * GRID);
    for (uint32_t index = 0; index < vertices.size(); ++index) {
        vertices[index].position = {static_cast<float>(index % GRID) * 0.1f, static_cast<float>(index / GRID) * 0.1f, 10.0f};
    }
    std::vector<uint32_t> indices;
    for (uint32_t y = 0; y + 1 < GRID; ++y) {
        for (uint32_t x = 0; x + 1 < GRID; ++x) {
            const uint32_t corner = y * GRID + x;
            indices.insert(indices.end(), {corner, corner + GRID, corner + 1, corner + 1, corner + GRID, corner + GRID + 1});
        }
    }
    m_device.m_supportMeshShaders = true;
    r::RenderMeshItem item;
    item.EditGeometry().vertexBuffer = m_resources.Buffers().CreateVertex(vertices.data(), vertices.size() * sizeof(r::Vertex), sizeof(r::Vertex));
    item.EditGeometry().indexBuffer = m_resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
    item.EditGeometry().vertexCount = static_cast<uint32_t>(vertices.size());
    item.EditGeometry().indexCount = static_cast<uint32_t>(indices.size());
    item.EditGeometry().vertexStride = sizeof(r::Vertex);
    SetOpaqueStandardMaterial(item, m_resources.Shaders().Load("OcclusionCameraFixture.hlsl"));
    // GBuffer の標準シェーダーは ALPHA_CLIP の契約で書かれている (alphaCutoff が 0 なら不透明と同じに描く)。
    item.material.shaderCapabilities.opacity = r::ShaderOpacityContract::ALPHA_CLIP;
    ASSERT_TRUE(r::IsMeshletDrawCandidate(item, false, r::MeshletDrawPass::GBUFFER));
    const math::Matrix4 world = math::Matrix4::Identity();
    for (const bool verification : {true, false}) {
        SCOPED_TRACE(verification);
        const auto view = r::MakeRenderCullingView(m_sceneCamera, verification ? &m_gameCamera : nullptr, JITTER_X, JITTER_Y);
        // DeferredGBufferPass と同じく、見えるかの行列に判定ビューの行列を渡す。
        const r::MeshletDrawRequest request{view.viewProjection, world, r::MeshletDrawPass::GBUFFER, item, false, true, true};
        r::DrawCall draw;
        draw.vertexBuffer = item.Geometry().vertexBuffer;
        draw.indexBuffer = item.Geometry().indexBuffer;
        draw.indexCount = item.Geometry().indexCount;
        ASSERT_TRUE(r::TryPrepareMeshletDraw(m_resources, m_device, m_device, request, draw));

        // 定数の並び: 先頭 96 バイトが 6 平面、256 バイト目から 64 バイトが Hi-Z の投影の行列 (MeshletGeometry.hlsli)。
        const auto& bytes = ConstantBytes(draw.constantBuffers[r::cb::MESHLET_GEOMETRY]);
        ASSERT_EQ(bytes.size(), 320u);
        std::array<float, 24> planes{};
        std::memcpy(planes.data(), bytes.data(), sizeof(planes));
        // 平面は判定の行列 (通常のビューではジッター込み) から作る。以前の描画の b0 の行列から作っていたときと同じ値。
        ExpectSamePlanes(planes.data(), math::Frustum::FromViewProjection(view.viewProjection));
        math::Matrix4 cullMatrix;
        std::memcpy(cullMatrix.m, bytes.data() + 256, sizeof(cullMatrix.m));
        ExpectSameMatrix(cullMatrix, view.viewProjection);
    }
}

/// @brief InstancedMesh の視錐台判定は、判定ビューの錐台で行う (パスごとに描くカメラから作り直さない)。
TEST_F(OcclusionCameraTest, InstancesAreFrustumCulledWithTheCullingView)
{
    // z = -10 の 1 個体は、描くカメラには映るが、+Z を向くゲームカメラの背後にある。
    auto data = std::make_shared<r::InstanceSetData>();
    data->placements.push_back({1, {0, 0, -10}, {0, 0, 0}, {1, 1, 1}, true});
    r::RenderInstanceInput input;
    input.identity = {1, 1};
    input.localBoundsRadius = 0.5f;
    input.lodCount = 1;
    input.data = data;
    const auto snapshot = Scene();
    r::RenderMeshItem mesh = snapshot->items[0];
    snapshot->EditView().instances.push_back(input);
    snapshot->EditView().instances.back().parts.push_back({mesh, 0});
    r::RenderViewResources viewResources;
    for (const bool verification : {true, false}) {
        SCOPED_TRACE(verification);
        r::OcclusionCuller culler;
        r::RenderViewInputs context{{}, {m_device, m_resources, m_sceneCamera, m_settings, {}, UINT32_MAX}};
        Configure(context, snapshot, culler, verification);
        context.viewResources = &viewResources;
        context.occlusionCuller = nullptr;
        context.occlusionCullingEnabled = false;
        context.frustumCullingEnabled = true;
        r::RenderPassOutputs outputs;

        r::ExecuteInstanceForward(r::GeometryDrawParts{r::PartReader{context}}, outputs);

        EXPECT_EQ(outputs.stats.frustumCulled, verification ? 1u : 0u);
    }
}

/// @brief 計画を省略したフレームでも、別カメラを切り替えれば遮蔽の準備は毎フレームその判定ビューで作り直される。
TEST_F(OcclusionCameraTest, ReusedPlansStillPrepareOcclusionFromTheCurrentCullingView)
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
    static constexpr r::GraphBufferId OUTPUT{"ObserverOutput"};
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
        pipeline.SetOutputs(OUTPUT);
        pipeline.AddPass<ForwardOccluderRolePass>();
        int observerRuns = 0;
        bool occluded = false;
        pipeline.AddRawPass("OcclusionObserver", [](r::PassBuilder& builder) {
            builder.Read(ForwardOccluderRolePass::SOURCE).Write(OUTPUT);
        }, [&] {
            ++observerRuns;
            occluded = r::IsViewOccluded(r::ViewVisibility{context}, target.boundsCenter, target.boundsRadius);
        }, false);
        // RenderSystem と同じく、フレームごとに判定ビューを組み立て直す。
        context.cullingView = r::MakeRenderCullingView(m_sceneCamera, frames[frame] ? &m_gameCamera : nullptr, JITTER_X, JITTER_Y);

        ASSERT_TRUE(pipeline.Execute(context, outputs));

        EXPECT_EQ(observerRuns, 1);
        EXPECT_EQ(occluded, frames[frame]);
        EXPECT_TRUE(pipeline.LastReport().culledPasses.empty());
    }
}

} // namespace
} // namespace fbzz::tests
