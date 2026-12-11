/// @file    RenderWaterExtractor.cpp
/// @brief   シーンの水域を描画パスに渡す抽出処理。
/// @author  Hasegawa Jin
/// @date    2026-06-18

#include "../RenderCandidateLease.hpp"
#include "RenderWaterAppearance.hpp"
#include "RenderWaterResources.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Fluid/Rendering/VelocityFieldAtlas.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Engine/Rendering/Extraction/Water/RenderWaterExtractor.hpp>
#include <Engine/Scene/Systems/Water/WaterSystem.hpp>
#include <Engine/Scene/Water/Surface/WaterDepthField.hpp>
#include <Engine/Scene/Water/Surface/WaterExclusion.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterDetailNoise.hpp>
#include <Graphics/Frame/RenderData/EffectRenderInputs.hpp>
#include <algorithm>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::scene {

namespace {
using namespace water_render_detail;

/// @brief 描画する水面 1 つの、準備の途中結果。
struct WaterCandidate {
    EntityID entity; ///< 水面の Entity。
    WaterComponent* water = nullptr; ///< 水面のコンポーネント。
    GameObject* ownerObject = nullptr; ///< 水面を持つ GameObject。
    const Transform* surfaceTransform = nullptr; ///< 水面の姿勢。
    const WaterSplineSnapshot* spline = nullptr; ///< スプライン水面の幾何。
    bool splineSurface = false; ///< スプライン幾何で描く水面か。
    bool horizonSurface = false; ///< 地平線まで広がる水面か。
    WaterCacheKey cacheKey{}; ///< 描画キャッシュの索引。
    renderer::WaterWaveMargin margin{}; ///< 波の変位が AABB からはみ出す量。
    asset::MaterialAsset::AuthoringSnapshotPtr materialSnapshot; ///< 材質の所有。material の寿命を保つ。
    const asset::MaterialAssetAuthoring* material = nullptr; ///< 読み取り用の材質。
    bool buildSurfaceClusters = false; ///< 表面クラスターも作るか。
    WaterMesh* mesh = nullptr; ///< キャッシュ上のメッシュ。
    const WaterRippleState* rippleState = nullptr; ///< キャッシュ上の波紋の状態。
    const renderer::WaterDetailNoise* detailNoise = nullptr; ///< さざ波タイルのベイク結果。
};

/// @brief シーンの水域を集め、描画入力へ詰めて output へ追加する。
class WaterInputCollector {
public:
    WaterInputCollector(const RenderViewInputs& context, renderer::EffectRenderInputs& output)
        : m_context(context), m_scene(context.scene), m_resources(context.resources), m_output(output)
    {
    }

    /// @brief 水面の準備から、描画入力の組み立て、水平線の材質の連結までを行う。
    void Run()
    {
        NormalizeSurfaceExtents();
        {
            FBZZ_PROFILE_SCOPE("WaterPrepare::Surfaces");
            PrepareWaterSceneSurfaces(m_scene);
        }
        PrepareCache();
        CollectSelectedZoneOwners();
        // 水体ごとの処理: 描画できない水面 (無効・ゾーン所属・非対応・除外設定の不正・形状なし) を先に除く。
        detail::RenderCandidateLease candidateLease;
        auto& candidates = candidateLease.Entities();
        const auto entities = m_scene.GetEntities<WaterComponent>();
        candidates.assign(entities.begin(), entities.end());
        for (const EntityID entity : candidates) {
            WaterCandidate candidate;
            if (ResolveCandidate(entity, candidate)) {
                AppendWaterInput(candidate);
            }
        }
        LinkHorizonWaterMaterials(m_output.water, m_horizonMaterialLinks);
    }

private:
    /// @brief メッシュ寸法の正規化: 有効な水面の広がりを範囲内へ丸め、以降の準備が同じ値を読めるようにする。
    void NormalizeSurfaceExtents()
    {
        for (auto [water, transform] : m_scene.View<WaterComponent, Transform>()) {
            if (!water.enabled || IsSplineSurface(WaterSurfaceEffectiveShape(water, WaterSurfaceReadView::SIMULATION))
                || !IsWaterSurfaceSupported(water, transform, WaterSurfaceReadView::SIMULATION)) {
                continue;
            }
            water.extentX = (std::clamp)(water.extentX, 0.1f, 10000.0f);
            water.extentZ = (std::clamp)(water.extentZ, 0.1f, 10000.0f);
        }
    }

    /// @brief 準備: 水面と深度場を更新し、描画キャッシュから消えた水体を解放する。
    /// 地形との交差に使う入力は、有効なときだけ後続へ渡す。
    void PrepareCache()
    {
        m_cache = &WaterRenderCache::Acquire(m_scene, m_resources);
        m_cache->ReleaseUnavailableBodies(m_scene, m_resources);
        {
            FBZZ_PROFILE_SCOPE("WaterPrepare::DepthFields");
            PrepareWaterDepthFields(m_scene, WaterSurfaceReadView::SIMULATION);
        }
        m_validTerrainInputs = m_cache->CollectTerrainInputs(m_scene, m_terrainInputs);
        if (!m_validTerrainInputs) {
            m_terrainInputs = {};
        }
    }

    /// @brief 選択中の水面が属するゾーンの所有者を集める。
    /// ゾーンの水面は所有者側の入力で描かれるため、所有者も選択表示にする。
    void CollectSelectedZoneOwners()
    {
        for (const auto& selected : m_context.settings.selection.selectedObjects) {
            const EntityID selectedId{selected.index, selected.generation};
            const WaterComponent* selectedWater = m_scene.GetComponent<WaterComponent>(selectedId);
            if (selectedWater) {
                const EntityID owner = WaterSurfaceZoneOwner(*selectedWater, WaterSurfaceReadView::SIMULATION);
                if (owner.IsValid()) {
                    m_selectedZoneOwners.insert((static_cast<uint64_t>(owner.generation) << 32u) | owner.index);
                }
            }
        }
    }

    /// @brief 水面が描画できるか確かめ、形状・テクスチャの更新要求をキャッシュへ伝えて candidate へ記録する。
    /// @return 描画しない水面 (無効・ゾーン所属・非対応・除外設定の不正・形状なし・非アクティブ) なら false。
    bool ResolveCandidate(EntityID entity, WaterCandidate& candidate)
    {
        auto* ownerObject = m_scene.GetGameObject(entity);
        auto* waterComponent = m_scene.GetComponent<WaterComponent>(entity);
        if (!ownerObject || !waterComponent) {
            return false;
        }
        auto& water = *waterComponent;
        const auto& objectTransform = ownerObject->transform;
        if (!water.enabled || WaterSurfaceZoneOwner(water, WaterSurfaceReadView::SIMULATION).IsValid()) {
            return false;
        }
        const Transform& surfaceTransform = WaterSurfaceTransform(water, objectTransform,
            WaterSurfaceReadView::SIMULATION);
        if (!IsWaterSurfaceSupported(water, surfaceTransform, WaterSurfaceReadView::SIMULATION)) {
            return false;
        }
        // 無効な除外設定を空のmaskへ置き換えると乾燥領域が水没するため、描画はfail-closed。
        if (const auto* exclusions = WaterSurfaceExclusions(water, WaterSurfaceReadView::SIMULATION);
            exclusions && !exclusions->valid) {
            return false;
        }
        const bool splineSurface = UsesWaterSurfaceGeometry(water, WaterSurfaceReadView::SIMULATION);
        const bool horizonSurface = WaterSurfaceUsesHorizon(water, WaterSurfaceReadView::SIMULATION);
        const WaterSplineSnapshot* spline = WaterSurfaceGeometry(water, WaterSurfaceReadView::SIMULATION);
        if (splineSurface && !spline) {
            return false;
        }
        NormalizeWaterMeshSettings(water, splineSurface);

        // キャッシュの無効化: 形状・テクスチャの更新要求を描画キャッシュへ伝える。非アクティブな水面はここで止める。
        const WaterCacheKey cacheKey{m_scene.GetRenderSceneGeneration(), entity.index, entity.generation};
        WaterRenderCache::Invalidate(cacheKey, water.meshDirty, water.texDirty || water.foamDirty);
        if (!ownerObject->activeInHierarchy()) {
            return false;
        }
        candidate.entity = entity;
        candidate.water = &water;
        candidate.ownerObject = ownerObject;
        candidate.surfaceTransform = &surfaceTransform;
        candidate.spline = spline;
        candidate.splineSurface = splineSurface;
        candidate.horizonSurface = horizonSurface;
        candidate.cacheKey = cacheKey;
        return true;
    }

    /// @brief 資源の準備: 材質を読み、メッシュ・地形テクスチャ・波紋をキャッシュ上で用意する。
    void PrepareResources(WaterCandidate& c)
    {
        WaterComponent& water = *c.water;
        c.margin = ComputeWaveMargin(water, c.horizonSurface);
        c.materialSnapshot = LoadWaterMaterialSnapshot(water.materialPath);
        c.material = c.materialSnapshot ? &c.materialSnapshot->Data() : nullptr;
        const auto textureRequest = ResolveWaterTextureRequest(water, *c.surfaceTransform, m_terrainInputs,
            m_validTerrainInputs, c.material);

        // 湖岸・川岸を固定したクラスターは、通常のインデックス描画でも選択できる。
        const bool meshShaderMode = m_context.settings.geometry.drawMode == renderer::GeometryDrawMode::MESH_SHADER;
        c.buildSurfaceClusters = c.splineSurface && (water.adaptivePatchLod || meshShaderMode);
        m_cache->PrepareMesh(c.cacheKey, water, m_resources, c.buildSurfaceClusters);
        m_cache->PrepareTerrainTextures(c.cacheKey, water, *c.surfaceTransform,
            {m_terrainInputs, textureRequest}, {m_context.resourceOps, m_resources});
        c.rippleState = &m_cache->PrepareRipples(c.cacheKey, water, *c.surfaceTransform, m_resources);

        c.mesh = &m_cache->MeshFor(c.cacheKey);
        WaterMesh& mesh = *c.mesh;
        const bool stripsReady = mesh.patchGrid ? mesh.patchGrid->stripsReady : mesh.stripsReady;
        if (!c.splineSurface && !stripsReady
            && m_context.settings.geometry.rasterMode == renderer::RasterGeometryMode::TRIANGLE_STRIP
            && m_context.settings.geometry.drawMode != renderer::GeometryDrawMode::GPU_INDIRECT) {
            FBZZ_PROFILE_SCOPE("WaterPrepare::StripIndices");
            PrepareWaterStripBuffers(water, mesh, m_resources);
        }
    }

    /// @brief 水の描画定数を作るためのフレームごとの入力。ビュー射影は持たず、空の反射は 1 に固定する。
    WaterConstantsContext MakeConstantsContext(const WaterCandidate& c) const
    {
        return {math::Matrix4::Identity(), m_context.time, 1.0f, *c.detailNoise, m_resources};
    }

    /// @brief 形状・定数を詰める。スプライン水面なら、その定数と水平線の材質の連結も加える。
    void FillGeometryAndConstants(const WaterCandidate& c, renderer::RenderWaterInput& input)
    {
        const WaterComponent& water = *c.water;
        input.layer = static_cast<uint32_t>(m_scene.GetGameObject(c.entity)->layer);
        const uint64_t entityKey = (static_cast<uint64_t>(c.entity.generation) << 32u) | c.entity.index;
        input.selected = m_context.settings.selection.IsSelected(c.entity.index, c.entity.generation)
            || m_selectedZoneOwners.contains(entityKey);
        input.margin = c.margin;
        PopulateWaterGeometry(input, water, *c.mesh, c.splineSurface, c.horizonSurface, c.buildSurfaceClusters);
        {
            FBZZ_PROFILE_SCOPE("WaterPrepare::Constants");
            input.constants = BuildWaterConstants(water, c.material, *c.surfaceTransform, MakeConstantsContext(c));
            input.constants.waterfallSeams = water.EffectiveWaterfallSeams(WaterSurfaceReadView::SIMULATION);
            input.constants.horizonWaveSeams = water.EffectiveHorizonWaveSeams(WaterSurfaceReadView::SIMULATION);
        }
        if (c.splineSurface) {
            ApplySplineWaterConstants(water, *c.spline, input.constants);
            LinkHorizonReceiver(water, *c.spline, input.constants);
        }
        const auto& textures = m_cache->TerrainTexturesFor(c.cacheKey);
        input.constants.terrainInfoParams = textures.terrainInfoParams;
        input.constants.terrainDomain = textures.terrainDomain;
    }

    /// @brief 水平線の波の継ぎ目がある川なら、材質を受け取る水面との連結を記録する。
    void LinkHorizonReceiver(const WaterComponent& water, const WaterSplineSnapshot& spline,
        const renderer::WaterCB& constants)
    {
        if (!(constants.horizonWaveSeams.front().w > 0.0f && spline.horizonMouth.w > 0.0f)) {
            return;
        }
        const auto* receiver = water.horizonMaterialReceiver.Resolve(m_scene);
        if (receiver) {
            const auto receiverId = receiver->GetID();
            m_horizonMaterialLinks.push_back({m_output.water.size(),
                (static_cast<uint64_t>(receiverId.generation) << 32u) | receiverId.index, spline.horizonMouth});
        }
    }

    /// @brief 水中の媒質・効果・テクスチャ・見た目を詰める。
    void FillMediumAndTextures(const WaterCandidate& c, renderer::RenderWaterInput& input)
    {
        const WaterComponent& water = *c.water;
        {
            FBZZ_PROFILE_SCOPE("WaterPrepare::Medium");
            input.medium = BuildMediumInput(water, *c.surfaceTransform, {c.entity, c.material, *c.mesh, c.margin},
                input.constants);
        }
        const auto& textures = m_cache->TerrainTexturesFor(c.cacheKey);
        input.medium.depthIsUniform = textures.depthIsUniform;
        input.effects = BuildWaterEffectParams(c.material);
        ResolveZoneWaterMaterials(m_scene, c.entity, water, *c.surfaceTransform, input, MakeConstantsContext(c));
        input.detailNoise = c.detailNoise->texture;
        input.foam = textures.terrainInfoTexture;
        input.ripple = c.rippleState->texture;
        input.velocityField = asset::VelocityFieldAtlas::Texture(m_resources);
        BindWaterAppearance(c.material, *m_cache, c.cacheKey, input, m_resources);
    }

    /// @brief 描画入力の組み立て: 資源・形状・定数・水中の媒質・効果・テクスチャを RenderWaterInput へ詰めて output へ追加する。
    void AppendWaterInput(WaterCandidate& c)
    {
        PrepareResources(c);
        renderer::RenderWaterInput input;
        c.detailNoise = &renderer::GetWaterDetailNoise(m_resources);
        FillGeometryAndConstants(c, input);
        FillMediumAndTextures(c, input);
        m_output.water.push_back(std::move(input));
    }

    const RenderViewInputs& m_context; ///< このビューの入力。
    Scene& m_scene; ///< 水面を持つ Scene。
    renderer::ResourceManager& m_resources; ///< GPU 資源の確保先。
    renderer::EffectRenderInputs& m_output; ///< 描画入力の追加先。
    WaterRenderCache* m_cache = nullptr; ///< この Scene の描画キャッシュ。PrepareCache が設定する。
    WaterTerrainInfoInputs m_terrainInputs; ///< 地形との交差に使う入力。無効なら空。
    bool m_validTerrainInputs = false; ///< m_terrainInputs が有効か。
    std::unordered_set<uint64_t> m_selectedZoneOwners; ///< 選択中の水面が属するゾーンの所有者。
    std::vector<HorizonMaterialLink> m_horizonMaterialLinks; ///< 水平線の材質の連結。
};
}

void CollectWaterInputs(const RenderViewInputs& context, renderer::EffectRenderInputs& output)
{
    WaterInputCollector(context, output).Run();
}

}
