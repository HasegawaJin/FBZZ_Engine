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
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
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
    static ViewPolicy CapturePolicy(const RenderViewInputs& ctx)
    {
        // 今のカメラとカリングの設定を記録する。
        const auto& camera=ctx.camera;
        ViewPolicy result{{camera.m_position.x,camera.m_position.y,camera.m_position.z,
            camera.m_rotation.x,camera.m_rotation.y,camera.m_rotation.z,camera.m_rotation.w,
            camera.m_fovY,camera.m_aspect,camera.m_near,camera.m_far,camera.m_orthoHeight,
            ctx.cullMaxDistance,ctx.cullingBoundsPadding},ctx.height,ctx.cullingMask,camera.m_projection,
            ctx.hasLayerCullDistances,ctx.cullDistanceSpherical};
        std::copy_n(ctx.cullLayerDistances,32,result.values.begin()+14);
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
};

PreparedInstanceShadowBatch::PreparedInstanceShadowBatch()=default;
PreparedInstanceShadowBatch::~PreparedInstanceShadowBatch()=default;
PreparedInstanceShadowBatch::PreparedInstanceShadowBatch(PreparedInstanceShadowBatch&&) noexcept=default;
PreparedInstanceShadowBatch& PreparedInstanceShadowBatch::operator=(PreparedInstanceShadowBatch&&) noexcept=default;

uint32_t InstanceShadowOcclusionViewMask(RenderViewInputs& context,std::span<const InstanceShadowView> views)
{
    // 影のビューのうち、配置物の Hi-Z による遮蔽判定を使えるビューを、ビットマスクで返す関数。使えるかは、配置物ごとに、そのビューで見えるかの粗い判定で決める。
    using namespace instancing;
    const auto scene=context.renderInputs;
    if (!scene || !SupportsTerrainHiZMode(context)) {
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
    const auto* ownedCache=context.resources.Lifetime().TryGetOwnedSystem<instancing::InstanceResources>();
    const auto& sources=ownedCache ? ownedCache->sources : NO_SOURCES;
    const uint64_t frame=context.resources.Lifetime().FrameStamp();
    uint32_t mask=0;
    // 影を落とす配置物を 1 つずつ調べ、見えるビューを mask へ足す。
    for (const auto& input : scene->View().instances) {
        if (!input.castShadows || input.selectionOnly || !HasValidInput(context,input)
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
        const auto commonView=MakeInstanceView(context,input,views.front().frustum,true);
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

PreparedInstanceShadowBatch PrepareInstanceShadowBatch(RenderViewInputs& ctx, RenderPassOutputs& out,std::span<const InstanceShadowView> views,
    std::vector<ComputeCall>& commands)
{
    // 全ての影ビューについて、配置物の GPU カリングを先に用意し、コンピュート呼び出しを commands へ貯める関数。実際の起動は呼び出し側が行い、結果を使った描画は SubmitInstanceShadowBatchView で行う。
    // 方向光のカスケードが複数あるときは、1 回のコンピュート呼び出しで、全カスケードをまとめて処理する。
    using namespace instancing;
    PreparedInstanceShadowBatch result;
    const auto scene=ctx.renderInputs;
    if (!scene || scene->View().instances.empty() || views.empty()) {
        return result;
    }
    auto& cache=instancing::InstanceResources::Acquire(ctx.resources);
    result.m_state=std::make_unique<PreparedInstanceShadowBatch::State>();
    auto& state=*result.m_state;
    state.scene=scene;
    state.cache=&cache;
    state.generation=cache.generation;
    state.frame=ctx.resources.Lifetime().FrameStamp();
    state.policy=PreparedInstanceShadowBatch::State::CapturePolicy(ctx);
    state.views.reserve(views.size());
    for (const auto& view : views) {
        state.views.push_back({view,{}});
    }
    const bool hasHiZ = std::any_of(views.begin(), views.end(), [](const auto& view) { return view.hierarchy.depths.IsValid(); });
    const size_t firstCommand=commands.size();
    cache.UpdateWindFrame(ctx);
    instancing::InstanceGpuCuller gpuCuller(ctx,cache);

    // 同一フレームの配置差し替え時だけ、提出待ちの参照を索引化する。
    std::optional<std::unordered_set<const InstanceSource*>> admittedSources;
    // 配置物を 1 つずつ準備する。影を落とす配置物だけが対象。
    for (const auto& input : scene->View().instances) {
        if (!state.ResourcesCurrent(ctx.resources)) {
            break;
        }
        if (input.selectionOnly || !input.castShadows || !HasValidInput(ctx,input)) {
            continue;
        }
        auto* source=cache.PrepareSource(ctx, out,input,[&](const instancing::InstanceSource& currentSource) {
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
        if (!state.ResourcesCurrent(ctx.resources)) {
            break;
        }
        if (source->activeCount==0) {
            continue;
        }
        const auto commonView=MakeInstanceView(ctx,input,views.front().frustum,true);
        const size_t sourceIndex=state.sources.size();
        // この配置元が見える影ビューを調べる。小さすぎて影を落とさない、または視錐台や距離で外れるビューは除く。方向光のビューは、まとめて処理する候補の一覧にも記録する。
        std::array<size_t,kMaxShadowCascades> cascadeIndices{};
        uint32_t cascadeCount=0;
        bool admitted=false;
        for (size_t viewIndex=0;viewIndex<state.views.size();++viewIndex) {
            auto& light=state.views[viewIndex];
            const float shadowLodScale=ShadowLodScale(light.input,input.vegetationBudget.enabled);
            if (SourceShadowMinimumLod(*source,shadowLodScale)==SHADOW_CASTER_CULLED
                || SourceVisibility(*source,commonView,light.input.frustum)!=VisibilityResult::VISIBLE) {
                continue;
            }
            light.sets.push_back({sourceIndex,SIZE_MAX,{},false});
            admitted=true;
            if (light.input.directional && cascadeCount<cascadeIndices.size()) {
                cascadeIndices[cascadeCount++]=viewIndex;
            }
        }
        if (!admitted) {
            continue;
        }
        state.sources.push_back({&input,source,commonView});
        if (admittedSources) {
            admittedSources->insert(source);
        }
        // GPU カリングを使えない配置元は、描画のときに CPU で選ぶので、ここでは用意しない。常駐のシェーダーがそろっていない場合も同じ。
        if (!gpuCuller.CanPrepare(input,*source,commonView.counts[0])) {
            continue;
        }
        const bool residentShaders=std::all_of(input.parts.begin(),input.parts.end(),[&](const auto& part) {
            const auto& material=part.mesh.material;
            return ctx.resources.Get(cache.shaders[ResidentShaderSlot(InstancePass::SHADOW, material)]) != nullptr;
        });
        if (!residentShaders) {
            continue;
        }
        const bool useHiZ=hasHiZ && HasShadowHiZBounds(input);

        // カスケードが複数ある方向光は、専用のシェーダー (InstanceCascadeLodCull) で、全カスケードをまとめて 1 回で処理する。
        if (cascadeCount>1) {
            if (!ctx.resources.Get(cache.cascadeCullShader)) {
                cache.cascadeCullShader=ctx.resources.Shaders().Load("Assets/Shaders/Pipeline/InstanceCascadeLodCull.cs.hlsl");
            }
            if (ctx.resources.Get(cache.cascadeCullShader)) {
                std::array<math::Frustum,kMaxShadowCascades> frusta;
                for (uint32_t i=0;i<cascadeCount;++i) {
                    frusta[i]=state.views[cascadeIndices[i]].input.frustum;
                }
                auto gpuView=commonView;
                auto compute=gpuCuller.PrepareBuffers(input,*source,gpuView,std::span{frusta}.first(cascadeCount),
                    cache.cascadeCullShader);
                if (compute) {
                    std::array<InstanceView,kMaxShadowCascades> cascadeViews;
                    uint32_t preserveDetailMask=0;
                    // カスケードごとに、視錐台・LOD・Hi-Z を設定したビュー入力を作る。
                    for (uint32_t i=0;i<cascadeCount;++i) {
                        auto& light=state.views[cascadeIndices[i]];
                        cascadeViews[i]=gpuView;
                        SetFrustumPlanes(cascadeViews[i],light.input.frustum);
                        ConfigureShadowLod(cascadeViews[i], light.input, input.vegetationBudget.enabled);
                        if (useHiZ) {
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
                        set.selection={compute->uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)],compute->uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)],i*commonView.counts[2]};
                        set.firstGroupedCascade=i==0;
                    }
                    // 方向光用のシェーダーは、常駐の球を 1 度だけ読み、まとめたビューを順に処理する。詳細を保つカスケードの印と、カスケード数を、先頭のビュー入力に入れる。
                    cascadeViews[0].terrainDepth[2]=preserveDetailMask;
                    cascadeViews[0].terrainDepth[3]=cascadeCount;
                    ctx.resources.Update(compute->srvBuffers[srv::CULL_VIEW],cascadeViews.data(),cascadeCount*sizeof(InstanceView));
                    commands.push_back(std::move(*compute));
                }
            }
        }
        // まとめて処理できなかったビュー (点光源など) は、ビューごとに GPU カリングを用意する。
        for (auto& light : state.views) {
            if (light.sets.empty() || light.sets.back().sourceIndex!=sourceIndex || light.sets.back().receipt!=SIZE_MAX) {
                continue;
            }
            auto view=commonView;
            SetFrustumPlanes(view,light.input.frustum);
            ConfigureShadowLod(view, light.input, input.vegetationBudget.enabled);
            auto compute=gpuCuller.PrepareBuffers(input,*source,view,std::span{&light.input.frustum,1},cache.shaders[INSTANCE_CULL_SHADER]);
            if (!compute) {
                continue;
            }
            if (useHiZ) {
                instancing::InstanceGpuCuller::BindShadowHiZ(view,light.input,*compute);
            }
            ctx.resources.Update(compute->srvBuffers[srv::CULL_VIEW],&view,sizeof(view));
            auto& set=light.sets.back();
            set.receipt=commands.size();
            set.selection={compute->uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)],compute->uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)]};
            commands.push_back(std::move(*compute));
        }
    }
    // 準備している間に、リソースやシーンやカメラの設定が変わっていたら、結果は古くて使えない。GPU カリングを取り消して、CPU で描く (cpuReplay)。
    if (!state.ResourcesCurrent(ctx.resources) || ctx.renderInputs.get()!=scene.get()
        || state.policy!=PreparedInstanceShadowBatch::State::CapturePolicy(ctx)) {
        state.cpuReplay=true;
        commands.resize(firstCommand);
    }
    return result;
}

void SubmitInstanceShadowBatchView(RenderViewInputs& ctx, RenderPassOutputs& out,const PreparedInstanceShadowBatch& batch,size_t viewIndex,
    std::span<const uint8_t> receipts,ResourceHandle<ConstantBufferTag> lightFrame)
{
    // 準備したバッチのうち、1 つの影ビューぶんの描画を提出する関数。GPU カリングを起動できた配置元は、その結果で描き、できなかった配置元は、CPU で選んで描く。
    using namespace instancing;
    if (!batch.m_state || !batch.m_state->ResourcesCurrent(ctx.resources) || viewIndex>=batch.m_state->views.size()) {
        return;
    }
    const auto& state=*batch.m_state;
    const auto& view=state.views[viewIndex];
    auto plan = instancing::InstancePassPlan::Shadow(view.input.frustum, lightFrame);
    plan.shadowView = &view.input;
    // バッチを使えない (取り消された、またはシーンや設定が変わった) ときは、GPU カリングなしで、通常のパス実行で描く。
    if (state.cpuReplay || ctx.renderInputs.get()!=state.scene.get()
        || state.policy!=PreparedInstanceShadowBatch::State::CapturePolicy(ctx)) {
        plan.enableGpu = false;
        instancing::InstancePassExecutor(ctx, out, plan).Run();
        return;
    }
    const instancing::InstanceSetSubmitter submitter(ctx, out, *state.cache, plan, view.input.frustum, false);
    // このビューに見える配置元を 1 つずつ描く。
    for (const auto& work : view.sets) {
        if (!state.ResourcesCurrent(ctx.resources)) {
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
