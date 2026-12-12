/// @file    RayGraphDeclarations.hpp
/// @brief   レイトレーシングの各パイプラインが RenderGraph へ申告する外部資源 (TLAS・ヒット表・ライト表) の共通の宣言関数。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#pragma once
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/RayTracing/PathTracing/RayPathScene.hpp>
#include <Graphics/Features/RayTracing/Scene/RayEnvironment.hpp>
#include <Graphics/Features/RayTracing/Scene/RayTracingScene.hpp>
#include <Graphics/Features/RayTracing/Scene/SurfaceMaterialData.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <cstdint>
#include <optional>
#include <utility>

namespace fbzz::renderer {

/// @brief グラフの外から供給される資源の宣言の雛形を作る。
/// @return external、非 transient、エイリアス不可の宣言。
[[nodiscard]] inline RenderGraphResourceDesc MakeImportedDesc()
{
    RenderGraphResourceDesc desc;
    desc.external = true;
    desc.transient = false;
    desc.allowAliasing = false;
    return desc;
}

/// @brief 構造化バッファを、要素数と要素の大きさから容量を決めて申告する。
/// @param[in,out] pipeline 申告先。
/// @param[in] id 資源の ID。
/// @param[in] handle 申告するバッファ。
/// @param[in] count 要素数。
/// @param[in] stride 要素 1 つの大きさ [byte]。
inline void DeclareImportedRecords(RenderPipeline& pipeline, GraphStructuredBufferId id,
    ResourceHandle<StructuredBufferTag> handle, uint64_t count, uint64_t stride)
{
    auto desc = MakeImportedDesc();
    desc.byteSize = count * stride;
    desc.stride = static_cast<uint32_t>(stride);
    pipeline.DeclareStructuredBuffer(id, handle, desc);
}

/// @brief TLAS の申告に使う資源の ID の組。
struct RayGraphSceneNames {
    GraphAccelId tlas;                                ///< TLAS。
    GraphStructuredBufferId hitRecords;               ///< ヒット表。
    std::optional<GraphStructuredBufferId> materials; ///< 表面材質表。無ければ申告しない。
    GraphResourceSeries<BufferTag> readBuffers;       ///< 表の背後にある読み取り元バッファの並び。番号は RaySceneGpu::readBuffers の添字。
};

/// @brief TLAS・ヒット表・表面材質表と、表の背後にある読み取り元バッファをビューのグラフへ取り込む。
/// @note TLAS の構築が予約されていれば (このフレームで最初に取り込むビュー)、BLAS・TLAS の構築のパスも足す。
/// @note 構築のパスは names.tlas を AS_WRITE で書くので、TRACE_READ で読むパスより前に並ぶ。後のビューは構築済みの TLAS を読むだけ。
/// @param[in,out] pipeline 申告先。
/// @param[in,out] scene シーン単位の持ち主。構築の予約を消す。
/// @param[in] resources バッファの大きさを引く Manager。
/// @param[in] gpu 申告する GPU 公開結果。
/// @param[in] names 資源の ID。materials が無ければ表面材質表は申告しない。
/// @note 読み取り元テクスチャは呼び出し側ごとに宣言の形が違うので、ここでは申告しない。
inline void ImportRayScene(RenderPipeline& pipeline, RayTracingScene& scene, ResourceManager& resources,
    const RaySceneGpu& gpu, const RayGraphSceneNames& names)
{
    pipeline.DeclareAccelerationStructure(names.tlas, gpu.topLevel, MakeImportedDesc());
    DeclareImportedRecords(pipeline, names.hitRecords, gpu.hitRecords, gpu.instanceCount, sizeof(RayHitRecord));
    if (names.materials) {
        DeclareImportedRecords(pipeline, *names.materials, gpu.surfaceMaterials, gpu.instanceCount, sizeof(RaySurfaceRecord));
    }
    // 描画パスから直接見えない bindless 参照も、表と一緒にグラフへ取り込む。
    for (size_t i = 0; i < gpu.readBuffers.size(); ++i) {
        const auto* buffer = resources.Get(gpu.readBuffers[i]);
        auto desc = MakeImportedDesc();
        desc.byteSize = buffer ? buffer->GetSize() : 0;
        desc.stride = buffer ? buffer->GetStride() : 0;
        pipeline.DeclareBuffer(names.readBuffers.At(i), gpu.readBuffers[i], desc);
    }
    // このフレームでまだ構築していない AS があれば、構築のパスをこのビューのグラフに足す。
    scene.AddPendingBuilds(pipeline, resources, gpu, names.tlas);
}

/// @brief パストレーシングのライト表 (発光体・デルタライト・形状ライト・環境分布表) の資源の ID の組。
struct RayPathLightNames {
    GraphStructuredBufferId emitters;          ///< 発光体の表。
    GraphStructuredBufferId deltaLights;       ///< デルタライトの表。
    GraphStructuredBufferId shapes;            ///< 形状ライトの表。
    GraphStructuredBufferId environmentTable;  ///< 環境分布表。
};

/// @brief パス状態が持つライト表 4 つを申告する。
/// @tparam State pathScene・emitters・deltaLights・shapes・environmentDistribution・environmentTable を持つ状態。
/// @param[in,out] pipeline 申告先。
/// @param[in] state ライト表を持つ状態。
/// @param[in] names 資源の ID。
template<class State>
void DeclareRayPathLightBuffers(RenderPipeline& pipeline, const State& state, const RayPathLightNames& names)
{
    DeclareImportedRecords(pipeline, names.emitters, state.emitters, state.pathScene.emitters.size(), sizeof(RayPathEmitterRecord));
    DeclareImportedRecords(pipeline, names.deltaLights, state.deltaLights, state.pathScene.deltaLights.size(), sizeof(RayPathDeltaRecord));
    DeclareImportedRecords(pipeline, names.shapes, state.shapes, state.pathScene.shapes.size(), sizeof(RayPathShapeRecord));
    DeclareImportedRecords(pipeline, names.environmentTable, state.environmentTable,
        state.environmentDistribution.records.size(), sizeof(RayEnvironmentRecord));
}

/// @brief パス状態のライト表 (発光体・デルタライト・形状ライト) を、シーンの内容の版が変わったときだけ作り直す。
/// @tparam State pathScene・emitterRevision・emitters・deltaLights・shapes を持つ状態。
/// @param[in,out] resources 表を作る・返す Manager。
/// @param[in,out] state 作り直す先の状態。表が空のライトは空ハンドルのままにする。
template<class State>
void RefreshRayPathLightBuffers(ResourceManager& resources, State& state)
{
    // 版が同じで、必要な表がすべて生きているなら何もしない。
    if (state.emitterRevision == state.pathScene.contentRevision
        && (state.pathScene.emitters.empty() || resources.Get(state.emitters))
        && (state.pathScene.deltaLights.empty() || resources.Get(state.deltaLights))
        && (state.pathScene.shapes.empty() || resources.Get(state.shapes))) {
        return;
    }
    resources.Release(state.emitters);
    resources.Release(state.deltaLights);
    resources.Release(state.shapes);
    state.emitters = {};
    state.deltaLights = {};
    state.shapes = {};
    if (!state.pathScene.emitters.empty()) {
        state.emitters = resources.Buffers().CreateStructured(state.pathScene.emitters.data(),
            static_cast<uint32_t>(state.pathScene.emitters.size()), sizeof(RayPathEmitterRecord));
    }
    if (!state.pathScene.deltaLights.empty()) {
        state.deltaLights = resources.Buffers().CreateStructured(state.pathScene.deltaLights.data(),
            static_cast<uint32_t>(state.pathScene.deltaLights.size()), sizeof(RayPathDeltaRecord));
    }
    if (!state.pathScene.shapes.empty()) {
        state.shapes = resources.Buffers().CreateStructured(state.pathScene.shapes.data(),
            static_cast<uint32_t>(state.pathScene.shapes.size()), sizeof(RayPathShapeRecord));
    }
    state.emitterRevision = state.pathScene.contentRevision;
}

/// @brief 環境マップを重点サンプリングする分布表を、環境が変わったときだけ作り直す。環境が無ければ表と画像を空に戻す。
/// @tparam State environmentDistribution・environmentTable・environment を持つ状態。
/// @tparam Environment requested・pixels・rawTexture を持つ環境の入力。
/// @param[in,out] resources 表を作る・返す Manager。
/// @param[in] environment 環境の入力。requested が false なら環境なしとして扱う。
/// @param[in,out] state 更新する状態。失敗したときは分布表を差し替えない。
/// @return 準備できたら true。分布の構築または表の作成に失敗したら false。
template<class State, class Environment>
[[nodiscard]] bool RefreshRayEnvironmentTable(ResourceManager& resources, const Environment& environment, State& state)
{
    if (!environment.requested) {
        resources.Release(state.environmentTable);
        state.environmentTable = {};
        state.environment = {};
        state.environmentDistribution = {};
        return true;
    }
    if (state.environmentDistribution.contentVersion != environment.pixels->contentVersion
        || !resources.Get(state.environmentTable)) {
        RayEnvironmentDistribution distribution;
        if (!BuildRayEnvironmentDistribution(environment, distribution)) {
            return false;
        }
        const auto table = resources.Buffers().CreateStructured(distribution.records.data(),
            static_cast<uint32_t>(distribution.records.size()), sizeof(RayEnvironmentRecord));
        if (!resources.Get(table)) {
            return false;
        }
        resources.Release(state.environmentTable);
        state.environmentTable = table;
        state.environmentDistribution = std::move(distribution);
    }
    state.environment = environment.rawTexture;
    return true;
}

} // namespace fbzz::renderer
