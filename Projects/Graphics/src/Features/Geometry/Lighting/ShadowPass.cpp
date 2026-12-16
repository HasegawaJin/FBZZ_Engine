/// @file    ShadowPass.cpp
/// @brief   影パスの実行順 (カスケード・Spot / Point のアトラスを 1 パスで描く)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 1 枚の深度テクスチャを 2x2 のタイルへ分け、カスケードごとに別タイルへ描き込む
/// @note (アトラス)。カスケードの分割位置・行列・タイル矩形は RenderSystem が
/// @note RenderViewInputs::shadowCascades へ組み立て済みで、このパスは
/// @note 「caster を 1 回だけ集める → 静的キャッシュを更新する → タイルごとに提出する」を行う。
/// @note 役割ごとの分割先: ShadowCasterCollection.cpp (収集) / ShadowCasterSubmission.cpp (提出) /
/// @note ShadowTileRenderer.cpp (タイル描画) / StaticShadowCache.cpp (静的深度) / ShadowPipelineRequests.cpp (PSO 要求)。
#include "ShadowCaster.hpp"
#include "ShadowCasterVisibility.hpp"
#include "ShadowTileRenderer.hpp"
#include "StaticShadowCache.hpp"
#include "../RenderScenePassHelpers.hpp"
#include "../Instancing/InstanceShadowBatch.hpp"
#include "../Surfaces/TerrainShadowBatch.hpp"
#include "../../../RHI/Commands/GpuCullDrawQueue.hpp"
#include "../../../Frame/Visibility/RenderSceneSpatialQueries.hpp"
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowPass.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {

namespace {
using namespace shadow_detail;

/// 今フレーム実際に描くビュー (方向光のカスケードと、点光源・スポットの面) の集合。
struct ShadowViewSet {
    std::array<int, kMaxShadowCascades> directionalIndices{};         ///< 描くカスケードの元の番号。
    std::array<ShadowCascade, kMaxShadowCascades> directionalViews{};   ///< 描くカスケード。
    std::array<PunctualShadowView, kMaxPunctualShadows> punctualViews{}; ///< 描く点光源・スポットの面。
    /// GPU での可視判定に渡す情報。方向光のビューの後ろに点光源のビューを続ける。
    std::array<InstanceShadowView, kMaxShadowCascades + kMaxPunctualShadows> visibilityViews{};
    int directionalViewCount = 0;      ///< 描くカスケードの数。
    int localViewCount = 0;            ///< 描く点光源・スポットの面の数。
    size_t bakedViewIndex = SIZE_MAX;  ///< ベイク済みの深度を使うカスケードの、directionalViews 内の位置。無ければ SIZE_MAX。
    uint32_t staticCacheViewMask = 0;  ///< 静的キャッシュの深度を使うカスケードのビット (directionalViews の位置)。
};

/// ビューの集め方の指定。
struct ShadowViewPlan {
    int cascadeCount = 0;               ///< カスケード数。
    int localViewCount = 0;             ///< 点光源・スポットの面の数。
    uint32_t directionalUpdateMask = 0; ///< 今フレーム更新するカスケードのビット。
    size_t bakedCascadeIndex = SIZE_MAX; ///< ベイク済みの深度で代替するカスケード。無ければ SIZE_MAX。
};

/// 点光源・スポットのアトラスと、方向光のアトラスの深度をクリアして始める。
/// Spot / Point のスロットの割り当てはフレームごとに変わる (カメラが動けば近い順が入れ替わる) ため、前フレームの深度が
/// 残っていると割り当て直後の 1 フレームだけ別ライトの遮蔽を引いてしまう。方向光側もクリアしないと前フレームの影が残る。
void ClearShadowAtlases(const ViewCore& core, bool hasPunctualAtlas, ResourceHandle<RenderTargetTag> shadowAtlas)
{
    auto& commands = core.Commands();
    if (hasPunctualAtlas) {
        commands.SetRenderTarget(core.Res().Target(resname::PUNCTUAL_SHADOW_MAP), core.Resources());
        commands.ClearDepth();
    }
    commands.SetRenderTarget(shadowAtlas, core.Resources());
    commands.ClearDepth();
}

/// 影を落とす物体 (caster) を、静的メッシュ → スキンメッシュの順に同じ collector で集める。
/// 空間クエリ (空間分割による絞り込み) が使える場合は、影の候補をそれで絞ってから収集し、使えない場合はすべての物体から集める。
/// 集めた caster が持つメッシュ項目へのポインターは提出が終わるまで同じシーンを指すので、戻り値のスナップショットを呼び出し側が保持する。
std::shared_ptr<const RenderInputs> CollectShadowCasters(const ShadowViewParts& view, uint32_t directionalUpdateMask,
    const math::Matrix4& sortView, uint32_t bakedCascadeBit, uint32_t staticCascadeMask, std::vector<ShadowCaster>& casters)
{
    std::shared_ptr<const RenderInputs> spatialSnapshot;
    spatial_detail::CandidateBatch candidates;
    if (spatial_detail::MeshSpatialQueriesEnabled()) {
        const ViewVisibility& visibility = view.draw.visibility;
        candidates = spatial_detail::CollectShadowCandidates(visibility.core.PassInputs(), visibility.core.OutputRT(), visibility.culling, directionalUpdateMask);
        spatialSnapshot = candidates.snapshot;
    }
    const auto* validCandidates = candidates.snapshot ? &candidates : nullptr;
    const ShadowCasterCollector collector(view, directionalUpdateMask, sortView, validCandidates, bakedCascadeBit, staticCascadeMask);
    collector.CollectStatic(casters);
    collector.CollectSkinned(casters);
    // 光源に近い順。Hi-Z が後続の遮蔽フラグメントを捨てられるようにする。
    std::stable_sort(casters.begin(), casters.end(),
                     [](const ShadowCaster& a, const ShadowCaster& b) {
                         return a.depthKey < b.depthKey;
                     });
    return spatialSnapshot;
}

/// 更新するカスケードと、点光源・スポットの面を、描くビューの配列へ集める。更新しないカスケードは前フレームの影をそのまま使う。
void GatherShadowViews(const RenderLightingInput& lighting, const RenderPassOutputs& out, const ShadowViewPlan& plan, ShadowViewSet& set)
{
    const auto& cache = out.staticShadowCache;
    set.localViewCount = plan.localViewCount;
    for (int index = 0; index < plan.cascadeCount; ++index) {
        if ((plan.directionalUpdateMask & (1u << index)) == 0) {
            continue;
        }
        if (static_cast<size_t>(index) == plan.bakedCascadeIndex) {
            set.bakedViewIndex = set.directionalViewCount;
        }
        set.directionalIndices[set.directionalViewCount] = index;
        // 静的キャッシュが使えるカスケードは、ビットを立てておく。後でこのビューの描画にキャッシュの深度を渡す。
        if (cache.readyMask & (1u << index)) {
            set.staticCacheViewMask |= 1u << set.directionalViewCount;
        }
        const auto& view = set.directionalViews[set.directionalViewCount] = lighting.shadowCascades[index];
        // 手前側 (NEAR_VEGETATION_SHADOW_CASCADES 個) のカスケードは、投影された大きさに応じた LOD (細かさの切り替え) を保つ。枝や樹冠の影が読み取りやすいままになる。
        set.visibilityViews[set.directionalViewCount++] = {view.frustum, true, index < NEAR_VEGETATION_SHADOW_CASCADES, view.texelWorldSize,
            view.viewProjection, view.viewportX, view.viewportY, view.viewportSize, {}};
    }
    for (int index = 0; index < plan.localViewCount; ++index) {
        const auto& view = set.punctualViews[index] = lighting.punctualShadowViews[index];
        set.visibilityViews[set.directionalViewCount + index] = {view.frustum, false, false, 0.0f,
            view.viewProjection, view.viewportX, view.viewportY, view.viewportSize, {}};
    }
}

/// 影パス 1 回の描画の実行役。GPU での可視判定の準備と起動、Hi-Z の有効判定、タイルの描画を、同じ状態を共有して行う。
struct ShadowPassRun {
    const ShadowViewParts& parts;                        ///< 描画の束と影の状態。
    RenderPassOutputs& out;                              ///< 統計と静的影キャッシュの結果の書き込み先。
    ShadowViewSet& set;                                  ///< 描くビューの集合。
    const std::vector<ShadowCaster>& casters;            ///< 収集済みの caster。
    std::span<const DirectionalShadowBatchEntry> directionalBatchOrder; ///< 方向光のインスタンス描画の並び順。
    ResourceHandle<RenderTargetTag> shadowAtlas;         ///< 方向光の影アトラス。
    ResourceHandle<RenderTargetTag> punctualAtlas;       ///< 点光源・スポットの影アトラス。
    ResourceHandle<TextureTag> staticDepth;              ///< 方向光の静的キャッシュの深度。使えなければ無効。
    ResourceHandle<TextureTag> staticPunctualDepth;      ///< 点光源・スポットの静的キャッシュの深度。
    std::shared_ptr<const RenderInputs> scene;           ///< 準備時のシーン。Hi-Z の有効判定で比べる。
    ResourceEpoch resourceEpoch;                         ///< 準備時のリソース世代。
    uint64_t resourceFrame = 0;                          ///< 準備時のフレーム番号。
    std::vector<ComputeCall> commands;                   ///< 貯めた GPU 可視判定のコンピュート呼び出し。
    std::vector<uint8_t> receipts;                       ///< 各呼び出しが実行されたかの記録。
    PreparedInstanceShadowBatch instanceBatch;           ///< インスタンス描画の可視判定の結果。
    PreparedTerrainShadowBatch terrainBatch;             ///< 地形の影の可視判定の結果。
    uint32_t directionalHiZMask = 0;                     ///< Hi-Z を使う方向光ビューのビット。
    uint32_t punctualHiZMask = 0;                        ///< Hi-Z を使う点光源ビューのビット。

    /// @return 描画の束が持つ共通部分 (描画の記録・資源の管理器・カメラ)。
    const ViewCore& Core() const { return parts.draw.visibility.core; }

    /// @return 可視性の束。
    const ViewVisibility& Visibility() const { return parts.draw.visibility; }

    std::span<InstanceShadowView> Views()
    {
        return std::span{set.visibilityViews}.first(static_cast<size_t>(set.directionalViewCount + set.localViewCount));
    }

    /// 貯めたコンピュート呼び出しを GPU へ起動する。起動したら貯めた分を空にする。
    void Dispatch()
    {
        receipts.resize(commands.size());
        if (!commands.empty()) {
            FBZZ_PROFILE_SCOPE("ShadowVisibility::Dispatch");
            gpu_cull_detail::TryDispatchSequence(Core().Commands(), Core().Resources(), commands, receipts);
        }
        commands.clear();
    }

    /// Hi-Z (深度の階層 mip。遠くの物体が隠れているかを素早く判定する) が今も有効かを返す。
    /// シーンが切り替わった・リソースが作り直された・フレームが進んだ場合は、古い Hi-Z を使えないので false。
    bool DepthCurrent() const
    {
        ResourceManager& resources = Core().Resources();
        return Visibility().culling.occlusionCullingEnabled && Core().PassInputs().renderInputs == scene
            && resourceEpoch.IsCurrent(resources) && resources.Lifetime().FrameStamp() == resourceFrame;
    }

    /// 実際に何か描いたビューについてだけ、遮蔽物の段階で Hi-Z を作る。何も描いていないタイルから作っても意味が無いため。
    void PrepareHiZIfNeeded(ShadowTilePhase phase, uint32_t drawnMask, uint32_t hiZMask, ResourceHandle<RenderTargetTag> atlas,
        std::span<InstanceShadowView> views)
    {
        const uint32_t readyHiZMask = drawnMask & hiZMask;
        if (phase == ShadowTilePhase::OCCLUDERS && readyHiZMask != 0 && DepthCurrent()) {
            ShadowTileRenderer::PrepareAtlasHiZ(Visibility(), atlas, views, readyHiZMask);
        }
    }

    /// 方向光のカスケードを 1 つずつ描く。描画先をアトラスへ切り替えてから始める。
    void DrawDirectionalTiles(const ShadowTileRenderer& tiles, ShadowTilePhase phase)
    {
        uint32_t drawnMask = 0;
        Core().Commands().SetRenderTarget(shadowAtlas, Core().Resources());
        for (int i = 0; i < set.directionalViewCount; ++i) {
            const int before = out.stats.shadowDrawCalls;
            tiles.DrawCascade(set.directionalViews[i], set.directionalIndices[i], i,
                static_cast<size_t>(i) == set.bakedViewIndex,
                (set.staticCacheViewMask & (1u << i)) != 0 ? staticDepth : ResourceHandle<TextureTag>{}, phase);
            if (before != out.stats.shadowDrawCalls) {
                drawnMask |= 1u << i;
            }
        }
        PrepareHiZIfNeeded(phase, drawnMask, directionalHiZMask, shadowAtlas, Views().first(set.directionalViewCount));
    }

    /// 点光源・スポットライトの影を、同様に 1 ビューずつ描く。
    void DrawPunctualTiles(const ShadowTileRenderer& tiles, ShadowTilePhase phase)
    {
        uint32_t drawnMask = 0;
        Core().Commands().SetRenderTarget(punctualAtlas, Core().Resources());
        for (int i = 0; i < set.localViewCount; ++i) {
            const int before = out.stats.shadowDrawCalls;
            const auto tileDepth = (out.staticPunctualShadowCache.readyMask & (1u << i)) != 0
                ? staticPunctualDepth : ResourceHandle<TextureTag>{};
            tiles.DrawPunctualView(set.punctualViews[i], i, static_cast<size_t>(set.directionalViewCount + i), tileDepth, phase);
            if (before != out.stats.shadowDrawCalls) {
                drawnMask |= 1u << i;
            }
        }
        PrepareHiZIfNeeded(phase, drawnMask, punctualHiZMask, punctualAtlas, Views().subspan(set.directionalViewCount));
    }

    /// 指定した段階 (phase) で、影のタイルを実際に描く。方向光のカスケード → 点光源・スポットの順に、ビューごとに描く。
    void DrawTiles(ShadowTilePhase phase)
    {
        const ShadowSelections selections{instanceBatch, terrainBatch, receipts, directionalBatchOrder};
        const ShadowTileRenderer tiles(parts, out, casters, selections);
        if (set.directionalViewCount > 0) {
            DrawDirectionalTiles(tiles, phase);
        }
        if (set.localViewCount > 0) {
            DrawPunctualTiles(tiles, phase);
        }
    }

    /// GPU での可視判定から描画までを実行する。
    void Run()
    {
        auto views = Views();
        const uint32_t hiZViewMask = DepthCurrent() ? InstanceShadowOcclusionViewMask(Visibility(), views) : 0u;
        directionalHiZMask = hiZViewMask & ((1u << set.directionalViewCount) - 1u);
        punctualHiZMask = hiZViewMask >> set.directionalViewCount;
        const bool useHiZ = hiZViewMask != 0;
        {
            // GPU での可視判定の準備。Hi-Z を使わない場合は、ここでインスタンス描画のバッチも作る。地形の影のバッチは常に作る。
            FBZZ_PROFILE_SCOPE("ShadowVisibility::Prepare");
            if (!useHiZ) {
                instanceBatch = PrepareInstanceShadowBatch(Visibility(), out, views, commands);
            }
            terrainBatch = PrepareTerrainShadowBatch(Visibility(), views, commands, set.bakedViewIndex);
        }
        // 貯めた可視判定の計算を GPU で実行する。
        Dispatch();
        if (useHiZ) {
            // Hi-Z を使う場合は 2 段階で描く。まず遮蔽物 (OCCLUDERS) になる物体だけを描いて Hi-Z を作り、
            // 次にそれを使って隠れるインスタンスを除いてから残り (INSTANCES) を描く。Hi-Z を使わないなら ALL で 1 回に描く。
            DrawTiles(ShadowTilePhase::OCCLUDERS);
            // 途中でリソースが変わって Hi-Z が無効になったら、Hi-Z を捨てる。
            if (!DepthCurrent()) {
                for (auto& view : views) {
                    view.hierarchy = {};
                }
            }
            instanceBatch = PrepareInstanceShadowBatch(Visibility(), out, views, commands);
            Dispatch();
        }
        DrawTiles(useHiZ ? ShadowTilePhase::INSTANCES : ShadowTilePhase::ALL);
    }
};
/// @brief 静的な影 (ベイク済みの深度と静的キャッシュ) の使い方。
struct StaticShadowInputs {
    size_t bakedCascadeIndex = SIZE_MAX;  ///< ベイク済みの深度を書き戻すカスケード。使わないときは SIZE_MAX。
    uint32_t bakedCascadeBit = 0;  ///< ベイク済みの静的メッシュを含むカスケードのビット。
    ResourceHandle<RenderTargetTag> cacheAtlas;  ///< 静的キャッシュのアトラス。
    ResourceHandle<TextureTag> staticDepth;  ///< 静的キャッシュの深度テクスチャ。使えなければ空。
    uint32_t cascadeMask = 0;  ///< このフレームに静的キャッシュを使うカスケードのビット。使えないときは 0。
};

/// @brief ベイク済みの深度と静的キャッシュを、このフレームに使えるかを判定する。使えなければ静的キャッシュのカスケードを空にする。
StaticShadowInputs ResolveStaticShadowInputs(const ShadowInputs& in, ResourceHandle<RenderTargetTag> shadowAtlas,
    bool needDirectional, int cascadeCount)
{
    const ViewCore& core = in.core;
    auto& resources = core.Resources();
    const auto& common = core.Owner<CommonRenderResources>();
    StaticShadowInputs inputs;
    // ベイク済みの方向光の影 (静的メッシュを事前に描いた深度) の情報。最も遠いカスケードに使う。
    const auto& baked = in.shadowState.directionalShadowBake;
    // ベイク済みの深度を最も遠いカスケードへ書き戻して使えるか。カスケードが 2 つ以上あり、深度・復元用シェーダー・復元用 PSO・物体定数バッファーがそろっているときだけ true。
    const bool restoreStaticDepth = needDirectional && cascadeCount > 1 && resources.Get(baked.depth)
        && resources.Get(baked.restoreShader) && resources.Get(baked.restorePipeline) && resources.Get(common.objectCB);
    inputs.bakedCascadeIndex = restoreStaticDepth ? static_cast<size_t>(cascadeCount - 1) : SIZE_MAX;
    inputs.bakedCascadeBit = restoreStaticDepth && baked.includesStaticMeshes ? (1u << inputs.bakedCascadeIndex) : 0u;
    // 静的な影のキャッシュ (動かない物体の影を毎フレーム描き直さずに済ませる仕組み)。
    const auto& cache = in.shadowState.staticShadowCache;
    inputs.cacheAtlas = cache.atlas.IsValid() ? core.Res().Target(resname::STATIC_SHADOW_MAP) : ResourceHandle<RenderTargetTag>{};
    inputs.staticDepth = inputs.cacheAtlas.IsValid() && inputs.cacheAtlas == cache.atlas && inputs.cacheAtlas != shadowAtlas
        ? resources.RenderTargets().GetDepthTexture(inputs.cacheAtlas) : ResourceHandle<TextureTag>{};
    // 静的キャッシュを使えるか。キャッシュするカスケードがあり、必要なテクスチャ・シェーダー・定数バッファーがそろっていて、
    // GPU が深度の領域クリア (depthRegionClear) に対応しているときだけ true。
    const bool useStaticCache = needDirectional && cache.cascadeMask != 0 && resources.Get(inputs.staticDepth)
        && resources.Get(common.depthCopyShader) && resources.Get(core.Owner<ShadowResources>().shadowShader) && resources.Get(common.defaultPSO)
        && resources.Get(common.frameCB) && resources.Get(common.objectCB) && core.Info().GetCapabilities().depthRegionClear;
    inputs.cascadeMask = useStaticCache ? cache.cascadeMask : 0;
    return inputs;
}
} // namespace

void ShadowPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 影 (シャドウマップ) を作るパスの本体。描画の流れでは、ライティングで影を読むより前に毎フレーム 1 回呼ばれる。
    // シャドウマップは「光の側から見た深度 (距離) の絵」で、後のライティングで「この点は光から遮られているか」を調べるのに使う。
    // ここでは、影を落とす物体 (caster) の収集、静的な影のキャッシュの更新、カスケード (方向光) とライト (点光源・スポット) ごとのタイル描画を行う。
    const ViewCore& core = in.core;
    auto& resources = core.Resources();
    const RenderLightingInput& lighting = core.PassInputs().Lighting();
    const ShadowViewParts view{GeometryDrawParts{core, in.view, in.environment, in.access, in.screenSpace}, in.shadowState};

    // 点光源・スポットライトの静的な影のキャッシュ状態を、毎フレーム「何も準備できていない」に戻す。この後の処理で、使えるタイルだけを立て直す。
    out.staticPunctualShadowCache.readyMask = 0;
    out.staticPunctualShadowCache.publishedTileMask = 0;
    out.staticPunctualShadowCache.updateMask = 0;

    // 今フレームの点光源・スポットライトの影ビュー数。配列の上限を超えないよう丸める。
    const int punctualViewCount =
        std::clamp(lighting.punctualShadowViewCount, 0, kMaxPunctualShadows);
    const bool hasPunctualAtlas = core.Res().Target(resname::PUNCTUAL_SHADOW_MAP).IsValid();
    // カスケード数 (最低 1、上限まで)。
    const int cascadeCount = std::clamp(lighting.shadowCascadeCount, 1, kMaxShadowCascades);
    // 今フレーム更新するカスケードのビットマスク。遠いカスケードは毎フレームは更新しない、といった間引きに使う。
    const uint32_t updateMask = shadow_visibility_detail::DirectionalUpdateMask(lighting);
    // 方向光の影を入れるアトラス (1 枚のテクスチャにカスケードのタイルを並べたもの)。
    const auto shadowAtlas = core.Res().Target(resname::SHADOW_MAP);
    ClearShadowAtlases(core, hasPunctualAtlas, shadowAtlas);

    // 影が無効の設定なら、クリアだけ済ませて何も描かずに戻る。
    if (!in.shadow.enabled) {
        return;
    }
    // 影の濃さが 0 のときは面の陰影に深度が一切効かない (`Shadow.hlsli`:
    // `lerp(1 - shadowStrength, 1, factor)` が常に 1 を返す) ため、caster の提出を丸ごと省く。
    // 光芒 (VolumetricLight) は shadowStrength を通さず生の遮蔽を読むため、有効なときは
    // このスキップを行わない。
    // lighting.shadowStrength は Directional の設定。Spot / Point は自前のスロットごとの強度を
    // 持つので、こちらが 0 でも描く必要がある。
    // 方向光の影が必要か。影の濃さが 0 でない、または光芒 (ボリューメトリックライト) が有効なとき。
    const bool needDirectional = (lighting.shadowStrength > 0.0f) || in.volumetricLight.enabled;
    const bool needPunctual    = hasPunctualAtlas && punctualViewCount > 0;
    // どちらの影も不要なら、物体の収集も描画もしないで戻る。
    if (!needDirectional && !needPunctual) {
        return;
    }

    const uint32_t directionalUpdateMask = needDirectional ? updateMask : 0;
    const auto staticInputs = ResolveStaticShadowInputs(in, shadowAtlas, needDirectional, cascadeCount);
    const auto cacheAtlas = staticInputs.cacheAtlas;
    const auto staticDepth = staticInputs.staticDepth;
    const size_t bakedCascadeIndex = staticInputs.bakedCascadeIndex;
    const uint32_t bakedCascadeBit = staticInputs.bakedCascadeBit;
    // 静的キャッシュを使うカスケードは、入力ではなく出力へ置く。以降の収集と更新はこの値を読む。
    out.staticShadowCache.cascadeMask = staticInputs.cascadeMask;

    // caster の収集はフレームに 1 回だけ
    // シーン走査・GetComponent・bounds 計算・ソートはカスケード間で共有できる。カスケード
    // ごとに違うのは「どの錐台に入るか」だけなので、それを cascadeMask へ畳み込み、描画側は
    // マスクを見て投げるだけにする。収集バッファはフレームをまたいで使い回し、ヒープ確保を
    // 避ける。バッファは thread_local で、呼んだスレッドごとに別々に持つ
    // (複数のビューが別スレッドでこのパスを実行しても、互いの収集結果を壊さない)。
    thread_local std::vector<ShadowCaster> casters;
    casters.clear();
    // 並び順はカスケードによらず同じなので、ソート基準はカスケード 0 の view でよい。
    // 戻り値のスナップショットは、途中でリソースのフック (コールバック) が別のスナップショットを公開しても元のデータを指し続けるよう、提出が終わるまで持つ。
    const auto spatialSnapshot = CollectShadowCasters(view, directionalUpdateMask, lighting.shadowCascades[0].view, bakedCascadeBit, staticInputs.cascadeMask, casters);
    (void)spatialSnapshot;

    // 方向光の影をインスタンス描画 (同じメッシュを 1 回の命令でまとめて描く) するための並び順。CPU 描画かつ GPU インスタンシングが有効なときだけ作る。
    thread_local std::vector<DirectionalShadowBatchEntry> directionalBatchOrder;
    directionalBatchOrder.clear();
    if (needDirectional && in.geometry.drawMode == GeometryDrawMode::CPU && in.geometry.gpuInstancing
        && core.Owner<ShadowResources>().shadowInstancedShader.IsValid()) {
        PrepareDirectionalShadowBatchOrder(casters, directionalBatchOrder);
    }

    // 静的キャッシュの深度を、必要なら更新する (動かない物体の影を、キャッシュ用のアトラスへ描く)。
    CachedInstanceIndices cachedInstances;
    UpdateStaticDirectionalShadowDepth(view, out, casters, cacheAtlas, cascadeCount, cachedInstances);

    const int localViewCount = needPunctual ? punctualViewCount : 0;
    // 点光源・スポットライト側の静的な深度キャッシュを準備する。
    const auto staticPunctualDepth = PrepareStaticPunctualDepth(view.draw.visibility, in.shadowState, out,
        std::span{lighting.punctualShadowViews}.first(localViewCount), casters);
    // ここからは、今フレーム実際に描くビューを配列へ集める。
    ShadowViewSet viewSet;
    GatherShadowViews(lighting, out, {cascadeCount, localViewCount, directionalUpdateMask, bakedCascadeIndex}, viewSet);
    // タイルへ復元した配置物だけを、そのカスケードの通常描画から除く。
    for (size_t index = 0; index < viewSet.directionalViewCount; ++index) {
        viewSet.visibilityViews[index].cachedInstances = std::move(cachedInstances[viewSet.directionalIndices[index]]);
    }
    ShadowPassRun run{view, out, viewSet, casters, directionalBatchOrder, shadowAtlas, core.Res().Target(resname::PUNCTUAL_SHADOW_MAP),
        staticDepth, staticPunctualDepth, core.PassInputs().renderInputs, resources.Lifetime().CurrentEpoch(), resources.Lifetime().FrameStamp()};
    run.Run();

    // 後続パスがビューポートを RT 全体だと仮定してよいよう、タイル絞りを解除しておく。
    // SetRenderTarget を経由しない描画がこの直後に来ても壊れないようにする保険。
    const uint32_t atlasResolution = (std::max)(in.shadow.mapResolution, 1u);
    core.Commands().SetViewport(0, 0, atlasResolution, atlasResolution);
}

void ShadowPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // パスが使うリソースの宣言。書き込むシャドウマップと、使う場合の静的キャッシュを登録して、レンダーグラフ (パスの実行順を決める仕組み) に依存関係を伝える。
    // Directional の CSM と Spot / Point のアトラスを 1 パスで描く。caster の収集と
    // ソートを両者で共有するので、分けるとシーン走査が丸ごと 2 回になる。
    builder.Write(resname::SHADOW_MAP).Write(resname::PUNCTUAL_SHADOW_MAP);
    if (plan.shadowState.staticShadowCache.atlas.IsValid()) {
        builder.ReadWrite(resname::STATIC_SHADOW_MAP);
    }
    if (plan.shadowState.staticPunctualShadowCache.atlas.IsValid()) {
        builder.ReadWrite(resname::STATIC_PUNCTUAL_SHADOW_MAP);
    }
}

FBZZ_DEFINE_PASS_WITH(ShadowPass, FBZZ_GRAPHICS_API);
} // namespace fbzz::renderer
