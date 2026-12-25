/// @file    AuxiliaryViewCapture.cpp
/// @brief   補助ビュー (鏡・ポータルなど) の撮影: 周辺メッシュを別カメラで描くパスの登録と、撮影用の照明・影の準備。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "CubemapCapture.hpp"
#include "ProbeCaptureInternal.hpp"
#include <Core/Util/Fnv1a.hpp>
#include "../RenderScenePassHelpers.hpp"
#include "ClusterLightCulling.hpp"
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Features/Pipeline/View/AuxiliaryViews.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/Features/Geometry/Lighting/RenderProbeCapture.hpp>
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
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>
namespace fbzz::renderer {

using probe_capture_detail::CaptureCandidate;
using probe_capture_detail::CaptureCommandCache;
using probe_capture_detail::CaptureFaceScene;
using probe_capture_detail::CollectCaptureCandidates;
using probe_capture_detail::PreparedCaptureDraw;
using probe_capture_detail::RenderSceneFace;
using probe_capture_detail::VisibleCaptureItem;

namespace {

/// @brief 補助ビューの撮影用に、ライト・ポストプロセス・大気の定数を書いて準備する。
/// @param[in] core 撮影する側のビューの共通部分 (シーン入力・照明の入力・時刻・定数バッファの持ち主を読む)。
/// @param[in] shadow 影の設定 (撮影用の影の定数を作る)。
/// @param[in] atmosphere 撮影に使う大気の定数。
/// @return 準備できたら true。シーン入力や撮影用の定数バッファが無ければ false。
bool PrepareSurfaceCaptureLighting(const ViewCore& core, const ShadowSettings& shadow, const AtmosphereCB& atmosphere)
{
    const RenderPassInputs& inputs = core.PassInputs();
    if (!inputs.renderInputs || !PrepareProbeCaptureShadowConstants(core, shadow)) {
        return false;
    }

    auto& resources = core.Resources();
    resources.Update(core.Owner<CommonRenderResources>().lightCB, &inputs.Lighting().lightData, sizeof(inputs.Lighting().lightData));
    PostProcCB post{};
    post.exposure = 1.0f;
    post.time = inputs.time;
    resources.Update(core.Owner<PostProcessResources>().postprocCB, &post, sizeof(post));
    resources.Update(core.Owner<SkyResources>().atmCB, &atmosphere, sizeof(atmosphere));
    return true;
}

/// @brief 撮影のカメラでライトを振り分け、面撮影の材質が読む一覧と、その引き方の定数を用意する。
/// @param[in] parts 撮影する側のビューの描画の束 (ライトの配列を読む)。
/// @param[in] targetHandle 描画先。大きさから 1 タイルの画素数を決める。
/// @param[in] camera 撮影のカメラ。
/// @param[in] frame 撮影のカメラの行列。
/// @note 主ビューの一覧は主カメラの視錐台で作るので、別の視点からは引けない。全部のライトを順に調べると、画素ごとの手間がライトの本数に比例する。
/// @note 1 つのクラスターへ kMaxLightsPerCluster を超えて届いたライトは、主ビューと同じく番号の大きいものから捨てる。
void PrepareSurfaceCaptureLights(const GeometryDrawParts& parts, ResourceHandle<RenderTargetTag> targetHandle,
    const Camera& camera, const PerFrameCB& frame)
{
    const ViewCore& core = parts.visibility.core;
    auto& resources = core.Resources();
    const auto* target = resources.Get(targetHandle);
    if (!target) {
        return;
    }

    const auto& common = core.Owner<CommonRenderResources>();
    const auto& cluster = core.Owner<ClusterLightResources>();
    const ClusterLightCullView view{common.frameCB, core.Owner<ProbeCaptureResources>().surfaceCaptureClusterCB,
        parts.view.punctualLightBuffer};
    const auto lightCount = static_cast<uint32_t>(core.PassInputs().Lighting().punctualLights.size());
    // 撮影の行列は正射影の印を持たず、正射影のクラスターを作れない。そのときと、絞るライトが無いときは、配列を順に調べる。
    const bool listed = lightCount > 0 && !IsOrthographicProjection(camera.m_projection) && CanCullClusterLights(cluster, view);

    // クラスターは撮影のカメラの近い面から遠い面までを覆う。映る物は必ずどれかのクラスターに入る。
    ClusterConstantsCB constants = MakeClusterGridConstants(target->GetWidth(), target->GetHeight(), camera.m_near, camera.m_far);
    constants.clusterLightMode = static_cast<uint32_t>(listed ? ClusterLightMode::Clustered : ClusterLightMode::Linear);
    constants.punctualLightCount = lightCount;
    resources.Update(view.clusterCB, &constants, sizeof(constants));
    if (!listed) {
        return;
    }

    resources.Update(common.frameCB, &frame, sizeof(frame));
    RecordClusterLightCull(core, cluster, view);
}

/// @brief DrawSurfaceCapture が撮影する周辺メッシュの候補と、作業用の領域。
struct SurfaceCaptureScene {
    std::span<const uint32_t> excludedIndices; ///< 描かない元物体の添字 (昇順)。
    std::span<const CaptureCandidate> candidates; ///< 描画候補。
    std::vector<VisibleCaptureItem>& visible; ///< 可視選別の結果を受ける作業用配列。
    CaptureCommandCache* cache; ///< 準備済み命令のキャッシュ。無ければ毎回準備する。
};

/// @brief カメラ 1 台ぶんの撮影を行う。描画先をクリアし、空 (あれば) と周辺メッシュを描く。
/// @param[in] parts 撮影する側のビューの描画の束。
/// @param[in] input 描画先と解像度。
/// @param[in] camera 撮影のカメラ。
/// @param[in] scene 候補と作業用の領域。
void DrawSurfaceCapture(const GeometryDrawParts& parts, const RenderReflectionProbeInput& input, const Camera& camera,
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
    const ViewCore& core = parts.visibility.core;
    // 描き始める前に、この視点の画素へ届くライトの一覧を作る。
    if (UsesSurfaceCaptureLightList(parts)) {
        PrepareSurfaceCaptureLights(parts, input.target, camera, frame);
    }
    core.Commands().SetRenderTarget(input.target, core.Resources());
    core.Commands().Clear(camera.m_backgroundColor);
    core.Commands().ClearDepth();
    // 空を描く資源がそろっていて、空を描く設定のときだけ空を描く。
    const bool skyReady = core.Owner<SkyResources>().HasSkydome();
    if (core.PassInputs().Environment().sky && skyReady) {
        DrawCaptureSky(core, frame);
    }
    RenderSceneFace(parts, {input, frame, {camera.GetForward(), camera.GetUp()}, candidates, visible, cache, &camera,
        excludedIndices});
}

/// メインのカメラとは別の視点 (補助ビュー) を描くレンダーグラフのパス。別視点の映像を別の描画先へ撮る。
/// @note Plan は持たない。申告 (Setup) が読むのはパス自身の引数 (描画先の名前) で、Plan のバイト列 (計画の省略の比較) に出せないため。
/// @note       同じ位置・同じ名前のパスでも描画先の名前は変わりうるので、計画は毎フレーム呼ぶ (HasPlanSnapshot は false)。
/// @note 撮影の中の配置物は、ExecuteInstanceCapture が入れ子のビュー (ViewCore::Capture) で描く。入力全体は受け取らない。
class AuxiliaryViewPass final : public RenderPassWith<AuxiliaryViewPass> {
public:
    /// @brief 記録 (Run) と有効かの判定が読む部品。描画の束 (GeometryDrawParts) の 5 つと、撮影用の影の定数を作る影の設定。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源・シーン入力・照明の入力・時刻。
        const RenderViewResources& view; ///< このビューの資源 (照明の束縛が読む)。
        const RenderEnvironmentState& environment; ///< IBL・ライトプローブ・面撮影の b8。
        const RenderPassResourceAccess& access; ///< パス資源への経路。
        const RenderScreenSpaceState& screenSpace; ///< 画面空間の出力 (撮影では束縛を外すが、束の一部として渡す)。
        const ShadowSettings& shadow; ///< 撮影用の影の定数を作る影の設定。

        /// @return 5 つの部品から作った描画の束。
        [[nodiscard]] GeometryDrawParts Parts() const { return GeometryDrawParts{core, view, environment, access, screenSpace}; }
    };

    AuxiliaryViewPass(std::string name, std::vector<AuxiliaryRenderView> views,
        const AtmosphereCB& atmosphere, bool allowCulling)
        : m_name(std::move(name)), m_views(std::move(views)), m_atmosphere(atmosphere), m_allowCulling(allowCulling) {}

    std::string_view Name() const override { return m_name; }
    bool AllowCulling() const override { return m_allowCulling; }
    /// @return シーン入力があるときだけ載る (撮る物が無ければ何もしない)。
    bool IsEnabled(const Inputs& in) const { return in.core.PassInputs().renderInputs != nullptr; }

    /// @brief どの描画先へ書くかを、レンダーグラフ (パスの実行順を決める仕組み) へ宣言する。パス自身の引数だけを読む。
    void Setup(PassBuilder& builder) const
    {
        for (const auto& view : m_views) {
            builder.Write(view.targetId);
        }
    }

    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
    {
        // パスの実行。ビューを 1 つずつ、それぞれの描画先へ撮影する。
        const ViewCore& core = in.core;
        if (!PrepareSurfaceCaptureLighting(core, in.shadow, m_atmosphere)) {
            return;
        }
        const GeometryDrawParts parts = in.Parts();
        const auto candidates = CollectCaptureCandidates(core, true);
        std::vector<VisibleCaptureItem> visible;
        std::optional<CaptureCommandCache> cache;
        // ビューが複数ある場合だけ、準備した描画命令を共有するためのキャッシュを作る。
        if (m_views.size() > 1) {
            cache.emplace(candidates.size());
        }
        for (const auto& view : m_views) {
            const auto targetHandle = resources.Target(view.targetId);
            const auto* target = core.Resources().Get(targetHandle);
            if (!target) {
                continue;
            }

            // 描画先とその高さ (解像度) だけを持つ入力を作る。sourceIndex は UINT32_MAX にして、除外される物体が無いことを示す。
            RenderReflectionProbeInput input;
            input.sourceIndex = UINT32_MAX;
            input.target = targetHandle;
            input.resolution = target->GetHeight();
            DrawSurfaceCapture(parts, input, view.camera,
                {view.excludedIndices, candidates, visible, cache ? &*cache : nullptr});
        }
        core.Commands().SetRenderTarget({}, core.Resources());
    }

private:
    std::string m_name; ///< グラフと GPU プロファイラーで使うパス名。
    std::vector<AuxiliaryRenderView> m_views; ///< このフレームの独立した投影と出力先。
    AtmosphereCB m_atmosphere; ///< 各ビューの空と照明に共通する大気設定。
    bool m_allowCulling; ///< すべての描画先が未使用の場合にグラフから省くか。
};

} // namespace

bool CaptureSurfaceView(const GeometryDrawParts& parts, const ShadowSettings& shadow, const RenderReflectionProbeInput& input,
                        const Camera& camera, std::span<const uint32_t> excludedIndices)
{
    // 1 つのカメラの視点から、指定の描画先へ周辺を撮影する関数。補助ビューの 1 回だけの撮影で使われる。
    // 撮影の補助関数は部品だけを読む。部品の束は呼び出し側が 1 回だけ作って渡す。
    const ViewCore& core = parts.visibility.core;
    if (!core.Resources().Get(input.target) || !PrepareSurfaceCaptureLighting(core, shadow, input.atmosphere)) {
        return false;
    }
    const auto candidates = CollectCaptureCandidates(core, false);

    std::vector<VisibleCaptureItem> visible;
    DrawSurfaceCapture(parts, input, camera, {excludedIndices, candidates, visible, nullptr});
    core.Commands().SetRenderTarget({}, core.Resources());
    return true;
}

bool PrepareSurfaceCaptureShading(const ViewCore& core, RenderEnvironmentState& environment, const AdvancedGraphicsCB* viewShading)
{
    // 撮影用の拡張グラフィックス定数を、主ビューの値を元に作る関数。画面の画素に依存する効果は、撮影では意味を持たないので切る。
    // 結果は環境の状態の surfaceCaptureAdvancedCB (面撮影の材質が読む b8) に書く。最初に空へ戻し、用意できたときだけ設定する。
    environment.surfaceCaptureAdvancedCB = {};
    if (!viewShading) {
        return false;
    }
    auto& resources = core.Resources();
    const auto surfaceCaptureCB = core.Owner<ProbeCaptureResources>().surfaceCaptureAdvancedCB;
    const auto* buffer = resources.Get(surfaceCaptureCB);
    if (!buffer || buffer->GetSize() < sizeof(AdvancedGraphicsCB)) {
        return false;
    }

    // IBL・天候・Light Probe Volume は主ビューの値を引き継ぐ。AO と接触影は主カメラの画素の値なので、撮影では受けない。
    AdvancedGraphicsCB shading = *viewShading;
    shading.screenAoStrength = 0.0f;
    shading.screenContactShadowStrength = 0.0f;
    // 撮影の時点でキューブが揃っていなければ、未束縛の SRV を引かせず環境光の代替へ戻す。
    const bool iblBound = environment.iblIrradiance.IsValid() && environment.iblPrefilter.IsValid()
        && core.Owner<SkyResources>().iblBrdfLut.IsValid();
    if (!iblBound) {
        shading.iblIntensity = 0.0f;
    }

    resources.Update(surfaceCaptureCB, &shading, sizeof(shading));
    environment.surfaceCaptureAdvancedCB = surfaceCaptureCB;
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
        if (view.targetId.Name().empty() || !names.insert(view.targetId.Name()).second || !targets.insert(view.target.id).second) {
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
        pipeline.DeclareTarget(views[index].targetId, views[index].target, descriptions[index]);
    }
    pipeline.AddPass<AuxiliaryViewPass>(std::move(passName), std::move(views), atmosphere, allowCulling);
    return true;
}

} // namespace fbzz::renderer
