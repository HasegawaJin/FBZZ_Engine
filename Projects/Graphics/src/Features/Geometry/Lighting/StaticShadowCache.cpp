/// @file    StaticShadowCache.cpp
/// @brief   影の静的深度キャッシュの更新 (方向光カスケードの内容署名・描き直し、Spot / Point タイルの署名と再利用)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "StaticShadowCache.hpp"
#include "StaticInstanceShadow.hpp"
#include "../Surfaces/TerrainShadowBatch.hpp"
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <vector>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer::shadow_detail {

namespace {

void UpdateStaticShadowCascade(const ViewVisibility& visibility, RenderPassOutputs& out, const ShadowCascade& cascade, int cascadeIndex,
    const std::vector<ShadowCaster>& casters)
{
    // 静的キャッシュ用のアトラスで、カスケード 1 枚ぶんのタイルを描き直す関数。動かない物体だけを描く。
    // このカスケードのタイルにビューポートを絞り、そのタイルの深度だけをクリアする (アトラスの他のタイルの内容は残す)。
    visibility.core.Commands().SetViewport(cascade.viewportX, cascade.viewportY, cascade.viewportSize, cascade.viewportSize);
    visibility.core.Commands().ClearDepthRegion(cascade.viewportX, cascade.viewportY, cascade.viewportSize, cascade.viewportSize);
    // カスケードを「カメラ」として扱うための定数 (行列・視点・平行投影・静止形状フラグ) を書く。
    PerFrameCB frame{};
    frame.viewProjection = cascade.viewProjection;
    frame.view = cascade.view;
    frame.cameraPos = cascade.eyePos;
    frame.isOrthographic = 1.0f;
    frame.cameraPassFlag = 1.0f;
    const auto& common = visibility.core.Owner<CommonRenderResources>();
    visibility.core.Resources().Update(common.frameCB, &frame, sizeof(frame));
    EmitShadowCasters(visibility, out, casters, {cascadeIndex, false, cascade.viewProjection,
        cascade.viewportSize, ShadowCasterFilter::STATIC_ONLY});
    // 準備済みの GPU 選択は無い (空の batch は現在のシーンと一致しないので CPU の選択へ戻る)。
    const PreparedTerrainShadowBatch noBatch{};
    const TerrainShadowHandles terrainHandles{visibility.core.Owner<ShadowResources>().shadowShader, common.defaultPSO, common.frameCB, common.objectCB};
    const TerrainShadowSelection terrainSelection{&noBatch, 0, {}, &cascade.viewProjection, false, TerrainShadowCasterFilter::STATIC_ONLY};
    SubmitTerrainShadowBatchView(visibility, out, cascade.frustum, terrainHandles, terrainSelection);
}

/// @brief 静的メッシュ 1 つぶんの署名 (ハッシュ値) を作る。
/// 頂点・インデックスのバッファー (番号と世代)、内容のバージョン、インデックス数、材質の両面・深度バイアス、ワールド行列を混ぜる。
/// どれか 1 つでも変わると署名が変わり、その静的な影が描き直される。
uint64_t StaticMeshContentKey(const ShadowCaster& caster, uint64_t vertexVersion, uint64_t indexVersion)
{
    const auto& item = *caster.item;
    uint64_t key = CONTENT_HASH_OFFSET;
    for (const auto handle : {item.Geometry().vertexBuffer, item.Geometry().indexBuffer}) {
        AppendContentHash(key, handle.id);
        AppendContentHash(key, handle.gen);
    }
    AppendContentHash(key, vertexVersion);
    AppendContentHash(key, indexVersion);
    AppendContentHash(key, item.Geometry().indexCount);
    AppendContentHash(key, item.material.doubleSided);
    AppendContentHash(key, static_cast<uint32_t>(item.material.depthBias));
    AppendContentHash(key, std::bit_cast<uint32_t>(item.material.depthBiasSlope));
    AppendMatrixContentHash(key, caster.world);
    return key;
}

/// @brief 点光源の静的深度キャッシュを使える資源 (深度・シェーダー・定数バッファー・領域クリア対応) がそろっているか。
bool PunctualCacheResourcesReady(const ViewVisibility& visibility, ResourceHandle<TextureTag> depth)
{
    auto& resources = visibility.core.Resources();
    return resources.Get(depth) && resources.Get(visibility.core.Owner<CommonRenderResources>().depthCopyShader) && resources.Get(visibility.core.Owner<CommonRenderResources>().defaultPSO)
        && resources.Get(visibility.core.Owner<ShadowResources>().shadowShader) && resources.Get(visibility.core.Owner<CommonRenderResources>().frameCB)
        && resources.Get(visibility.core.Owner<CommonRenderResources>().objectCB) && visibility.core.Info().GetCapabilities().depthRegionClear;
}

std::array<uint64_t, kMaxShadowCascades> StaticShadowContentKeys(const ViewVisibility& visibility,
    const std::vector<ShadowCaster>& casters, uint32_t mask)
{
    // カスケードごとの「内容の署名 (ハッシュ値)」を作る関数。静的な物体の頂点・材質・位置などを混ぜ合わせた数値で、前フレームと同じなら描き直さなくてよい、という判断に使う。
    // まず地形の署名から始め、シェーダーのバージョンと描画モード (変わると見た目が変わる設定) を混ぜる。
    auto keys = TerrainShadowCacheContentKeys(visibility, mask);
    for (auto& key : keys) {
        AppendContentHash(key, visibility.core.Resources().Shaders().Version());
        AppendContentHash(key, static_cast<uint64_t>(visibility.geometry.rasterMode));
        AppendContentHash(key, static_cast<uint64_t>(visibility.geometry.drawMode));
    }
    // 静的キャッシュ対象の caster を 1 つずつ署名へ混ぜる。
    for (const auto& caster : casters) {
        if (!caster.staticCache || (caster.cascadeMask & mask) == 0) {
            continue;
        }
        const auto& geometry = caster.item->Geometry();
        const uint64_t meshKey = StaticMeshContentKey(caster, geometry.vertexContentVersion, geometry.indexContentVersion);
        // このメッシュが映るカスケードの署名へ、メッシュの署名を足す。
        for (int index = 0; index < kMaxShadowCascades; ++index) {
            if ((caster.cascadeMask & mask) & (1u << index)) {
                AppendContentHash(keys[index], meshKey);
            }
        }
    }
    return keys;
}

// ビューごとの、静的キャスターの署名の合計と個数。署名は足し算なので、キャスターの並び順が変わっても結果は変わらない。
struct PunctualMeshSignatures {
    std::array<uint64_t, kMaxPunctualShadows> keys{}; ///< ビューごとの、映る静的メッシュの署名の合計。
    std::array<uint32_t, kMaxPunctualShadows> counts{}; ///< ビューごとの、映る静的メッシュの数。
};

// 静的深度のキャッシュを作る対象のビュー (キャッシュ指定があり、タイルの大きさが 0 でないもの) を、ビットマスクにまとめる。
uint32_t PunctualEnabledViewMask(std::span<const PunctualShadowView> views)
{
    uint32_t enabledMask = 0;
    for (size_t index = 0; index < views.size(); ++index) {
        if (views[index].cacheStaticDepth && views[index].viewportSize != 0) {
            enabledMask |= 1u << index;
        }
    }
    return enabledMask;
}

// 範囲に入った静的キャスターの署名をビューへ集約する。列挙順の変化では深度を作り直さない。
// 内容のバージョンが 0 のバッファーを持つキャスターは、内容が確定していないので punctualCache を落とす。
PunctualMeshSignatures CollectPunctualMeshSignatures(ResourceManager& resources, std::vector<ShadowCaster>& casters,
                                                     uint32_t enabledMask)
{
    // ラスタ抽出はバッファ内容版を読まない。静的候補だけをまとめて照会し、RHI との同期を一度にする。
    std::vector<ShadowCaster*> candidates;
    std::vector<ResourceHandle<BufferTag>> buffers;
    for (auto& caster : casters) {
        if (caster.punctualCache && (caster.punctualMask & enabledMask) != 0) {
            candidates.push_back(&caster);
            buffers.push_back(caster.vertexBuffer);
            buffers.push_back(caster.indexBuffer);
        }
    }
    // 候補メッシュのバッファーの状態 (内容のバージョン) を、まとめて 1 回で問い合わせる。1 つずつ聞くより RHI との同期が少なくて済む。
    std::vector<BufferResourceState> states(buffers.size());
    resources.Buffers().GetStates(buffers, states);

    PunctualMeshSignatures signatures;
    // 候補の署名をビューごとに集計する。
    for (size_t candidateIndex = 0; candidateIndex < candidates.size(); ++candidateIndex) {
        auto& caster = *candidates[candidateIndex];
        const uint64_t vertexVersion = states[candidateIndex * 2].contentVersion;
        const uint64_t indexVersion = states[candidateIndex * 2 + 1].contentVersion;
        // 内容のバージョンが 0 のバッファーは、内容が確定していないので、キャッシュ対象から外す。
        if (vertexVersion == 0 || indexVersion == 0) {
            caster.punctualCache = false;
            continue;
        }
        uint32_t mask = caster.punctualMask & enabledMask;
        const uint64_t key = StaticMeshContentKey(caster, vertexVersion, indexVersion);
        // この caster が映る各ビューへ署名と個数を足す。署名は足し算なので、並び順が変わっても結果は変わらない。最下位の立っているビットを順に取り出して処理する。
        while (mask != 0) {
            const auto index = std::countr_zero(mask);
            signatures.keys[index] += key;
            ++signatures.counts[index];
            mask &= mask - 1;
        }
    }
    return signatures;
}

// タイルの署名。シーンの世代・シェーダーのバージョン・タイルの位置と大きさ・光の行列・映る静的メッシュの署名をすべて混ぜる。
uint64_t PunctualTileContentKey(const ViewVisibility& visibility, const PunctualShadowView& view,
                                uint64_t meshKey, uint32_t meshCount)
{
    uint64_t key = CONTENT_HASH_OFFSET;
    AppendContentHash(key, visibility.core.PassInputs().renderInputs ? visibility.core.PassInputs().renderInputs->sceneGeneration : 0);
    AppendContentHash(key, visibility.core.Resources().Shaders().Version());
    AppendContentHash(key, view.viewportX);
    AppendContentHash(key, view.viewportY);
    AppendContentHash(key, view.viewportSize);
    AppendContentHash(key, std::bit_cast<uint32_t>(view.texelAngularSize));
    AppendMatrixContentHash(key, view.viewProjection);
    AppendContentHash(key, meshKey);
    AppendContentHash(key, meshCount);
    return key;
}

// 1 つのビューのタイルへ、静的な物体だけの深度を描き直す。タイルの領域だけ深度をクリアして、光のカメラ定数を書く。
void RedrawStaticPunctualTile(const ViewVisibility& visibility, RenderPassOutputs& out,
                              ResourceHandle<RenderTargetTag> atlas, std::vector<ShadowCaster>& casters,
                              const PunctualShadowView& view, size_t viewIndex)
{
    FBZZ_PROFILE_SCOPE("PunctualStaticShadowCache::Update");
    auto& resources = visibility.core.Resources();
    visibility.core.Commands().SetRenderTarget(atlas, resources);
    visibility.core.Commands().SetViewport(view.viewportX, view.viewportY, view.viewportSize, view.viewportSize);
    visibility.core.Commands().ClearDepthRegion(view.viewportX, view.viewportY, view.viewportSize, view.viewportSize);
    PerFrameCB lightFrame{};
    lightFrame.viewProjection = view.viewProjection;
    lightFrame.view = view.view;
    lightFrame.cameraPos = view.eyePos;
    resources.Update(visibility.core.Owner<CommonRenderResources>().frameCB, &lightFrame, sizeof(lightFrame));
    EmitShadowCasters(visibility, out, casters, {static_cast<int>(viewIndex), true, view.viewProjection, view.viewportSize,
        ShadowCasterFilter::STATIC_ONLY});
}

}

ResourceHandle<TextureTag> PrepareStaticPunctualDepth(const ViewVisibility& visibility, const RenderShadowState& state, RenderPassOutputs& out,
    std::span<const PunctualShadowView> views, std::vector<ShadowCaster>& casters)
{
    // 点光源・スポットライトの静的な影を準備する関数。タイルごとに署名を作り、前回と同じなら前回の深度をそのまま使い、変わったタイルだけ描き直す。
    // 使える静的深度のテクスチャを返す。使えないときは空のハンドルを返す。
    const auto& cache = state.staticPunctualShadowCache;
    auto& result = out.staticPunctualShadowCache;
    if (!cache.atlas.IsValid() || views.empty()) {
        return {};
    }
    const auto atlas = visibility.core.Res().Target(resname::STATIC_PUNCTUAL_SHADOW_MAP);
    auto& resources = visibility.core.Resources();
    const bool dedicatedAtlas = atlas == cache.atlas && atlas != visibility.core.Res().Target(resname::PUNCTUAL_SHADOW_MAP);
    const auto depth = dedicatedAtlas ? resources.RenderTargets().GetDepthTexture(atlas) : ResourceHandle<TextureTag>{};
    // 必要なテクスチャ・シェーダー・定数バッファーがそろい、GPU が深度の領域クリアに対応しているときだけキャッシュを使える。
    if (!PunctualCacheResourcesReady(visibility, depth)) {
        return {};
    }

    // 範囲に入った静的キャスターの署名をタイルへ集約する。列挙順の変化では深度を作り直さない。
    const uint32_t enabledMask = PunctualEnabledViewMask(views);
    const PunctualMeshSignatures signatures = CollectPunctualMeshSignatures(resources, casters, enabledMask);

    // タイル再割当・資源の更新・キャスター変更を検知した場合は先に静的深度を描き直す。
    for (size_t index = 0; index < views.size(); ++index) {
        // 静的な物体が 1 つも映らないビューは、キャッシュを作る意味が無い。
        if (signatures.counts[index] == 0) {
            continue;
        }
        const auto& view = views[index];
        const uint32_t tileX = view.viewportX / view.viewportSize;
        const uint32_t tileY = view.viewportY / view.viewportSize;
        if (tileX >= PUNCTUAL_SHADOW_TILES_PER_SIDE || tileY >= PUNCTUAL_SHADOW_TILES_PER_SIDE) {
            continue;
        }
        const uint32_t physicalTile = tileY * PUNCTUAL_SHADOW_TILES_PER_SIDE + tileX;
        const uint32_t tileBit = 1u << physicalTile;
        const uint64_t key = PunctualTileContentKey(visibility, view, signatures.keys[index], signatures.counts[index]);
        // 前回再利用してよい状態でない、または署名が前回と違うタイルは、静的な深度を描き直す。
        if ((cache.reuseMask & tileBit) == 0 || cache.contentKeys[physicalTile] != key) {
            RedrawStaticPunctualTile(visibility, out, atlas, casters, view, index);
            result.updateMask |= tileBit;
            result.contentKeys[physicalTile] = key;
        }
        // このビューの静的深度が使える状態になったことを記録する。
        result.readyMask |= 1u << index;
        result.publishedTileMask |= tileBit;
    }
    return depth;
}

void UpdateStaticDirectionalShadowDepth(const ShadowViewParts& parts, RenderPassOutputs& out, const std::vector<ShadowCaster>& casters,
    ResourceHandle<RenderTargetTag> cacheAtlas, int cascadeCount, CachedInstanceIndices& cachedInstances)
{
    const auto& visibility = parts.draw.visibility;
    const auto& state = parts.state;
    const auto& cascades = visibility.core.PassInputs().Lighting().shadowCascades;
    // 方向光の静的キャッシュを更新する関数。署名を作り、前回と違うカスケード (または再利用できない状態) のカスケードだけ描き直す。
    auto& renderer = visibility.core.Commands();
    auto& resources = visibility.core.Resources();
    const auto& cache = state.staticShadowCache;
    auto& result = out.staticShadowCache;
    const uint32_t cascadeMask = result.cascadeMask;
    if (cascadeMask != 0) {
        auto keys = StaticShadowContentKeys(visibility, casters, cascadeMask);
        for (int index = 0; index < cascadeCount; ++index) {
            if ((cascadeMask & (1u << index)) != 0) {
                CollectStaticPlacements(visibility, out, cascades[index], keys[index], cachedInstances[index]);
            }
        }
        // 描き直すカスケードのビットマスク。再利用できない状態のものと、署名が前回と違うものを入れる。
        uint32_t updates = cascadeMask & ~cache.reuseMask;
        for (int index = 0; index < cascadeCount; ++index) {
            const uint32_t bit = 1u << index;
            if ((cascadeMask & bit) != 0 && cache.contentKeys[index] != keys[index]) {
                updates |= bit;
            }
        }
        if (updates != 0) {
            FBZZ_PROFILE_SCOPE("ShadowStaticCache::Update");
            renderer.SetRenderTarget(cacheAtlas, resources);
            for (int index = 0; index < cascadeCount; ++index) {
                if ((updates & (1u << index)) != 0) {
                    UpdateStaticShadowCascade(visibility, out, cascades[index], index, casters);
                    DrawStaticPlacements(parts.draw, out, cascades[index], cachedInstances[index]);
                }
            }
        }
        // 今回の署名を保存する。次のフレームは、これと比べて変化を判断する。
        result.contentKeys = keys;
        result.updateMask = updates;
        result.readyMask = cascadeMask;
    }
}

} // namespace fbzz::renderer::shadow_detail
