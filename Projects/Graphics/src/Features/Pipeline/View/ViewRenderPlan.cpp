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

/// @brief 描画構成の準備状況を調べるときに共通で使う資源の組。機能ごとの持ち主から、シェーダーや定数バッファを取り出す。
struct PlanProbe {
    ResourceManager& resources;           ///< 資源の存在確認に使うリソース管理。
    const RenderSettings& settings;       ///< 描画設定。
    RenderViewResources& view;            ///< 調べる対象のビュー。
    const CommonRenderResources& shared;  ///< ビュー間で共有する描画資源。

    /// 描画先 (レンダーターゲット) が存在し、ビューの大きさと一致しているか (大きさが違う描画先は使えない)。
    bool HasViewExtent(ResourceHandle<RenderTargetTag> handle) const
    {
        const auto* target = resources.Get(handle);
        return target && target->GetWidth() == view.width && target->GetHeight() == view.height;
    }

    /// 機能ごとの持ち主は作らずに引く。まだ無い (または空の) 持ち主は、その機能の資源が無いものとして扱う。
    template <typename Owner, typename Tag>
    ResourceHandle<Tag> Owned(ResourceHandle<Tag> Owner::* member) const
    {
        return OwnedHandle(resources, member);
    }

    /// 最終出力先が準備できているか。出力先を指定していれば、その大きさが画面と一致するか。指定が無ければバックバッファ (画面そのもの) の大きさと比べる。
    bool OutputsReady(const IRendererInfo& info) const
    {
        const auto* output = resources.Get(view.output);
        return view.nativeWidth > 0 && view.nativeHeight > 0
            && (view.output.IsValid()
                ? output && output->GetWidth() == view.nativeWidth && output->GetHeight() == view.nativeHeight
                : info.GetWidth() == view.nativeWidth && info.GetHeight() == view.nativeHeight);
    }

    /// 不透明物の描画に必要なものが揃っているか: GBuffer (法線などを書く中間画像) とそのシェーダー、ディファードライティングのシェーダー、深度コピーのシェーダー。
    auto Opaque() const
    {
        return OpaqueRenderAvailability{
            HasViewExtent(view.gbuffer) && resources.Get(view.gbuffer)->GetColorCount() == GBUFFER_COLOR_COUNT
                && resources.Get(Owned(&DeferredResources::gbufferShader)),
            resources.Get(Owned(&DeferredResources::deferredLightingShader)) != nullptr,
            resources.Get(shared.depthCopyShader) != nullptr,
        };
    }

    /// Raster の描画経路 (HDR・LDR の描画先、カメラ・オブジェクト・ライトの定数バッファ、PSO、合成シェーダー) が揃っているか。
    /// 解像度変換 (アップスケール) が必要なビューでは、変換元のテクスチャと、拡大または縮小用のシェーダー (無ければ単純コピー) も必要。
    bool RasterPipelineReady() const
    {
        const bool ready = HasViewExtent(view.hdr) && HasViewExtent(view.ldr)
            && resources.Get(shared.frameCB) && resources.Get(shared.objectCB)
            && resources.Get(shared.lightCB) && resources.Get(Owned(&PostProcessResources::postprocCB))
            && resources.Get(view.advancedGraphicsCB)
            && resources.Get(settings.IsWireframe() ? shared.wireframePSO : shared.defaultPSO)
            && resources.Get(shared.postprocPSO) && resources.Get(Owned(&PostProcessResources::compositeShader));
        if (!view.needsUpscale || !ready) {
            return ready;
        }
        const bool magnify = view.width < view.nativeWidth || view.height < view.nativeHeight;
        const auto filter = magnify ? Owned(&PostProcessResources::upscaleShader)
                                    : Owned(&PostProcessResources::downscaleShader);
        return HasViewExtent(view.upscaleSrc) && (resources.Get(filter) || resources.Get(shared.copyColorShader));
    }

    /// クラスタードライティング (画面を小さな領域に分け、領域ごとに影響するライトだけを計算する方式) の資源が揃っているか。
    bool ClusteredLightingReady(const RenderPassHandles& handles) const
    {
        return !settings.IsUnlit() && !settings.clustered.forceAllLights
            && resources.Get(handles.punctualLightBuffer) && resources.Get(Owned(&ClusterLightResources::clusterCB))
            && resources.Get(Owned(&ClusterLightResources::clusterIndexBuffer))
            && resources.Get(Owned(&ClusterLightResources::clusterCullCS));
    }
};

} // namespace

const ResolvedRenderPlan& PrepareViewRenderPlan(ResourceManager& resources, const IRendererInfo& info,
    const RenderSettings& settings, RenderViewResources& view, const ViewPlanShared& shared,
    const ViewPlanOptions& options)
{
    // ビューの資源 (描画先テクスチャ・シェーダー・定数バッファ) が揃っているかを調べ、実際に実行できる描画構成を決めて view.renderPlan に保存する。
    // 描画方式を決める流れ: 準備状況 (RenderAvailability) を集める -> 方式を解決 (ResolveRenderPlan) -> 拡張に任せる方式は拡張が解決。
    // 呼ばれる時期: ビューの描画の準備段階で、フレームごと。
    FBZZ_PROFILE_SCOPE("Graphics::PrepareViewRenderPlan");
    const PlanProbe probe{resources, settings, view, shared.common};
    RenderAvailability available;
    available.outputsReady = probe.OutputsReady(info);
    available.opaque = probe.Opaque();
    available.rasterPipelineReady = probe.RasterPipelineReady();
    available.clusteredLightingReady = probe.ClusteredLightingReady(shared.handles);

    // RASTER 以外の方式 (レイトレーシングなど) は、拡張が自分の状態から準備状況と被覆を決めて解決する。
    // 拡張に渡す入力をまとめ、拡張が方式を解決できるようにしてから、最終の描画計画を決める。
    const RenderPlanInputs planInputs{resources, settings, view, shared.common, shared.handles, info.GetCapabilities(),
        options.experimentalFeaturesEnabled};
    const ExtensionModeResolver resolver(options.extensions, planInputs, available);
    view.renderPlan = ResolveRenderPlan(settings, settings.modeRequest, available, &resolver);
    return view.renderPlan;
}

} // namespace fbzz::renderer
