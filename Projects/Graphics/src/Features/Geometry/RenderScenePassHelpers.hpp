/// @file    RenderScenePassHelpers.hpp
/// @brief   抽出済みメッシュ入力からビュー別の描画コマンドを組み立てる。
/// @author  Hasegawa Jin
/// @date    2026-09-20
#pragma once
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/ForwardShadingBindings.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ProbeCaptureResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/Geometry/MaterialPipelines.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Features/Geometry/RenderSceneDraw.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Visibility/RenderVisibility.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <cassert>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>

namespace fbzz::renderer {

/// @brief 画素の破棄が不要な不透明シャドウキャスターの深度書き込み PSO を取得する。
/// @param[in,out] resources PSO の登録先。
/// @param[in] doubleSided 両面を描画する場合は true。
/// @param[in] depthBias 深度バイアスの定数項。
/// @param[in] depthBiasSlope 深度勾配に掛けるバイアスの係数。
ResourceHandle<PipelineStateTag> GetOrCreateOpaqueShadowPSO(
    ResourceManager& resources, bool doubleSided, int32_t depthBias, float depthBiasSlope);

/// @brief 色を描く前に、同じ描画先へ深度だけを書く PSO を取得する。
/// @param[in,out] resources PSO の登録先。
/// @param[in] doubleSided 両面を描画する場合は true。
/// @param[in] depthBias 色の描画の深度バイアスの定数項。深度は、これより少しだけ奥に書く。
/// @param[in] depthBiasSlope 色の描画の、深度勾配に掛けるバイアスの係数。
/// @note 色の描画の設定 (手前なら描いて深度を書く) は変えない。いちばん手前の面は、少し奥に書いた深度をいつも越えるので、
///       同じ画素に同じ色と深度が残る。奥の面は、画素の色を計算する前に落ちる。
ResourceHandle<PipelineStateTag> GetOrCreateDepthPrepassPSO(
    ResourceManager& resources, bool doubleSided, int32_t depthBias, float depthBiasSlope);

/// @brief 抽出済みのシーン入力を返す。
/// @param[in] inputs パスが読む入力データ (シーン入力を持つ)。
/// @return シーン入力への参照。抽出前 (null) で呼ぶと assert で止まる。
inline const renderer::RenderInputs& SceneInput(const RenderPassInputs& inputs)
{
    assert(inputs.renderInputs && "RenderInputs must be extracted after skinning and before drawing");
    return *inputs.renderInputs;
}

/// @brief オブジェクトがこのビューの描画対象のレイヤーにあり、LOD でも見えているか。
/// @param[in] cullingMask このビューで描画を許すレイヤーのビット集合 (ViewCore::CullingMask)。
/// @param[in] object 調べるオブジェクト。
inline bool MatchesView(uint32_t cullingMask, const renderer::RenderObject& object)
{
    return object.lodVisible && (object.layer < 32 && (cullingMask & (uint32_t{1} << object.layer)) != 0);
}

/// @brief カリングに使う境界球。半径が正のときだけビューの余白 (cullingBoundsPadding) を足す。
/// @param[in] culling ビューのカリング設定。
/// @param[in] object 境界球を持つオブジェクト。
inline WorldBounds RenderBounds(const RenderCullingState& culling, const renderer::RenderObject& object)
{
    return { object.boundsCenter, object.boundsRadius > 0.0f
        ? object.boundsRadius + (std::max)(culling.cullingBoundsPadding, 0.0f) : 0.0f };
}

/// @note 実形状内部でも切り抜き・変形・フェード・深度移動があれば不透明被覆の証明には使えない。
/// @see Assets/Shaders/Material/Surface/PBR.hlsl MaterialConstants とアルファ・葉の頂点契約。
inline bool HasOpaqueOccluderCoverage(const RenderPlanSettings& plan, const RenderObject& object,
    const RenderMaterial& material)
{
    if (object.skinned || object.lodDither != 0 || object.leafWindBoundsPadding != 0 || plan.IsWireframe()
        || !material.valid || !IsOpaqueBlend(material.capabilities.blend)
        || material.shaderCapabilities.vertex != ShaderVertexContract::STANDARD_SURFACE
        || material.shaderCapabilities.opacity == ShaderOpacityContract::UNKNOWN
        || material.depthBias != 0 || material.depthBiasSlope != 0) {
        return false;
    }
    // Unlit などは補助シェーダーを持たなくても、標準頂点と不透明出力を明示できる。
    if (!material.shaderCapabilities.HasStandardVariants()) {
        return material.shaderCapabilities.HasOpaqueOutput();
    }
    uint32_t textureMask;
    std::memcpy(&textureMask, material.gbufferParams.data() + 80, sizeof(textureMask));
    // 浮動小数点のアルベドは負のアルファを持ち得るため、cutoff=0 だけでは被覆を証明できない。
    if (!material.shaderCapabilities.HasOpaqueOutput() && ((textureMask & (1u << srv::ALBEDO)) != 0 || material.textures[srv::ALBEDO].IsValid())) {
        return false;
    }
    float alpha, cutoff, wind;
    std::memcpy(&alpha, material.gbufferParams.data() + 12, sizeof(alpha));
    std::memcpy(&cutoff, material.gbufferParams.data() + 64, sizeof(cutoff));
    std::memcpy(&wind, material.gbufferParams.data() + 68, sizeof(wind));
    if (!std::isfinite(alpha) || alpha < 0 || !std::isfinite(cutoff) || cutoff > 0
        || !std::isfinite(wind) || wind != 0) {
        return false;
    }
    return true;
}

/// @brief 描くカメラ・判定ビューの錐台・カリング設定を、カリング判定が読む形 (RenderVisibilityQuery) にまとめる。
/// @param[in] visibility このビューの可視性の部品の束。
/// @note 距離と極小物は見え方なので描くカメラ、視錐台は見えるかなので判定ビュー (culling.cullingView) の錐台を使う。
inline renderer::RenderVisibilityQuery MakeVisibilityQuery(const ViewVisibility& visibility)
{
    const auto& culling = visibility.culling;
    return { visibility.core.GetCamera().m_position, culling.cullCameraForward,
        culling.frustumCullingEnabled ? CullingFrustum(culling.cullingView) : nullptr,
        culling.cullProjScaleY, culling.smallObjectScreenHeight, culling.cullDistanceSpherical, culling.cullOrthographic };
}

/// @brief オブジェクトの描画距離の上限。レイヤー別の上限があればそれ、なければビュー全体の上限。0 は無制限。
/// @param[in] culling ビューのカリング設定。
/// @param[in] object 距離を調べるオブジェクト。
inline float DrawDistance(const RenderCullingState& culling, const renderer::RenderObject& object)
{
    const float layerDistance = culling.cullLayerDistances[object.layer & (32 - 1)];
    return culling.hasLayerCullDistances && layerDistance > 0.0f ? layerDistance : culling.cullMaxDistance;
}

/// @brief オブジェクトがこのビューに見えるか (距離・極小・視錐台・遮蔽の順に判定) を調べ、外れた理由の統計を加算する。
/// @param[in] visibility このビューの可視性の部品の束。
/// @param[in,out] out 外れた理由の統計の書き込み先。
/// @param[in] object 調べるオブジェクト。
/// @param[in] gpuFrustum true なら視錐台の判定は GPU に任せ、CPU は推定値だけを統計に記録する。
inline bool IsRenderObjectVisible(const ViewVisibility& visibility, RenderPassOutputs& out, const renderer::RenderObject& object, bool gpuFrustum = false)
{
    const auto bounds = RenderBounds(visibility.culling, object);
    auto view = MakeVisibilityQuery(visibility);
    bool gpuEstimateOutside = false;
    // インスタンスバッチが GPU 上で視錐台を判定し、CPU カウンターは推定値だけを記録する。見積もった候補の数も数え、Stats が「CPU で見積もった分を含む」と示せるようにする。
    if (gpuFrustum && view.frustum) {
        gpuEstimateOutside = !view.frustum->IntersectsSphere(bounds.center, bounds.radius);
        view.frustum = nullptr;
        ++out.stats.gpuVisibilityEstimatedObjects;
    }
    switch (renderer::EvaluateVisibility(view,
        { bounds.center, bounds.radius, DrawDistance(visibility.culling, object) })) {
    case renderer::VisibilityResult::DISTANCE_CULLED:
        ++out.stats.distanceCulled;
        return false;
    case renderer::VisibilityResult::SMALL_OBJECT_CULLED:
        ++out.stats.smallObjectCulled;
        return false;
    case renderer::VisibilityResult::FRUSTUM_CULLED:
        ++out.stats.frustumCulled;
        return false;
    case renderer::VisibilityResult::VISIBLE:
        if (gpuEstimateOutside) {
            ++out.stats.frustumCulled;
        }
        if (IsViewOccluded(visibility, bounds.center, bounds.radius)) {
            if (!gpuEstimateOutside) {
                ++out.stats.occlusionCulled;
            }
            return false;
        }
        return true;
    }
    return true;
}

/// @note t14/t15 は VS のボーンパレット専用で、粒子やメッシュレットの描画には束縛しない。
inline void BindGpuBonePalette(DrawCall& draw, const RenderObject& object)
{
    if (object.gpuBones.current.IsValid()) {
        draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = object.gpuBones.current;
        draw.constantBuffers[cb::SKINNING] = {};
    }
}

/// @brief 材質の PSO を取る。ワイヤーフレーム表示なら辺だけを描く PSO にする。
/// @param[in] visibility このビューの可視性の束 (資源の管理器と、表示モードを読む)。
/// @param[in] material PSO の元になる材質。
inline auto MaterialPipeline(const ViewVisibility& visibility, const renderer::RenderMaterial& material)
{
    return GetOrCreateMaterialPSO(visibility.core.Resources(), material.capabilities.blend,
        material.doubleSided, material.depthBias, material.depthBiasSlope, visibility.plan.IsWireframe() ? renderer::MaterialFillMode::WIREFRAME : renderer::MaterialFillMode::SOLID);
}

/// @brief メインビューのシャドウ描画より前に使うプローブ撮影用の定数を更新する。
/// @param[in] core 撮影する側のビューの共通部分 (照明の入力・資源・撮影用の定数バッファの持ち主を読む)。メインビューの定数は保持する。
/// @param[in] shadow 影の設定 (雲影と光源の形状を写す)。
/// @return 撮影用の定数バッファを更新できた場合は true。不足時は定数を更新せず false。
[[nodiscard]] bool PrepareProbeCaptureShadowConstants(const ViewCore& core, const ShadowSettings& shadow);

/// @brief 撮影の描画が、撮影のカメラで振り分けたライトの一覧を読むか。
/// @param[in] parts 撮影ビューの描画部品。
/// @return 鏡などの面撮影で、主ビューもクラスターでライトを絞っているなら true。false なら、撮影は全部のライトを順に調べる。
/// @note SAMPLED は少数のライトを選んで TAA でならす方式なので、TAA の無い撮影では使わない。
inline bool UsesSurfaceCaptureLightList(const GeometryDrawParts& parts)
{
    const ViewCore& core = parts.visibility.core;
    return parts.environment.surfaceCaptureAdvancedCB.IsValid()
        && core.PassInputs().Lighting().clusterLightMode == ClusterLightMode::Clustered
        && core.Owner<ProbeCaptureResources>().surfaceCaptureClusterCB.IsValid();
}

/// @brief プローブ撮影に、全部のライトの配列と撮影専用の影設定を束縛する。鏡などの面撮影には、撮影のカメラで振り分けた一覧も渡す。
/// @param[in,out] draw プローブ撮影の描画コマンド。
/// @param[in] parts プローブ撮影用の定数バッファと照明資源を読む、撮影ビューの描画部品。
inline void BindProbeCaptureLightingResources(DrawCall& draw, const GeometryDrawParts& parts)
{
    BindForwardShadingResources(draw, parts, true);
    const auto& probeCapture = parts.visibility.core.Owner<ProbeCaptureResources>();
    draw.constantBuffers[cb::SHADOW] = probeCapture.reflectionProbeCaptureShadowCB;
    draw.constantBuffers[cb::PUNCTUAL_SHADOW] = probeCapture.reflectionProbeCapturePunctualCB;

    // メインビュー用のアトラスと画面空間テクスチャは、描画前のプローブ撮影では参照できない。
    for (const uint32_t slot : {srv::SHADOW, srv::SCREEN_AO, srv::CONTACT_SHADOW, srv::PUNCTUAL_SHADOW, srv::LIGHT_COOKIE}) {
        draw.textures[slot] = {};
    }

    // 鏡などの面撮影は主ビューと同じ IBL と b8 で照らし、映り込みの環境光と天候を主ビューにそろえる。
    // キューブ撮影は自分が IBL の元になるため、面撮影の b8 が無いときは従来どおり IBL を使わない。
    const RenderEnvironmentState& environment = parts.environment;
    if (environment.surfaceCaptureAdvancedCB.IsValid()) {
        draw.constantBuffers[cb::ADVANCED_GRAPHICS] = environment.surfaceCaptureAdvancedCB;
        draw.textures[srv::IBL_IRRADIANCE] = environment.iblIrradiance;
        draw.textures[srv::IBL_PREFILTER] = environment.iblPrefilter;
        draw.textures[srv::IBL_BRDF_LUT] = parts.visibility.core.Owner<SkyResources>().iblBrdfLut;
    }

    // 面撮影の画素は、撮影のカメラで振り分けたライトだけを調べる。一覧は DrawSurfaceCapture が視点ごとに作り直す。
    if (UsesSurfaceCaptureLightList(parts)) {
        draw.constantBuffers[cb::CLUSTER] = probeCapture.surfaceCaptureClusterCB;
        draw.psBuffers[PixelBufferIndex(srv::CLUSTER_INDICES)] = parts.visibility.core.Owner<ClusterLightResources>().clusterIndexBuffer;
    }
}

inline bool HasColorGeometry(const renderer::RenderMeshItem& item)
{
    return item.visible && item.Geometry().vertexBuffer.IsValid() && item.Geometry().indexBuffer.IsValid();
}

/// @note 現在のビューで解決した資源を借用する。登録簿やハンドルをパス・ビューの外に保持しない。
/// @note 長いリソース名の一時文字列確保を個体ごとに繰り返さないよう、走査の前に解決する。
/// @see https://github.com/microsoft/STL/blob/main/stl/inc/xstring basic_string の短い文字列の格納と string_view からの構築。
inline DrawCall ForwardPassBindings(const GeometryDrawParts& parts, bool bindIbl = true)
{
    const ViewCore& core = parts.visibility.core;
    const auto& common = core.Owner<CommonRenderResources>();
    DrawCall draw;
    draw.constantBuffers[cb::CAMERA] = common.frameCB;
    draw.constantBuffers[cb::OBJECT] = common.objectCB;
    draw.constantBuffers[cb::LIGHT] = common.lightCB;
    draw.constantBuffers[cb::SHADOW] = core.Owner<ShadowResources>().shadowCB;
    draw.constantBuffers[cb::ADVANCED_GRAPHICS] = parts.view.advancedGraphicsCB;
    BindForwardShadingResources(draw, parts);
    draw.textures[srv::SHADOW] = core.Resources().RenderTargets().GetDepthTexture(core.Res().Target(resname::SHADOW_MAP));
    if (bindIbl) {
        draw.textures[srv::IBL_IRRADIANCE] = parts.environment.iblIrradiance;
        draw.textures[srv::IBL_PREFILTER] = parts.environment.iblPrefilter;
        draw.textures[srv::IBL_BRDF_LUT] = core.Owner<SkyResources>().iblBrdfLut;
    }
    return draw;
}

inline DrawCall ForwardDrawWithBindings(const ViewVisibility& visibility, const RenderObject& object,
                                       const RenderMeshItem& item, const DrawCall& bindings)
{
    const auto& material = item.material;
    DrawCall draw = bindings;
    draw.vertexBuffer = object.skinned ? item.Geometry().skinningVertexBuffer : item.Geometry().vertexBuffer;
    draw.indexBuffer = item.Geometry().indexBuffer;
    draw.indexCount = item.Geometry().indexCount;
    draw.vertexCount = item.Geometry().vertexCount;
    draw.shader = material.shader;
    draw.pipelineState = MaterialPipeline(visibility, material);
    draw.layer = IsOpaqueBlend(material.capabilities.blend)
        ? RenderLayer::OPAQUE_LAYER : RenderLayer::TRANSPARENT_LAYER;
    draw.constantBuffers[cb::MATERIAL] = material.paramsBuffer;
    if (object.skinned) {
        draw.constantBuffers[cb::SKINNING] = object.skinningPalette;
        BindGpuBonePalette(draw, object);
    }
    for (size_t i = 0; i < material.textures.size(); ++i) {
        draw.textures[i] = material.textures[i];
    }
    return draw;
}

}
