/// @file    FiberRenderPass.cpp
/// @brief   共通 RHI で表面繊維 (殻・ひれ・葉) の描画命令を組み立てて提出し、各パス (色・GBuffer・速度・影・選択) の入口を持つ。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "FiberRenderInternal.hpp"
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/RHI/Geometry/FiberGeometry.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/ScreenSpaceOcclusionReads.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <limits>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Geometry/Lighting/LightAtlasReads.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterOpticsReads.hpp>
namespace fbzz::renderer {

using fiber_detail::AdvanceFiberHistory;
using fiber_detail::FiberMotionCB;
using fiber_detail::FiberPassMode;
using fiber_detail::FiberResources;
using fiber_detail::FiberShape;
using fiber_detail::FiberShaderSlot;
using fiber_detail::FiberUpload;
using fiber_detail::GetFiberBladeIndexBuffer;
using fiber_detail::GetFiberResources;
using fiber_detail::GetFiberShader;
using fiber_detail::UploadIfChanged;

namespace {

/// @brief 繊維パス 1 回ぶん (1 モード) の共通状態。繊維 1 つごとの処理へ渡す。
struct FiberPassScope {
    const GeometryDrawParts& parts; ///< 描画先・設定・環境・資源を読む部品の束。
    RenderPassOutputs& out; ///< 統計と提出数の書き込み先。
    FiberResources& cache; ///< この ResourceManager の繊維資源。
    FiberPassMode mode; ///< 描くモード (色・GBuffer・速度・影・選択)。
    const math::Frustum* lightFrustum = nullptr; ///< 影モードの光源視錐台。影以外は null。
    bool wireframe = false; ///< 色パスでワイヤーフレーム表示か。
    renderer::ResourceHandle<renderer::PipelineStateTag> colorPipeline; ///< 色パスで使うパイプライン状態。
};

/// @brief 繊維 1 つの描画に使うシェーダー・描き方の決定結果。
struct FiberDraw {
    bool drawFins = false; ///< ひれを描くか。
    bool drawShells = false; ///< 殻を描くか。
    bool drawBlades = false; ///< 葉を描くか。
    bool skinned = false; ///< スキニング (骨による変形) 付きの繊維か。
    bool shellPreSkinned = false; ///< 殻がスキニング済みの頂点バッファを使うか。
    bool bladeStrip = false; ///< 葉をトライアングルストリップで描くか。
    decltype(RenderFiberInput::skinnedVertices) skinnedVertices; ///< スキニング済みの頂点バッファ (殻用)。
    renderer::ResourceHandle<renderer::ShaderTag> shellShader; ///< 殻のシェーダー。使わなければ無効。
    renderer::ResourceHandle<renderer::ShaderTag> finShader; ///< ひれのシェーダー。使わなければ無効。
    renderer::ResourceHandle<renderer::ShaderTag> bladeShader; ///< 葉のシェーダー。使わなければ無効。
    ResourceHandle<BufferTag> bladeIndices; ///< 葉のインデックスバッファ。無ければ無効。
};

/// @brief 影モードなら影用、それ以外なら通常の提出関数で描画命令を提出する。
void SubmitFiberCall(const FiberPassScope& scope, renderer::DrawCall& call)
{
    if (scope.mode == FiberPassMode::SHADOW) {
        SubmitCountedShadow(scope.parts.visibility.core, scope.out, call);
    } else {
        SubmitCounted(scope.parts.visibility.core, scope.out, call);
    }
}

/// @brief 資源・パイプライン・カメラ定数・描画先を用意する。描けないなら false。
/// @param[in,out] visibility 描画の文脈。
/// @param[in] mode 描くモード。
/// @param[in] lightFrame 影モードの光源カメラ。影以外は null。
/// @param[out] scope 用意した共通状態 (戻り値が true のときだけ有効)。
bool PrepareFiberPass(const GeometryDrawParts& parts, FiberPassMode mode, const PerFrameCB* lightFrame, FiberPassScope& scope)
{
    const ViewVisibility& visibility = parts.visibility;
    auto& resources = visibility.core.Resources();
    auto& cache = scope.cache;
    // 資源がまだ作られていない (初期化前やデバイス再作成直後) 場合は描かずに戻る。モードごとに必要な資源も以降で確認する。
    if (!cache.m_material.IsValid() || !cache.m_frame.IsValid() || !cache.m_pipeline.IsValid()) {
        return false;
    }
    if (mode == FiberPassMode::VELOCITY && !cache.m_motion.IsValid()) {
        return false;
    }
    if (mode == FiberPassMode::COLOR && visibility.core.Layout().isDeferred && !cache.m_deferredPipeline.IsValid()) {
        return false;
    }
    scope.mode = mode;
    // ワイヤーフレーム表示は色パスのときだけ。専用の PSO に差し替える。
    scope.wireframe = mode == FiberPassMode::COLOR && visibility.plan.IsWireframe();
    scope.colorPipeline = scope.wireframe
        ? GetOrCreateMaterialPSO(resources, BlendMode::OPAQUE_BLEND, true, 0, 0.0f, renderer::MaterialFillMode::WIREFRAME)
        : (visibility.core.Layout().isDeferred ? cache.m_deferredPipeline : cache.m_pipeline);
    // カメラ定数 (ビュー・射影行列など) を作って GPU へ書く。影モードでは光源から見た値、それ以外は TAA のジッターを含む通常カメラの値を使う。
    const auto cameraData = lightFrame ? *lightFrame
        : MakeCameraFrameCB(visibility.core.GetCamera(), visibility.core.Layout().taaJitterNdcX, visibility.core.Layout().taaJitterNdcY);
    resources.Update(visibility.core.Owner<CommonRenderResources>().frameCB, &cameraData, sizeof(cameraData));
    // 描画先をモードごとに決めて設定する。GBuffer・速度・HDR の 3 つで、影と選択マスクは呼び出し側がすでに描画先を設定済み。
    if (mode != FiberPassMode::SHADOW && mode != FiberPassMode::SELECTION) {
        const GraphTargetId target = mode == FiberPassMode::GBUFFER ? resname::GBUFFER
            : mode == FiberPassMode::VELOCITY ? resname::VELOCITY : resname::HDR;
        if (!visibility.core.Res().Target(target).IsValid()) {
            return false;
        }
        visibility.core.Commands().SetRenderTarget(visibility.core.Res().Target(target), resources);
    }
    return true;
}

/// @brief 繊維が距離・視錐台・オクルージョンのどれかで描画対象から外れるかを判定する。
/// @param[in] scope 共通状態。統計カウンターは scope.out に加算する。
/// @param[in] surface 判定する繊維。
/// @return 描かずに飛ばすなら true。
bool IsFiberCulled(const FiberPassScope& scope, const RenderFiberInput& surface)
{
    const GeometryDrawParts& parts = scope.parts;
    const ViewVisibility& visibility = parts.visibility;
    auto& out = scope.out;
    // 境界球 (中心と半径) があるものは、ここで見えるかどうかを判定して、見えなければ描かずに次へ進む。
    if (!surface.hasBounds) {
        return false;
    }
    const WorldBounds bounds{surface.boundsCenter, surface.boundsRadius};
    // 影モードは光源の視錐台との交差だけを見る。距離・オクルージョンの判定は行わない。
    if (scope.lightFrustum) {
        return !scope.lightFrustum->IntersectsSphere(bounds.center, bounds.radius);
    }
    // 通常モードの判定を順に行う。遠すぎる物 (距離カリング) → カメラの視錐台の外 (視錐台カリング) → 他の物に隠れている物 (オクルージョンカリング)。
    // 統計は色パスのときだけ加算する。
    const bool countStats = scope.mode == FiberPassMode::COLOR;
    if (!IsWithinDrawDistance(MakeVisibilityQuery(visibility), {bounds.center, bounds.radius, visibility.culling.hasLayerCullDistances && visibility.culling.cullLayerDistances[surface.layer] > 0 ? visibility.culling.cullLayerDistances[surface.layer] : visibility.culling.cullMaxDistance})) {
        if (countStats) {
            ++out.stats.distanceCulled;
        }
        return true;
    }
    const auto& cullingFrustum = visibility.culling.cullingView.frustum;
    if (visibility.culling.frustumCullingEnabled && cullingFrustum
        && !cullingFrustum->IntersectsSphere(bounds.center, bounds.radius)) {
        if (countStats) {
            ++out.stats.frustumCulled;
        }
        return true;
    }
    if (scope.mode != FiberPassMode::SELECTION
        && IsViewOccluded(visibility, bounds.center, bounds.radius > 0
            ? bounds.radius + std::max(visibility.culling.cullingBoundsPadding, 0.0f) : 0)) {
        if (countStats) {
            ++out.stats.occlusionCulled;
        }
        return true;
    }
    return false;
}

/// @brief 距離 LOD を frame へ反映する。遠距離を超えたら描かないので false。
/// @param[in] fiber 繊維の設定 (LOD の距離と層数)。
/// @param[in] distance LOD の基準点とカメラの距離 [m]。
/// @param[out] frame 層数と lod.x / lod.y を書き換えるフレーム定数。
bool ApplyDistanceLod(const FiberDrawSettings& fiber, float distance, FiberFrameCB& frame)
{
    const float sparseStart = fiber.m_terrainSparseLodStart;
    const bool sparseTerrain = sparseStart > 0.0f && distance >= sparseStart;
    // 距離 LOD が有効なとき、近距離から遠距離にかけて層数と根元数を減らし、遠距離を超えたら描かない。
    const float nearDistance=std::max(fiber.m_lodNear,0.0f);
    const float farDistance=std::max(fiber.m_lodFar,nearDistance+0.1f);
    if (distance>=farDistance) {
        return false;
    }
    frame.m_shellCount=static_cast<float>(renderer::FiberLodShellCount(fiber.m_shellCount,fiber.m_minShellCount,distance,nearDistance,farDistance));
    const float t=std::clamp((distance-nearDistance)/(farDistance-nearDistance),0.0f,1.0f);
    // lod.x は葉の「提出する割合」で、遠距離で 1.0 から 0.25 まで減らす。lod.y は遠距離の手前 10% の区間で 1 から 0 へ落とす係数で、端で急に消えないようにする。
    frame.m_lod.x=1.0f-0.75f*t;
    frame.m_lod.y=std::clamp((farDistance-distance)/(0.1f*(farDistance-nearDistance)),0.0f,1.0f);
    // 地形の疎なバッファへ切り替わる距離がある場合は、切り替え前後で密度が揃うように割合を上書きする。
    if (sparseStart > 0.0f) {
        // 生成済み根元の先頭を使い、疎なバッファへ切り替わる前後で同じ密度にする。
        const float start = sparseTerrain ? sparseStart : nearDistance;
        const float end = sparseTerrain ? farDistance : sparseStart;
        const float fraction = sparseTerrain ? 0.25f : TERRAIN_SPARSE_BLADE_DENSITY_SCALE;
        frame.m_lod.x = std::lerp(1.0f, fraction, std::clamp((distance - start) / (end - start), 0.0f, 1.0f));
    }
    return true;
}

/// @brief 繊維 1 つのフレーム定数 (層数・LOD・葉の分割数・ハイブリッド) を今フレームの距離に合わせて作る。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
/// @param[in] drawBlades 葉を描くか。
/// @param[out] frame 作ったフレーム定数。
/// @return 遠すぎて描かないなら false。
bool BuildFiberFrame(const FiberPassScope& scope, const RenderFiberInput& surface, bool drawBlades, FiberFrameCB& frame)
{
    const auto& fiber = surface.settings;
    const ViewVisibility& visibility = scope.parts.visibility;
    // フレーム定数をコピーし、層数と LOD (遠いほど軽くする設定) を今フレームの距離に合わせて書き換える。
    frame = surface.frame;
    frame.m_shellCount = static_cast<float>(std::clamp(fiber.m_shellCount, 1, 64));
    // LOD の基準点とカメラの距離。以降の LOD の計算はこの距離を使う。
    const float distance=(surface.lodCenter-visibility.core.GetCamera().m_position).Length();
    const float sparseStart = fiber.m_terrainSparseLodStart;
    const bool sparseTerrain = sparseStart > 0.0f && distance >= sparseStart;
    if (fiber.m_distanceLod && !ApplyDistanceLod(fiber, distance, frame)) {
        return false;
    }
    // 葉の分割数。影は専用の設定があればそれを使い、1〜6 の範囲に収める (インデックスバッファが 6 本のため)。疎な地形の遠景では 1 に固定する。
    if (drawBlades) {
        const int segments = scope.mode == FiberPassMode::SHADOW && fiber.m_shadowBladeSegments > 0
            ? fiber.m_shadowBladeSegments : fiber.m_bladeSegments;
        frame.m_lod.z = sparseTerrain ? 1.0f : static_cast<float>(std::clamp(segments, 1, 6));
    }
    // 影は層の隙間が見えにくく、カスケード・光源の面の数だけ全層を描くので層数を別に絞る。層間隔は fiberShellCount から求まるので視差の上乗せも自動で太る。
    if (scope.mode == FiberPassMode::SHADOW) {
        frame.m_shellCount = std::min(frame.m_shellCount, static_cast<float>(std::clamp(fiber.m_shadowShellCount, 1, 64)));
    }
    // 殻とひれを併用するモードかどうかをシェーダーへ伝える。
    frame.m_hybrid = fiber.m_mode == FiberRenderMode::HYBRID ? 1.0f : 0.0f;
    return true;
}

/// @brief 殻・ひれ・葉のシェーダーを取得し、スキニング済み頂点を解決する。描けないなら false。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
/// @param[in,out] draw drawFins / drawShells / drawBlades / skinned を入力とし、シェーダーと頂点を書く。
bool ResolveFiberShaders(const FiberPassScope& scope, const RenderFiberInput& surface, FiberDraw& draw)
{
    const auto mode = scope.mode;
    auto& resources = scope.parts.visibility.core.Resources();
    // スキニング (骨による変形) 済みの頂点が準備できていれば、殻はそれを使う。準備できていない場合は描かずに次へ進む。速度モードは前フレームとの比較のため常にシェーダー側で変形する。
    draw.skinnedVertices = surface.skinnedVertices;
    if (draw.skinned && draw.drawShells && surface.preparedSkinning && mode != FiberPassMode::VELOCITY
        && !ResolvePreparedSkinningOutput(surface.preparedSkinning, surface.preparedSkinningWrite, draw.skinnedVertices)) {
        return false;
    }
    draw.shellPreSkinned = draw.skinned && draw.skinnedVertices.IsValid() && mode != FiberPassMode::VELOCITY;
    // 今回使う 3 種類 (殻・ひれ・葉) のシェーダーを取得する。葉はスキニング非対応なので、スキンドなら使わない。
    const auto* appearance = surface.appearance.get();
    if (draw.drawShells) {
        draw.shellShader = GetFiberShader(scope.cache, resources, mode, FiberShape::SHELL, draw.skinned && !draw.shellPreSkinned, appearance);
    }
    if (draw.drawFins) {
        draw.finShader = GetFiberShader(scope.cache, resources, mode, FiberShape::FIN, draw.skinned, appearance);
    }
    if (draw.drawBlades && !draw.skinned) {
        draw.bladeShader = GetFiberShader(scope.cache, resources, mode, FiberShape::BLADE, false, appearance);
    }
    // どのシェーダーも使えない (読み込み失敗など) ならこの繊維は描けないので飛ばす。
    return draw.shellShader.IsValid() || draw.finShader.IsValid() || draw.bladeShader.IsValid();
}

/// @brief 葉の描き方 (三角形リスト・ストリップ・インデックス付き) を決める。lod.w=1 はインスタンス描画の方式を表す。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
/// @param[in,out] draw bladeStrip と bladeIndices を書く。
/// @param[in,out] frame lod.w を書く。
void ChooseBladeDrawStyle(const FiberPassScope& scope, const RenderFiberInput& surface, FiberDraw& draw, FiberFrameCB& frame)
{
    if (!draw.bladeShader.IsValid()) {
        return;
    }
    frame.m_lod.w = 0.0f;
    const auto geometryMode = scope.parts.visibility.geometry.rasterMode;
    if (geometryMode == RasterGeometryMode::TRIANGLE_LIST) {
        return;
    }
    // 専用シェーダーがインスタンス方式に対応していないなら、従来の三角形リストのままにする。
    const bool customBladeShader = surface.appearance
        && surface.appearance->shaders[static_cast<size_t>(scope.mode) * 2] == draw.bladeShader;
    if (customBladeShader && !scope.parts.visibility.core.Resources().Shaders().GetCapabilities(draw.bladeShader).SupportsInstancedFiberBlade()) {
        return;
    }
    draw.bladeStrip = geometryMode == RasterGeometryMode::TRIANGLE_STRIP;
    if (geometryMode == RasterGeometryMode::INDEXED_FIBER_LIST) {
        draw.bladeIndices = GetFiberBladeIndexBuffer(scope.cache, static_cast<uint32_t>(frame.m_lod.z));
    }
    if (draw.bladeStrip || draw.bladeIndices.IsValid()) {
        frame.m_lod.w = 1.0f;
    }
}

/// @brief 材質の定数バッファを結び付ける。素材が独自パラメーターを持つならその定数バッファを使う。
/// @param[in,out] call 結び付け先の描画命令。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
void BindFiberMaterial(renderer::DrawCall& call, const FiberPassScope& scope, const RenderFiberInput& surface)
{
    auto& resources = scope.parts.visibility.core.Resources();
    auto& cache = scope.cache;
    const auto& settings = surface.material;
    call.constantBuffers[cb::MATERIAL] = cache.m_material;
    // 素材が独自の材質パラメーターを持つ場合は、その定数バッファを使う。先頭の標準部分だけ今回の設定で上書きし、変化があるときだけ送る。
    if (!surface.appearance || surface.appearance->params.size() < sizeof(settings)) {
        return;
    }
    const auto& appearance = *surface.appearance;
    if (appearance.materialCB.IsValid()
        && std::memcmp(appearance.params.data(), &settings, sizeof(settings)) == 0) {
        call.constantBuffers[cb::MATERIAL] = appearance.materialCB;
        return;
    }
    auto bytes = appearance.params;
    std::memcpy(bytes.data(), &settings, sizeof(settings));
    const auto* buffer = resources.Get(cache.m_appearanceMaterial);
    if (!buffer || buffer->GetSize() < bytes.size()) {
        if (cache.m_appearanceMaterial.IsValid()) {
            resources.Release(cache.m_appearanceMaterial);
        }
        cache.m_appearanceMaterial = resources.Buffers().CreateConstant(static_cast<uint32_t>(bytes.size()));
        cache.m_appearanceBytes.clear();
    }
    if (cache.m_appearanceBytes != bytes) {
        resources.Update(cache.m_appearanceMaterial, bytes.data(), static_cast<uint32_t>(bytes.size()));
        cache.m_appearanceBytes = std::move(bytes);
    }
    call.constantBuffers[cb::MATERIAL] = cache.m_appearanceMaterial;
}

/// @brief 色パスの照明用の資源 (光源・影・IBL 環境光) を結び付ける。
void BindFiberColorResources(renderer::DrawCall& call, const GeometryDrawParts& parts)
{
    const ViewVisibility& visibility = parts.visibility;
    call.constantBuffers[cb::LIGHT] = visibility.core.Owner<CommonRenderResources>().lightCB;
    call.constantBuffers[cb::SHADOW] = visibility.core.Owner<ShadowResources>().shadowCB;
    call.constantBuffers[cb::ADVANCED_GRAPHICS] = parts.view.advancedGraphicsCB;
    BindForwardShadingResources(call, parts);
    call.textures[srv::SHADOW] = visibility.core.Resources().RenderTargets().GetDepthTexture(visibility.core.Res().Target(resname::SHADOW_MAP));
    call.textures[srv::IBL_IRRADIANCE] = parts.environment.iblIrradiance;
    call.textures[srv::IBL_PREFILTER] = parts.environment.iblPrefilter;
    call.textures[srv::IBL_BRDF_LUT] = visibility.core.Owner<SkyResources>().iblBrdfLut;
}

/// @brief 速度モードの定数 (前フレームの変形・TAA ジッター) を送り、深度などを結び付ける。
/// @param[in,out] call 結び付け先の描画命令。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
/// @param[in] frame 今フレームのフレーム定数。
/// @param[in] drawBlades 葉を描くか (履歴の識別に使う頂点の種類が変わる)。
void BindFiberVelocity(renderer::DrawCall& call, const FiberPassScope& scope, const RenderFiberInput& surface,
                       const FiberFrameCB& frame, bool drawBlades)
{
    const GeometryDrawParts& parts = scope.parts;
    const ViewVisibility& visibility = parts.visibility;
    auto& resources = visibility.core.Resources();
    // 速度モードは前フレームとの差から動きベクトルを作る。履歴を進めて前フレームの変形を取り出し、モーション定数へ詰める。
    const uint64_t geometryIdentity = drawBlades
        ? (static_cast<uint64_t>(surface.blades.m_blades.gen)<<32)|surface.blades.m_blades.id
        : (static_cast<uint64_t>(surface.vertices.gen)<<32)|surface.vertices.id;
    auto& history = AdvanceFiberHistory(scope.cache, surface, visibility.core, frame, geometryIdentity);
    const auto& prev = history.m_previous;
    FiberMotionCB motion{};
    motion.m_previousWorld = prev.m_world;
    motion.m_previousNormal = math::Matrix4::InverseTransposeAffine(prev.m_world);
    motion.m_previousWindTime = {prev.m_wind.x, prev.m_wind.y, prev.m_wind.z, prev.m_time};
    motion.m_previousShape = {prev.m_length, prev.m_windResponse, prev.m_maxBend, prev.m_gravityBend};
    motion.m_previousGust = {prev.m_turbulence, prev.m_pulseFrequency, 0.0f, 0.0f};
    // 履歴が有効で、スキンドなら前フレームの骨行列も有効なときだけ 1 を立てる。無効なら速度は 0 として扱う。TAA のジッターも渡す。
    motion.m_motion = {visibility.core.Layout().taaJitterNdcX, visibility.core.Layout().taaJitterNdcY, history.m_valid && (!surface.skinned || surface.validPreviousSkin) ? 1.0f : 0.0f, 0.0f};
    UploadIfChanged(resources, scope.cache.m_motion, scope.cache.m_uploadedMotion, motion);
    call.constantBuffers[cb::FIBER_MOTION] = scope.cache.m_motion;
    call.constantBuffers[cb::ADVANCED_GRAPHICS] = parts.view.advancedGraphicsCB;
    call.textures[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(visibility.core.Res().Target(resname::HDR));
}

/// @brief 描画命令の共通部分 (PSO・定数バッファ・フロー・骨行列・モード別の資源) を組み立てる。
/// @param[in] scope 共通状態。
/// @param[in] surface 対象の繊維。
/// @param[in] draw 描き方の決定結果。
/// @param[in] frame 今フレームのフレーム定数。
renderer::DrawCall BuildFiberCall(const FiberPassScope& scope, const RenderFiberInput& surface,
                                  const FiberDraw& draw, const FiberFrameCB& frame)
{
    const GeometryDrawParts& parts = scope.parts;
    const ViewVisibility& visibility = parts.visibility;
    const auto mode = scope.mode;
    // 描画コマンドを組み立てる。PSO と定数バッファの割り当て (カメラ・オブジェクト・材質など) を最初に決める。
    renderer::DrawCall call;
    call.pipelineState = scope.cache.m_pipeline;
    if (mode == FiberPassMode::COLOR) {
        // Deferred は GBuffer の深度を転写済み。DEPTH_SKY (等しい深度も通す) / 読取専用で固有の繊維照明を上書きする。
        call.pipelineState = scope.colorPipeline;
    }
    call.constantBuffers[cb::CAMERA] = visibility.core.Owner<CommonRenderResources>().frameCB;
    call.constantBuffers[cb::OBJECT] = visibility.core.Owner<CommonRenderResources>().objectCB;
    BindFiberMaterial(call, scope, surface);
    call.constantBuffers[cb::FIBER_FRAME] = scope.cache.m_frame;
    call.constantBuffers[cb::FIBER_CONTACT] = scope.cache.m_contacts;
    // 局所 FlowField は VS の t2 (vsBuffers[1])、Baked の速度場アトラスは t26。GPU 粒子と同じ組。
    // 局所フローフィールド (風などの流れ) と、ベイクした速度場アトラスをシェーダーへ渡す。
    call.vsBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = surface.flows;
    call.textures[srv::VELOCITY_FIELD] = surface.velocityField;
    // スキニング用の骨行列 (今フレームと前フレーム) を渡す。
    if (draw.skinned) {
        call.constantBuffers[cb::SKINNING]=surface.skin;
        call.constantBuffers[cb::FIBER_PREVIOUS_SKINNING]=surface.previousSkin;
    }
    if (mode==FiberPassMode::SELECTION) {
        call.pipelineState=scope.cache.m_pipeline;
    }
    // 色パスは光源・影・IBL (環境光) などの照明用の資源をまとめて渡す。
    if (mode == FiberPassMode::COLOR) {
        BindFiberColorResources(call, parts);
    }
    if (mode == FiberPassMode::VELOCITY) {
        BindFiberVelocity(call, scope, surface, frame, draw.drawBlades);
    }
    return call;
}

/// @brief ひれ (薄い板状の描画物) を、専用の頂点・インデックスバッファで描く。
void SubmitFiberFins(const FiberPassScope& scope, const RenderFiberInput& surface, const FiberDraw& draw, renderer::DrawCall& call)
{
    if (!draw.finShader.IsValid()) {
        return;
    }
    const auto& fins = surface.fins;
    if (!fins.m_vertices.IsValid() || !fins.m_indices.IsValid()) {
        return;
    }
    call.shader = draw.finShader;
    call.vertexBuffer = fins.m_vertices;
    call.indexBuffer = fins.m_indices;
    call.indexCount = fins.m_indexCount;
    SubmitFiberCall(scope, call);
}

/// @brief 殻を描く。元メッシュを層の数だけインスタンス描画して重ねる。スキニング済みなら頂点バッファを差し替える。
void SubmitFiberShells(const FiberPassScope& scope, const RenderFiberInput& surface, const FiberDraw& draw,
                       const FiberFrameCB& frame, renderer::DrawCall& call)
{
    if (!draw.shellShader.IsValid()) {
        return;
    }
    call.shader = draw.shellShader;
    call.vertexBuffer = draw.shellPreSkinned ? draw.skinnedVertices : surface.vertices;
    if (draw.shellPreSkinned && surface.preparedSkinning) {
        call.preparedSkinning = surface.preparedSkinning;
        call.preparedSkinningRow = surface.preparedSkinningWrite;
    }
    call.indexBuffer = surface.indices;
    call.indexCount = surface.indexCount;
    call.instanceCount = static_cast<uint32_t>(frame.m_shellCount);
    SubmitFiberCall(scope, call);
}

/// @brief 葉を描く。頂点バッファは持たず、葉の根元データから頂点シェーダーが形を作る。
void SubmitFiberBlades(const FiberPassScope& scope, const RenderFiberInput& surface, const FiberDraw& draw,
                       const FiberFrameCB& frame, renderer::DrawCall& call)
{
    if (!draw.bladeShader.IsValid()) {
        return;
    }
    call.preparedSkinning.reset();
    call.preparedSkinningRow = 0;
    const auto& blades=surface.blades;
    if (!blades.m_blades.IsValid() || blades.m_bladeCount == 0) {
        return;
    }
    // 頂点バッファなし。距離 LOD は先頭から提出する根元数を減らす。
    // 距離 LOD の割合ぶんだけ先頭から根元を提出する。0 になったらこの繊維は描かない。
    const auto bladeCount = static_cast<uint32_t>(static_cast<float>(blades.m_bladeCount) * frame.m_lod.x);
    if (bladeCount == 0) {
        return;
    }
    const auto segments = static_cast<uint32_t>(frame.m_lod.z);
    call.shader = draw.bladeShader;
    call.vertexBuffer = {};
    call.indexBuffer = draw.bladeIndices;
    call.indexCount = draw.bladeIndices.IsValid() ? segments * 6u : 0;
    call.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = blades.m_blades;
    if (draw.bladeStrip) {
        call.topology = PrimitiveTopology::TRIANGLE_STRIP;
    }
    // インスタンス方式は 1 本を左右 2 インスタンスで描く。そうでない方式は根元ごとに 12 頂点 × 分割数を並べる。
    if (frame.m_lod.w != 0.0f) {
        call.vertexCount = 2u * (segments + 1u);
        call.instanceCount = 2u * bladeCount;
    } else {
        call.vertexCount = bladeCount * segments * 12u;
        call.instanceCount = 1;
    }
    SubmitFiberCall(scope, call);
}

/// @brief 繊維 1 つを、可視判定・LOD・シェーダー選択のあと殻・ひれ・葉として描く。
/// @param[in] scope 共通状態。
/// @param[in] surface 描く繊維。
void DrawFiberSurface(const FiberPassScope& scope, const RenderFiberInput& surface)
{
    const GeometryDrawParts& parts = scope.parts;
    const ViewVisibility& visibility = parts.visibility;
    auto& out = scope.out;
    auto& resources = visibility.core.Resources();
    const auto mode = scope.mode;
    // カメラが見るレイヤー (ビットマスク) に含まれない繊維は描かない。レイヤーは 0〜31 の 32 個。
    if (surface.layer >= 32 || (visibility.core.CullingMask() & (1u << surface.layer)) == 0) {
        return;
    }
    if (mode == FiberPassMode::SELECTION && !surface.selected) {
        return;
    }
    const auto& fiber = surface.settings;
    // 接触 (踏まれて倒れる表現などの入力) の定数を、変化があるときだけ送る。
    UploadIfChanged(resources, scope.cache.m_contacts, scope.cache.m_uploadedContacts, surface.contacts);
    FiberDraw draw;
    draw.drawFins = fiber.m_mode == FiberRenderMode::FIN
        || (fiber.m_mode == FiberRenderMode::HYBRID && mode != FiberPassMode::SHADOW);
    draw.drawShells = fiber.m_mode == FiberRenderMode::SHELL || fiber.m_mode == FiberRenderMode::HYBRID;
    draw.drawBlades = fiber.m_mode == FiberRenderMode::BLADE;
    draw.skinned = surface.skinned;
    // オブジェクト定数 (ワールド行列など) はコピーして使う。ワイヤーフレームのときは照明の扱いだけ書き換える。
    auto object = surface.object;
    if (scope.wireframe) {
        object.objectParams.y = visibility.plan.IsUnlit() ? 2.0f : 1.0f;
    }
    if (mode == FiberPassMode::SHADOW && !surface.cast) {
        return;
    }
    // 統計用に、色パスのときだけ描画対象数を数える。他のモードで数えると同じ物を何度も数えてしまう。
    if (mode == FiberPassMode::COLOR) {
        ++out.stats.totalObjects;
    }
    FiberFrameCB frame;
    if (IsFiberCulled(scope, surface) || !BuildFiberFrame(scope, surface, draw.drawBlades, frame)
        || !ResolveFiberShaders(scope, surface, draw)) {
        return;
    }
    ChooseBladeDrawStyle(scope, surface, draw, frame);
    // ここまでで決めた値を定数バッファへ書き込む。以降は描画コマンド (DrawCall) に、使うシェーダー・バッファ・テクスチャを順に詰めて提出する。
    resources.Update(visibility.core.Owner<CommonRenderResources>().objectCB, &object, sizeof(object));
    UploadIfChanged(resources, scope.cache.m_material, scope.cache.m_uploadedMaterial, surface.material);
    UploadIfChanged(resources, scope.cache.m_frame, scope.cache.m_uploadedFrame, frame);
    auto call = BuildFiberCall(scope, surface, draw, frame);
    SubmitFiberFins(scope, surface, draw, call);
    SubmitFiberShells(scope, surface, draw, frame, call);
    SubmitFiberBlades(scope, surface, draw, frame, call);
}

void ExecuteFiberGeometry(const GeometryDrawParts& parts, RenderPassOutputs& out, FiberPassMode mode,
    const PerFrameCB* lightFrame = nullptr, const math::Frustum* lightFrustum = nullptr)
{
    // 繊維 (毛・草・ひれ状の描画物) を 1 モードぶん描く本体。色・GBuffer・速度・影・選択マスクの全モードがここを通る。
    // 可視判定 (レイヤー・距離・視錐台・オクルージョン) と LOD を決めたうえで、殻 (shell)・ひれ (fin)・葉 (blade) を描画コマンドとして提出する。
    // lightFrame / lightFrustum は影モードのとき、光源から見たカメラと視錐台として渡される。
    // 描く繊維が 1 つも無ければ何もしない。
    const ViewVisibility& visibility = parts.visibility;
    const auto& scene = visibility.core.PassInputs().renderInputs;
    if (!scene || scene->View().fibers.empty()) {
        return;
    }
    FiberPassScope scope{parts, out, GetFiberResources(visibility.core.Resources()), mode, lightFrustum};
    if (!PrepareFiberPass(parts, mode, lightFrame, scope)) {
        return;
    }
    // ここから繊維 1 つごとの処理。可視判定を通ったものだけが、最後の描画提出まで進む。
    for (const auto& surface : scene->View().fibers) {
        DrawFiberSurface(scope, surface);
    }
}
}
void FiberRenderPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // フレームグラフへ、このパスが読み書きする資源を宣言する。HDR は読み書き、影・点光源影・ライトクッキーは読み取り。
    // 水媒質が計画されていれば水のアトラスも読み、画面空間のオクルージョン (AO) の読み取りも宣言する。
    builder.ReadWrite(resname::HDR);
    DeclareLightAtlasReads(builder);
    if (plan.water.waterMediumPlanned) {
        DeclareWaterMediumRead(builder);
    }
    DeclareScreenSpaceOcclusionReads(builder, plan.screenSpace, plan.contactShadow);
}

bool FiberRenderPass::IsEnabled(const Plan& plan) const
{
    // 描く繊維があるときだけこのパスを有効にする。繊維の有無はビューを組む側が 1 回だけ数えて fibersPresent へ載せている。
    return plan.fibers.fibersPresent;
}

void FiberRenderPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 繊維を HDR へ描く。
    ExecuteFiberPass(in.Parts(), out);
}

FBZZ_DEFINE_PASS_WITH(FiberRenderPass, FBZZ_GRAPHICS_API);
void ExecuteFiberSelectionMask(const GeometryDrawParts& parts, RenderPassOutputs& out)
{
    // エディターの選択アウトライン用マスクへ、選択中の繊維を描く。
    ExecuteFiberGeometry(parts, out, FiberPassMode::SELECTION);
}
void ExecuteFiberPass(const GeometryDrawParts& parts, RenderPassOutputs& out)
{
    // Forward / Deferred の色パスとして繊維を HDR へ描く。
    ExecuteFiberGeometry(parts, out, FiberPassMode::COLOR);
}
void ExecuteFiberGBufferPass(const GeometryDrawParts& parts, RenderPassOutputs& out)
{
    // GBuffer パスとして繊維を描く。
    ExecuteFiberGeometry(parts, out, FiberPassMode::GBUFFER);
}
void ExecuteFiberVelocityPass(const GeometryDrawParts& parts, RenderPassOutputs& out)
{
    // 速度パスとして繊維の動きベクトルを描く。TAA やモーションブラーが使う。
    ExecuteFiberGeometry(parts, out, FiberPassMode::VELOCITY);
}
void SubmitFiberShadowCasters(const GeometryDrawParts& parts, RenderPassOutputs& out, const PerFrameCB& frame, const math::Frustum& frustum)
{
    // 影のパスから呼ばれ、繊維を影マップへ描く。frame と frustum は光源側のカメラと視錐台。
    ExecuteFiberGeometry(parts, out, FiberPassMode::SHADOW, &frame, &frustum);
}
}
