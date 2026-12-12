/// @file    RayTracingSceneTests.cpp
/// @brief   シーン単位の持ち主 (RayTracingScene) の準備の回数・構築のパスの順と依存・加速構造の資源の扱いを、偽のデバイスで確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include <TestKit/TestKit.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include <Graphics/Features/RayTracing/Scene/RayTracingScene.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Features/RayTracing/RayGraphDeclarations.hpp>
#include "../../Fixtures/FakeRayTracingDevice.hpp"
#include <cstring>
#include <memory>
#include <string>

namespace fbzz::tests {
namespace {

using renderer::AccelerationStructureKind;

/// @brief ビューと同じ形で TLAS を取り込む資源の ID。
const renderer::RayGraphSceneNames SCENE_NAMES{renderer::resname::RAY_SCENE_TLAS, renderer::resname::RAY_HIT_RECORDS,
    renderer::resname::RAY_SURFACE_MATERIALS, renderer::resname::RAY_READ_BUFFERS};

class RayTracingSceneTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        // 三角形 1 つの頂点 (60 byte の標準頂点) とインデックス。偽のデバイスは中身の版 1 と bindless 添字を返す。
        const std::vector<uint8_t> vertices(3 * 60, 0);
        const uint32_t indices[] = {0, 1, 2};
        m_vertices = m_resources.Buffers().CreateVertex(vertices.data(), vertices.size(), 60);
        m_indices = m_resources.Buffers().CreateIndex(indices, 3);
    }

    /// @brief 三角形 1 つの物をレイヤー 0 に置いた描画入力を作る。ビューごとの抽出の代わりに、同じシーンから何度でも作れる。
    /// @return シーン世代 17 の描画入力。
    std::shared_ptr<renderer::RenderInputs> MakeInputs() const
    {
        auto inputs = std::make_shared<renderer::RenderInputs>();
        inputs->sceneGeneration = 17;
        renderer::RenderObject object;
        object.sourceIndex = 5;
        object.sourceGeneration = 2;
        object.firstItem = 0;
        object.itemCount = 1;
        object.world = math::Matrix4::Translate({1, 2, 3});
        renderer::RenderMeshItem item;
        auto& geometry = item.EditGeometry();
        geometry.objectIndex = 0;
        geometry.vertexBuffer = m_vertices;
        geometry.indexBuffer = m_indices;
        geometry.vertexContentVersion = 1;
        geometry.indexContentVersion = 1;
        geometry.vertexStride = 60;
        geometry.vertexCount = 3;
        geometry.indexCount = 3;
        item.material.valid = true;
        renderer::EditRayMaterial(item.material).capabilities = {true, renderer::RayOpacity::OPAQUE_SURFACE};
        inputs->geometry.EditObjects().push_back(object);
        inputs->items.push_back(item);
        return inputs;
    }

    /// @brief TLAS を取り込み、TRACE_READ で読む観測のパスを足したビューのグラフを実行する。
    /// @param[in,out] context 実行するビューの入力。
    /// @param[in] gpu 取り込む準備結果。
    /// @param[in] label 観測のパスが実行されたときに記録する印。
    /// @param[out] pipeline 実行したグラフ。計画の文字列と寿命を読む。
    void TraceView(renderer::RenderViewInputs& context, const renderer::RaySceneGpu& gpu, const std::string& label,
        renderer::RenderPipeline& pipeline)
    {
        auto& scene = m_resources.Lifetime().AcquireOwnedSystem<renderer::RayTracingScene>();
        pipeline.BeginBuild();
        renderer::ImportRayScene(pipeline, scene, m_resources, gpu, SCENE_NAMES);
        pipeline.AddRawPass("TraceObserver", [](renderer::PassBuilder& builder) {
            builder.Read(renderer::resname::RAY_SCENE_TLAS, renderer::PassBuilder::Purpose::TRACE_READ);
        }, [this, label] { m_log.events.push_back(label); }, false);
        renderer::RenderPassOutputs outputs;
        ASSERT_TRUE(pipeline.Execute(context, outputs));
    }

    FakeRayTracingLog m_log; ///< 偽のデバイスの記録。
    FakeRayTracingDevice m_device{m_log}; ///< 加速構造の作成と構築を記録する偽のデバイス。
    renderer::ResourceManager m_resources{m_device}; ///< 偽のデバイスの上の資源の管理器。
    renderer::RenderSettings m_settings; ///< ビューの設定 (既定)。
    renderer::Camera m_camera; ///< ビューのカメラ (既定)。
    renderer::ResourceHandle<renderer::BufferTag> m_vertices; ///< 三角形の頂点。
    renderer::ResourceHandle<renderer::BufferTag> m_indices; ///< 三角形のインデックス。
};

/// @brief 同じフレームの 2 つのビューは、同じレイヤー集合の対象集合と TLAS を 1 回だけ作って共有する。
TEST_F(RayTracingSceneTest, PreparesOncePerFrameAndLayerSetAcrossViews)
{
    auto& scene = m_resources.Lifetime().AcquireOwnedSystem<renderer::RayTracingScene>();
    const auto inputsA = MakeInputs();
    const auto inputsB = MakeInputs();
    renderer::RenderViewInputs viewA{{}, {m_device, m_resources, m_camera, m_settings, {}, ~0u}};
    renderer::RenderViewInputs viewB{{}, {m_device, m_resources, m_camera, m_settings, {}, ~0u}};
    viewA.experimentalFeaturesEnabled = viewB.experimentalFeaturesEnabled = true;
    viewA.frameStamp = viewB.frameStamp = 5;
    const renderer::RaySceneDevice deviceA{renderer::ViewCore{viewA}};
    const renderer::RaySceneDevice deviceB{renderer::ViewCore{viewB}};
    const renderer::RaySceneRequest request{1u, renderer::RaySceneRule::SOLID_DIELECTRICS};

    // 2 つ目のビューは集め直さない (同じ実体を返す)。
    const auto& collectedA = scene.FrameScene(deviceA, *inputsA, request);
    const auto& collectedB = scene.FrameScene(deviceB, *inputsB, request);
    EXPECT_EQ(&collectedA, &collectedB);
    ASSERT_EQ(collectedA.instances.size(), 1u);

    // TLAS と表も 1 回だけ用意する。BLAS 1 つと TLAS 1 つを作り、構築はまだ予約だけ。
    const auto gpuA = scene.FrameGpu(deviceA, *inputsA, request);
    const auto gpuB = scene.FrameGpu(deviceB, *inputsB, request);
    ASSERT_TRUE(gpuA.ready);
    EXPECT_EQ(gpuA.topLevel, gpuB.topLevel);
    EXPECT_EQ(gpuA.hitRecords, gpuB.hitRecords);
    EXPECT_EQ(m_log.CreatedCount(AccelerationStructureKind::BOTTOM_LEVEL), 1u);
    EXPECT_EQ(m_log.CreatedCount(AccelerationStructureKind::TOP_LEVEL), 1u);
    EXPECT_TRUE(m_log.events.empty());

    // 別のレイヤー集合は別の TLAS。形状は同じなので BLAS は共有する。
    const auto wider = scene.FrameGpu(deviceA, *inputsA, {3u, renderer::RaySceneRule::SOLID_DIELECTRICS});
    ASSERT_TRUE(wider.ready);
    EXPECT_NE(wider.topLevel, gpuA.topLevel);
    EXPECT_EQ(m_log.CreatedCount(AccelerationStructureKind::BOTTOM_LEVEL), 1u);
    EXPECT_EQ(m_log.CreatedCount(AccelerationStructureKind::TOP_LEVEL), 2u);

    // 同じレイヤー集合でも集める規則が違えば別の TLAS を持ち、先の TLAS を退役させない。
    const auto opaqueOnly = scene.FrameGpu(deviceA, *inputsA, {1u, renderer::RaySceneRule::OPAQUE_SURFACES});
    ASSERT_TRUE(opaqueOnly.ready);
    EXPECT_NE(opaqueOnly.topLevel, gpuA.topLevel);
    EXPECT_NE(m_resources.Get(gpuA.topLevel), nullptr);

    // 次のフレームは集め直すが、内容が同じなら TLAS と表を使い回し、新しい AS を作らない。
    viewA.frameStamp = 6;
    const renderer::RaySceneDevice nextFrame{renderer::ViewCore{viewA}};
    const auto next = scene.FrameGpu(nextFrame, *inputsA, request);
    EXPECT_EQ(next.topLevel, gpuA.topLevel);
    EXPECT_EQ(next.hitRecords, gpuA.hitRecords);
    EXPECT_EQ(m_log.CreatedCount(AccelerationStructureKind::TOP_LEVEL), 3u);
    scene.ReleaseResources(m_resources);
}

/// @brief 構築のパスは TLAS を TRACE_READ で読むパスより前に並び、最初に取り込むビューのグラフにだけ入る。AS はヒープへ置かず、他の資源と領域を共有しない。
TEST_F(RayTracingSceneTest, BuildPassesPrecedeTraceReadOnceAndAccelerationStructuresAreNotAliased)
{
    auto& scene = m_resources.Lifetime().AcquireOwnedSystem<renderer::RayTracingScene>();
    const auto inputs = MakeInputs();
    renderer::RenderViewInputs viewA{{}, {m_device, m_resources, m_camera, m_settings, {}, ~0u}};
    renderer::RenderViewInputs viewB{{}, {m_device, m_resources, m_camera, m_settings, {}, ~0u}};
    viewA.experimentalFeaturesEnabled = viewB.experimentalFeaturesEnabled = true;
    viewA.frameStamp = viewB.frameStamp = 5;
    const renderer::RaySceneRequest request{1u, renderer::RaySceneRule::SOLID_DIELECTRICS};
    const auto gpu = scene.FrameGpu(renderer::RaySceneDevice{renderer::ViewCore{viewA}}, *inputs, request);
    ASSERT_TRUE(gpu.ready);

    // 最初のビュー: BLAS の構築 → TLAS の構築 → TLAS を読むパスの順に実行する。
    renderer::RenderPipeline first;
    TraceView(viewA, gpu, "trace:A", first);
    const std::vector<std::string> firstEvents{"build:BLAS", "build:TLAS", "trace:A"};
    EXPECT_EQ(m_log.events, firstEvents);
    const auto& firstPlan = first.LastPlanDescription();
    EXPECT_NE(firstPlan.find("BuildRayBLAS0"), std::string::npos);
    EXPECT_NE(firstPlan.find("BuildRaySceneTLAS"), std::string::npos);
    EXPECT_LT(firstPlan.find("BuildRayBLAS0"), firstPlan.find("BuildRaySceneTLAS"));
    EXPECT_LT(firstPlan.find("BuildRaySceneTLAS"), firstPlan.find("TraceObserver"));
    // 加速構造はヒープへ置かず (heapIndex -1)、領域を共有せず、エイリアスを許さない。
    size_t accelerationLifetimes = 0;
    for (const auto& lifetime : first.LastReport().lifetimes) {
        if (lifetime.desc.kind != renderer::RenderGraphResourceKind::AccelerationStructure) {
            continue;
        }
        ++accelerationLifetimes;
        EXPECT_EQ(lifetime.heapIndex, -1) << lifetime.name;
        EXPECT_FALSE(lifetime.sharesMemory) << lifetime.name;
        EXPECT_FALSE(lifetime.desc.allowAliasing) << lifetime.name;
    }
    EXPECT_EQ(accelerationLifetimes, 2u);

    // 同じフレームの 2 つ目のビューは構築済みの TLAS を読むだけ。構築のパスは足さない。
    const auto sameGpu = scene.FrameGpu(renderer::RaySceneDevice{renderer::ViewCore{viewB}}, *inputs, request);
    renderer::RenderPipeline second;
    TraceView(viewB, sameGpu, "trace:B", second);
    EXPECT_EQ(m_log.EventCount("build:BLAS"), 1u);
    EXPECT_EQ(m_log.EventCount("build:TLAS"), 1u);
    EXPECT_EQ(m_log.events.back(), "trace:B");
    EXPECT_EQ(second.LastPlanDescription().find("BuildRay"), std::string::npos);
    scene.ReleaseResources(m_resources);
}

/// @brief 構築が拒まれた AS は未構築のまま残り、次のフレームの準備が作り直して構築を予約し直す。
TEST_F(RayTracingSceneTest, RejectedBuildIsRecreatedByTheNextFramePreparation)
{
    auto& scene = m_resources.Lifetime().AcquireOwnedSystem<renderer::RayTracingScene>();
    const auto inputs = MakeInputs();
    renderer::RenderViewInputs view{{}, {m_device, m_resources, m_camera, m_settings, {}, ~0u}};
    view.experimentalFeaturesEnabled = true;
    view.frameStamp = 5;
    const renderer::RaySceneRequest request{1u, renderer::RaySceneRule::SOLID_DIELECTRICS};
    const auto rejected = scene.FrameGpu(renderer::RaySceneDevice{renderer::ViewCore{view}}, *inputs, request);
    m_log.rejectBuilds = true;
    renderer::RenderPipeline first;
    TraceView(view, rejected, "trace:rejected", first);
    EXPECT_FALSE(m_resources.Get(rejected.topLevel)->IsBuilt());

    m_log.rejectBuilds = false;
    view.frameStamp = 6;
    const auto rebuilt = scene.FrameGpu(renderer::RaySceneDevice{renderer::ViewCore{view}}, *inputs, request);
    ASSERT_TRUE(rebuilt.ready);
    EXPECT_NE(rebuilt.topLevel, rejected.topLevel);
    EXPECT_EQ(rebuilt.builtBottomLevels, 1u);
    EXPECT_TRUE(rebuilt.builtTopLevel);
    renderer::RenderPipeline second;
    TraceView(view, rebuilt, "trace:rebuilt", second);
    EXPECT_TRUE(m_resources.Get(rebuilt.topLevel)->IsBuilt());
    scene.ReleaseResources(m_resources);
}

/// @brief 作る BLAS・TLAS の入力とヒット表の中身は、対象集合の形状・インスタンスと同じ (RT-1 の前と同じ組み立て方)。
TEST_F(RayTracingSceneTest, AccelerationInputsAndHitTableMatchTheCollectedScene)
{
    auto& scene = m_resources.Lifetime().AcquireOwnedSystem<renderer::RayTracingScene>();
    const auto inputs = MakeInputs();
    renderer::RenderViewInputs view{{}, {m_device, m_resources, m_camera, m_settings, {}, ~0u}};
    view.experimentalFeaturesEnabled = true;
    view.frameStamp = 5;
    const renderer::RaySceneDevice device{renderer::ViewCore{view}};
    const renderer::RaySceneRequest request{1u, renderer::RaySceneRule::SOLID_DIELECTRICS};
    const auto& collected = scene.FrameScene(device, *inputs, request);
    const auto gpu = scene.FrameGpu(device, *inputs, request);
    ASSERT_TRUE(gpu.ready);
    ASSERT_EQ(m_log.creates.size(), 2u);

    // BLAS の入力は形状の三角形入力そのもの。
    const auto& bottom = m_log.creates[0];
    ASSERT_EQ(bottom.kind, AccelerationStructureKind::BOTTOM_LEVEL);
    ASSERT_EQ(bottom.desc.geometries.size(), 1u);
    const auto& triangles = bottom.desc.geometries[0];
    const auto& expected = collected.geometries[0].triangles;
    EXPECT_EQ(triangles.vertices, expected.vertices);
    EXPECT_EQ(triangles.indices, expected.indices);
    EXPECT_EQ(triangles.vertexCount, 3u);
    EXPECT_EQ(triangles.indexCount, 3u);
    EXPECT_EQ(triangles.opaque, expected.opaque);

    // TLAS のインスタンスは BLAS・変換・密な ID・用途 mask・両面の区分を写す。
    const auto& top = m_log.creates[1];
    ASSERT_EQ(top.kind, AccelerationStructureKind::TOP_LEVEL);
    ASSERT_EQ(top.desc.instances.size(), 1u);
    const auto& instance = top.desc.instances[0];
    const auto& source = collected.instances[0];
    EXPECT_EQ(instance.bottomLevel, gpu.bottomLevels[0].handle);
    EXPECT_EQ(instance.instanceId, source.denseInstanceId);
    EXPECT_EQ(instance.mask, source.mask);
    EXPECT_EQ(instance.doubleSided, source.doubleSided);
    EXPECT_EQ(std::memcmp(&instance.transform, &source.world, sizeof(source.world)), 0);

    // ヒット表は頂点・インデックスの bindless 添字と描画範囲、物の完全 ID を持つ。
    const auto* table = static_cast<const FakeRayStructuredBuffer*>(m_resources.Get(gpu.hitRecords));
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->Bytes().size(), sizeof(renderer::RayHitRecord));
    renderer::RayHitRecord record;
    std::memcpy(&record, table->Bytes().data(), sizeof(record));
    EXPECT_EQ(record.vertexSrv, m_resources.Get(m_vertices)->GetBindlessSrvIndex());
    EXPECT_EQ(record.indexSrv, m_resources.Get(m_indices)->GetBindlessSrvIndex());
    EXPECT_EQ(record.vertexStride, 60u);
    EXPECT_EQ(record.indexCount, 3u);
    EXPECT_EQ(record.vertexCount, 3u);
    EXPECT_EQ(record.objectIndex, 5u);
    EXPECT_EQ(record.objectGeneration, 2u);
    EXPECT_EQ(record.sceneGenerationLow, 17u);
    EXPECT_EQ(record.sceneGenerationHigh, 0u);
    EXPECT_EQ(gpu.readBuffers.size(), 2u);
    scene.ReleaseResources(m_resources);
}

} // namespace
} // namespace fbzz::tests
