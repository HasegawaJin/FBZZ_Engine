/// @file    RenderWaterResources.cpp
/// @brief   シーンと GPU リソース管理元に対応する水面キャッシュの寿命と更新。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include "RenderWaterResources.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Extraction/Water/RenderWaterExtractor.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "../SceneScopedGpuOwner.hpp"
#include <algorithm>

namespace fbzz::scene::water_render_detail {

namespace {

/// @brief 水面キャッシュの持ち主。Scene の解放・Entity の解放は通知、リセットは ReleaseResources で返す。
/// @note Invalidate がシーンを描く全 ResourceManager のキャッシュへ届くよう、生存中の持ち主を一覧で持つ。
class WaterRenderOwner final : public SceneScopedGpuOwner<WaterRenderCache> {
public:
    WaterRenderOwner() { Live().push_back(this); }
    ~WaterRenderOwner() override { std::erase(Live(), this); }
    WaterRenderOwner(const WaterRenderOwner&) = delete;
    WaterRenderOwner& operator=(const WaterRenderOwner&) = delete;

    /// @brief 生存中の持ち主。資源管理スレッドからだけ触る。
    static std::vector<WaterRenderOwner*>& Live()
    {
        static std::vector<WaterRenderOwner*> owners;
        return owners;
    }
};

}

WaterPatchGrid::WaterPatchGrid(renderer::ResourceManager& resourceManager)
    : resources(resourceManager)
{
}

WaterPatchGrid::~WaterPatchGrid()
{
    Release();
}

void WaterPatchGrid::Release()
{
    if (vertexBuffer.IsValid()) {
        resources.Release(vertexBuffer);
    }
    vertexBuffer = {};
    for (auto& buffer : indexBuffers) {
        if (buffer.IsValid()) {
            resources.Release(buffer);
        }
        buffer = {};
    }
    for (auto& strip : strips) {
        if (strip.buffer.IsValid()) {
            resources.Release(strip.buffer);
        }
        strip.buffer = {};
    }
}

void ReleaseWaterMesh(WaterMesh& mesh, renderer::ResourceManager& resources)
{
    for (auto& chunk : mesh.chunks) {
        if (chunk.vertexBuffer.IsValid()) {
            resources.Release(chunk.vertexBuffer);
        }
        if (chunk.indexBuffer.IsValid()) {
            resources.Release(chunk.indexBuffer);
        }
        if (chunk.strip.buffer.IsValid()) {
            resources.Release(chunk.strip.buffer);
        }
    }
    if (mesh.surfaceClusterIndices.IsValid()) {
        resources.Release(mesh.surfaceClusterIndices);
    }
    if (mesh.surfaceClusterVertices.IsValid()) {
        resources.Release(mesh.surfaceClusterVertices);
    }
    mesh = {};
}

template<class Erase>
void WaterRenderCache::ReleaseEntries(renderer::ResourceManager& resources, Erase erase)
{
    erase(m_meshes, [&](WaterMesh& mesh) {
        ReleaseWaterMesh(mesh, resources);
    });
    erase(m_appearances, [&](renderer::Material& appearance) {
        if (appearance.paramsBuffer.IsValid()) {
            resources.Release(appearance.paramsBuffer);
        }
        appearance.paramsBuffer = {};
    });
    erase(m_textures, [&](const WaterTextures& textures) {
        if (textures.terrainInfoTexture.IsValid()) {
            resources.Release(textures.terrainInfoTexture);
        }
    });
    erase(m_ripples, [&](const WaterRippleState& ripple) {
        if (ripple.texture.IsValid()) {
            resources.Release(ripple.texture);
        }
    });
}

void WaterRenderCache::ReleaseGpu(renderer::ResourceManager& resources)
{
    // 共有グリッドは複数のメッシュが持つので、メッシュを捨てる前に GPU 資源を返しておく。
    for (auto& [key, mesh] : m_meshes) {
        if (mesh.patchGrid) {
            mesh.patchGrid->Release();
        }
    }
    ReleaseEntries(resources, [](auto& entries, auto release) {
        for (auto& entry : entries) {
            release(entry.second);
        }
        entries.clear();
    });
    m_dirtyMeshes.clear();
    m_dirtyTextures.clear();
    m_terrainInfo.clear();
}

WaterRenderCache& WaterRenderCache::Acquire(Scene& scene, renderer::ResourceManager& resources)
{
    return resources.Lifetime().AcquireOwnedSystem<WaterRenderOwner>().Acquire(scene.GetRenderSceneGeneration());
}

/// @note フラグを消す前にシーンを描く全リソース管理元へ変更を伝える。
void WaterRenderCache::Invalidate(const WaterCacheKey& key, bool meshDirty, bool textureDirty)
{
    for (auto* owner : WaterRenderOwner::Live()) {
        auto* cache = owner->Find(key.sceneGeneration);
        if (!cache) {
            continue;
        }
        if (meshDirty) {
            cache->m_dirtyMeshes.insert(key);
        }
        if (textureDirty) {
            cache->m_dirtyTextures.insert(key);
        }
    }
}

void WaterRenderCache::OnEntityReleased(uint64_t sceneGeneration, EntityID entity, SceneGpuEntityKind kind,
    renderer::ResourceManager& resources)
{
    if (kind != SceneGpuEntityKind::WATER) {
        return;
    }
    const WaterCacheKey key{sceneGeneration, entity.index, entity.generation};
    ReleaseEntries(resources, [&](auto& entries, auto release) {
        const auto entry = entries.find(key);
        if (entry == entries.end()) {
            return;
        }
        release(entry->second);
        entries.erase(entry);
    });
    m_dirtyMeshes.erase(key);
    m_dirtyTextures.erase(key);
}

void WaterRenderCache::ReleaseUnavailableBodies(Scene& scene, renderer::ResourceManager& resources)
{
    // 水域の削除時は、単独の水域とゾーンに属する水域のどちらも専用の描画リソースを解放する。
    ReleaseEntries(resources, [&](auto& entries, auto release) {
        std::erase_if(entries, [&](auto& entry) {
            const auto& key = entry.first;
            const auto* water = scene.GetComponent<WaterComponent>({key.entityIndex, key.entityGeneration});
            if (water && !WaterSurfaceZoneOwner(*water, WaterSurfaceReadView::SIMULATION).IsValid()) {
                return false;
            }
            release(entry.second);
            return true;
        });
    });
}

bool WaterRenderCache::CollectTerrainInputs(Scene& scene, WaterTerrainInfoInputs& terrainInputs)
{
    FBZZ_PROFILE_SCOPE("WaterPrepare::TerrainSources");
    // Terrain は抽出中だけ借用する。同じフレームの追加・削除・配列移動後も再取得する。
    return m_terrainInfo[scene.GetRenderSceneGeneration()].TryCollect(scene, terrainInputs);
}

void WaterRenderCache::PrepareMesh(const WaterCacheKey& key, WaterComponent& water,
    renderer::ResourceManager& resources, bool buildSurfaceClusters)
{
    const auto cachedMesh = m_meshes.find(key);
    const bool geometryChanged = cachedMesh != m_meshes.end()
        && (cachedMesh->second.geometry != ResolveWaterMeshGeometry(water)
            || (buildSurfaceClusters && !cachedMesh->second.surfaceClustersAttempted));
    if (m_dirtyMeshes.contains(key) || cachedMesh == m_meshes.end() || geometryChanged) {
        FBZZ_PROFILE_SCOPE("WaterPrepare::Mesh");
        BuildWaterMesh(water, m_meshes[key], m_patchGrids, resources, buildSurfaceClusters);
        m_dirtyMeshes.erase(key);
        m_dirtyTextures.insert(key);
        water.meshDirty = false;
        water.foamDirty = true;
    }
}

void WaterRenderCache::PrepareTerrainTextures(const WaterCacheKey& key, WaterComponent& water,
    const Transform& transform, const WaterTerrainInfoInputs& terrainInputs, const WaterTextureRequest& request,
    renderer::IRenderResourceFactory& renderer, renderer::ResourceManager& resources)
{
    if (m_dirtyTextures.contains(key) || !m_textures.contains(key)
        || m_textures.at(key).signature != request.signature) {
        FBZZ_PROFILE_SCOPE("WaterPrepare::Textures");
        const bool replaceTexture = m_dirtyTextures.erase(key) != 0;
        WaterTextures& textures = m_textures[key];
        UpdateWaterTextures(
            textures, water, transform, terrainInputs, request, replaceTexture, renderer, resources);
        water.texDirty = false;
        water.foamDirty = false;
    }
}

const WaterRippleState& WaterRenderCache::PrepareRipples(const WaterCacheKey& key, const WaterComponent& water,
    const Transform& transform, renderer::ResourceManager& resources)
{
    // 波紋がなく既存テクスチャも有効なら CPU 更新・GPU アップロードを省く。
    // 最後の波紋が消えたフレームにも、中立値で焼き直す。
    WaterRippleState& rippleState = m_ripples[key];
    if (rippleState.dirty || !rippleState.texture.IsValid()
        || !water.ripples.empty() || rippleState.previousBakeHadRipples) {
        FBZZ_PROFILE_SCOPE("WaterPrepare::Ripples");
        UpdateRippleState(rippleState, water, transform, resources);
    }
    return rippleState;
}

}
