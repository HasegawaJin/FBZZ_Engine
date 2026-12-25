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
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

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

    /// @brief 配置物 1 セットを CPU で選別して描き、描画命令が指した可視の配置スロットを、描いた順で返す。
    /// @param[in] scene 部品 1 つ・LOD 1 段の配置物を 1 セットだけ持つ描画入力。
    /// @pre 可視 ID のバッファーが作られる前に、m_device.m_captureStructuredBytes を true にしてある。
    std::vector<uint32_t> DrawnSlots(const std::shared_ptr<r::RenderInputs>& scene)
    {
        std::vector<r::DrawCall> draws;
        m_device.m_drawCalls = &draws;
        (void)Draw(scene, {.gpu = false});
        m_device.m_drawCalls = nullptr;
        if (draws.size() != 1u) {
            ADD_FAILURE() << "draw calls: " << draws.size();
            return {};
        }
        const auto& draw = draws.front();
        const auto ids = std::find_if(draw.vsBuffers.begin(), draw.vsBuffers.end(), [](const auto& handle) { return handle.IsValid(); });
        const auto* buffer = ids != draw.vsBuffers.end() ? m_resources.Get(*ids) : nullptr;
        if (!buffer || !m_device.m_structuredBytes.contains(buffer)) {
            ADD_FAILURE() << "visible instance ids were not captured";
            return {};
        }
        std::vector<uint32_t> slots(draw.instanceCount);
        std::memcpy(slots.data(), m_device.m_structuredBytes.at(buffer).data(), slots.size() * sizeof(uint32_t));
        return slots;
    }

    /// @brief 配置物の速度だけを 1 回描き、送られた描画命令を返す。資源フレームを進めてから描く。
    /// @param[in] scene 描画入力。
    /// @param[in] time 風の時刻 [s]。前の呼び出しの時刻との差が、1 フレームの長さになる。
    /// @param[in] gpu 配置物の GPU カリングを使える設定にするか。
    std::vector<r::DrawCall> VelocityDraws(const std::shared_ptr<r::RenderInputs>& scene, float time, bool gpu)
    {
        m_resources.Lifetime().AdvanceFrame();
        m_settings.geometry.bulkInstanceGpuCulling = gpu;
        r::RenderViewInputs context{{}, {m_device, m_resources, m_camera, m_settings, {}, UINT32_MAX}};
        context.viewResources = &m_viewResources;
        context.renderInputs = scene;
        context.width = 128;
        context.height = 128;
        context.isDeferred = true;
        context.frustumCullingEnabled = true;
        context.time = time;
        context.cullingView = r::MakeRenderCullingView(m_camera, nullptr, 0.0f, 0.0f);
        std::vector<r::DrawCall> draws;
        r::RenderPassOutputs outputs;
        m_device.m_drawCalls = &draws;
        r::ExecuteInstanceVelocity(r::GeometryDrawParts{r::PartReader{context}}, outputs);
        m_device.m_drawCalls = nullptr;
        return draws;
    }

    /// @brief 幹 (部品 0) と葉 (部品 1) を持つ配置物を、画面の中央付近に 64 個置く。
    /// @param[in] identity 配置元の番号。ほかの配置物と重ねない。
    /// @param[in] windStrength 葉の揺れの強さ [m]。
    /// @param[in] scale 配置の拡大率。
    std::shared_ptr<r::RenderInputs> Trees(uint64_t identity, float windStrength, float scale = 1.0f)
    {
        const auto scene = Scene(64, 0);
        auto& input = scene->EditView().instances.front();
        input.identity = {1, identity};
        auto data = std::make_shared<r::InstanceSetData>(*input.data);
        for (auto& placement : data->placements) {
            placement.scale = {scale, scale, scale};
        }
        input.data = data;
        input.parts.push_back({QuadMesh(), 0});
        const float wind[]{windStrength, 1.0f};
        std::memcpy(input.parts[1].mesh.material.gbufferParams.data() + 68, wind, sizeof(wind));
        return scene;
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

/// @brief CPU の選別は、有効で錐台と交わる配置だけを、スロットの昇順で 1 回ずつ描く。配置の数と、調べる順番 (全走査・植生の区画) によらない。
/// @note 配置 1 つを動かす部分更新の後も、動いた後の位置で判定する。
TEST_F(InstanceCullStatsTest, CpuSelectionDrawsEachIntersectingPlacementOnceInSlotOrder)
{
    m_device.m_captureStructuredBytes = true;
    constexpr float RADIUS = 0.2f;
    const auto frustum = r::MakeRenderCullingView(m_camera, nullptr, 0.0f, 0.0f).frustum;
    ASSERT_TRUE(frustum.has_value());
    uint64_t identity = 1;
    // 100 個は 1 回にまとめて判定する 64 個の組に満たない端数を、600 個は多数の可視 ID を番号順に戻す経路を通す。
    for (const uint32_t count : {100u, 600u}) {
        for (const bool vegetation : {false, true}) {
            SCOPED_TRACE(count);
            SCOPED_TRACE(vegetation);
            // 錐台 (|x|, |y| < 5) の内側・境目・外側へ散らばるように置き、7 個おきに無効にする。
            auto data = std::make_shared<r::InstanceSetData>();
            for (uint32_t index = 0; index < count; ++index) {
                const float x = static_cast<float>(index * 37 % 101) * 0.16f - 8.0f;
                const float y = static_cast<float>(index * 53 % 97) * 0.16f - 8.0f;
                data->placements.push_back({index + 1, {x, y, 0}, {0, 0, 0}, {1, 1, 1}, index % 7 != 0});
            }
            const auto expected = [&](const r::InstanceSetData& set) {
                std::vector<uint32_t> slots;
                for (uint32_t slot = 0; slot < set.placements.size(); ++slot) {
                    const auto& placement = set.placements[slot];
                    if (placement.active && frustum->IntersectsSphere(placement.position, RADIUS)) {
                        slots.push_back(slot);
                    }
                }
                return slots;
            };
            const auto scene = Scene(1, 0);
            auto& input = scene->EditView().instances.front();
            input.identity = {identity++, 7};
            input.localBoundsRadius = RADIUS;
            input.vegetationBudget.enabled = vegetation;
            input.data = data;

            const auto visible = expected(*data);
            ASSERT_GT(visible.size(), 10u);
            ASSERT_LT(visible.size(), static_cast<size_t>(count));
            EXPECT_EQ(DrawnSlots(scene), visible);

            // 見えていた配置の 1 つを、錐台の外へ動かす。
            auto moved = std::make_shared<r::InstanceSetData>(*data);
            moved->parentRevision = data->revision;
            moved->revision = data->revision + 1;
            moved->placements[visible[3]].position.x = 1000.0f;
            moved->dirtySlots = {visible[3]};
            input.data = moved;

            EXPECT_EQ(DrawnSlots(scene), expected(*moved));
        }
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

/// @brief 動いていない配置物の速度は、葉の部品だけを描く。幹の部品の動きはカメラの動きだけなので、読む側が深度から求める。動いた配置物は、全部品を描く。
TEST_F(InstanceCullStatsTest, VelocityOfStillPlacementsDrawsOnlyTheLeafParts)
{
    constexpr float FRAME = 1.0f / 60.0f;
    float time = 0.0f;
    for (const bool gpu : {false, true}) {
        SCOPED_TRACE(gpu);
        // 正射影の高さ 10 m を 128 px で描くので、1 m は 12.8 px。強さ 0.05 m の葉は、1/60 秒で最大 0.03 px 動く。
        const auto scene = Trees(gpu ? 3u : 2u, 0.05f);
        auto& input = scene->EditView().instances.front();
        VelocityDraws(scene, time, gpu);
        // 風の時刻が進まなければ、葉も動かない。
        EXPECT_TRUE(VelocityDraws(scene, time, gpu).empty());

        time += FRAME;
        const auto still = VelocityDraws(scene, time, gpu);
        ASSERT_EQ(still.size(), 1u);
        EXPECT_EQ(still[0].vertexBuffer, input.parts[1].mesh.Geometry().vertexBuffer);

        input.world.m[0][3] += 0.1f;
        time += FRAME;
        EXPECT_EQ(VelocityDraws(scene, time, gpu).size(), 2u);
        time += FRAME;
        EXPECT_EQ(VelocityDraws(scene, time, gpu).size(), 1u);
    }
}

/// @brief 揺れが画面で分からないほど小さい配置物は、葉の速度も描かない。配置の拡大率と、透視投影での遠さも数える。
TEST_F(InstanceCullStatsTest, VelocitySkipsLeavesThatMoveLessThanTheReaderCanTell)
{
    constexpr float FRAME = 1.0f / 60.0f;
    constexpr float STRENGTH = 0.05f;
    const auto visible = Trees(2, STRENGTH);
    const auto faint = Trees(3, 0.01f);
    const auto enlarged = Trees(4, 0.01f, 4.0f);
    float time = 0.0f;
    const auto drawCount = [&](const std::shared_ptr<r::RenderInputs>& scene, bool gpu) {
        time += FRAME;
        return VelocityDraws(scene, time, gpu).size();
    };
    for (const auto& scene : {visible, faint, enlarged}) {
        VelocityDraws(scene, time, false);
    }

    for (const bool gpu : {false, true}) {
        SCOPED_TRACE(gpu);
        EXPECT_EQ(drawCount(visible, gpu), 1u);
        // 強さ 0.01 m の葉は 0.006 px しか動かない。4 倍に拡大すると 0.024 px 動く。
        EXPECT_EQ(drawCount(faint, gpu), 0u);
        EXPECT_EQ(drawCount(enlarged, gpu), 1u);
        // 動いた配置物は、揺れがどれだけ小さくても全部品を描く。
        faint->EditView().instances.front().world.m[0][3] += 0.1f;
        EXPECT_EQ(drawCount(faint, gpu), 2u);
    }

    // 透視投影では、同じ揺れも遠いほど小さく見える。動きが 0.02 px になる距離の、半分と 2 倍から見る。
    m_camera.m_projection = r::ProjectionMode::Perspective;
    const float pixelsPerMeter = std::abs(m_camera.GetProjectionMatrix().m[1][1]) * 64.0f;
    const float limit = STRENGTH * 2.858f * FRAME * pixelsPerMeter / 0.02f;
    for (const bool gpu : {false, true}) {
        SCOPED_TRACE(gpu);
        m_camera.m_position = {0, 0, -0.5f * limit};
        EXPECT_EQ(drawCount(visible, gpu), 1u);
        m_camera.m_position = {0, 0, -2.0f * limit};
        EXPECT_EQ(drawCount(visible, gpu), 0u);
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
