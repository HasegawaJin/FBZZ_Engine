/// @file    ShadowPass.cpp
/// @brief   影パスの実行順 (カスケード・Spot / Point のアトラスを 1 パスで描く)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 1 枚の深度テクスチャを 2x2 のタイルへ分け、カスケードごとに別タイルへ描き込む
/// @note (アトラス)。カスケードの分割位置・行列・タイル矩形は RenderSystem が
/// @note RenderPassContext::shadowCascades へ組み立て済みで、このパスは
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

namespace fbzz::renderer {

void ExecuteShadowPass(RenderPassContext& ctx)
{
    // 影 (シャドウマップ) を作るパスの本体。描画の流れでは、ライティングで影を読むより前に毎フレーム 1 回呼ばれる。
    // シャドウマップは「光の側から見た深度 (距離) の絵」で、後のライティングで「この点は光から遮られているか」を調べるのに使う。
    // ここでは、影を落とす物体 (caster) の収集、静的な影のキャッシュの更新、カスケード (方向光) とライト (点光源・スポット) ごとのタイル描画を行う。
    using namespace shadow_detail;
    auto& renderer  = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;
    const auto& rs  = ctx.settings;

    // 点光源・スポットライトの静的な影のキャッシュ状態を、毎フレーム「何も準備できていない」に戻す。この後の処理で、使えるタイルだけを立て直す。
    ctx.staticPunctualShadowCache.readyMask = 0;
    ctx.staticPunctualShadowCache.publishedTileMask = 0;
    ctx.staticPunctualShadowCache.updateMask = 0;

    // 今フレームの点光源・スポットライトの影ビュー数。配列の上限を超えないよう丸める。
    const int punctualViewCount =
        std::clamp(ctx.Lighting().punctualShadowViewCount, 0, kMaxPunctualShadows);
    const bool hasPunctualAtlas = ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP).IsValid();
    // カスケード数 (最低 1、上限まで)。
    const int cascadeCount = std::clamp(ctx.Lighting().shadowCascadeCount, 1, kMaxShadowCascades);
    // 今フレーム更新するカスケードのビットマスク。遠いカスケードは毎フレームは更新しない、といった間引きに使う。
    const uint32_t updateMask = shadow_visibility_detail::DirectionalUpdateMask(ctx);
    // 方向光の影を入れるアトラス (1 枚のテクスチャにカスケードのタイルを並べたもの)。
    const auto shadowAtlas = ctx.Res().Target(resname::SHADOW_MAP);

    // Spot / Point のアトラスも毎フレームまっさらにしてから始める。スロットの割り当ては
    // フレームごとに変わる (カメラが動けば近い順が入れ替わる) ため、前フレームの深度が
    // 残っていると割り当て直後の 1 フレームだけ別ライトの遮蔽を引いてしまう。
    if (hasPunctualAtlas) {
        renderer.SetRenderTarget(ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP), resources);
        renderer.ClearDepth();
    }

    // 方向光の影アトラスも深度をクリアして始める。クリアしないと前フレームの影が残る。
    renderer.SetRenderTarget(shadowAtlas, resources);
    renderer.ClearDepth();

    // 影が無効の設定なら、クリアだけ済ませて何も描かずに戻る。
    if (!rs.shadowEnabled) {
        return;
    }
    // 影の濃さが 0 のときは面の陰影に深度が一切効かない (`Shadow.hlsli`:
    // `lerp(1 - shadowStrength, 1, factor)` が常に 1 を返す) ため、caster の提出を丸ごと省く。
    // 光芒 (VolumetricLight) は shadowStrength を通さず生の遮蔽を読むため、有効なときは
    // このスキップを行わない。
    // ctx.Lighting().shadowStrength は Directional の設定。Spot / Point は自前のスロットごとの強度を
    // 持つので、こちらが 0 でも描く必要がある。
    // 方向光の影が必要か。影の濃さが 0 でない、または光芒 (ボリューメトリックライト) が有効なとき。
    const bool needDirectional = (ctx.Lighting().shadowStrength > 0.0f) || rs.volumetricLight.enabled;
    const bool needPunctual    = hasPunctualAtlas && punctualViewCount > 0;
    // どちらの影も不要なら、物体の収集も描画もしないで戻る。
    if (!needDirectional && !needPunctual) {
        return;
    }

    const uint32_t directionalUpdateMask = needDirectional ? updateMask : 0;
    // 復元資源が失効していれば同じ投影に全キャスターを再描画する。
    // ベイク済みの方向光の影 (静的メッシュを事前に描いた深度) の情報。最も遠いカスケードに使う。
    const auto& baked = ctx.directionalShadowBake;
    // ベイク済みの深度を最も遠いカスケードへ書き戻して使えるか。カスケードが 2 つ以上あり、深度・復元用シェーダー・復元用 PSO・物体定数バッファーがそろっているときだけ true。
    const bool restoreStaticDepth = needDirectional && cascadeCount > 1 && resources.Get(baked.depth)
        && resources.Get(baked.restoreShader) && resources.Get(baked.restorePipeline) && resources.Get(ctx.handles.objectCB);
    const size_t bakedCascadeIndex = restoreStaticDepth ? static_cast<size_t>(cascadeCount - 1) : SIZE_MAX;
    const uint32_t bakedCascadeBit = restoreStaticDepth && baked.includesStaticMeshes ? (1u << bakedCascadeIndex) : 0u;
    const auto shadowScene = ctx.renderInputs;
    const auto shadowResourceEpoch = resources.Lifetime().CurrentEpoch();
    const auto shadowResourceFrame = resources.Lifetime().FrameStamp();
    // 静的な影のキャッシュ (動かない物体の影を毎フレーム描き直さずに済ませる仕組み)。
    auto& cache = ctx.staticShadowCache;
    const auto cacheAtlas = cache.atlas.IsValid() ? ctx.Res().Target(resname::STATIC_SHADOW_MAP) : ResourceHandle<RenderTargetTag>{};
    const auto staticDepth = cacheAtlas.IsValid() && cacheAtlas == cache.atlas && cacheAtlas != shadowAtlas
        ? resources.RenderTargets().GetDepthTexture(cacheAtlas) : ResourceHandle<TextureTag>{};
    // 静的キャッシュを使えるか。キャッシュするカスケードがあり、必要なテクスチャ・シェーダー・定数バッファーがそろっていて、
    // GPU が深度の領域クリア (depthRegionClear) に対応しているときだけ true。
    const bool useStaticCache = needDirectional && cache.cascadeMask != 0 && resources.Get(staticDepth)
        && resources.Get(h.depthCopyShader) && resources.Get(h.shadowShader) && resources.Get(h.defaultPSO)
        && resources.Get(h.frameCB) && resources.Get(h.objectCB) && ctx.info.GetCapabilities().depthRegionClear;
    if (!useStaticCache) {
        cache.cascadeMask = 0;
    }

    // caster の収集はフレームに 1 回だけ
    // シーン走査・GetComponent・bounds 計算・ソートはカスケード間で共有できる。カスケード
    // ごとに違うのは「どの錐台に入るか」だけなので、それを cascadeMask へ畳み込み、描画側は
    // マスクを見て投げるだけにする。収集バッファはフレームをまたいで使い回し、ヒープ確保を
    // 避ける。ShadowPass はレンダースレッド 1 本からしか呼ばれない (RenderGraph 直列実行)。
    static std::vector<ShadowCaster> casters;
    casters.clear();

    // 並び順はカスケードによらず同じなので、ソート基準はカスケード 0 の view でよい。
    const math::Matrix4& sortView = ctx.Lighting().shadowCascades[0].view;
    // 集めた caster が持つメッシュ項目へのポインターは、提出が終わるまで同じシーンのデータを指す。途中でリソースのフック (コールバック) が別のスナップショットを公開しても、元のデータを保持しておくため、スナップショットを持ち続ける。
    std::shared_ptr<const RenderInputs> spatialSnapshot;
    // 空間クエリ (空間分割による絞り込み) が使える場合は、影の候補をそれで絞ってから収集する。使えない場合は、すべての物体から集める。
    // どちらも静的メッシュ → スキンメッシュの順に、同じ collector で集める。
    if (spatial_detail::MeshSpatialQueriesEnabled()) {
        const auto candidates = spatial_detail::CollectShadowCandidates(ctx, directionalUpdateMask);
        spatialSnapshot = candidates.snapshot;
        const auto* validCandidates = candidates.snapshot ? &candidates : nullptr;
        const ShadowCasterCollector collector(ctx, directionalUpdateMask, sortView, validCandidates, bakedCascadeBit);
        collector.CollectStatic(casters);
        collector.CollectSkinned(casters);
    } else {
        const ShadowCasterCollector collector(ctx, directionalUpdateMask, sortView, nullptr, bakedCascadeBit);
        collector.CollectStatic(casters);
        collector.CollectSkinned(casters);
    }

    // 光源に近い順。Hi-Z が後続の遮蔽フラグメントを捨てられるようにする。
    std::stable_sort(casters.begin(), casters.end(),
                     [](const ShadowCaster& a, const ShadowCaster& b) {
                         return a.depthKey < b.depthKey;
                     });

    // 方向光の影をインスタンス描画 (同じメッシュを 1 回の命令でまとめて描く) するための並び順。CPU 描画かつ GPU インスタンシングが有効なときだけ作る。
    static std::vector<DirectionalShadowBatchEntry> directionalBatchOrder;
    directionalBatchOrder.clear();
    if (needDirectional && rs.geometryDrawMode == GeometryDrawMode::CPU && rs.gpuInstancing
        && h.shadowInstancedShader.IsValid()) {
        PrepareDirectionalShadowBatchOrder(casters, directionalBatchOrder);
    }

    uint32_t staticCacheViewMask = 0;
    // 静的キャッシュの深度を、必要なら更新する (動かない物体の影を、キャッシュ用のアトラスへ描く)。
    UpdateStaticDirectionalShadowDepth(ctx, casters, cacheAtlas, cascadeCount);

    const int localViewCount = needPunctual ? punctualViewCount : 0;
    // 点光源・スポットライト側の静的な深度キャッシュを準備する。
    const auto staticPunctualDepth = PrepareStaticPunctualDepth(ctx,
        std::span{ctx.Lighting().punctualShadowViews}.first(localViewCount), casters);
    // ここからは、今フレーム実際に描くビュー (方向光のカスケードと、点光源・スポットの面) を配列へ集める。
    // visibilityViews は、GPU での可視判定 (どの物体がどのビューに見えるか) に渡す情報で、方向光のビューの後ろに点光源のビューを続ける。
    std::array<int, kMaxShadowCascades> directionalIndices;
    std::array<ShadowCascade, kMaxShadowCascades> directionalViews;
    std::array<PunctualShadowView, kMaxPunctualShadows> punctualViews;
    std::array<InstanceShadowView, kMaxShadowCascades + kMaxPunctualShadows> visibilityViews;
    int directionalViewCount = 0;
    size_t bakedViewIndex = SIZE_MAX;
    // 更新するカスケードだけを集める。更新しないカスケードは前フレームの影をそのまま使う。
    for (int index = 0; index < cascadeCount; ++index) {
        if ((directionalUpdateMask & (1u << index)) == 0) {
            continue;
        }
        if (static_cast<size_t>(index) == bakedCascadeIndex) {
            bakedViewIndex = directionalViewCount;
        }
        // 手前側 (NEAR_VEGETATION_SHADOW_CASCADES 個) のカスケードは、投影された大きさに応じた LOD (細かさの切り替え) を保つ。枝や樹冠の影が読み取りやすいままになる。
        directionalIndices[directionalViewCount] = index;
        // 静的キャッシュが使えるカスケードは、ビットを立てておく。後でこのビューの描画にキャッシュの深度を渡す。
        if (cache.readyMask & (1u << index)) {
            staticCacheViewMask |= 1u << directionalViewCount;
        }
        const auto& view = directionalViews[directionalViewCount] = ctx.Lighting().shadowCascades[index];
        visibilityViews[directionalViewCount++] = {view.frustum, true, index < NEAR_VEGETATION_SHADOW_CASCADES, view.texelWorldSize,
            view.viewProjection, view.viewportX, view.viewportY, view.viewportSize, {}};
    }
    // 点光源・スポットライトのビューも同様に集める。
    for (int index = 0; index < localViewCount; ++index) {
        const auto& view = punctualViews[index] = ctx.Lighting().punctualShadowViews[index];
        visibilityViews[directionalViewCount + index] = {view.frustum, false, false, 0.0f,
            view.viewProjection, view.viewportX, view.viewportY, view.viewportSize, {}};
    }
    const auto views = std::span{visibilityViews}.first(static_cast<size_t>(directionalViewCount + localViewCount));
    // GPU で可視判定をするコンピュート呼び出しを、ここへ貯めて、あとでまとめて起動する。receipts は各呼び出しが実行されたかの記録。
    std::vector<ComputeCall> commands;
    std::vector<uint8_t> receipts;
    PreparedInstanceShadowBatch instanceBatch;
    PreparedTerrainShadowBatch terrainBatch;
    // 貯めたコンピュート呼び出しを GPU へ起動する関数 (ラムダ)。起動したら貯めた分を空にする。
    const auto dispatch = [&] {
        receipts.resize(commands.size());
        if (!commands.empty()) {
            FBZZ_PROFILE_SCOPE("ShadowVisibility::Dispatch");
            gpu_cull_detail::TryDispatchSequence(renderer, resources, commands, receipts);
        }
        commands.clear();
    };
    // Hi-Z (深度の階層 mip。遠くの物体が隠れているかを素早く判定する) が今も有効かを調べる関数。
    // シーンが切り替わった・リソースが作り直された・フレームが進んだ場合は、古い Hi-Z を使えないので false を返す。
    const auto depthCurrent = [&] {
        return ctx.occlusionCullingEnabled && ctx.renderInputs == shadowScene
            && shadowResourceEpoch.IsCurrent(resources) && resources.Lifetime().FrameStamp() == shadowResourceFrame;
    };
    // Hi-Z による遮蔽判定を使うビューのビットマスク。方向光のビューと点光源のビューに分けて持つ。
    const uint32_t hiZViewMask = depthCurrent() ? InstanceShadowOcclusionViewMask(ctx, views) : 0u;
    const uint32_t directionalHiZMask = hiZViewMask & ((1u << directionalViewCount) - 1u);
    const uint32_t punctualHiZMask = hiZViewMask >> directionalViewCount;
    const auto punctualAtlas = ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP);
    // 指定した段階 (phase) で、影のタイルを実際に描く関数 (ラムダ)。方向光のカスケード → 点光源・スポットの順に、ビューごとに描く。
    // 描いたタイルについては、Hi-Z (次の段階の遮蔽判定に使う深度の階層) を作る。
    const auto drawTiles = [&](ShadowTilePhase phase) {
        const ShadowSelections selections{instanceBatch, terrainBatch, receipts, directionalBatchOrder};
        const ShadowTileRenderer tiles(ctx, casters, selections);
        // 方向光のカスケードを 1 つずつ描く。描画先をアトラスへ切り替えてから始める。
        if (directionalViewCount > 0) {
            uint32_t drawnMask = 0;
            renderer.SetRenderTarget(shadowAtlas, resources);
            for (int i = 0; i < directionalViewCount; ++i) {
                const int before = ctx.statsShadowDrawCalls;
                tiles.DrawCascade(directionalViews[i], directionalIndices[i], i,
                    static_cast<size_t>(i) == bakedViewIndex,
                    (staticCacheViewMask & (1u << i)) != 0 ? staticDepth : ResourceHandle<TextureTag>{}, phase);
                if (before != ctx.statsShadowDrawCalls) {
                    drawnMask |= 1u << i;
                }
            }
            // 実際に何か描いたビューについてだけ Hi-Z を作る。何も描いていないタイルから作っても意味が無いため。
            const uint32_t readyHiZMask = drawnMask & directionalHiZMask;
            if (phase == ShadowTilePhase::OCCLUDERS && readyHiZMask != 0 && depthCurrent()) {
                ShadowTileRenderer::PrepareAtlasHiZ(ctx, shadowAtlas, views.first(directionalViewCount), readyHiZMask);
            }
        }
        // 点光源・スポットライトの影を、同様に 1 ビューずつ描く。
        if (localViewCount > 0) {
            uint32_t drawnMask = 0;
            renderer.SetRenderTarget(punctualAtlas, resources);
            for (int i = 0; i < localViewCount; ++i) {
                const int before = ctx.statsShadowDrawCalls;
                const auto tileDepth = (ctx.staticPunctualShadowCache.readyMask & (1u << i)) != 0
                    ? staticPunctualDepth : ResourceHandle<TextureTag>{};
                tiles.DrawPunctualView(punctualViews[i], i, static_cast<size_t>(directionalViewCount + i), tileDepth, phase);
                if (before != ctx.statsShadowDrawCalls) {
                    drawnMask |= 1u << i;
                }
            }
            const uint32_t readyHiZMask = drawnMask & punctualHiZMask;
            if (phase == ShadowTilePhase::OCCLUDERS && readyHiZMask != 0 && depthCurrent()) {
                ShadowTileRenderer::PrepareAtlasHiZ(ctx, punctualAtlas, views.subspan(directionalViewCount), readyHiZMask);
            }
        }
    };

    const bool useHiZ = hiZViewMask != 0;
    {
        // GPU での可視判定の準備。Hi-Z を使わない場合は、ここでインスタンス描画のバッチも作る。地形の影のバッチは常に作る。
        FBZZ_PROFILE_SCOPE("ShadowVisibility::Prepare");
        if (!useHiZ) {
            instanceBatch = PrepareInstanceShadowBatch(ctx, views, commands);
        }
        terrainBatch = PrepareTerrainShadowBatch(ctx, views, commands, bakedViewIndex);
    }
    // 貯めた可視判定の計算を GPU で実行する。
    dispatch();
    if (useHiZ) {
        // Hi-Z を使う場合は 2 段階で描く。まず遮蔽物 (OCCLUDERS) になる物体だけを描いて Hi-Z を作り、
        // 次にそれを使って隠れるインスタンスを除いてから残り (INSTANCES) を描く。Hi-Z を使わないなら ALL で 1 回に描く。
        drawTiles(ShadowTilePhase::OCCLUDERS);
        // 途中でリソースが変わって Hi-Z が無効になったら、Hi-Z を捨てる。
        if (!depthCurrent()) {
            for (auto& view : views) {
                view.hierarchy = {};
            }
        }
        instanceBatch = PrepareInstanceShadowBatch(ctx, views, commands);
        dispatch();
    }
    drawTiles(useHiZ ? ShadowTilePhase::INSTANCES : ShadowTilePhase::ALL);

    // 後続パスがビューポートを RT 全体だと仮定してよいよう、タイル絞りを解除しておく。
    // SetRenderTarget を経由しない描画がこの直後に来ても壊れないようにする保険。
    const uint32_t atlasResolution = (std::max)(rs.shadow.mapResolution, 1u);
    renderer.SetViewport(0, 0, atlasResolution, atlasResolution);
}


void ShadowPass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    // パスが使うリソースの宣言。書き込むシャドウマップと、使う場合の静的キャッシュを登録して、レンダーグラフ (パスの実行順を決める仕組み) に依存関係を伝える。
    // Directional の CSM と Spot / Point のアトラスを 1 パスで描く。caster の収集と
    // ソートを両者で共有するので、分けるとシーン走査が丸ごと 2 回になる。
    builder.Write(resname::SHADOW_MAP).Write(resname::PUNCTUAL_SHADOW_MAP);
    if (ctx.staticShadowCache.atlas.IsValid()) {
        builder.ReadWrite(resname::STATIC_SHADOW_MAP);
    }
    if (ctx.staticPunctualShadowCache.atlas.IsValid()) {
        builder.ReadWrite(resname::STATIC_PUNCTUAL_SHADOW_MAP);
    }
}

void ShadowPass::Execute(PassResources&, RenderPassContext& ctx)
{
    // パス実行の入口。実処理は ExecuteShadowPass に任せる。
    ExecuteShadowPass(ctx);
}
} // namespace fbzz::renderer
