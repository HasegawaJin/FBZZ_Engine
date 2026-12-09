/// @file    RayGeometryCache.cpp
/// @brief   版付き形状の AS 構築と TLAS・ヒット表の不可分な交換。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include <Graphics/Features/RayTracing/Scene/RayGeometryCache.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Features/RayTracing/RayResourceNames.hpp>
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
RenderGraphResourceDesc BufferDescription(const IBuffer& buffer)
{
    RenderGraphResourceDesc desc;
    desc.kind = RenderGraphResourceKind::Buffer;
    desc.external = true;
    desc.transient = false;
    desc.allowAliasing = false;
    desc.byteSize = buffer.GetSize();
    desc.stride = buffer.GetStride();
    return desc;
}
RenderGraphResourceDesc AsDescription(bool external)
{
    RenderGraphResourceDesc desc;
    desc.kind = RenderGraphResourceKind::AccelerationStructure;
    desc.external = external;
    desc.transient = false;
    desc.allowAliasing = false;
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
} // namespace

/// Prepare の 1 回分が共有する作業状態。段階ごとの関数へ値を渡すためにまとめる。
struct RayGeometryCache::PrepareState {
    const RayScene& scene; ///< 抽出済みの対象集合。
    RenderViewInputs& context; ///< 資源と DIRECT キューを借用する描画文脈。
    ResourceManager& resources; ///< context が持つ資源管理。
    RaySceneUse use; ///< TLAS・表の用途。
    uint64_t frameStamp = 0; ///< 今回の描画フレーム番号。
    RaySceneGpu result; ///< 公開する GPU 結果。
    std::vector<ResourceHandle<AccelerationStructureTag>> bottomLevels; ///< 形状ごとの BLAS。
    std::vector<std::string> bottomNames; ///< 準備グラフ上の BLAS 名。
    std::vector<size_t> createdGeometry; ///< 今回新規に作った m_geometry の添字。
    bool buildSucceeded = true; ///< 記録した AS 構築がすべて成功しているか。
    bool createdTopLevel = false; ///< 今回 TLAS を新規作成したか。
    bool createdHitRecords = false; ///< 今回ヒット表を新規作成したか。
    bool createdSurfaceMaterials = false; ///< 今回材質表を新規作成したか。
    std::vector<RayInstance> instances; ///< TLAS へ渡すインスタンス。
    std::vector<RayHitRecord> records; ///< ヒット表の内容。
    std::vector<RaySurfaceRecord> surfaces; ///< 材質表の内容。
    SceneEntry* existing = nullptr; ///< 同じシーン・レイヤー・用途の既存エントリ。無ければ nullptr。
    bool reuseTopLevel = false; ///< 既存の TLAS を再利用するか。
    bool reuseHitRecords = false; ///< 既存のヒット表を再利用するか。
    bool reuseSurfaceMaterials = false; ///< 既存の材質表を再利用するか。
};

RaySceneGpu RayGeometryCache::AbandonPrepare(PrepareState& state)
{
    // Reused immutable tables still belong to the prior entry; only this attempt's allocations may be retired on failure.
    auto& resources = state.resources;
    if (state.createdTopLevel) {
        resources.Release(state.result.topLevel);
    }
    if (state.createdHitRecords) {
        resources.Release(state.result.hitRecords);
    }
    if (state.createdSurfaceMaterials) {
        resources.Release(state.result.surfaceMaterials);
    }
    for (auto index : state.createdGeometry) {
        resources.Release(m_geometry[index].handle);
    }
    std::erase_if(m_geometry, [&](const GeometryEntry& entry) { return !resources.Get(entry.handle); });
    m_preparation.BeginBuild();
    return RaySceneGpu{};
}

bool RayGeometryCache::PrepareBottomLevels(PrepareState& state)
{
    using Usage = RenderResourceUsage;
    using Purpose = RenderResourceAccessPurpose;
    auto& resources = state.resources;
    const auto& scene = state.scene;
    state.bottomLevels.reserve(scene.geometries.size());
    state.bottomNames.reserve(scene.geometries.size());
    state.createdGeometry.reserve(scene.geometries.size());
    for (size_t i = 0; i < scene.geometries.size(); ++i) {
        const auto& geometry = scene.geometries[i];
        const auto& key = geometry.key;
        if (!IsGeometryKeyConsistent(geometry) || !AreGeometryBuffersReadable(resources, key)) {
            return false;
        }
        auto* vertices = resources.Get(key.vertices);
        auto* indices = resources.Get(key.indices);

        const auto vertexName = "RayVertex" + std::to_string(i);
        const auto indexName = "RayIndex" + std::to_string(i);
        const auto bottomName = "RayBLAS" + std::to_string(i);
        m_preparation.DeclareBuffer(vertexName, key.vertices, BufferDescription(*vertices));
        if (key.indexCount) {
            m_preparation.DeclareBuffer(indexName, key.indices, BufferDescription(*indices));
        }
        auto found = std::find_if(m_geometry.begin(), m_geometry.end(), [&](const GeometryEntry& entry) {
            return entry.key == key && resources.Get(entry.handle);
        });
        if (found == m_geometry.end()) {
            AccelerationStructureDesc desc;
            desc.geometries.push_back(geometry.triangles);
            const auto handle = resources.Buffers().CreateAccelerationStructure(desc);
            if (!handle.IsValid()) {
                return false;
            }
            state.createdGeometry.push_back(m_geometry.size());
            m_geometry.push_back({key, handle, state.frameStamp});
            found = m_geometry.end() - 1;
            m_preparation.DeclareAccelerationStructure(bottomName, handle, AsDescription(false));
            std::vector<RenderResourceAccess> accesses = {
                {vertexName, Usage::Read, Purpose::BUILD_INPUT},
                {bottomName, Usage::Write, Purpose::AS_WRITE}};
            if (key.indexCount) {
                accesses.push_back({indexName, Usage::Read, Purpose::BUILD_INPUT});
            }
            m_preparation.AddRawPass("Build" + bottomName, std::move(accesses),
                [&state, bottomName](PassResources& inputs) {
                    if (state.buildSucceeded) {
                        state.buildSucceeded = state.context.rayTracing.BuildAccelerationStructure(
                            inputs.AccelerationStructure(bottomName), state.resources);
                    }
                });
            ++state.result.builtBottomLevels;
        } else {
            found->lastUse = state.frameStamp;
            m_preparation.DeclareAccelerationStructure(bottomName, found->handle, AsDescription(true));
        }
        state.bottomLevels.push_back(found->handle);
        state.bottomNames.push_back(bottomName);
        AppendReadResource(state.result.readBuffers, key.vertices);
        if (key.indexCount) {
            AppendReadResource(state.result.readBuffers, key.indices);
        }
    }
    return true;
}

bool RayGeometryCache::BuildInstanceRecords(PrepareState& state)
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
        state.instances.push_back({state.bottomLevels[instance.geometryIndex], instance.world,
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

bool RayGeometryCache::PrepareTables(PrepareState& state)
{
    auto& resources = state.resources;
    const auto& scene = state.scene;
    auto existing = std::find_if(m_scenes.begin(), m_scenes.end(), [&](const SceneEntry& entry) {
        return entry.sceneGeneration == scene.sceneGeneration && entry.layerMask == scene.layerMask
            && entry.use == state.use;
    });
    const bool hasExisting = existing != m_scenes.end();
    state.existing = hasExisting ? &*existing : nullptr;
    state.reuseTopLevel = hasExisting && state.createdGeometry.empty()
        && SameInstances(existing->instances, state.instances) && resources.Get(existing->gpu.topLevel);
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

bool RayGeometryCache::BuildTopLevel(PrepareState& state)
{
    using Usage = RenderResourceUsage;
    using Purpose = RenderResourceAccessPurpose;
    auto& resources = state.resources;
    auto& context = state.context;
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
    m_preparation.DeclareAccelerationStructure(resname::RAY_TLAS, state.result.topLevel, AsDescription(false));
    std::vector<RenderResourceAccess> topAccesses;
    topAccesses.reserve(state.bottomNames.size() + 1);
    topAccesses.push_back({std::string(resname::RAY_TLAS), Usage::Write, Purpose::AS_WRITE});
    for (const auto& name : state.bottomNames) {
        topAccesses.push_back({name, Usage::Read, Purpose::BUILD_INPUT});
    }
    m_preparation.AddRawPass("BuildRayTLAS", std::move(topAccesses), [&state](PassResources& inputs) {
        if (state.buildSucceeded) {
            state.buildSucceeded = state.context.rayTracing.BuildAccelerationStructure(
                inputs.AccelerationStructure(resname::RAY_TLAS), state.resources);
        }
    });
    // ビュー graph の import は準備 graph の生存判定に伝わらないため出力を明示する。
    m_preparation.SetOutputs({resname::RAY_TLAS});
    if (state.use == RaySceneUse::PROJECT) {
        m_preparation.SetGpuProfilerHooks(context.gpuScopes.begin, context.gpuScopes.end);
    }
    auto savedRegistry = std::move(context.resourceRegistry);
    // 準備グラフの統計は主ビューの統計へ足さないので、使い捨ての出力へ書く。
    RenderPassOutputs preparationOutputs;
    const bool executed = m_preparation.Execute(context, preparationOutputs);
    context.resourceRegistry = std::move(savedRegistry);
    m_preparation.SetGpuProfilerHooks({}, {});
    if (!executed || !state.buildSucceeded) {
        return false;
    }
    state.result.builtTopLevel = true;
    return true;
}

void RayGeometryCache::PublishScene(PrepareState& state)
{
    auto& resources = state.resources;
    const auto& scene = state.scene;
    auto* existing = state.existing;
    if (existing) {
        // Publish only after all new allocations/builds succeed; unchanged handles keep their prior GPU lifetime and are never retired here.
        if (!state.reuseTopLevel) {
            resources.Release(existing->gpu.topLevel);
        }
        if (!state.reuseHitRecords) {
            resources.Release(existing->gpu.hitRecords);
        }
        if (!state.reuseSurfaceMaterials) {
            resources.Release(existing->gpu.surfaceMaterials);
        }
        *existing = {scene.sceneGeneration, scene.layerMask, state.use, std::move(state.instances),
            std::move(state.records), std::move(state.surfaces), state.result, state.frameStamp};
    } else {
        m_scenes.push_back({scene.sceneGeneration, scene.layerMask, state.use, std::move(state.instances),
            std::move(state.records), std::move(state.surfaces), state.result, state.frameStamp});
    }
}

RaySceneGpu RayGeometryCache::Prepare(const RayScene& scene, RenderViewInputs& context, RaySceneUse use)
{
    RaySceneGpu result;
    auto& resources = context.resources;
    if (!context.experimentalFeaturesEnabled
        || !context.info.GetCapabilities().inlineRayQuery || !scene.sceneGeneration) {
        return result;
    }
    const auto frameStamp = context.frameStamp;
    Prune(resources, frameStamp);
    if (scene.instances.empty()) {
        result.ready = true;
        result.hybridCandidatePolicy = scene.hybridCandidatePolicy;
        return result;
    }
    if (scene.instances.size() > 0x1000000u) {
        return result;
    }

    m_preparation.BeginBuild();
    PrepareState state{scene, context, resources, use, frameStamp};
    // 各段階は失敗したら false を返し、ここで今回の確保分だけを退役して空の結果を返す。
    if (!PrepareBottomLevels(state) || !BuildInstanceRecords(state) || !PrepareTables(state)
        || !BuildTopLevel(state)) {
        return AbandonPrepare(state);
    }
    m_preparation.BeginBuild();
    state.result.instanceCount = static_cast<uint32_t>(state.instances.size());
    state.result.ready = true;
    state.result.hybridCandidatePolicy = scene.hybridCandidatePolicy;
    PublishScene(state);
    return state.result;
}

void RayGeometryCache::Prune(ResourceManager& resources, uint64_t frameStamp)
{
    // 交互に描くビューを保持しつつ、閉じた Scene と旧 geometry 版を無期限に残さない。
    const auto expired = [&](uint64_t use) { return frameStamp > use && frameStamp - use > 2; };
    std::erase_if(m_scenes, [&](const SceneEntry& entry) {
        if (!expired(entry.lastUse)) {
            return false;
        }
        resources.Release(entry.gpu.topLevel);
        resources.Release(entry.gpu.hitRecords);
        resources.Release(entry.gpu.surfaceMaterials);
        return true;
    });
    std::erase_if(m_geometry, [&](const GeometryEntry& entry) {
        if (!expired(entry.lastUse)) {
            return false;
        }
        resources.Release(entry.handle);
        return true;
    });
}

void RayGeometryCache::Release(ResourceManager& resources)
{
    for (const auto& scene : m_scenes) {
        resources.Release(scene.gpu.topLevel);
        resources.Release(scene.gpu.hitRecords);
        resources.Release(scene.gpu.surfaceMaterials);
    }
    for (const auto& geometry : m_geometry) {
        resources.Release(geometry.handle);
    }
    m_scenes.clear();
    m_geometry.clear();
    m_preparation.BeginBuild();
}
} // namespace fbzz::renderer
