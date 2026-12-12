/// @file    RayTracingScene.cpp
/// @brief   シーン単位の加速構造と表の、フレームごとの準備・版付きの再利用・構築のパスの予約。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include <Graphics/Features/RayTracing/Scene/RayTracingScene.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include "../Passes/RayAccelerationBuildPasses.hpp"
#include <algorithm>

namespace fbzz::renderer {
namespace {

template<typename Tag>
void AppendReadResource(std::vector<ResourceHandle<Tag>>& reads, ResourceHandle<Tag> handle)
{
    const bool alreadyRegistered = std::any_of(reads.begin(), reads.end(), [handle](ResourceHandle<Tag> registered) {
        return registered == handle;
    });
    if (!alreadyRegistered) {
        reads.push_back(handle);
    }
}

bool SameInstances(const std::vector<RayInstance>& left, const std::vector<RayInstance>& right)
{
    if (left.size() != right.size()) {
        return false;
    }
    for (size_t i = 0; i < left.size(); ++i) {
        const auto& a = left[i];
        const auto& b = right[i];
        if (a.bottomLevel != b.bottomLevel || a.instanceId != b.instanceId || a.mask != b.mask
            || a.doubleSided != b.doubleSided || a.frontCounterClockwise != b.frontCounterClockwise) {
            return false;
        }
        for (uint32_t row = 0; row < 4; ++row) {
            for (uint32_t col = 0; col < 4; ++col) {
                if (a.transform.m[row][col] != b.transform.m[row][col]) {
                    return false;
                }
            }
        }
    }
    return true;
}

/// @brief グラフの外で作った資源 (構築の入力のバッファ・AS) を取り込むときの宣言の雛形。
/// @return external、非 transient、エイリアス不可の宣言。AS は他の資源と領域を共有させない。
RenderGraphResourceDesc ImportedDescription()
{
    RenderGraphResourceDesc desc;
    desc.external = true;
    desc.transient = false;
    desc.allowAliasing = false;
    return desc;
}

/// @param[in] buffer 構築の入力のバッファ。
/// @return バッファの大きさと要素の間隔を写した取り込みの宣言。
RenderGraphResourceDesc BufferDescription(const IBuffer& buffer)
{
    auto desc = ImportedDescription();
    desc.kind = RenderGraphResourceKind::Buffer;
    desc.byteSize = buffer.GetSize();
    desc.stride = buffer.GetStride();
    return desc;
}

/// 形状 1 つのキーと三角形入力が食い違っていないかを確かめる。
/// @param[in] geometry 抽出済みの形状。
/// @return キーと三角形入力が全項目で一致すれば true。
bool IsGeometryKeyConsistent(const RaySceneGeometry& geometry)
{
    const auto& key = geometry.key;
    const auto& triangles = geometry.triangles;
    return triangles.vertices == key.vertices && triangles.indices == key.indices
        && triangles.firstVertex == key.firstVertex && triangles.vertexCount == key.vertexCount
        && triangles.positionOffset == key.positionOffset && triangles.firstIndex == key.firstIndex
        && triangles.indexCount == key.indexCount && triangles.opaque == key.opaque;
}

/// 形状の頂点・インデックスバッファが、キーの版と一致し、シェーダーから読める状態かを確かめる。
/// @param[in] resources バッファを引く資源管理。
/// @param[in] key 形状のキー。
/// @return すべて満たせば true。
bool AreGeometryBuffersReadable(ResourceManager& resources, const RayGeometryKey& key)
{
    auto* vertices = resources.Get(key.vertices);
    auto* indices = resources.Get(key.indices);
    // サイズと頂点形式を確認してから、シェーダー用のディスクリプターを取得する。
    const bool validVertexBuffer = vertices && vertices->GetContentVersion() == key.vertexContentVersion
        && vertices->GetStride() == key.vertexStride && vertices->GetSize() <= UINT32_MAX;
    if (!validVertexBuffer || (indices && indices->GetSize() > UINT32_MAX)) {
        return false;
    }
    if (vertices->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
        return false;
    }
    if (key.indexCount && (!indices || indices->GetContentVersion() != key.indexContentVersion
        || indices->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX)) {
        return false;
    }
    return true;
}

/// インスタンス 1 つ分のヒット表レコードを組み立てる。
/// @param[in] resources バッファの bindless 添字を引く資源管理。
/// @param[in] key インスタンスが参照する形状のキー。
/// @param[in] instance 対象のインスタンス。
/// @return GPU のヒット表へ書くレコード。
RayHitRecord MakeHitRecord(ResourceManager& resources, const RayGeometryKey& key, const RaySceneInstance& instance)
{
    RayHitRecord record;
    record.vertexSrv = resources.Get(key.vertices)->GetBindlessSrvIndex();
    if (key.indexCount) {
        record.indexSrv = resources.Get(key.indices)->GetBindlessSrvIndex();
    }
    record.vertexStride = key.vertexStride;
    record.positionOffset = key.positionOffset;
    record.firstVertex = key.firstVertex;
    record.firstIndex = key.firstIndex;
    record.indexCount = key.indexCount;
    record.vertexCount = key.vertexCount;
    record.objectIndex = instance.objectId.index;
    record.objectGeneration = instance.objectId.generation;
    record.sceneGenerationLow = static_cast<uint32_t>(instance.objectId.sceneGeneration);
    record.sceneGenerationHigh = static_cast<uint32_t>(instance.objectId.sceneGeneration >> 32);
    return record;
}

/// 材質が使うテクスチャの bindless 添字を表面レコードへ書き、読み取り資源として登録する。
/// @param[in] resources テクスチャを引く資源管理。
/// @param[in] instance 対象のインスタンス。
/// @param[in,out] surface 添字を書き込む表面レコード。
/// @param[in,out] readTextures 読み取り資源の登録先。
/// @return 全テクスチャが有効なら true。1 つでも古い・未割り当てなら false。
bool ResolveSurfaceTextures(ResourceManager& resources, const RaySceneInstance& instance,
    RaySurfaceRecord& surface, std::vector<ResourceHandle<TextureTag>>& readTextures)
{
    for (uint32_t slot = 0; slot < instance.surface.textures.size(); ++slot) {
        if ((surface.textureMask & (1u << slot)) == 0) {
            continue;
        }
        const auto& binding = instance.surface.textures[slot];
        const auto* texture = resources.Get(binding.texture);
        if (!texture || !texture->IsRayMaterialTexture() || binding.contentVersion == 0
            || texture->GetContentVersion() != binding.contentVersion
            || texture->GetBindlessIndex() == INVALID_BINDLESS_INDEX) {
            return false;
        }
        surface.textureSrv[slot] = texture->GetBindlessIndex();
        AppendReadResource(readTextures, binding.texture);
    }
    return true;
}

/// 構造化バッファの表が、有効な bindless 添字を持って生きているかを確かめる。
/// @param[in] resources 表を引く資源管理。
/// @param[in] handle 確かめる表。
/// @return 生きていて添字が有効なら true。
bool IsTableReady(ResourceManager& resources, ResourceHandle<StructuredBufferTag> handle)
{
    const auto* table = resources.Get(handle);
    return table && table->GetBindlessIndex() != INVALID_BINDLESS_INDEX;
}

/// @param[in] use しばらく使われていないかを確かめる最後の使用フレーム。
/// @param[in] frameStamp 今回のフレーム番号。
/// @return 2 フレームより長く使われていなければ true。交互に描くビューの分は残す。
bool IsExpired(uint64_t use, uint64_t frameStamp)
{
    return frameStamp > use && frameStamp - use > 2;
}

} // namespace

RaySceneBuildOptions MakeRaySceneBuildOptions(uint32_t layerMask, RaySceneRule rule)
{
    // 規則ごとに、中実誘電体を集めるかと Hybrid の候補規則を使うかを決める。
    RaySceneBuildOptions options;
    options.layerMask = layerMask;
    options.allowSolidDielectrics = rule != RaySceneRule::OPAQUE_SURFACES;
    options.hybridCandidatePolicy = rule == RaySceneRule::HYBRID_CANDIDATES;
    return options;
}

/// Prepare の 1 回分が共有する作業状態。段階ごとの関数へ値を渡すためにまとめる。
struct RayTracingScene::PrepareState {
    const RayScene& scene; ///< 抽出済みの対象集合。
    ResourceManager& resources; ///< 資源の管理器。
    RaySceneUse use; ///< TLAS・表の用途。
    uint64_t frameStamp = 0; ///< 今回の描画フレーム番号。
    RaySceneGpu result; ///< 公開する GPU 結果。
    std::vector<RayGeometryKey> createdGeometry; ///< 今回新規に作った BLAS のキー。
    bool createdTopLevel = false; ///< 今回 TLAS を新規作成したか。
    bool createdHitRecords = false; ///< 今回ヒット表を新規作成したか。
    bool createdSurfaceMaterials = false; ///< 今回材質表を新規作成したか。
    std::vector<RayInstance> instances; ///< TLAS へ渡すインスタンス。
    std::vector<RayHitRecord> records; ///< ヒット表の内容。
    std::vector<RaySurfaceRecord> surfaces; ///< 材質表の内容。
    SceneEntry* existing = nullptr; ///< 同じシーン・レイヤー・規則・用途の既存エントリ。無ければ nullptr。
    bool reuseTopLevel = false; ///< 既存の TLAS を再利用するか。
    bool reuseHitRecords = false; ///< 既存のヒット表を再利用するか。
    bool reuseSurfaceMaterials = false; ///< 既存の材質表を再利用するか。
};

bool RayTracingScene::IsPending(ResourceHandle<AccelerationStructureTag> handle) const
{
    return std::find(m_pendingBuilds.begin(), m_pendingBuilds.end(), handle) != m_pendingBuilds.end();
}

bool RayTracingScene::TakePending(ResourceHandle<AccelerationStructureTag> handle)
{
    const auto found = std::find(m_pendingBuilds.begin(), m_pendingBuilds.end(), handle);
    if (found == m_pendingBuilds.end()) {
        return false;
    }
    m_pendingBuilds.erase(found);
    return true;
}

bool RayTracingScene::IsUsable(ResourceManager& resources, ResourceHandle<AccelerationStructureTag> handle) const
{
    // 構築のパスはグラフの実行中に構築する。予約がもう消えているのに構築されていなければ、
    // 構築に失敗したか、足したグラフが実行されなかった。その AS は使い回さずに作り直す。
    const auto* structure = resources.Get(handle);
    return structure && (IsPending(handle) || structure->IsBuilt());
}

RaySceneGpu RayTracingScene::AbandonPrepare(PrepareState& state)
{
    // Reused immutable tables still belong to the prior entry; only this attempt's allocations may be retired on failure.
    auto& resources = state.resources;
    if (state.createdTopLevel) {
        TakePending(state.result.topLevel);
        resources.Release(state.result.topLevel);
    }
    if (state.createdHitRecords) {
        resources.Release(state.result.hitRecords);
    }
    if (state.createdSurfaceMaterials) {
        resources.Release(state.result.surfaceMaterials);
    }
    for (const auto& key : state.createdGeometry) {
        const auto found = m_geometry.find(key);
        TakePending(found->second.handle);
        resources.Release(found->second.handle);
        m_geometry.erase(found);
    }
    return RaySceneGpu{};
}

bool RayTracingScene::PrepareBottomLevels(PrepareState& state)
{
    auto& resources = state.resources;
    const auto& scene = state.scene;
    state.result.bottomLevels.reserve(scene.geometries.size());
    state.createdGeometry.reserve(scene.geometries.size());
    for (const auto& geometry : scene.geometries) {
        const auto& key = geometry.key;
        if (!IsGeometryKeyConsistent(geometry) || !AreGeometryBuffersReadable(resources, key)) {
            return false;
        }

        // 同じキーの BLAS が使えればそのまま使う。無い・退役した・構築に失敗したものは作り直す。
        auto found = m_geometry.find(key);
        if (found != m_geometry.end() && !IsUsable(resources, found->second.handle)) {
            resources.Release(found->second.handle);
            m_geometry.erase(found);
            found = m_geometry.end();
        }
        if (found == m_geometry.end()) {
            AccelerationStructureDesc desc;
            desc.geometries.push_back(geometry.triangles);
            const auto handle = resources.Buffers().CreateAccelerationStructure(desc);
            if (!handle.IsValid()) {
                return false;
            }
            // 新しい BLAS はまだ構築しない。最初にこの集合の TLAS を取り込むビューのグラフが構築のパスを持つ。
            found = m_geometry.emplace(key, GeometryEntry{handle, state.frameStamp}).first;
            state.createdGeometry.push_back(key);
            m_pendingBuilds.push_back(handle);
            ++state.result.builtBottomLevels;
        } else {
            found->second.lastUse = state.frameStamp;
        }
        const bool hasIndices = key.indexCount != 0;
        state.result.bottomLevels.push_back({found->second.handle, key.vertices,
            hasIndices ? key.indices : ResourceHandle<BufferTag>{}});
        AppendReadResource(state.result.readBuffers, key.vertices);
        if (hasIndices) {
            AppendReadResource(state.result.readBuffers, key.indices);
        }
    }
    return true;
}

bool RayTracingScene::BuildInstanceRecords(PrepareState& state)
{
    auto& resources = state.resources;
    const auto& scene = state.scene;
    state.instances.reserve(scene.instances.size());
    state.records.reserve(scene.instances.size());
    state.surfaces.reserve(scene.instances.size());
    for (size_t i = 0; i < scene.instances.size(); ++i) {
        const auto& instance = scene.instances[i];
        if (instance.geometryIndex >= scene.geometries.size() || instance.denseInstanceId != i) {
            return false;
        }
        const auto& key = scene.geometries[instance.geometryIndex].key;
        state.instances.push_back({state.result.bottomLevels[instance.geometryIndex].handle, instance.world,
            instance.denseInstanceId, instance.mask, instance.doubleSided, false});
        state.records.push_back(MakeHitRecord(resources, key, instance));
        auto surface = MakeRaySurfaceRecord(instance.surface);
        if (surface.supported && !ResolveSurfaceTextures(resources, instance, surface, state.result.readTextures)) {
            return false;
        }
        state.surfaces.push_back(surface);
    }
    return true;
}

bool RayTracingScene::PrepareTables(PrepareState& state)
{
    auto& resources = state.resources;
    const auto& scene = state.scene;
    auto existing = std::find_if(m_scenes.begin(), m_scenes.end(), [&](const SceneEntry& entry) {
        return entry.sceneGeneration == scene.sceneGeneration && entry.layerMask == scene.layerMask
            && entry.use == state.use && entry.allowSolidDielectrics == scene.allowSolidDielectrics
            && entry.hybridCandidatePolicy == scene.hybridCandidatePolicy;
    });
    const bool hasExisting = existing != m_scenes.end();
    state.existing = hasExisting ? &*existing : nullptr;
    state.reuseTopLevel = hasExisting && state.createdGeometry.empty()
        && SameInstances(existing->instances, state.instances) && IsUsable(resources, existing->gpu.topLevel);
    state.reuseHitRecords = hasExisting && existing->records == state.records
        && IsTableReady(resources, existing->gpu.hitRecords);
    state.reuseSurfaceMaterials = hasExisting && existing->surfaces == state.surfaces
        && IsTableReady(resources, existing->gpu.surfaceMaterials);
    // Instance transforms affect only TLAS; table reuse requires exact current content and a live descriptor after all source-version validation.
    // フレーム記録中の DEFAULT upload は描画フェンスを消費するため、変更した表だけ immutable UPLOAD の新しい版にする。
    if (state.reuseHitRecords) {
        state.result.hitRecords = existing->gpu.hitRecords;
    }
    else {
        state.result.hitRecords = resources.Buffers().CreateStructured(state.records.data(),
            static_cast<uint32_t>(state.records.size()), sizeof(RayHitRecord));
        state.createdHitRecords = true;
    }
    if (state.reuseSurfaceMaterials) {
        state.result.surfaceMaterials = existing->gpu.surfaceMaterials;
    }
    else {
        state.result.surfaceMaterials = resources.Buffers().CreateStructured(state.surfaces.data(),
            static_cast<uint32_t>(state.surfaces.size()), sizeof(RaySurfaceRecord));
        state.createdSurfaceMaterials = true;
    }
    return IsTableReady(resources, state.result.hitRecords) && IsTableReady(resources, state.result.surfaceMaterials);
}

bool RayTracingScene::PrepareTopLevel(PrepareState& state)
{
    auto& resources = state.resources;
    if (state.reuseTopLevel) {
        state.result.topLevel = state.existing->gpu.topLevel;
        return true;
    }
    AccelerationStructureDesc topDesc;
    topDesc.kind = AccelerationStructureKind::TOP_LEVEL;
    topDesc.instances = state.instances;
    state.result.topLevel = resources.Buffers().CreateAccelerationStructure(topDesc);
    state.createdTopLevel = true;
    if (!resources.Get(state.result.topLevel)) {
        return false;
    }
    // TLAS もまだ構築しない。BLAS の構築のパスの後に、TLAS を取り込むビューのグラフで構築する。
    m_pendingBuilds.push_back(state.result.topLevel);
    state.result.builtTopLevel = true;
    return true;
}

void RayTracingScene::PublishScene(PrepareState& state)
{
    auto& resources = state.resources;
    const auto& scene = state.scene;
    SceneEntry entry{scene.sceneGeneration, scene.layerMask, state.use, scene.allowSolidDielectrics,
        scene.hybridCandidatePolicy, std::move(state.instances), std::move(state.records), std::move(state.surfaces),
        state.result, state.frameStamp};
    auto* existing = state.existing;
    if (!existing) {
        m_scenes.push_back(std::move(entry));
        return;
    }
    // Publish only after all new allocations succeed; unchanged handles keep their prior GPU lifetime and are never retired here.
    if (!state.reuseTopLevel) {
        TakePending(existing->gpu.topLevel);
        resources.Release(existing->gpu.topLevel);
    }
    if (!state.reuseHitRecords) {
        resources.Release(existing->gpu.hitRecords);
    }
    if (!state.reuseSurfaceMaterials) {
        resources.Release(existing->gpu.surfaceMaterials);
    }
    *existing = std::move(entry);
}

RaySceneGpu RayTracingScene::Prepare(const RayScene& scene, const RaySceneDevice& device, RaySceneUse use)
{
    // 対象集合 1 つの BLAS・TLAS・ヒット表・材質表を、キャッシュから使い回すか新しく作る。
    // 新しく作った AS は構築を予約するだけで、構築は TLAS を取り込むビューのグラフのパスが行う。
    RaySceneGpu result;
    auto& resources = device.resources;
    if (!device.experimentalFeaturesEnabled || !device.capabilities.inlineRayQuery || !scene.sceneGeneration) {
        return result;
    }
    const auto frameStamp = device.frameStamp;
    Trim(resources, frameStamp);
    if (scene.instances.empty()) {
        result.ready = true;
        result.hybridCandidatePolicy = scene.hybridCandidatePolicy;
        return result;
    }
    if (scene.instances.size() > 0x1000000u) {
        return result;
    }

    PrepareState state{scene, resources, use, frameStamp};
    // 各段階は失敗したら false を返し、ここで今回の確保分だけを退役して空の結果を返す。
    if (!PrepareBottomLevels(state) || !BuildInstanceRecords(state) || !PrepareTables(state)
        || !PrepareTopLevel(state)) {
        return AbandonPrepare(state);
    }
    state.result.instanceCount = static_cast<uint32_t>(state.instances.size());
    state.result.ready = true;
    state.result.hybridCandidatePolicy = scene.hybridCandidatePolicy;
    PublishScene(state);
    return state.result;
}

void RayTracingScene::AddPendingBuilds(RenderPipeline& pipeline, ResourceManager& resources, const RaySceneGpu& gpu,
    GraphAccelId topLevelId)
{
    // 予約された構築を、TLAS を取り込むビューのグラフへパスとして足す。
    // 新しい BLAS が出れば TLAS も必ず作り直すので、TLAS の予約が無ければ足すものは無い (前のビューか前のフレームで構築済み)。
    if (!TakePending(gpu.topLevel)) {
        return;
    }

    // 形状ごとの BLAS を取り込み、予約の残っている BLAS だけ構築のパスを足す。
    // パスは頂点 (とインデックス) を BUILD_INPUT で読み、BLAS を AS_WRITE で書く。
    std::vector<GraphAccelId> bottomIds;
    bottomIds.reserve(gpu.bottomLevels.size());
    for (size_t i = 0; i < gpu.bottomLevels.size(); ++i) {
        const auto& bottom = gpu.bottomLevels[i];
        const auto bottomId = resname::RAY_BOTTOM_LEVELS.At(i);
        pipeline.DeclareAccelerationStructure(bottomId, bottom.handle, ImportedDescription());
        bottomIds.push_back(bottomId);
        if (!TakePending(bottom.handle)) {
            continue;
        }
        const auto* vertices = resources.Get(bottom.vertices);
        const auto* indices = resources.Get(bottom.indices);
        RayBlasBuildPass::Ids ids{bottomId, resname::RAY_VERTEX_BUFFERS.At(i), std::nullopt};
        pipeline.DeclareBuffer(ids.vertices, bottom.vertices, BufferDescription(*vertices));
        if (indices) {
            ids.indices = resname::RAY_INDEX_BUFFERS.At(i);
            pipeline.DeclareBuffer(*ids.indices, bottom.indices, BufferDescription(*indices));
        }
        pipeline.AddPass<RayBlasBuildPass>(ids);
    }

    // TLAS の構築のパスは、すべての BLAS を BUILD_INPUT で読み、ビューが TRACE_READ で読む TLAS を AS_WRITE で書く。
    pipeline.AddPass<RayTlasBuildPass>(topLevelId, std::move(bottomIds));
}

RayTracingScene::FrameEntry& RayTracingScene::FindOrCollect(const RaySceneDevice& device, const RenderInputs& inputs,
    const RaySceneRequest& request)
{
    // 同じフレーム・同じシーン・同じ要求なら、前のビュー・前の効果が集めた集合をそのまま返す。
    BeginFrame(device);
    for (auto& entry : m_frame) {
        if (entry.request == request && entry.sceneGeneration == inputs.sceneGeneration) {
            return entry;
        }
    }
    // このフレームで初めての要求だけ、描画入力から対象集合を集める。
    auto& entry = m_frame.emplace_back();
    entry.request = request;
    entry.sceneGeneration = inputs.sceneGeneration;
    entry.scene = BuildRayScene(inputs, MakeRaySceneBuildOptions(request.layerMask, request.rule));
    return entry;
}

const RayScene& RayTracingScene::FrameScene(const RaySceneDevice& device, const RenderInputs& inputs,
    const RaySceneRequest& request)
{
    return FindOrCollect(device, inputs, request).scene;
}

const RaySceneGpu& RayTracingScene::FrameGpu(const RaySceneDevice& device, const RenderInputs& inputs,
    const RaySceneRequest& request)
{
    // TLAS と表の準備も、フレーム × 要求ごとに 1 回だけ行う。失敗もそのフレームの結果として覚える。
    auto& entry = FindOrCollect(device, inputs, request);
    if (!entry.gpuPrepared) {
        entry.gpu = Prepare(entry.scene, device, request.use);
        entry.gpuPrepared = true;
    }
    return entry.gpu;
}

void RayTracingScene::BeginFrame(const RaySceneDevice& device)
{
    // フレームの区切りで、前フレームの準備結果を捨て、しばらく使われていない AS と表を退役させる。
    if (m_frameStarted && m_frameStamp == device.frameStamp) {
        return;
    }
    m_frameStarted = true;
    m_frameStamp = device.frameStamp;
    m_frame.clear();
    Trim(device.resources, device.frameStamp);
}

void RayTracingScene::Trim(ResourceManager& resources, uint64_t frameStamp)
{
    // 交互に描くビューを保持しつつ、閉じた Scene と旧 geometry 版を無期限に残さない。
    std::erase_if(m_scenes, [&](const SceneEntry& entry) {
        if (!IsExpired(entry.lastUse, frameStamp)) {
            return false;
        }
        resources.Release(entry.gpu.topLevel);
        resources.Release(entry.gpu.hitRecords);
        resources.Release(entry.gpu.surfaceMaterials);
        return true;
    });
    std::erase_if(m_geometry, [&](const auto& entry) {
        if (!IsExpired(entry.second.lastUse, frameStamp)) {
            return false;
        }
        resources.Release(entry.second.handle);
        return true;
    });
    // 退役した AS の構築の予約は、もう足す先が無いので消す。
    std::erase_if(m_pendingBuilds, [&](ResourceHandle<AccelerationStructureTag> handle) { return !resources.Get(handle); });
}

void RayTracingScene::ReleaseResources(ResourceManager& resources)
{
    for (const auto& scene : m_scenes) {
        resources.Release(scene.gpu.topLevel);
        resources.Release(scene.gpu.hitRecords);
        resources.Release(scene.gpu.surfaceMaterials);
    }
    for (const auto& geometry : m_geometry) {
        resources.Release(geometry.second.handle);
    }
    m_scenes.clear();
    m_geometry.clear();
    m_pendingBuilds.clear();
    m_frame.clear();
    m_frameStarted = false;
    m_frameStamp = 0;
}

} // namespace fbzz::renderer
