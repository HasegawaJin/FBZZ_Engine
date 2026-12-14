/// @file    ViewPassStages.cpp
/// @brief   ビューのパス構成のうち、不透明・半透明・シーン HDR・提示の段のパス登録。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#include "ViewPipelineInternal.hpp"
#include <Graphics/Features/Geometry/Effects/DecalDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/Effects/DecalPass.hpp>
#include <Graphics/Features/Geometry/Effects/MeshTrailRenderPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleOverdrawPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleReactivePass.hpp>
#include <Graphics/Features/Geometry/Effects/TrailRenderPass.hpp>
#include <Graphics/Features/Geometry/ObjectMaskPass.hpp>
#include <Graphics/Features/Pipeline/Geometry/GeometryPipeline.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "../../PostProcess/PostProcessGraphPasses.hpp"

namespace fbzz::renderer::view_pipeline_detail {

void AddOpaquePasses(RenderPipeline& pipeline, RenderViewInputs& context, RenderViewResources& view,
    CommonRenderResources& shared, const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions)
{
    // ジオメトリの準備 (影・クラスターなど) と、不透明物の描画パスを登録する。ディファードでは、GBuffer を書いた後に拡張のパスを差し込む。
    const ResolvedRenderPlan& plan = view.renderPlan;
    BuildGeometryPreparation(pipeline, plan.clusteredLighting);
    BuildGeometryPipeline(pipeline, plan.rasterPlan, [&]() {
        for (const auto& extension : extensions.renderExtensions) {
            extension->AddAfterGBufferPasses(pipeline, context, view, shared);
        }
    }, context.IsScreenFirstReflectionPlanned());

    // ホストの設定と、ユーザーが不透明の直後に挿入するパスを登録する。
    if (extensions.setup) {
        extensions.setup();
    }
    if (extensions.userPasses) {
        extensions.userPasses(UserRenderPassInjectionPoint::AfterOpaque);
    }

    // 物体マスクを作る。描くのは形なので、不透明が出そろったここで行う。
    // 半透明より前でよい: マスクの中身は «不透明の形と、その時点の深度» で決まり、深度を書かない半透明を待っても結果は変わらない。
    // ここより後ろへ置くと、AfterOpaque 段のカスタムパスがマスクを読めなくなる (順序が閉じない)。
    pipeline.AddPass<ObjectMaskPass>();

    // 不透明の直後の段のカスタム効果。背景だけが描かれていて、デカール・トレイル・パーティクル・半透明はまだ乗っていない。
    // 画面を歪める効果をこの後 (SceneHDR) に置くと、既に描かれたパーティクルごと曲がって «エフェクトだけ別の場所に居る» 絵になる。
    AddCustomHdrPasses(pipeline, "CustomAfterOpaque", options.customAfterOpaqueIndices);
}

void AddTransparentPasses(RenderPipeline& pipeline, const OpaqueRenderPlan& opaquePlan)
{
    // 半透明物と、その後に重ねる効果のパスを登録する。順序: 半透明 -> 水の合成 -> デカール (地面や壁に貼る絵) -> トレイル (軌跡) -> フロクセル霧 -> パーティクル -> パーティクルの可視化と TAA の反応マスク。
    BuildGeometryTransparency(pipeline, opaquePlan);
    BuildWaterComposition(pipeline);

    // デカールには不透明と水面の合成後の深度を渡す。深度のコピーは一時資源 (DeclareViewTransients が申告済み) に書く。
    pipeline.AddPass<DecalDepthCopyPass>();
    pipeline.AddPass<DecalPass>();

    pipeline.AddPass<MeshTrailRenderPass>();
    pipeline.AddPass<TrailRenderPass>();

    // 粒子は同じフレームの霧を読み、直後の可視化と TAA 反応マスクが粒子の描画記録を使う。
    pipeline.AddPass<FroxelFogPass>();
    pipeline.AddPass<ParticlePass>();
    pipeline.AddPass<ParticleOverdrawPass>();
    pipeline.AddPass<ParticleReactivePass>();
}

void AddSceneHdrPasses(RenderPipeline& pipeline, const std::vector<uint32_t>& customEffects,
    const ViewPipelineExtensions& extensions)
{
    // HDR の最後の段のパスを登録する。選択のマスク、シーン HDR 段のカスタム効果、自動露出 (測光)、深度の診断表示の順。
    if (extensions.selectionMask) {
        extensions.selectionMask();
    }

    // 全ジオメトリを描き終えた HDR にユーザー効果を重ねてから測光する。
    // 診断線とレンズフレアは測光より後に合成し、Scene View の露出へ影響させない。
    AddCustomHdrPasses(pipeline, "CustomSceneHDR", customEffects);
    pipeline.AddPass<AutoExposurePass>();
    if (extensions.depthDebug) {
        extensions.depthDebug();
    }
}

void AddPresentationPasses(RenderPipeline& pipeline, RenderViewInputs& context, RenderViewResources& view,
    CommonRenderResources& shared, const ViewPipelineExtensions& extensions, GraphTargetId source)
{
    // 画面に出すための最後の段を登録する。診断線・デバッグ表示、必要ならアップスケール (内部解像度から出力の大きさへ拡大) 、最後に UI を重ねる。
    // 深度を使わない診断線はトーンマップ後の内部解像度へ描く。
    for (const auto& extension : extensions.renderExtensions) {
        extension->AddPresentationDiagnostics(pipeline, context, view, shared, source);
    }
    if (extensions.overlayDebug) {
        extensions.overlayDebug(source);
    }

    // UI は、拡大して実際の出力の大きさに戻したあとに重ねる。
    if (source == resname::UPSCALE_SRC) {
        pipeline.AddPass<UpscalePass>();
    }
    if (extensions.ui) {
        extensions.ui();
    }
}

} // namespace fbzz::renderer::view_pipeline_detail
