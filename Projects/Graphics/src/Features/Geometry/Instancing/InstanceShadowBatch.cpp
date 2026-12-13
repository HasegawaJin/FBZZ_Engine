/// @file    InstanceShadowBatch.cpp
/// @brief   全ライトビューの配置物の可視性を先にまとめて用意し、影アトラスの描画で各ビューの結果を再生する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceShadowBatch.hpp"
#include "InstanceGpuCuller.hpp"
#include "InstanceInputRules.hpp"
#include "InstanceMaterialRules.hpp"
#include "InstancePassExecutor.hpp"
#include "InstancePassPlan.hpp"
#include "InstanceResidentSet.hpp"
#include "InstanceSetSubmitter.hpp"
#include "InstanceVisibility.hpp"
#include "InstanceLodRules.hpp"
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

namespace fbzz::renderer {
/// 準備した影のバッチの中身。全ての影ビュー (カスケード・点光源) について、配置物の可視判定を先に GPU で行った結果と、それを再生 (描画) するのに必要な情報を持つ。
struct PreparedInstanceShadowBatch::State {
    /// 準備したときのカメラ・カリングの設定を記録する構造体。描画のときに設定が変わっていたら、結果が古いので使わない。
    struct ViewPolicy {
        std::array<float,46> values{};
        uint32_t height=0,mask=0;
        ProjectionMode projection=ProjectionMode::Perspective;
        bool layerDistances=false,sphericalDistance=false;
        bool operator==(const ViewPolicy&) const=default;
    };
    static ViewPolicy CapturePolicy(const ViewVisibility& visibility)
    {
        // 今のカメラとカリングの設定を記録する。
        const auto& camera=visibility.core.GetCamera();
        const RenderCullingState& culling=visibility.culling;
        ViewPolicy result{{camera.m_position.x,camera.m_position.y,camera.m_position.z,
            camera.m_rotation.x,camera.m_rotation.y,camera.m_rotation.z,camera.m_rotation.w,
            camera.m_fovY,camera.m_aspect,camera.m_near,camera.m_far,camera.m_orthoHeight,
            culling.cullMaxDistance,culling.cullingBoundsPadding},visibility.core.Layout().height,visibility.core.CullingMask(),camera.m_projection,
            culling.hasLayerCullDistances,culling.cullDistanceSpherical};
        std::copy_n(culling.cullLayerDistances,32,result.values.begin()+14);
        return result;
    }
    struct SourceEntry {
        const RenderInstanceInput* input;
        instancing::InstanceSource* source;
        instancing::InstanceView view;
    };
    struct PendingSet {
        size_t sourceIndex;
        size_t receipt=SIZE_MAX;
        instancing::InstanceSetSelection selection;
        bool firstGroupedCascade=false;
    };
    struct LightView {
        InstanceShadowView input;
        std::vector<PendingSet> sets;
    };
    std::shared_ptr<const RenderInputs> scene;
    instancing::InstanceResources* cache=nullptr;
    uint64_t generation=0,frame=0;
    ViewPolicy policy;
    std::vector<SourceEntry> sources;
    std::vector<LightView> views;
    bool cpuReplay=false;

    bool ResourcesCurrent(const ResourceManager& resources) const
    {
        // 準備した後に、リソースが作り直された、またはフレームが進んでいないかを調べる。
        return cache->generation==generation && resources.Lifetime().FrameStamp()==frame;
    }

    /// 配置元 1 つの GPU カリングの準備に使う入力。
    struct CullJob {
        const RenderInstanceInput& input;           ///< 描く配置物の入力。
        instancing::InstanceSource& source;         ///< 常駐の配置元。
        const instancing::InstanceView& commonView; ///< ビューに依存しない共通のビュー入力。
        bool useHiZ;                                ///< Hi-Z による遮蔽判定を使うか。
    };
    /// 配置元をどの影ビューへ登録したかの結果。
    struct Admission {
        bool admitted = false;       ///< 1 つでも影ビューに登録したか。
        uint32_t cascadeCount = 0;   ///< まとめて処理する候補にした方向光のビューの数。
    };
    Admission AdmitViews(const RenderInstanceInput& input, const instancing::InstanceSource& source,
        const instancing::InstanceView& commonView, size_t sourceIndex, std::array<size_t,kMaxShadowCascades>& cascadeIndices);
    void PrepareCascadeCull(ResourceManager& resources, instancing::InstanceGpuCuller& gpuCuller, const CullJob& job,
        std::span<const size_t> cascadeIndices, std::vector<ComputeCall>& commands);
    void PrepareViewCull(ResourceManager& resources, instancing::InstanceGpuCuller& gpuCuller, const CullJob& job,
        size_t sourceIndex, std::vector<ComputeCall>& commands);
};

PreparedInstanceShadowBatch::PreparedInstanceShadowBatch()=default;
PreparedInstanceShadowBatch::~PreparedInstanceShadowBatch()=default;
PreparedInstanceShadowBatch::PreparedInstanceShadowBatch(PreparedInstanceShadowBatch&&) noexcept=default;
PreparedInstanceShadowBatch& PreparedInstanceShadowBatch::operator=(PreparedInstanceShadowBatch&&) noexcept=default;

uint32_t InstanceShadowOcclusionViewMask(const ViewVisibility& visibility,std::span<const InstanceShadowView> views)
{
    // 影のビューのうち、配置物の Hi-Z による遮蔽判定を使えるビューを、ビットマスクで返す関数。使えるかは、配置物ごとに、そのビューで見えるかの粗い判定で決める。
    using namespace instancing;
    const auto scene=visibility.core.PassInputs().renderInputs;
    if (!scene || !SupportsTerrainHiZMode(visibility)) {
        return 0;
    }
    // ビットマスクに収まる数 (32) までに絞る。
    views=views.first(std::min<size_t>(views.size(),std::numeric_limits<uint32_t>::digits));
    // 影の大きさが 0 でないビューが、対象になれる。
    uint32_t eligible=0;
    for (size_t i=0;i<views.size();++i) {
        if (views[i].viewportSize>0) {
            eligible|=1u<<i;
        }
    }
    if (eligible==0) {
        return 0;
    }

    // 持ち主は Manager ごとに 1 つで、Reset のたびに常駐データを空にする。まだ作られていなければ空の表を引く。
    static const instancing::InstanceResources::SourceMap NO_SOURCES;
    const auto* ownedCache=visibility.core.Resources().Lifetime().TryGetOwnedSystem<instancing::InstanceResources>();
    const auto& sources=ownedCache ? ownedCache->sources : NO_SOURCES;
    const uint64_t frame=visibility.core.Resources().Lifetime().FrameStamp();
    uint32_t mask=0;
    // 影を落とす配置物を 1 つずつ調べ、見えるビューを mask へ足す。
    for (const auto& input : scene->View().instances) {
        if (!input.castShadows || input.selectionOnly || !HasValidInput(visibility.core.CullingMask(),input)
            || input.data->placements.size()<MIN_GPU_PLACEMENTS || !HasShadowHiZBounds(input)) {
            continue;
        }
        const auto entry=sources.find(input.identity);
        // まだ準備していない配置物や、編集された配置物は、どのビューにも入り得るので、すべての対象ビューを返す。バッチの準備が、一度に配置と GPU のバッファーを用意する。
        if (entry==sources.end() || entry->second.preparedFrame>frame || !entry->second.Matches(input)) {
            return eligible;
        }
        const auto& source=entry->second;
        if (source.activeCount==0) {
            continue;
        }
        const auto commonView=MakeInstanceView(visibility,input,views.front().frustum,true);
        // まだ見えると分かっていないビューだけを調べる。立っているビットを小さい方から取り出して処理する。
        for (uint32_t pending=eligible & ~mask;pending!=0;pending&=pending-1) {
            const auto i=std::countr_zero(pending);
            const float shadowLodScale=ShadowLodScale(views[i],input.vegetationBudget.enabled);
            if (SourceShadowMinimumLod(source,shadowLodScale)==SHADOW_CASTER_CULLED) {
                continue;
            }
            if (SourceVisibility(source,commonView,views[i].frustum)==VisibilityResult::VISIBLE) {
                mask|=1u<<i;
            }
        }
        if (mask==eligible) {
            return mask;
        }
    }
    return mask;
}

PreparedInstanceShadowBatch::State::Admission PreparedInstanceShadowBatch::State::AdmitViews(
    const RenderInstanceInput& input, const instancing::InstanceSource& source, const instancing::InstanceView& commonView,
    size_t sourceIndex, std::array<size_t,kMaxShadowCascades>& cascadeIndices)
{
    // この配置元が見える影ビューを調べる。小さすぎて影を落とさない、または視錐台や距離で外れるビューは除く。方向光のビューは、まとめて処理する候補の一覧にも記録する。
    using namespace instancing;
    Admission result;
    for (size_t viewIndex=0;viewIndex<views.size();++viewIndex) {
        auto& light=views[viewIndex];
        if (!light.input.cachedInstances.empty()) {
            const auto index = static_cast<uint32_t>(&input - scene->View().instances.data());
            if (std::binary_search(light.input.cachedInstances.begin(), light.input.cachedInstances.end(), index)) {
                continue;
            }
        }
        const float shadowLodScale=ShadowLodScale(light.input,input.vegetationBudget.enabled);
        if (SourceShadowMinimumLod(source,shadowLodScale)==SHADOW_CASTER_CULLED
            || SourceVisibility(source,commonView,light.input.frustum)!=VisibilityResult::VISIBLE) {
            continue;
        }
        light.sets.push_back({sourceIndex,SIZE_MAX,{},false});
        result.admitted=true;
        if (light.input.directional && result.cascadeCount<cascadeIndices.size()) {
            cascadeIndices[result.cascadeCount++]=viewIndex;
        }
    }
    return result;
}

void PreparedInstanceShadowBatch::State::PrepareCascadeCull(ResourceManager& resources, instancing::InstanceGpuCuller& gpuCuller,
    const CullJob& job, std::span<const size_t> cascadeIndices, std::vector<ComputeCall>& commands)
{
    // カスケードが複数ある方向光は、専用のシェーダー (InstanceCascadeLodCull) で、全カスケードをまとめて 1 回で処理する。
    using namespace instancing;
    const auto cascadeCount=static_cast<uint32_t>(cascadeIndices.size());
    if (cascadeCount<=1) {
        return;
    }
    if (!resources.Get(cache->cascadeCullShader)) {
        cache->cascadeCullShader=resources.Shaders().Load("Assets/Shaders/Pipeline/InstanceCascadeLodCull.cs.hlsl");
    }
    if (!resources.Get(cache->cascadeCullShader)) {
        return;
    }
    std::array<math::Frustum,kMaxShadowCascades> frusta;
    for (uint32_t i=0;i<cascadeCount;++i) {
        frusta[i]=views[cascadeIndices[i]].input.frustum;
    }
    auto gpuView=job.commonView;
    auto compute=gpuCuller.PrepareBuffers(job.input,job.source,gpuView,std::span{frusta}.first(cascadeCount),
        cache->cascadeCullShader);
    if (!compute) {
        return;
    }
    std::array<InstanceView,kMaxShadowCascades> cascadeViews;
    uint32_t preserveDetailMask=0;
    // カスケードごとに、視錐台・LOD・Hi-Z を設定したビュー入力を作る。
    for (uint32_t i=0;i<cascadeCount;++i) {
        auto& light=views[cascadeIndices[i]];
        cascadeViews[i]=gpuView;
        SetFrustumPlanes(cascadeViews[i],light.input.frustum);
        ConfigureShadowLod(cascadeViews[i], light.input, job.input.vegetationBudget.enabled);
        if (job.useHiZ) {
            instancing::InstanceGpuCuller::BindShadowHiZ(cascadeViews[i],light.input,*compute);
        }
        // まとめて処理するシェーダーは、区画あたりの予算を最初のビュー (0 番) から読み、近いカスケードを自分で除く。
        cascadeViews[i].vegetation[2] = gpuView.vegetation[2];
        if (light.input.preserveVegetationDetail) {
            preserveDetailMask|=1u<<i;
        }
        // 各カスケードの結果の位置 (どの引数の並びを使うか) を記録する。
        auto& set=light.sets.back();
        set.receipt=commands.size();
        set.selection={compute->uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)],compute->uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)],i*job.commonView.counts[2]};
        set.firstGroupedCascade=i==0;
    }
    // 方向光用のシェーダーは、常駐の球を 1 度だけ読み、まとめたビューを順に処理する。詳細を保つカスケードの印と、カスケード数を、先頭のビュー入力に入れる。
    cascadeViews[0].terrainDepth[2]=preserveDetailMask;
    cascadeViews[0].terrainDepth[3]=cascadeCount;
    resources.Update(compute->srvBuffers[srv::CULL_VIEW],cascadeViews.data(),cascadeCount*sizeof(InstanceView));
    commands.push_back(std::move(*compute));
}

void PreparedInstanceShadowBatch::State::PrepareViewCull(ResourceManager& resources, instancing::InstanceGpuCuller& gpuCuller,
    const CullJob& job, size_t sourceIndex, std::vector<ComputeCall>& commands)
{
    // まとめて処理できなかったビュー (点光源など) は、ビューごとに GPU カリングを用意する。
    using namespace instancing;
    for (auto& light : views) {
        if (light.sets.empty() || light.sets.back().sourceIndex!=sourceIndex || light.sets.back().receipt!=SIZE_MAX) {
            continue;
        }
        auto view=job.commonView;
        SetFrustumPlanes(view,light.input.frustum);
        ConfigureShadowLod(view, light.input, job.input.vegetationBudget.enabled);
        auto compute=gpuCuller.PrepareBuffers(job.input,job.source,view,std::span{&light.input.frustum,1},cache->shaders[INSTANCE_CULL_SHADER]);
        if (!compute) {
            continue;
        }
        if (job.useHiZ) {
            instancing::InstanceGpuCuller::BindShadowHiZ(view,light.input,*compute);
        }
        resources.Update(compute->srvBuffers[srv::CULL_VIEW],&view,sizeof(view));
        auto& set=light.sets.back();
        set.receipt=commands.size();
        set.selection={compute->uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)],compute->uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)]};
        commands.push_back(std::move(*compute));
    }
}

namespace {
/// GPU 常駐のシェーダー (影用) が、配置物のすべての部品の材質についてそろっているか。そろっていなければ GPU カリングは使わず、描画のときに CPU で選ぶ。
bool HasResidentShadowShaders(ResourceManager& resources, const instancing::InstanceResources& cache, const RenderInstanceInput& input)
{
    using namespace instancing;
    return std::all_of(input.parts.begin(),input.parts.end(),[&](const auto& part) {
        const auto& material=part.mesh.material;
        return resources.Get(cache.shaders[ResidentShaderSlot(InstancePass::SHADOW, material)]) != nullptr;
    });
}
}

PreparedInstanceShadowBatch PrepareInstanceShadowBatch(const ViewVisibility& visibility, RenderPassOutputs& out,std::span<const InstanceShadowView> views,
    std::vector<ComputeCall>& commands)
{
    // 全ての影ビューについて、配置物の GPU カリングを先に用意し、コンピュート呼び出しを commands へ貯める関数。実際の起動は呼び出し側が行い、結果を使った描画は SubmitInstanceShadowBatchView で行う。
    // 方向光のカスケードが複数あるときは、1 回のコンピュート呼び出しで、全カスケードをまとめて処理する。
    using namespace instancing;
    PreparedInstanceShadowBatch result;
    ResourceManager& resources=visibility.core.Resources();
    const auto scene=visibility.core.PassInputs().renderInputs;
    if (!scene || scene->View().instances.empty() || views.empty()) {
        return result;
    }
    auto& cache=instancing::InstanceResources::Acquire(resources);
    result.m_state=std::make_unique<PreparedInstanceShadowBatch::State>();
    auto& state=*result.m_state;
    state.scene=scene;
    state.cache=&cache;
    state.generation=cache.generation;
    state.frame=resources.Lifetime().FrameStamp();
    state.policy=PreparedInstanceShadowBatch::State::CapturePolicy(visibility);
    state.views.reserve(views.size());
    for (const auto& view : views) {
        state.views.push_back({view,{}});
    }
    const bool hasHiZ = std::any_of(views.begin(), views.end(), [](const auto& view) { return view.hierarchy.depths.IsValid(); });
    const size_t firstCommand=commands.size();
    cache.UpdateWindFrame(resources,visibility.core.PassInputs().time);
    instancing::InstanceGpuCuller gpuCuller(visibility,out,cache);

    // 同一フレームの配置差し替え時だけ、提出待ちの参照を索引化する。
    std::optional<std::unordered_set<const InstanceSource*>> admittedSources;
    // 配置物を 1 つずつ準備する。影を落とす配置物だけが対象。
    for (const auto& input : scene->View().instances) {
        if (!state.ResourcesCurrent(resources)) {
            break;
        }
        if (input.selectionOnly || !input.castShadows || !HasValidInput(visibility.core.CullingMask(),input)) {
            continue;
        }
        auto* source=cache.PrepareSource(resources, out,input,[&](const instancing::InstanceSource& currentSource) {
            if (!admittedSources) {
                admittedSources.emplace();
                admittedSources->reserve(scene->View().instances.size());
                for (const auto& entry : state.sources) {
                    admittedSources->insert(entry.source);
                }
            }
            return !admittedSources->contains(&currentSource);
        });
        if (!source) {
            // 同じ識別子で、別のデータを持つ配置が同じフレームに現れたときは、順序どおりに CPU で描く必要があるので、このバッチは諦める。ここまでに貯めた GPU カリングも取り消す (cpuReplay)。
            state.cpuReplay=true;
            commands.resize(firstCommand);
            return result;
        }
        if (!state.ResourcesCurrent(resources)) {
            break;
        }
        if (source->activeCount==0) {
            continue;
        }
        const auto commonView=MakeInstanceView(visibility,input,views.front().frustum,true);
        const size_t sourceIndex=state.sources.size();
        std::array<size_t,kMaxShadowCascades> cascadeIndices{};
        const auto admission=state.AdmitViews(input,*source,commonView,sourceIndex,cascadeIndices);
        if (!admission.admitted) {
            continue;
        }
        state.sources.push_back({&input,source,commonView});
        if (admittedSources) {
            admittedSources->insert(source);
        }
        // GPU カリングを使えない配置元は、描画のときに CPU で選ぶので、ここでは用意しない。常駐のシェーダーがそろっていない場合も同じ。
        if (!gpuCuller.CanPrepare(input,*source,commonView.counts[0]) || !HasResidentShadowShaders(resources,cache,input)) {
            continue;
        }
        const PreparedInstanceShadowBatch::State::CullJob job{input,*source,commonView,hasHiZ && HasShadowHiZBounds(input)};
        state.PrepareCascadeCull(resources,gpuCuller,job,std::span<const size_t>{cascadeIndices.data(),admission.cascadeCount},commands);
        state.PrepareViewCull(resources,gpuCuller,job,sourceIndex,commands);
    }
    // 準備している間に、リソースやシーンやカメラの設定が変わっていたら、結果は古くて使えない。GPU カリングを取り消して、CPU で描く (cpuReplay)。
    if (!state.ResourcesCurrent(resources) || visibility.core.PassInputs().renderInputs.get()!=scene.get()
        || state.policy!=PreparedInstanceShadowBatch::State::CapturePolicy(visibility)) {
        state.cpuReplay=true;
        commands.resize(firstCommand);
    }
    return result;
}

void SubmitInstanceShadowBatchView(const GeometryDrawParts& parts, RenderPassOutputs& out,const PreparedInstanceShadowBatch& batch,size_t viewIndex,
    std::span<const uint8_t> receipts,ResourceHandle<ConstantBufferTag> lightFrame)
{
    // 準備したバッチのうち、1 つの影ビューぶんの描画を提出する関数。GPU カリングを起動できた配置元は、その結果で描き、できなかった配置元は、CPU で選んで描く。
    using namespace instancing;
    const ViewVisibility& visibility=parts.visibility;
    ResourceManager& resources=visibility.core.Resources();
    if (!batch.m_state || !batch.m_state->ResourcesCurrent(resources) || viewIndex>=batch.m_state->views.size()) {
        return;
    }
    const auto& state=*batch.m_state;
    const auto& view=state.views[viewIndex];
    auto plan = instancing::InstancePassPlan::Shadow(view.input.frustum, lightFrame);
    plan.shadowView = &view.input;
    // バッチを使えない (取り消された、またはシーンや設定が変わった) ときは、GPU カリングなしで、通常のパス実行で描く。
    if (state.cpuReplay || visibility.core.PassInputs().renderInputs.get()!=state.scene.get()
        || state.policy!=PreparedInstanceShadowBatch::State::CapturePolicy(visibility)) {
        plan.enableGpu = false;
        instancing::InstancePassExecutor(parts, out, plan).Run();
        return;
    }
    const instancing::InstanceSetSubmitter submitter(parts, out, *state.cache, plan, view.input.frustum, false);
    // このビューに見える配置元を 1 つずつ描く。
    for (const auto& work : view.sets) {
        if (!state.ResourcesCurrent(resources)) {
            return;
        }
        const auto& entry=state.sources[work.sourceIndex];
        const bool recorded=work.receipt<receipts.size() && receipts[work.receipt]!=0;
        if (recorded && work.firstGroupedCascade) {
            FBZZ_PROFILE_SCOPE("ShadowVisibility::DirectionalCascadeDispatch");
        }
        auto selectionView=entry.view;
        ConfigureShadowLod(selectionView,view.input,entry.input->vegetationBudget.enabled);
        submitter.Submit(*entry.input,*entry.source,selectionView,recorded ? &work.selection : nullptr,nullptr);
    }
}

} // namespace fbzz::renderer
