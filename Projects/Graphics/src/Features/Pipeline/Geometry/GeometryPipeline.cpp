/// @file    GeometryPipeline.cpp
/// @brief   Forward / Deferred の登録を分離し、共通パスを同じグラフへ組む。
/// @author  Hasegawa Jin
/// @date    2026-09-20
#include <Graphics/Features/Pipeline/Geometry/GeometryPipeline.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterMediumAtlasPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterInterfacePass.hpp>
#include <Graphics/Frame/View/OpaqueRenderPlan.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputePass.hpp>
#include <Graphics/Features/Geometry/DeferredDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/DeferredForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/DeferredLightingPass.hpp>
#include <Graphics/Features/Geometry/DeferredOpaqueDepthPass.hpp>
#include <Graphics/Features/Geometry/ForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/ForwardTransparentPass.hpp>
#include <Graphics/Features/Geometry/GBufferPass.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightCullPass.hpp>
#include <Graphics/Features/Geometry/Lighting/LightCookiePass.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowPass.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyPass.hpp>
#include <Graphics/Features/Geometry/Lighting/SunMoonPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterCausticsPass.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Passes/Blackboard/OcclusionBlackboardKeys.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>

namespace fbzz::renderer {
namespace {

/// @brief 遮蔽用の深度 (オクルーダー深度) を描くパス。RenderPassWith で書いた。
/// @note 計画 (IsEnabled・Setup) は GPU 遮蔽を使う見込みか (gpuOcclusionEnabled) だけを読む。
class OccluderDepthPass final : public RenderPassWith<OccluderDepthPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。
    struct Plan {
        const RenderGpuOcclusionPlan& gpuOcclusion; ///< GPU 遮蔽を使う見込みか。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の管理器・可視性の束の元。
        const RenderCullingState& culling; ///< 判定ビュー (地形を遮蔽物に載せるか)。
    };

    std::string_view Name() const override { return DEPTH_PREPASS; }
    bool IsEnabled(const Plan& plan) const { return plan.gpuOcclusion.gpuOcclusionEnabled; }
    void Setup(PassBuilder& builder, const Plan&) const
    {
        builder.Write(OCCLUDER_DEPTH).SetAutoTarget(OCCLUDER_DEPTH)
               .WriteBlackboard(bbkey::OCCLUDER_DEPTH_READY).WriteBlackboard(bbkey::OCCLUDER_ITEMS);
    }

    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out)
    {
        // 遮蔽用の深度 (オクルーダー深度) を作る。後の「隠れている物を描かない」判定 (オクルージョンカリング) で使う、簡易な深度画像。
        // 描画先が無い、またはビューの状態が古いときは何もしない。
        const ViewCore& core = in.core;
        const ViewVisibility visibility = core.Visibility();
        const auto target = resources.Target(OCCLUDER_DEPTH);
        if (!core.Resources().Get(target) || !IsViewOcclusionCurrent(visibility)) {
            return;
        }
        // 深度を最も遠い値で塗りつぶしてから、地形と不透明メッシュの深度だけを描く (色は描かない)。
        core.Commands().ClearDepth();
        // 地形の遮蔽深度は、判定ビューが地形を遮蔽物に載せるときだけ描く。
        const bool terrainSubmitted = in.culling.cullingView.terrainOccluders && DrawTerrainOccluderDepth(visibility, out);
        const bool meshSubmitted = DrawOpaqueOccluderDepth(visibility, out);
        // 何か描けたときだけ「深度が使える」という合図 (ブラックボード) を立てる。後続のパスはこの合図を見て実行を決める。
        resources.Blackboard(bbkey::OCCLUDER_DEPTH_READY) = (terrainSubmitted || meshSubmitted) && IsViewOcclusionCurrent(visibility);
    }
};

/// @brief 遮蔽深度から Hi-Z (階層的な深度) を作るパス。RenderPassWith で書いた。
/// @note 計画 (IsEnabled・Setup) は GPU 遮蔽を使う見込みか (gpuOcclusionEnabled) だけを読む。
class OcclusionHiZPass final : public RenderPassWith<OcclusionHiZPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。
    struct Plan {
        const RenderGpuOcclusionPlan& gpuOcclusion; ///< GPU 遮蔽を使う見込みか。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の管理器・遮蔽の準備が今の条件か。
        const RenderViewLayout& layout; ///< Hi-Z の大きさと照合するビューの解像度。
    };

    std::string_view Name() const override { return BUILD_OCCLUSION_HIZ; }
    bool IsEnabled(const Plan& plan) const { return plan.gpuOcclusion.gpuOcclusionEnabled; }
    void Setup(PassBuilder& builder, const Plan&) const
    {
        builder.Read(OCCLUDER_DEPTH, PassBuilder::Purpose::SHADER_READ).Write(OCCLUSION_HIZ, PassBuilder::Purpose::UAV)
               .ReadBlackboardIfWritten(bbkey::OCCLUDER_DEPTH_READY)
               .WriteBlackboard(bbkey::OCCLUSION_HIZ_BUFFER);
    }

    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
    {
        // 作れなかったフレームに前回のハンドルが残らないよう、先に無効へ戻す。
        resources.Blackboard(bbkey::OCCLUSION_HIZ_BUFFER) = {};
        const ViewCore& core = in.core;
        const ViewVisibility visibility = core.Visibility();
        if (!resources.Blackboard(bbkey::OCCLUDER_DEPTH_READY) || !IsViewOcclusionCurrent(visibility)) {
            return;
        }
        // Hi-Z (階層的な深度) を作る。深度画像を縮小しながら各階層に「その領域で最も手前の距離」を持たせた表で、物体が隠れているかを素早く判定できる。
        // 画面サイズが一致しているときだけ、結果をブラックボード (OCCLUSION_HIZ_BUFFER) へ公開する。
        const auto hierarchy = BuildGpuHiZ(core.Commands(), core.Info(), core.Resources(), resources.Target(OCCLUDER_DEPTH));
        if (hierarchy.reversedZ && hierarchy.width == in.layout.width && hierarchy.height == in.layout.height
            && hierarchy.depths.IsValid() && IsViewOcclusionCurrent(visibility)) {
            resources.Blackboard(bbkey::OCCLUSION_HIZ_BUFFER) = hierarchy.depths;
        }
    }
};

/// @brief 遮蔽の GPU 判定でメッシュごとの描画引数を作るパス。RenderPassWith で書いた。
/// @note 計画 (IsEnabled・Setup) は GPU 遮蔽を使う見込みか (gpuOcclusionEnabled) だけを読む。
class MeshOcclusionPass final : public RenderPassWith<MeshOcclusionPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。
    struct Plan {
        const RenderGpuOcclusionPlan& gpuOcclusion; ///< GPU 遮蔽を使う見込みか。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の管理器・可視性の束の元。
    };

    std::string_view Name() const override { return CULL_OCCLUDED_MESHES; }
    bool IsEnabled(const Plan& plan) const { return plan.gpuOcclusion.gpuOcclusionEnabled; }
    void Setup(PassBuilder& builder, const Plan&) const
    {
        builder.Read(OCCLUSION_HIZ, PassBuilder::Purpose::SHADER_READ)
            .Write(OCCLUSION_DRAW_ARGUMENTS, PassBuilder::Purpose::UAV)
            .ReadBlackboardIfWritten(bbkey::OCCLUDER_DEPTH_READY)
            .ReadBlackboardIfWritten(bbkey::OCCLUSION_HIZ_BUFFER)
            .WriteBlackboard(bbkey::OCCLUSION_MESH_ARGUMENTS)
            .WriteBlackboard(bbkey::OCCLUSION_COUNTED)
            .WriteBlackboard(bbkey::OCCLUSION_ARGUMENTS_BUFFER);
    }
    void Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
    {
        // 判定できなかったフレームに前回のハンドルが残らないよう、先に無効へ戻す。
        resources.Blackboard(bbkey::OCCLUSION_ARGUMENTS_BUFFER) = {};
        const ViewVisibility visibility = in.core.Visibility();
        CullOccludedMeshes(visibility, ReadViewGpuHiZ(visibility));
    }
};

void BuildScreenSpaceOcclusion(RenderPipeline& pipeline)
{
    // 画面空間の遮蔽系パス (GTAO・接触影・SSAO) を、描画グラフへ登録する。どれを実際に実行するかは各パスの IsEnabled が決める。
    pipeline.AddPass<GTAOPass>();
    pipeline.AddPass<ContactShadowsPass>();
    pipeline.AddPass<SSAOPass>();
}

void BuildSkyBackground(RenderPipeline& pipeline)
{
    // 空と太陽・月のパスを登録する。
    pipeline.AddPass<SkyPass>();
    pipeline.AddPass<SunMoonPass>();
}

void BuildSkyComposition(RenderPipeline& pipeline)
{
    // 空の背景に加えて、ボリューメトリッククラウド (立体的な雲) のパスを登録する。
    BuildSkyBackground(pipeline);
    pipeline.AddPass<VolumetricCloudPass>();
}

void BuildForwardOpaque(RenderPipeline& pipeline, bool depthNormalPrepass)
{
    // フォワード方式 (物を描くとき同時にライティングも計算する方式) の不透明物パスを登録する。
    // depthNormalPrepass が true のときは、先に深度と法線だけを描いて AO などの画面空間の結果を用意し、本描画で読めるようにする。
    if (depthNormalPrepass) {
        pipeline.AddPass<DepthNormalPrepassPass>();
        // 地形も AO の遮蔽者・受け手になるためプリパスへ含める。
        pipeline.AddPass<TerrainGBufferPass>();
        // Forward は各材質が遮蔽を読むため、本描画前に結果を揃える。
        BuildScreenSpaceOcclusion(pipeline);
    }

    // 本描画: 不透明メッシュと地形を描き、空と雲を重ねる。
    pipeline.AddPass<ForwardOpaquePass>();
    pipeline.AddPass<TerrainForwardPass>();
    BuildSkyComposition(pipeline);

    if (depthNormalPrepass) {
        pipeline.AddPass<SSRPass>();
        pipeline.AddPass<SSRResolvePass>();
    }
}

void BuildDeferredOpaque(RenderPipeline& pipeline, const std::function<void()>& deferredSurfaceReady,
    bool hybridScreenFirst)
{
    // ディファード方式 (まず法線・色などを GBuffer に書き、あとで画面単位でまとめてライティングする方式) の不透明物パスを登録する。
    // 流れ: GBuffer 描画 -> 深度コピー -> フォワードで描く不透明物 -> 全不透明物の深度コピー -> 画面空間の遮蔽 -> ライティング -> 空と雲 -> 反射 (SSR)。
    // hybridScreenFirst が true のときは、レイトレーシング併用のため、先に基準の照明と SSR を済ませてから最終のライティングを行う。
    pipeline.AddPass<GBufferPass>();
    pipeline.AddPass<TerrainGBufferPass>();
    pipeline.AddPass<DeferredDepthCopyPass>();
    if (!hybridScreenFirst) {
        // GBuffer に入らない不透明物も、接触影を落とし、屈折や水面の反射に当たる。深度が要るので照明より先に描く。
        // ライティングは、この深度が GBuffer より手前の画素を飛ばす。描画を 2 回に分けないので、描画命令は増えない。
        /// @see Docs/design/graphics-library.md 5.4 深度・法線の契約
        pipeline.AddPass<DeferredForwardOpaquePass>();
        pipeline.AddPass<DeferredOpaqueDepthPass>();
    }
    BuildScreenSpaceOcclusion(pipeline);
    if (hybridScreenFirst) {
        // SSR の入力は baseline の一度目の照明。最終 resolve の RT/SSR を循環参照しない。
        pipeline.AddPass<ReflectionSourceLightingPass>();
        BuildSkyBackground(pipeline);
        pipeline.AddPass<SSRPass>();
    }
    if (deferredSurfaceReady) {
        deferredSurfaceReady();
    }
    pipeline.AddPass<DeferredLightingPass>();
    // 雲は前景にも合成するため baseline へ入れず、最終照明後に一度だけ重ねる。
    if (hybridScreenFirst) {
        pipeline.AddPass<VolumetricCloudPass>();
        pipeline.AddPass<DeferredForwardOpaquePass>();
    }
    else {
        BuildSkyComposition(pipeline);
    }
    pipeline.AddPass<FiberRenderPass>();
    // SSR は不透明 HDR から解決し、透明色を反射元や反射の受け手へ混入させない。
    if (!hybridScreenFirst) {
        pipeline.AddPass<SSRPass>();
        pipeline.AddPass<SSRResolvePass>();
    }
}

} // namespace

void BuildGeometryPreparation(RenderPipeline& pipeline, bool clusteredEnabled)
{
    // ジオメトリ描画の前に必要な準備パス (スキニング・ライトのクラスタ分け・ライトクッキー・影・水の媒質アトラス) を登録する。
    // 呼ばれる時期: 描画グラフの組み立て時 (ビューごと)。
    // スキニング出力は現在グラフの論理資源でないため、影より先の登録を保つ。
    pipeline.AddPass<SkinningComputePass>();
    if (clusteredEnabled) {
        pipeline.AddPass<ClusterLightCullPass>();
    }
    pipeline.AddPass<LightCookiePass>();
    pipeline.AddPass<ShadowPass>();
    pipeline.AddPass<WaterMediumAtlasPass>();
}

void BuildGeometryPipeline(RenderPipeline& pipeline, const renderer::OpaqueRenderPlan& plan,
    const std::function<void()>& deferredSurfaceReady, bool hybridScreenFirst)
{
    // 不透明物の描画パスを組み立てる。最初にオクルージョンカリング用のパス (遮蔽深度 -> Hi-Z -> メッシュの除外) を置き、そのあと描画方式 (Deferred か Forward) に合わせたパスを登録する。
    pipeline.AddPass<OccluderDepthPass>();
    pipeline.AddPass<OcclusionHiZPass>();
    pipeline.AddPass<MeshOcclusionPass>();
    if (plan.UsesDeferredLighting()) {
        BuildDeferredOpaque(pipeline, deferredSurfaceReady, hybridScreenFirst);
    }
    else {
        BuildForwardOpaque(pipeline, plan.HasScreenSpaceInputs());
    }
}

void BuildGeometryTransparency(RenderPipeline& pipeline, const renderer::OpaqueRenderPlan& plan)
{
    // 半透明物 (ガラス・パーティクルなど) の描画パスを登録する。ディファードかどうかで描き方が少し変わる。
    if (plan.UsesDeferredLighting()) {
        pipeline.AddPass<DeferredForwardTransparentPass>();
        return;
    }
    pipeline.AddPass<ForwardTransparentPass>();
}

void BuildWaterComposition(RenderPipeline& pipeline)
{
    // 水の合成に関するパスを登録する。水面 -> 体積光 -> コースティクス (水面で曲がった光が水底に作る揺らぐ模様) -> 水の描画 -> 水中の半透明物の順。
    // 水面の後に光芒・コースティクスを足すと、水底への効果が水面を覆ってしまうため、順序が決まっている。
    pipeline.AddPass<WaterInterfacePass>();
    // 水面の後で光芒・コースティクスを足すと、水底への効果が水面を覆う。
    pipeline.AddPass<VolumetricLightPass>();
    pipeline.AddPass<WaterCausticsPass>();
    pipeline.AddPass<WaterRenderPass>();
    pipeline.AddPass<WaterfallSurfacesPass>();
}

} // namespace fbzz::renderer
