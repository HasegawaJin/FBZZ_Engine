/// @file    InstancePassExecutor.cpp
/// @brief   配置物の 1 パスぶんの実行の実装。入力の選別、GPU カリングの Dispatch の貯め込みと記録、セットごとの描画の送信。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstancePassExecutor.hpp"
#include "InstanceGpuCuller.hpp"
#include "InstanceInputRules.hpp"
#include "InstanceMaterialRules.hpp"
#include "InstanceSetSubmitter.hpp"
#include "InstanceVisibility.hpp"
#include "../../../RHI/Commands/GpuCullDrawQueue.hpp"
#include "InstanceLodRules.hpp"
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer::instancing {
namespace {
/// @brief 判定ビューに錐台が無いビューで、錐台の引数を埋める値。ビュー入力の視錐台判定 (counts[3]) が 0 なので、平面は CPU でも GPU でも読まれない。
const math::Frustum NO_FRUSTUM_TEST{};

/// @brief 葉の揺れが画面上で分からない配置を、速度のパスから外すように、描画距離の上限を縮める。
/// @param[in] input 描く配置セット。どれかの部品の材質で葉が揺れるもの。
/// @param[in] source 動いていない配置元。最も大きい球の半径から、個体の拡大率を求める。
/// @param[in] seconds 前フレームからの風の時刻の差 [s]。
/// @param[in,out] view 縮めた上限を metrics.z へ書くビュー入力。
/// @return 揺れの分かる配置が残りうるなら true。false なら、このセットは描かなくてよい。
/// @note 描かなかった画素の速度は、読む側 (TAA とモーションブラー) が深度から求める。カメラの動きは残り、葉の揺れだけが 0 になる。
bool LimitToVisibleLeafMotion(const RenderInstanceInput& input,const InstanceSource& source,float seconds,InstanceView& view)
{
    // TAA.hlsl が「止まっている」とみなす、1 フレームの動きの大きさ [px]。これより小さい速度は、描いても履歴の引き方が変わらない。
    constexpr float STILL_MOTION_PIXELS=0.02f;
    // 境界球が無い配置では拡大率が分からないので、上限を変えずに全部描く。
    const float scale=source.maxActiveRadius/input.localBoundsRadius;
    if (!(input.localBoundsRadius>0.0f) || !std::isfinite(scale)) {
        return true;
    }

    float motion=0.0f;
    for (const auto& part : input.parts) {
        motion=std::max(motion,LeafMotionLimit(part.mesh.material,seconds));
    }
    // 1 m 先の動きが画面で何 px になるか。透視投影では、距離に反比例して小さくなる。
    const float pixels=motion*scale*view.cameraProjection.w;
    if (!std::isfinite(pixels)) {
        return true;
    }
    if (view.metrics.w>0.5f) {
        return pixels>=STILL_MOTION_PIXELS;
    }
    if (!(pixels>0.0f)) {
        return false;
    }
    const float limit=pixels/STILL_MOTION_PIXELS;
    view.metrics.z=view.metrics.z>0.0f ? std::min(view.metrics.z,limit) : limit;
    return true;
}
} // namespace

InstancePassExecutor::InstancePassExecutor(const GeometryDrawParts& parts, RenderPassOutputs& out, const InstancePassPlan& plan)
    : m_parts(parts), m_resources(parts.visibility.core.Resources()), m_out(out), m_plan(plan), m_pass(plan.pass),
      m_scene(parts.visibility.core.PassInputs().renderInputs)
{
    // 1 パスぶんの配置物の描画を行う係のコンストラクター。部品の束・描画の計画 (どのパスか、どの入力を描くか) と、描くシーンを保存する。
}

bool InstancePassExecutor::ResourcesCurrent() const
{
    // 配置物のリソースが、今のフレームのものかを調べる。リソースが作り直された、またはフレームが進んだ後は、古いバッファーを使えないので false。
    return m_cache->generation==m_resourceGeneration && m_resources.Lifetime().FrameStamp()==m_resourceFrame;
}

bool InstancePassExecutor::SameOcclusionPublication() const
{
    // 遮蔽判定のデータが、パスの開始時と同じものかを調べる。途中で別のシーンや別の遮蔽データへ差し替わっていれば false。
    const OcclusionPreparationStamp& prepared=m_parts.visibility.occlusion.occlusionPrepared;
    return m_parts.visibility.core.PassInputs().renderInputs.get()==m_scene.get() && prepared.culler==m_preparedCuller
        && prepared.cullerVersion==m_preparedCullerVersion && prepared.resourceFrame==m_occlusionFrame
        && prepared.resourceEpoch==m_occlusionEpoch;
}

bool InstancePassExecutor::OcclusionCurrent() const
{
    // 遮蔽判定のデータが、パスの開始時と同じで、かつ今のビューで使えるかを調べる。
    return SameOcclusionPublication() && IsViewOcclusionCurrent(m_parts.visibility);
}

bool InstancePassExecutor::UsesOcclusion(const ComputeCall& call)
{
    // コンピュート呼び出しが、遮蔽判定のデータ (地形の Hi-Z か、CPU の遮蔽データ) を使うかを調べる。
    return call.srvBuffers[TERRAIN_HIZ_SLOT].IsValid() || call.srvBuffers[srv::INSTANCE_OCCLUSION].IsValid();
}

void InstancePassExecutor::SubmitSet(const RenderInstanceInput& input,InstanceSource& source,const InstanceView& view,
    const ComputeCall* selection,const VegetationCandidates& vegetation) const
{
    // 配置物 1 セットの描画を提出する。GPU カリングの結果 (selection) があればそれを使って、無ければ CPU で選んで描く。
    const InstanceSetSubmitter submitter(m_parts,m_out,*m_cache,m_plan,*m_frustum,m_countStatistics);
    // CPU の遮蔽データを (有効で、まだ使えるなら) 渡す。CPU で選ぶときは選別に、GPU の結果を使うときは Stats の見積もりだけに使う。
    // GPU の Dispatch を準備したとき (InstanceGpuCuller::Prepare) と同じ条件なので、見積もりは GPU と同じ遮蔽データで区画を外す。
    auto* occlusion=view.culling.w>0 && OcclusionCurrent() ? m_parts.visibility.occlusion.occlusionCuller : nullptr;
    // GPU カリングの結果を使う場合は、可視 ID と間接描画の引数のバッファーを渡して描く。
    if (selection) {
        InstanceSetSelection selected{selection->uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)],selection->uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)],0,vegetation};
        // Hi-Z を束縛した Dispatch は、個体ごとの遮蔽を GPU の深度で判定している (CPU の遮蔽データは使っていない)。
        selected.occlusionOnGpuHiZ=selection->srvBuffers[TERRAIN_HIZ_SLOT].IsValid();
        submitter.Submit(input,source,view,&selected,occlusion);
    } else {
        submitter.Submit(input,source,view,nullptr,occlusion);
    }
}

void InstancePassExecutor::SubmitPending()
{
    // 貯めておいた GPU カリングのコンピュート呼び出しを、まとめて実行し、そのあとで、各セットの描画を提出する関数。
    // GPU カリングは、先に全セットぶんを起動し、後で結果を使って描く方が、GPU の待ち時間が少ない。
    // リソースが古ければ、貯めたセットは失効したバッファーを指すので何も描かない。描き切れたかは呼び出し側が ResourcesCurrent() で確かめる。
    if (!ResourcesCurrent() || m_dispatches.empty()) {
        return;
    }
    // 遮蔽のデータを使うカリングは、実行の前に、そのデータがまだ有効か確かめる。
    const bool needsProof=std::any_of(m_dispatches.begin(),m_dispatches.end(),&InstancePassExecutor::UsesOcclusion);
    std::vector<uint8_t> recorded(m_dispatches.size());
    // 起動の条件を満たしたら、貯めたコンピュート呼び出しを順に起動する。recorded には、起動できたかどうかを記録する。
    if (!needsProof || OcclusionCurrent()) {
        const bool hasHiZ=std::any_of(m_dispatches.begin(),m_dispatches.end(),[](const auto& call) {
            return call.srvBuffers[TERRAIN_HIZ_SLOT].IsValid();
        });
        if (hasHiZ) {
            FBZZ_PROFILE_SCOPE("InstanceVisibility::GpuTerrainHiZ");
            gpu_cull_detail::TryDispatchSequence(m_parts.visibility.core.Commands(),m_resources,m_dispatches,recorded);
        } else {
            gpu_cull_detail::TryDispatchSequence(m_parts.visibility.core.Commands(),m_resources,m_dispatches,recorded);
        }
    }
    // セットごとに描画を提出する。GPU カリングを起動できたセットは、その結果を使う。起動できなかった、または遮蔽データが古くなったセットは、CPU で選んで描く (フォールバック)。
    for (const auto& set : m_pending) {
        // リソースのフレームが無効になった後は、間接描画も、その代わりの描画も受け付けない。残りのセットは描かない。
        if (!ResourcesCurrent()) {
            return;
        }
        const ComputeCall* selection=nullptr;
        if (set.selection!=NO_SELECTION && recorded[set.selection]) {
            const auto& call=m_dispatches[set.selection];
            // 起動の待ちや、前のセットの描画の準備でコールバックが走り、遮蔽データが無効になることがあるので、使う直前にもう一度確かめる。
            if (!UsesOcclusion(call) || OcclusionCurrent()) {
                selection=&call;
            }
            if (selection && call.srvBuffers[TERRAIN_HIZ_SLOT].IsValid()) {
                FBZZ_PROFILE_SCOPE("InstanceVisibility::GpuTerrainHiZSubmitted");
            }
        }
        SubmitSet(*set.input,*set.source,set.view,selection,set.vegetation);
    }
    m_dispatches.clear();
    m_pending.clear();
}

void InstancePassExecutor::Run()
{
    // 配置物の 1 パスぶんを実行する入口の関数。パスの準備 (カメラの定数・視錐台・統計の有無・遮蔽データの記録) をし、入力を 1 つずつ処理し、最後に貯めた描画を提出する。
    if (!m_scene || m_scene->View().instances.empty()) {
        return;
    }
    const ViewCore& core = m_parts.visibility.core;
    const OcclusionPreparationStamp& prepared = m_parts.visibility.occlusion.occlusionPrepared;
    auto& cache=InstanceResources::Acquire(m_resources);
    m_cache=&cache;
    m_resourceGeneration=cache.generation;
    m_resourceFrame=m_resources.Lifetime().FrameStamp();
    // 風の動きのデータをフレームごとに更新する。
    cache.UpdateWindFrame(m_resources,core.PassInputs().time);
    // カメラの定数を作る。撮影では、TAA のジッター (微小な揺らし) なしの射影行列で作り直す。
    m_frame=MakeCameraFrameCB(core.GetCamera(),core.Layout().taaJitterNdcX,core.Layout().taaJitterNdcY);
    if (m_pass==InstancePass::CAPTURE) {
        m_frame.projection=core.GetCamera().GetProjectionMatrix();
        m_frame.viewProjection=m_frame.projection*m_frame.view;
        m_frame.invViewProjection=math::Matrix4::Inverse(m_frame.viewProjection);
    }
    // 視錐台 (カメラに映る範囲) を選ぶ。影のときは光源の視錐台、それ以外はビューの組み立てで作った判定ビューの錐台を使う (パスごとに作り直さない)。
    // 判定ビューに錐台が無いビューは、RenderCullingView の契約どおり視錐台で落とさない。MakeInstanceView がビュー入力の視錐台判定 (counts[3]) を切るので、平面を読まない値を指しておく。
    const auto& cullingFrustum=m_parts.visibility.culling.cullingView.frustum;
    if (m_plan.lightFrustum) {
        m_frustum=m_plan.lightFrustum;
    } else if (cullingFrustum) {
        m_frustum=&*cullingFrustum;
    } else {
        m_frustum=&NO_FRUSTUM_TEST;
    }
    // 描画の統計 (カリングされた数など) を数えるのは、G-buffer のパスと、Forward のうち Deferred でないときだけ。同じ物を何度も数えないため。
    m_countStatistics=m_pass==InstancePass::GBUFFER || (m_pass==InstancePass::FORWARD && !core.Layout().isDeferred);
    // 遮蔽判定のデータの状態を記録する。途中で差し替わった (古くなった) ことを、後で検出するため。
    m_preparedCuller=prepared.culler;
    m_preparedCullerVersion=prepared.cullerVersion;
    m_occlusionFrame=prepared.resourceFrame;
    m_occlusionEpoch=prepared.resourceEpoch;
    // カメラの定数を GPU へ書く。影のパスでは、ビューごとに別の定数を使うので、ここでは書かない。
    if (m_pass!=InstancePass::SHADOW) {
        m_resources.Update(core.Owner<CommonRenderResources>().frameCB,&m_frame,sizeof(m_frame));
    }
    for (const auto& input : m_scene->View().instances) {
        if (!ProcessInput(input)) {
            return;
        }
    }
    // 最後に、貯めたセットを描く。途中で資源が失効したら残りは描かれないが、このパスで続ける処理は無いので、確かめずに終える (入力の途中で失効したときと同じ扱い)。
    SubmitPending();
}

bool InstancePassExecutor::IsInputRejected(const RenderInstanceInput& input) const
{
    // このパスで描かない入力は、飛ばす。選択専用の入力は選択のパスだけで描く。不正な入力、パスの計画が受け付けない入力、除外指定の入力も飛ばす。
    const InstancePassPlan& plan = m_plan;
    // GPU 選択が失効して CPU で再提出する場合も、復元済みの配置物は二重描画しない。
    if (plan.shadowView && !plan.shadowView->cachedInstances.empty()) {
        const auto& cached = plan.shadowView->cachedInstances;
        const auto index = static_cast<uint32_t>(&input - m_scene->View().instances.data());
        if (std::binary_search(cached.begin(), cached.end(), index)) {
            return true;
        }
    }
    if (input.selectionOnly && m_pass != InstancePass::SELECTION) {
        return true;
    }
    if (!HasValidInput(m_parts.visibility.core.CullingMask(), input)) {
        return true;
    }
    if (!plan.acceptInput(input, m_parts.visibility.core.Layout().isDeferred, plan.excludedOwner)) {
        return true;
    }
    return !plan.excludedIndices.empty() && std::binary_search(plan.excludedIndices.begin(), plan.excludedIndices.end(),
        static_cast<uint32_t>(input.identity[1]));
}

bool InstancePassExecutor::IsSourceCulled(const RenderInstanceInput& input, InstanceSource& source,
                                          const InstanceView& view) const
{
    RenderPassOutputs& out = m_out;
    // 配置元の最も大きい球でも、影として小さすぎて描かないなら、この入力は描かない。
    if (SourceShadowMinimumLod(source,view.forward.w)==SHADOW_CASTER_CULLED) {
        return true;
    }
    // 配置元全体を、視錐台と距離で粗く判定する。外れたら、配置の数を統計へ加えて、描かない。
    const auto sourceVisibility=SourceVisibility(source,view,*m_frustum);
    if (sourceVisibility!=VisibilityResult::VISIBLE) {
        if (m_countStatistics) {
            CountRejected(out,sourceVisibility,static_cast<int>(source.activeCount));
        }
        return true;
    }
    // 配置元全体が、CPU の遮蔽データで隠れていれば、描かない。
    if (view.culling.w>0 && source.hasBounds && source.finiteBounds && SameOcclusionPublication()
        && IsViewAabbOccluded(m_parts.visibility,math::Matrix4::Identity(),source.boundsMin,source.boundsMax)) {
        if (m_countStatistics) {
            out.stats.occlusionCulled+=static_cast<int>(source.activeCount);
        }
        return true;
    }
    // 詳細度の上限を指定していない草木も、初めて遮蔽を調べるときに区画境界を作る。
    if (view.culling.w > 0 && !source.vegetationPrepared && source.activeCount >= MIN_GPU_PLACEMENTS) {
        const bool hasFoliage = std::any_of(input.parts.begin(), input.parts.end(),
            [](const auto& part) { return UsesAlphaShadow(part.mesh.material); });
        if (hasFoliage) {
            source.PrepareVegetationCells();
        }
    }
    return false;
}

bool InstancePassExecutor::AreResidentShadersReady(const RenderInstanceInput& input) const
{
    // 常駐データで描くためのシェーダーが、部品ごとにそろっているかを調べる。Forward 系のパスでは、描かない部品 (不透明でない、または Deferred が G-buffer で描く部品) を飛ばし、残りの部品の Forward 用シェーダーがそろっているかを調べる。
    const bool isDeferred = m_parts.visibility.core.Layout().isDeferred;
    InstanceResources& cache = *m_cache;
    const bool forwardPass = m_plan.UsesForwardShader();
    bool residentShaders = true;
    for (const auto& part : input.parts) {
        const auto& material = part.mesh.material;
        if (forwardPass) {
            if (m_pass == InstancePass::FORWARD && (!IsOpaqueBlend(material.capabilities.blend)
                || (isDeferred && material.shaderCapabilities.SupportsGBuffer()))) {
                continue;
            }
            residentShaders = residentShaders && m_resources.Get(cache.ForwardShader(m_resources, material));
            continue;
        }
        const InstanceShaderSlot shaderSlot = ResidentShaderSlot(m_pass, material);
        residentShaders = residentShaders && m_resources.Get(cache.shaders[shaderSlot]);
    }
    return residentShaders;
}

void InstancePassExecutor::QueueOrSubmitSet(const RenderInstanceInput& input, InstanceSource& source,
                                            const InstanceView& view, bool residentShaders)
{
    const InstancePassPlan& plan = m_plan;
    // GPU カリングが使える (計画で有効、シェーダーがそろう、条件を満たす) なら、準備して、コンピュート呼び出しを貯める。この時点では実行せず、SubmitPending でまとめて実行する。
    InstanceGpuCuller gpuCuller(m_parts.visibility,m_out,*m_cache);
    VegetationCandidates vegetation;
    auto selection=plan.enableGpu && residentShaders
        ? gpuCuller.Prepare(input,source,view,*m_frustum,{plan.hierarchy,m_scene.get(),m_parts.visibility.culling.cullingView.viewProjection},vegetation) : std::nullopt;
    // GPU カリングを貯めた場合は、あとで描く予定として、セットの情報を保存する。
    if (selection) {
        m_pending.push_back({&input,&source,view,m_dispatches.size(),vegetation});
        m_dispatches.push_back(std::move(*selection));
    // 他のセットの GPU カリングが貯まっている場合は、順序を守るため、このセットも予定として貯める。
    } else if (!m_dispatches.empty()) {
        m_pending.push_back({&input,&source,view,NO_SELECTION});
    }
    else {
        // 何も貯まっていなければ、すぐに CPU で選んで描く。
        SubmitSet(input,source,view,nullptr,{});
    }
}

bool InstancePassExecutor::ProcessInput(const RenderInstanceInput& input)
{
    // 配置物の入力 (1 セット) を 1 つ処理する関数。描く条件の確認、配置元の準備、粗いカリング、GPU カリングを使うかの判断を行う。
    // false を返すと、リソースが古くなったので、パス全体を中止する。
    RenderPassOutputs& out = m_out;
    if (IsInputRejected(input)) {
        return true;
    }
    if (!ResourcesCurrent()) {
        return false;
    }
    // 配置元 (配置の位置や境界を持つデータ) を準備する。準備の途中で、貯めた描画を先に提出する必要が出ることがある。
    // 提出の後で資源が失効していたら、配置元を置き換えずに打ち切らせる (false を返す)。
    auto* preparedSource = m_cache->PrepareSource(m_resources, out, input, [this](const InstanceSource&) {
        SubmitPending();
        return ResourcesCurrent();
    });
    if (!preparedSource || !ResourcesCurrent()) {
        return false;
    }
    auto& source=*preparedSource;
    if (m_countStatistics) {
        out.stats.totalObjects+=static_cast<int>(source.activeCount);
    }
    if (source.activeCount==0) {
        return true;
    }
    // 速度のパスでは、動いていない配置物は、速度が 0 なので描かない。ただし、葉が揺れる材質は、動いているものとして描く。
    if (m_pass==InstancePass::VELOCITY && !source.moved && std::none_of(input.parts.begin(),input.parts.end(),
        [](const auto& part) { return LeafAnimated(part.mesh.material); })) {
        return true;
    }
    // カリングと LOD のためのビュー入力を作る。影なら、影のビューに合わせた LOD の設定を足す。選択のパスでは遮蔽判定を使わない。
    auto view=MakeInstanceView(m_parts.visibility,input,*m_frustum,m_pass==InstancePass::SHADOW);
    if (m_plan.shadowView) {
        ConfigureShadowLod(view, *m_plan.shadowView, input.vegetationBudget.enabled);
    }
    if (m_pass==InstancePass::SELECTION) {
        view.culling.w=0;
    }
    // 選択の印と撮影 (鏡・反射) の絵には、網目をならす TAA が無い。LOD を混ぜずに境目で切り替える。
    if (m_pass==InstancePass::SELECTION || m_pass==InstancePass::CAPTURE) {
        view.transition={};
    }
    if (m_pass==InstancePass::VELOCITY && !source.moved
        && !LimitToVisibleLeafMotion(input,source,m_cache->windTime-m_cache->previousWindTime,view)) {
        return true;
    }
    if (IsSourceCulled(input, source, view)) {
        return true;
    }
    QueueOrSubmitSet(input, source, view, AreResidentShadersReady(input));
    return true;
}
} // namespace fbzz::renderer::instancing
