/// @file    AuxiliaryViewCapture.cpp
/// @brief   補助ビュー (鏡・ポータルなど) の撮影: 周辺メッシュを別カメラで描くパスの登録と、撮影用の照明・影の準備。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "CubemapCapture.hpp"
#include "ProbeCaptureInternal.hpp"
#include <Core/Util/Fnv1a.hpp>
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/Pipeline/View/AuxiliaryViews.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/Frame/Capture/RenderProbeCapture.hpp>
#include <Graphics/Features/Pipeline/Resources/ReflectionProbeResources.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowConstants.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <Graphics/Features/Geometry/Lighting/ProbeCaptureResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
namespace fbzz::renderer {

using probe_capture_detail::CaptureCandidate;
using probe_capture_detail::CaptureCommandCache;
using probe_capture_detail::CaptureFaceScene;
using probe_capture_detail::CollectCaptureCandidates;
using probe_capture_detail::PreparedCaptureDraw;
using probe_capture_detail::RenderSceneFace;
using probe_capture_detail::VisibleCaptureItem;

namespace {

bool PrepareSurfaceCaptureLighting(const RenderViewInputs& context, const AtmosphereCB& atmosphere)
{
    // 補助ビューの撮影用に、ライト・ポストプロセス・大気の定数を書いて準備する関数。
    if (!context.renderInputs || !PrepareProbeCaptureShadowConstants(context)) {
        return false;
    }

    const auto& common = ReadPart<CommonRenderResources>(context);
    auto& resources = context.resources;
    resources.Update(common.lightCB, &context.Lighting().lightData, sizeof(context.Lighting().lightData));
    PostProcCB post{};
    post.exposure = 1.0f;
    post.time = context.time;
    resources.Update(ReadPart<PostProcessResources>(context).postprocCB, &post, sizeof(post));
    resources.Update(ReadPart<SkyResources>(context).atmCB, &atmosphere, sizeof(atmosphere));
    return true;
}

/// @brief DrawSurfaceCapture が撮影する周辺メッシュの候補と、作業用の領域。
struct SurfaceCaptureScene {
    std::span<const uint32_t> excludedIndices; ///< 描かない元物体の添字 (昇順)。
    std::span<const CaptureCandidate> candidates; ///< 描画候補。
    std::vector<VisibleCaptureItem>& visible; ///< 可視選別の結果を受ける作業用配列。
    CaptureCommandCache* cache; ///< 準備済み命令のキャッシュ。無ければ毎回準備する。
};

void DrawSurfaceCapture(const RenderViewInputs& context, const RenderReflectionProbeInput& input, const Camera& camera,
    const SurfaceCaptureScene& scene)
{
    const auto excludedIndices = scene.excludedIndices;
    const auto candidates = scene.candidates;
    auto& visible = scene.visible;
    auto* cache = scene.cache;
    // カメラ 1 台ぶんの撮影を行う関数。描画先をクリアし、空 (あれば) と周辺メッシュを描く。
    // 各描画先に通常 Z 用の行列を渡し、色と深度をそのビューだけで初期化する。
    // カメラの行列などを、PerFrameCB (フレーム定数) へ詰める。
    PerFrameCB frame{};
    frame.view = camera.GetViewMatrix();
    frame.projection = camera.GetProjectionMatrix();
    frame.viewProjection = frame.projection * frame.view;
    frame.invViewProjection = math::Matrix4::Inverse(frame.viewProjection);
    frame.cameraPos = camera.m_position;
    frame.nearZ = camera.m_near;
    frame.farZ = camera.m_far;
    context.commands.SetRenderTarget(input.target, context.resources);
    context.commands.Clear(camera.m_backgroundColor);
    context.commands.ClearDepth();
    // 空を描く資源がそろっていて、空を描く設定のときだけ空を描く。
    const bool skyReady = ReadPart<SkyResources>(context).HasSkydome();
    if (context.Environment().sky && skyReady) {
        DrawCaptureSky(context, frame);
    }
    RenderSceneFace(context, {input, frame, {camera.GetForward(), camera.GetUp()}, candidates, visible, cache, &camera,
        excludedIndices});
}

/// メインのカメラとは別の視点 (補助ビュー) を描くレンダーグラフのパス。別視点の映像を別の描画先へ撮る。
class AuxiliaryViewPass final : public IRenderPass {
public:
    AuxiliaryViewPass(std::string name, std::vector<AuxiliaryRenderView> views,
        const AtmosphereCB& atmosphere, bool allowCulling)
        : m_name(std::move(name)), m_views(std::move(views)), m_atmosphere(atmosphere), m_allowCulling(allowCulling) {}

    std::string_view Name() const override { return m_name; }
    bool AllowCulling() const override { return m_allowCulling; }
    bool IsEnabled(const RenderViewInputs& context) const override { return context.renderInputs != nullptr; }

    void Setup(PassBuilder& builder, const RenderViewInputs&) const override
    {
        // どの描画先へ書くかを、レンダーグラフ (パスの実行順を決める仕組み) へ宣言する。
        for (const auto& view : m_views) {
            builder.Write(view.targetName);
        }
    }

    void Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&) override
    {
        // パスの実行。ビューを 1 つずつ、それぞれの描画先へ撮影する。
        if (!PrepareSurfaceCaptureLighting(context, m_atmosphere)) {
            return;
        }
        const auto candidates = CollectCaptureCandidates(context, true);
        std::vector<VisibleCaptureItem> visible;
        std::optional<CaptureCommandCache> cache;
        // ビューが複数ある場合だけ、準備した描画命令を共有するためのキャッシュを作る。
        if (m_views.size() > 1) {
            cache.emplace(candidates.size());
        }
        for (const auto& view : m_views) {
            const auto targetHandle = resources.Target(view.targetName);
            const auto* target = context.resources.Get(targetHandle);
            if (!target) {
                continue;
            }

            // 描画先とその高さ (解像度) だけを持つ入力を作る。sourceIndex は UINT32_MAX にして、除外される物体が無いことを示す。
            RenderReflectionProbeInput input;
            input.sourceIndex = UINT32_MAX;
            input.target = targetHandle;
            input.resolution = target->GetHeight();
            DrawSurfaceCapture(context, input, view.camera,
                {view.excludedIndices, candidates, visible, cache ? &*cache : nullptr});
        }
        context.commands.SetRenderTarget({}, context.resources);
    }

private:
    std::string m_name; ///< グラフと GPU プロファイラーで使うパス名。
    std::vector<AuxiliaryRenderView> m_views; ///< このフレームの独立した投影と出力先。
    AtmosphereCB m_atmosphere; ///< 各ビューの空と照明に共通する大気設定。
    bool m_allowCulling; ///< すべての描画先が未使用の場合にグラフから省くか。
};

} // namespace

bool CaptureSurfaceView(const RenderViewInputs& context, const RenderReflectionProbeInput& input,
                        const Camera& camera, std::span<const uint32_t> excludedIndices)
{
    // 1 つのカメラの視点から、指定の描画先へ周辺を撮影する関数。補助ビューの 1 回だけの撮影で使われる。
    if (!context.resources.Get(input.target) || !PrepareSurfaceCaptureLighting(context, input.atmosphere)) {
        return false;
    }
    const auto candidates = CollectCaptureCandidates(context, false);

    std::vector<VisibleCaptureItem> visible;
    DrawSurfaceCapture(context, input, camera, {excludedIndices, candidates, visible, nullptr});
    context.commands.SetRenderTarget({}, context.resources);
    return true;
}

bool PrepareSurfaceCaptureShading(RenderViewInputs& context, const AdvancedGraphicsCB* viewShading)
{
    // 撮影用の拡張グラフィックス定数を、主ビューの値を元に作る関数。画面の画素に依存する効果は、撮影では意味を持たないので切る。
    context.surfaceCaptureAdvancedCB = {};
    if (!viewShading) {
        return false;
    }
    auto& resources = context.resources;
    const auto surfaceCaptureCB = ReadPart<ProbeCaptureResources>(context).surfaceCaptureAdvancedCB;
    const auto* buffer = resources.Get(surfaceCaptureCB);
    if (!buffer || buffer->GetSize() < sizeof(AdvancedGraphicsCB)) {
        return false;
    }

    // IBL・天候・Light Probe Volume は主ビューの値を引き継ぐ。AO と接触影は主カメラの画素の値なので、撮影では受けない。
    AdvancedGraphicsCB shading = *viewShading;
    shading.screenAoStrength = 0.0f;
    shading.screenContactShadowStrength = 0.0f;
    // 撮影の時点でキューブが揃っていなければ、未束縛の SRV を引かせず環境光の代替へ戻す。
    const bool iblBound = context.iblIrradiance.IsValid() && context.iblPrefilter.IsValid()
        && ReadPart<SkyResources>(context).iblBrdfLut.IsValid();
    if (!iblBound) {
        shading.iblIntensity = 0.0f;
    }

    resources.Update(surfaceCaptureCB, &shading, sizeof(shading));
    context.surfaceCaptureAdvancedCB = surfaceCaptureCB;
    return true;
}

bool AddAuxiliaryViewPass(RenderPipeline& pipeline, ResourceManager& resources, std::string passName,
    std::vector<AuxiliaryRenderView> views, const AtmosphereCB& atmosphere, bool allowCulling)
{
    // 補助ビューのパスをパイプラインへ追加する関数。入力 (描画先・カメラの値) をすべて検証してから登録する。1 つでも不正なら何も登録しない。
    if (passName.empty() || views.empty()) {
        return false;
    }
    // 同じ名前・同じ描画先の重複を検出するための集合。
    std::unordered_set<std::string_view> names;
    std::unordered_set<uint32_t> targets;
    std::vector<RenderGraphResourceDesc> descriptions;
    descriptions.reserve(views.size());

    // すべての入力を確かめてから宣言する。無効なビューがあっても名前の一部を登録しない。
    for (auto& view : views) {
        // 描画先は、通常の Z (奥が 1) の、色 1 枚と深度を持つレンダーターゲットに限る。
        const auto* target = resources.Get(view.target);
        if (!target || target->IsReversedZ() || target->GetColorCount() != 1
            || !resources.RenderTargets().GetDepthTexture(view.target).IsValid()) {
            return false;
        }
        if (view.targetName.empty() || !names.insert(view.targetName).second || !targets.insert(view.target.id).second) {
            return false;
        }
        const auto& camera = view.camera;
        // カメラのクリップ距離 (近・遠) と縦横比が、有限で正しい値か確かめる。
        const bool validClipRange = std::isfinite(camera.m_near) && std::isfinite(camera.m_far)
            && camera.m_near > 0.0f && camera.m_far > camera.m_near;
        if (!validClipRange || !std::isfinite(camera.m_aspect) || camera.m_aspect <= 0.0f) {
            return false;
        }
        // 正射影なら高さ、透視なら視野角 (0 から 180 度の間) が正しい値か確かめる。
        const bool validProjection = IsOrthographicProjection(camera.m_projection)
            ? std::isfinite(camera.m_orthoHeight) && camera.m_orthoHeight > 0.0f
            : std::isfinite(camera.m_fovY) && camera.m_fovY > 0.0f && camera.m_fovY < 180.0f;
        if (!validProjection) {
            return false;
        }
        std::sort(view.excludedIndices.begin(), view.excludedIndices.end());

        // レンダーグラフに登録する描画先の説明。RGBA16F (16 ビット浮動小数) は、明るさが 1 を超える HDR の値を持てるため。
        // transient (フレーム内だけの一時リソース) にせず、エイリアシング (他のパスとメモリを共有すること) も許さない設定にしている。
        RenderGraphResourceDesc description;
        description.format = Format::RGBA16F;
        description.width = target->GetWidth();
        description.height = target->GetHeight();
        description.colorCount = 1;
        description.withDepth = true;
        description.transient = false;
        description.allowAliasing = false;
        descriptions.push_back(description);
    }

    // 検証が全部通ってから、描画先を宣言し、パスを追加する。
    for (size_t index = 0; index < views.size(); ++index) {
        pipeline.DeclareTarget(views[index].targetName, views[index].target, descriptions[index]);
    }
    pipeline.AddPass<AuxiliaryViewPass>(std::move(passName), std::move(views), atmosphere, allowCulling);
    return true;
}

} // namespace fbzz::renderer
