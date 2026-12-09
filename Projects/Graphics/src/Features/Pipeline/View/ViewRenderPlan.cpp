/// @file    ViewRenderPlan.cpp
/// @brief   現在のビュー資源から実行可能な描画構成を解決する。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Core/Profiler/ProfileScope.hpp>

namespace fbzz::renderer {
namespace {

/// @brief 登録された拡張を順に呼び、最初に描画方式を引き受けた拡張の結果を採用する。
class ExtensionModeResolver final : public IRenderModeResolver {
public:
    /// @param[in] extensions 登録された描画拡張の一覧。呼び出しの間だけ有効であること。
    /// @param[in] inputs 拡張へ渡す計画の入力。呼び出しの間だけ有効であること。
    /// @param[in] available 通常経路が埋めた準備状況。呼び出しの間だけ有効であること。
    ExtensionModeResolver(const RenderExtensionList& extensions, const RenderPlanInputs& inputs,
        const RenderAvailability& available)
        : m_extensions(extensions), m_inputs(inputs), m_available(available)
    {
        // 借用する 3 つの参照を保存するだけ。呼び出しの間だけ有効。
    }

    [[nodiscard]] bool Resolve(const RenderModeRequest& request, ResolvedRenderPlan& plan) const override
    {
        // 登録された拡張を順に尋ね、最初に引き受けた拡張の結果を計画へ書いて true を返す。誰も引き受けなければ false。
        for (const auto& extension : m_extensions) {
            if (extension->ResolveRenderMode(m_inputs, request, m_available, plan)) {
                return true;
            }
        }
        return false;
    }

private:
    const RenderExtensionList& m_extensions; ///< 登録された描画拡張の一覧への借用。
    const RenderPlanInputs& m_inputs; ///< 拡張へ渡す計画の入力への借用。
    const RenderAvailability& m_available; ///< 通常経路が埋めた準備状況への借用。
};

} // namespace

const ResolvedRenderPlan& PrepareViewRenderPlan(ResourceManager& resources, const IRendererInfo& info,
    const RenderSettings& settings, RenderViewResources& view,
    const CommonRenderResources& shared, const RenderPassHandles& handles,
    bool experimentalFeaturesEnabled, const RenderExtensionList& extensions)
{
    // ビューの資源 (描画先テクスチャ・シェーダー・定数バッファ) が揃っているかを調べ、実際に実行できる描画構成を決めて view.renderPlan に保存する。
    // 描画方式を決める流れ: 準備状況 (RenderAvailability) を集める -> 方式を解決 (ResolveRenderPlan) -> 拡張に任せる方式は拡張が解決。
    // 呼ばれる時期: ビューの描画の準備段階で、フレームごと。
    FBZZ_PROFILE_SCOPE("Graphics::PrepareViewRenderPlan");
    // 描画先 (レンダーターゲット) が存在し、ビューの大きさと一致しているかを調べるラムダ (大きさが違う描画先は使えない)。
    const auto hasViewExtent = [&](ResourceHandle<RenderTargetTag> handle) {
        const auto* target = resources.Get(handle);
        return target && target->GetWidth() == view.width && target->GetHeight() == view.height;
    };
    // 最終出力先が準備できているか。出力先を指定していれば、その大きさが画面と一致するか。指定が無ければバックバッファ (画面そのもの) の大きさと比べる。
    const auto* output = resources.Get(view.output);
    RenderAvailability available;
        available.outputsReady = view.nativeWidth > 0 && view.nativeHeight > 0
        && (view.output.IsValid()
            ? output && output->GetWidth() == view.nativeWidth && output->GetHeight() == view.nativeHeight
            : info.GetWidth() == view.nativeWidth && info.GetHeight() == view.nativeHeight);

    // 以下の 3 つのラムダは、機能ごとの資源の持ち主から、シェーダーや定数バッファを取り出す。
    // 機能ごとの持ち主は作らずに引く。まだ無い (または空の) 持ち主は、その機能の資源が無いものとして扱う。
    const auto deferredShader = [&](ResourceHandle<ShaderTag> DeferredResources::* member) {
        return OwnedHandle(resources, member);
    };
    const auto postShader = [&](ResourceHandle<ShaderTag> PostProcessResources::* member) {
        return OwnedHandle(resources, member);
    };
    const auto clusterBuffer = [&](ResourceHandle<ConstantBufferTag> ClusterLightResources::* member) {
        return OwnedHandle(resources, member);
    };

    // 不透明物の描画に必要なものが揃っているか: GBuffer (法線などを書く中間画像) とそのシェーダー、ディファードライティングのシェーダー、深度コピーのシェーダー。
    available.opaque = {
        hasViewExtent(view.gbuffer) && resources.Get(view.gbuffer)->GetColorCount() == GBUFFER_COLOR_COUNT
            && resources.Get(deferredShader(&DeferredResources::gbufferShader)),
        resources.Get(deferredShader(&DeferredResources::deferredLightingShader)) != nullptr,
        resources.Get(shared.depthCopyShader) != nullptr,
    };
    // Raster の描画経路 (HDR・LDR の描画先、カメラ・オブジェクト・ライトの定数バッファ、PSO、合成シェーダー) が揃っているか。
    available.rasterPipelineReady = hasViewExtent(view.hdr) && hasViewExtent(view.ldr)
        && resources.Get(shared.frameCB) && resources.Get(shared.objectCB)
        && resources.Get(shared.lightCB) && resources.Get(OwnedHandle(resources, &PostProcessResources::postprocCB))
        && resources.Get(view.advancedGraphicsCB)
        && resources.Get(settings.IsWireframe() ? shared.wireframePSO : shared.defaultPSO)
        && resources.Get(shared.postprocPSO) && resources.Get(postShader(&PostProcessResources::compositeShader));
    // 解像度変換 (アップスケール) が必要なビューでは、変換元のテクスチャと、拡大または縮小用のシェーダー (無ければ単純コピー) も必要。
    if (view.needsUpscale && available.rasterPipelineReady) {
        const bool magnify = view.width < view.nativeWidth || view.height < view.nativeHeight;
        const auto filter = magnify ? postShader(&PostProcessResources::upscaleShader)
                                    : postShader(&PostProcessResources::downscaleShader);
        available.rasterPipelineReady = hasViewExtent(view.upscaleSrc)
            && (resources.Get(filter) || resources.Get(shared.copyColorShader));
    }
    // クラスタードライティング (画面を小さな領域に分け、領域ごとに影響するライトだけを計算する方式) の資源が揃っているか。
    available.clusteredLightingReady = !settings.IsUnlit() && !settings.clustered.forceAllLights
        && resources.Get(handles.punctualLightBuffer) && resources.Get(clusterBuffer(&ClusterLightResources::clusterCB))
        && resources.Get(OwnedHandle(resources, &ClusterLightResources::clusterIndexBuffer))
        && resources.Get(OwnedHandle(resources, &ClusterLightResources::clusterCullCS));

    // RASTER 以外の方式 (レイトレーシングなど) は、拡張が自分の状態から準備状況と被覆を決めて解決する。
    // 拡張に渡す入力をまとめ、拡張が方式を解決できるようにしてから、最終の描画計画を決める。
    const RenderPlanInputs planInputs{resources, settings, view, shared, handles, info.GetCapabilities(),
        experimentalFeaturesEnabled};
    const ExtensionModeResolver resolver(extensions, planInputs, available);
    view.renderPlan = ResolveRenderPlan(settings, settings.modeRequest, available, &resolver);
    return view.renderPlan;
}

} // namespace fbzz::renderer
