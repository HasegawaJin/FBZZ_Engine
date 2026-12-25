/// @file    InstanceCullStatsTests.cpp
/// @brief   配置物と通常メッシュの GPU 束のカリング統計を偽の描画器で検証する。GPU で判定した描画は Stats を要求したときだけ CPU で数え、間接描画の三角形数を候補の総数で掛けない。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Culling/RenderCullingView.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/RenderInstanceInput.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>

namespace fbzz::tests {
namespace {
namespace r = renderer;

constexpr int QUAD_TRIANGLES = 2; ///< 配置 1 つが描く四角形の三角形数。
constexpr int QUAD_VERTICES = 4; ///< 配置 1 つが描く四角形の頂点数。

/// @brief 判定の条件。GPU で判定するか、Stats を要求するか、判定ビューに錐台を持たせるか。
struct DrawCondition {
    bool gpu = true; ///< 配置物の GPU カリング (間接描画) を使える設定にするか。
    bool statsRequested = false; ///< Stats を要求しているフレームとして描くか。
    bool frustum = true; ///< 判定ビューに錐台を持たせるか。false なら組み立てた後で錐台を外す。
};

/// @brief 1 回の描画の結果。統計と、偽の描画器が受け取った Dispatch の数。
struct DrawResult {
    r::RenderPassOutputs outputs; ///< パスが書いた統計。
    size_t dispatches = 0; ///< この描画で記録された GPU カリングの Dispatch の数。
};

/// @brief 正射影のカメラの前に配置を並べ、一部を錐台の外へ置いた配置物を、偽の描画器で G-buffer へ描く土台。
/// @note 偽の描画器は間接描画に対応しているふりをするので、64 個以上のセットは GPU カリングの経路に入る (Dispatch は記録だけ)。
class InstanceCullStatsTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        m_device.m_supportIndirectDraw = true;
        // 配置の行を常駐バッファーへ部分転送できるようにする。できないと常駐バッファーが捨てられ、インスタンス描画にならない。
        m_device.m_supportStructuredRegions = true;
        m_camera.m_position = {0, 0, -10};
        m_camera.LookAt({0, 0, 0});
        m_camera.m_projection = r::ProjectionMode::Orthographic;
        m_camera.m_orthoHeight = 10;
        m_camera.m_aspect = 1;
        m_camera.m_near = 0.1f;
        m_camera.m_far = 100;
        m_settings.geometry.gpuInstancing = true;
        m_settings.geometry.drawMode = r::GeometryDrawMode::GPU_INDIRECT;
    }

    /// @brief 錐台の中に inside 個、錐台の外 (x = 1000) に outside 個の配置を持つ、LOD 1 段・部品 1 つの配置物を作る。
    /// @param[in] inside カメラに映る配置の数。
    /// @param[in] outside 錐台の外の配置の数。
    std::shared_ptr<r::RenderInputs> Scene(uint32_t inside, uint32_t outside)
    {
        auto data = std::make_shared<r::InstanceSetData>();
        for (uint32_t index = 0; index < inside + outside; ++index) {
            // 映る配置は画面の中央付近 (|x|, |y| < 4) に格子状に並べる。外の配置は x = 1000 の列に並べる。
            const bool visible = index < inside;
            const float x = visible ? static_cast<float>(index % 16) * 0.5f - 3.75f : 1000.0f;
            const float y = visible ? static_cast<float>((index / 16) % 16) * 0.5f - 3.75f : static_cast<float>(index % 16);
            data->placements.push_back({index + 1, {x, y, 0}, {0, 0, 0}, {1, 1, 1}, true});
        }
        r::RenderInstanceInput input;
        input.identity = {1, 1};
        input.localBoundsRadius = 0.2f;
        input.lodCount = 1;
        input.data = data;
        input.parts.push_back({QuadMesh(), 0});
        auto snapshot = std::make_shared<r::RenderInputs>();
        snapshot->sceneGeneration = 1;
        snapshot->snapshotSerial = 1;
        snapshot->EditView().instances.push_back(std::move(input));
        return snapshot;
    }

    /// @brief 配置物を G-buffer のパスで 1 回描き、統計を返す。資源フレームを進めてから描く。
    /// @param[in] scene 描画入力。
    /// @param[in] condition GPU の経路・Stats の要求・判定ビューの錐台の有無。
    DrawResult Draw(const std::shared_ptr<r::RenderInputs>& scene, const DrawCondition& condition)
    {
        m_resources.Lifetime().AdvanceFrame();
        m_settings.geometry.bulkInstanceGpuCulling = condition.gpu;
        r::RenderViewInputs context{{}, {m_device, m_resources, m_camera, m_settings, {}, UINT32_MAX}};
        context.viewResources = &m_viewResources;
        context.renderInputs = scene;
        context.width = 128;
        context.height = 128;
        context.isDeferred = true;
        context.frustumCullingEnabled = true;
        context.occlusionCullingEnabled = false;
        context.cullingStatsRequested = condition.statsRequested;
        // 実際のビューと同じく判定ビューを組み立てる。錐台を外す条件では、組み立てた後で外す (視錐台で落とさないビューの契約を確かめる)。
        context.cullingView = r::MakeRenderCullingView(m_camera, nullptr, 0.0f, 0.0f);
        if (!condition.frustum) {
            context.cullingView.frustum.reset();
        }
        DrawResult result;
        const size_t dispatchesBefore = m_device.m_dispatches;
        r::ExecuteInstanceGBuffer(r::GeometryDrawParts{r::PartReader{context}}, result.outputs);
        result.dispatches = m_device.m_dispatches - dispatchesBefore;
        return result;
    }

    testkit::ResourceTrackingRenderer m_device; ///< GPU を作らない描画器。
    r::ResourceManager m_resources{m_device}; ///< 偽の描画器の上の資源の管理器。
    r::RenderSettings m_settings; ///< 描画設定。GPU の間接描画の方式にする。
    r::RenderViewResources m_viewResources; ///< ビューごとの資源 (定数バッファの置き場)。
    r::Camera m_camera; ///< 原点を正面から見る正射影のカメラ。映る範囲は x, y とも -5..5。

    /// @brief 標準 PBR・アルファクリップ (G-buffer へ描ける標準の材質) を持つ、三角形 2 枚の四角形の部品を作る。
    r::RenderMeshItem QuadMesh()
    {
        std::array<r::Vertex, QUAD_VERTICES> vertices{};
        vertices[0].position = {-0.1f, -0.1f, 0};
        vertices[1].position = {-0.1f, 0.1f, 0};
        vertices[2].position = {0.1f, 0.1f, 0};
        vertices[3].position = {0.1f, -0.1f, 0};
        const std::array<uint32_t, QUAD_TRIANGLES * 3> indices{0, 1, 2, 0, 2, 3};
        r::RenderMeshItem mesh;
        mesh.EditGeometry().vertexBuffer = m_resources.Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
        mesh.EditGeometry().indexBuffer = m_resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
        mesh.EditGeometry().vertexCount = QUAD_VERTICES;
        mesh.EditGeometry().indexCount = static_cast<uint32_t>(indices.size());
        mesh.material.valid = true;
        mesh.material.shader = m_resources.Shaders().Load("InstanceCullStatsFixture.hlsl");
        mesh.material.capabilities.gbufferEquivalentShader = true;
        mesh.material.shaderCapabilities.vertex = r::ShaderVertexContract::STANDARD_SURFACE;
        mesh.material.shaderCapabilities.surface = r::ShaderSurfaceContract::STANDARD_PBR;
        mesh.material.shaderCapabilities.opacity = r::ShaderOpacityContract::ALPHA_CLIP;
        mesh.material.alphaCutoff = 0.5f;
        mesh.material.shaderCapabilities.variants = r::ShaderVariantSet::STANDARD_SURFACE;
        const float alpha = 1;
        std::memcpy(mesh.material.gbufferParams.data() + 12, &alpha, sizeof(alpha));
        return mesh;
    }
};
} // namespace

/// @brief シーンが消えたら通常配置・プレビューの常駐バッファだけを直ちに返す。編集側は再転送しない。
TEST_F(InstanceCullStatsTest, SceneReleaseDropsResidentAndPreviewWithoutEvictingEditScene)
{
    const auto edit = Scene(64, 0);
    const auto play = Scene(64, 0);
    const auto preview = Scene(64, 0);
    constexpr uint64_t PLAY_GENERATION = 2;
    play->sceneGeneration = PLAY_GENERATION;
    preview->sceneGeneration = PLAY_GENERATION;
    play->EditView().instances[0].identity[0] = PLAY_GENERATION;
    preview->EditView().instances[0].identity[0] = PLAY_GENERATION ^ (1ull << 63);
    ASSERT_GT(Draw(edit, {}).outputs.stats.instanceUploadBytes, 0u);
    ASSERT_GT(Draw(play, {}).outputs.stats.instanceUploadBytes, 0u);
    ASSERT_GT(Draw(preview, {}).outputs.stats.instanceUploadBytes, 0u);

    const auto before = m_device.m_structuredAlive;
    r::ReleaseInstanceSceneResources(m_resources, PLAY_GENERATION);
    EXPECT_EQ(m_device.m_structuredAlive + 2u, before);
    r::ReleaseInstanceSceneResources(m_resources, PLAY_GENERATION);
    EXPECT_EQ(m_device.m_structuredAlive + 2u, before);
    EXPECT_EQ(Draw(edit, {}).outputs.stats.instanceUploadBytes, 0u);
    EXPECT_GT(Draw(play, {}).outputs.stats.instanceUploadBytes, 0u);
    EXPECT_GT(Draw(preview, {}).outputs.stats.instanceUploadBytes, 0u);
}

/// @brief GPU で判定したセットは、Stats を要求すると、錐台の外の個体を CPU で同じ規則で数えて Frustum の欄に入れる。三角形数は見えた個数だけで数える。
TEST_F(InstanceCullStatsTest, StatsRequestCountsGpuCulledPlacementsOutsideTheFrustum)
{
    const auto scene = Scene(60, 40);

    const auto result = Draw(scene, {.gpu = true, .statsRequested = true});

    // GPU カリングの経路に入ったこと (Dispatch が記録された) を先に確かめる。
    ASSERT_GT(result.dispatches, 0u);
    const auto& outputs = result.outputs;
    EXPECT_EQ(outputs.stats.totalObjects, 100);
    EXPECT_EQ(outputs.stats.frustumCulled, 40);
    EXPECT_EQ(outputs.stats.gpuVisibilityEstimatedObjects, 100);
    EXPECT_EQ(outputs.stats.gpuVisibilityUnknownObjects, 0);
    EXPECT_EQ(outputs.stats.drawCalls, 1);
    EXPECT_EQ(outputs.stats.gpuDeterminedDrawCalls, 0);
    EXPECT_EQ(outputs.stats.triangleCount, 60 * QUAD_TRIANGLES);
    EXPECT_EQ(outputs.stats.vertexCount, 60 * QUAD_VERTICES);
}

/// @brief Stats を要求しないフレームは CPU で数え直さない (見積もった候補が 0)。候補は未確定のまま残り、間接描画の三角形数は足さない。
TEST_F(InstanceCullStatsTest, WithoutStatsRequestGpuSetsStayUnknownAndAreNotCountedOnCpu)
{
    const auto scene = Scene(60, 40);

    const auto result = Draw(scene, {.gpu = true, .statsRequested = false});

    ASSERT_GT(result.dispatches, 0u);
    const auto& outputs = result.outputs;
    EXPECT_EQ(outputs.stats.gpuVisibilityEstimatedObjects, 0);
    EXPECT_EQ(outputs.stats.totalObjects, 100);
    EXPECT_EQ(outputs.stats.frustumCulled, 0);
    EXPECT_EQ(outputs.stats.gpuVisibilityUnknownObjects, 100);
    EXPECT_EQ(outputs.stats.drawCalls, 1);
    EXPECT_EQ(outputs.stats.gpuDeterminedDrawCalls, 1);
    // 以前は配置の総数 (100) × 2 = 200 を足していた。個数を CPU が知らないので足さない。
    EXPECT_EQ(outputs.stats.triangleCount, 0);
    EXPECT_EQ(outputs.stats.vertexCount, 0);
}

/// @brief 512 個以上のセットは、境界階層の枝で錐台の外をまとめて数えても、1 個ずつ数えたときと同じ数になる。
TEST_F(InstanceCullStatsTest, LargeGpuSetsCountRejectedBranchesAtOnceWithTheSameResult)
{
    const auto scene = Scene(256, 400);

    const auto result = Draw(scene, {.gpu = true, .statsRequested = true});

    ASSERT_GT(result.dispatches, 0u);
    const auto& outputs = result.outputs;
    EXPECT_EQ(outputs.stats.totalObjects, 656);
    EXPECT_EQ(outputs.stats.frustumCulled, 400);
    EXPECT_EQ(outputs.stats.gpuVisibilityEstimatedObjects, 656);
    EXPECT_EQ(outputs.stats.triangleCount, 256 * QUAD_TRIANGLES);
    EXPECT_EQ(outputs.stats.vertexCount, 256 * QUAD_VERTICES);
}

/// @brief CPU で判定するセットの統計は、Stats の要求の有無で変わらない (CPU の選別がそのまま統計になる)。
TEST_F(InstanceCullStatsTest, CpuSelectedSetStatisticsDoNotDependOnStatsRequest)
{
    const auto scene = Scene(60, 40);

    for (const bool requested : {false, true}) {
        SCOPED_TRACE(requested);
        const auto result = Draw(scene, {.gpu = false, .statsRequested = requested});

        EXPECT_EQ(result.dispatches, 0u);
        const auto& outputs = result.outputs;
        EXPECT_EQ(outputs.stats.totalObjects, 100);
        EXPECT_EQ(outputs.stats.frustumCulled, 40);
        EXPECT_EQ(outputs.stats.gpuVisibilityEstimatedObjects, 0);
        EXPECT_EQ(outputs.stats.gpuVisibilityUnknownObjects, 0);
        EXPECT_EQ(outputs.stats.drawCalls, 1);
        EXPECT_EQ(outputs.stats.gpuDeterminedDrawCalls, 0);
        EXPECT_EQ(outputs.stats.triangleCount, 60 * QUAD_TRIANGLES);
        EXPECT_EQ(outputs.stats.vertexCount, 60 * QUAD_VERTICES);
    }
}

/// @brief LOD を混ぜる途中の配置は、物体としては 1 つ、描画としては 2 つの LOD で 1 回ずつ数える。CPU と GPU のどちらで選んでも同じ。
TEST_F(InstanceCullStatsTest, BlendedPlacementCountsAsOneObjectDrawnInTwoLods)
{
    constexpr int COUNT = 64;
    const auto scene = Scene(COUNT, 0);
    auto& input = scene->EditView().instances.front();
    // 配置の画面高は 0.04。境目 0.03 の 2 倍から混ぜるので、全配置が LOD 0 から LOD 1 へ混ざる途中になる。
    input.lodCount = 2;
    input.lodHeights = {0.03f, 0.0f, 0.0f, 0.0f};
    input.lodBlend = 2.0f;
    input.parts.push_back({QuadMesh(), 1});

    for (const bool gpu : {false, true}) {
        SCOPED_TRACE(gpu);
        const auto result = Draw(scene, {.gpu = gpu, .statsRequested = true});

        EXPECT_EQ(result.dispatches > 0u, gpu);
        const auto& stats = result.outputs.stats;
        EXPECT_EQ(stats.totalObjects, COUNT);
        EXPECT_EQ(stats.KnownVisibleObjects(), COUNT);
        EXPECT_EQ(stats.drawCalls, 2);
        EXPECT_EQ(stats.triangleCount, 2 * COUNT * QUAD_TRIANGLES);
        EXPECT_EQ(stats.vertexCount, 2 * COUNT * QUAD_VERTICES);
    }
}

/// @brief 判定ビューの錐台が無い (nullopt) ビューでは、視錐台カリングが有効でも配置を視錐台で落とさない (RenderCullingView の契約)。
TEST_F(InstanceCullStatsTest, MissingCullingFrustumDoesNotFrustumCullPlacements)
{
    const auto scene = Scene(60, 40);

    for (const bool gpu : {false, true}) {
        SCOPED_TRACE(gpu);
        const auto result = Draw(scene, {.gpu = gpu, .statsRequested = true, .frustum = false});

        const auto& outputs = result.outputs;
        EXPECT_EQ(outputs.stats.totalObjects, 100);
        EXPECT_EQ(outputs.stats.frustumCulled, 0);
        EXPECT_EQ(outputs.stats.triangleCount, 100 * QUAD_TRIANGLES);
    }
}

/// @brief 通常のメッシュの束 (InstanceBatcher) を GPU で視錐台の外を省く間接描画で出すときも、三角形数を束の候補の数で掛けない。
/// @note Stats を要求すると、束の境界球を GPU と同じ判定で数えた個数で数え、要求しないフレームは GPU-sized draws に数える (配置物と同じ規則)。
TEST_F(InstanceCullStatsTest, GpuStaticMeshBatchCountsTrianglesFromTheEstimate)
{
    const auto mesh = QuadMesh();
    const auto baseShader = m_resources.Shaders().Load("InstanceCullStatsBatch.hlsl");
    const auto instancedShader = m_resources.Shaders().Load("InstanceCullStatsBatch.Instanced.hlsl");
    constexpr uint32_t INSIDE = 60;
    constexpr uint32_t OUTSIDE = 40;

    for (const bool requested : {false, true}) {
        SCOPED_TRACE(requested);
        m_resources.Lifetime().AdvanceFrame();
        r::RenderViewInputs context{{}, {m_device, m_resources, m_camera, m_settings, {}, UINT32_MAX}};
        context.viewResources = &m_viewResources;
        context.width = 128;
        context.height = 128;
        context.frustumCullingEnabled = true;
        context.cullingStatsRequested = requested;
        context.cullingView = r::MakeRenderCullingView(m_camera, nullptr, 0.0f, 0.0f);
        ASSERT_TRUE(context.cullingView.frustum.has_value());
        const math::Frustum frustum = *context.cullingView.frustum;
        const r::GeometryDrawParts parts{r::PartReader{context}};

        // 同じメッシュ・同じシェーダーの描画を 100 個積む。60 個は画面の中央、40 個は錐台の外 (x = 1000) に置く。束が 64 個以上なので GPU の選別の経路に入る。
        r::RenderPassOutputs outputs;
        r::InstanceBatcher batcher(parts.visibility, outputs, baseShader, instancedShader, false, &frustum);
        r::DrawCall draw;
        draw.shader = baseShader;
        draw.vertexBuffer = mesh.Geometry().vertexBuffer;
        draw.indexBuffer = mesh.Geometry().indexBuffer;
        draw.vertexCount = QUAD_VERTICES;
        draw.indexCount = QUAD_TRIANGLES * 3;
        for (uint32_t index = 0; index < INSIDE + OUTSIDE; ++index) {
            const bool visible = index < INSIDE;
            const float x = visible ? static_cast<float>(index % 8) - 3.5f : 1000.0f;
            const float y = static_cast<float>(index / 8 % 8) - 3.5f;
            r::PerObjectCB object{};
            object.world = math::Matrix4::Identity();
            object.worldInvTranspose = math::Matrix4::Identity();
            batcher.Add(draw, object, {x, y, 0.0f, 0.2f});
        }
        batcher.Flush();

        // CPU で錐台の外を外してから束ねる経路 (stats.instancedBatches が増える) ではなく、GPU の選別の経路に入ったこと。
        EXPECT_EQ(outputs.stats.instancedBatches, 0);
        EXPECT_EQ(outputs.stats.drawCalls, 1);
        if (requested) {
            EXPECT_EQ(outputs.stats.gpuDeterminedDrawCalls, 0);
            EXPECT_EQ(outputs.stats.triangleCount, static_cast<int>(INSIDE) * QUAD_TRIANGLES);
            EXPECT_EQ(outputs.stats.vertexCount, static_cast<int>(INSIDE) * QUAD_VERTICES);
        } else {
            // 以前は束の候補の数 (100) × 2 = 200 を足していた。個数を CPU が知らないので足さない。
            EXPECT_EQ(outputs.stats.gpuDeterminedDrawCalls, 1);
            EXPECT_EQ(outputs.stats.triangleCount, 0);
            EXPECT_EQ(outputs.stats.vertexCount, 0);
        }
    }
}
} // namespace fbzz::tests
