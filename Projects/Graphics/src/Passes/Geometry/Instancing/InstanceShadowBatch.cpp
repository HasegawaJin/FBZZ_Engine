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
#include <Graphics/RenderData/RenderInputs.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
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
struct PreparedInstanceShadowBatch::State {
    struct ViewPolicy {
        std::array<float,46> values{};
        uint32_t height=0,mask=0;
        ProjectionMode projection=ProjectionMode::Perspective;
        bool layerDistances=false,sphericalDistance=false;
        bool operator==(const ViewPolicy&) const=default;
    };
    static ViewPolicy CapturePolicy(const RenderPassContext& ctx)
    {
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
        return cache->generation==generation && resources.Lifetime().FrameStamp()==frame;
    }
};

PreparedInstanceShadowBatch::PreparedInstanceShadowBatch()=default;
PreparedInstanceShadowBatch::~PreparedInstanceShadowBatch()=default;
PreparedInstanceShadowBatch::PreparedInstanceShadowBatch(PreparedInstanceShadowBatch&&) noexcept=default;
PreparedInstanceShadowBatch& PreparedInstanceShadowBatch::operator=(PreparedInstanceShadowBatch&&) noexcept=default;

uint32_t InstanceShadowOcclusionViewMask(RenderPassContext& context,std::span<const InstanceShadowView> views)
{
    using namespace instancing;
    const auto scene=context.renderInputs;
    if (!scene || !SupportsTerrainHiZMode(context)) {
        return 0;
    }
    views=views.first(std::min<size_t>(views.size(),std::numeric_limits<uint32_t>::digits));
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
    for (const auto& input : scene->View().instances) {
        if (!input.castShadows || input.selectionOnly || !HasValidInput(context,input)
            || input.data->placements.size()<MIN_GPU_PLACEMENTS || !HasShadowHiZBounds(input)) {
            continue;
        }
        const auto entry=sources.find(input.identity);
        // Cold and edited sets may enter any light view. The batch prepares their rows and GPU buffers once.
        if (entry==sources.end() || entry->second.preparedFrame>frame || !entry->second.Matches(input)) {
            return eligible;
        }
        const auto& source=entry->second;
        if (source.activeCount==0) {
            continue;
        }
        const auto commonView=MakeInstanceView(context,input,views.front().frustum,true);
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

PreparedInstanceShadowBatch PrepareInstanceShadowBatch(RenderPassContext& ctx,std::span<const InstanceShadowView> views,
    std::vector<ComputeCall>& commands)
{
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
    const bool hasHiZ=std::any_of(views.begin(),views.end(),[](const auto& view) { return view.hierarchy.depths.IsValid(); });
    const size_t firstCommand=commands.size();
    cache.UpdateWindFrame(ctx);
    instancing::InstanceGpuCuller gpuCuller(ctx,cache);

    // 同一フレームの配置差し替え時だけ、提出待ちの参照を索引化する。
    std::optional<std::unordered_set<const InstanceSource*>> admittedSources;
    for (const auto& input : scene->View().instances) {
        if (!state.ResourcesCurrent(ctx.resources)) {
            break;
        }
        if (input.selectionOnly || !input.castShadows || !HasValidInput(ctx,input)) {
            continue;
        }
        auto* source=cache.PrepareSource(ctx,input,[&](const instancing::InstanceSource& currentSource) {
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
            // A duplicate identity with different resident data needs ordered CPU replay before its rows are replaced.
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
                    for (uint32_t i=0;i<cascadeCount;++i) {
                        auto& light=state.views[cascadeIndices[i]];
                        cascadeViews[i]=gpuView;
                        SetFrustumPlanes(cascadeViews[i],light.input.frustum);
                        ConfigureShadowLod(cascadeViews[i], light.input, input.vegetationBudget.enabled);
                        if (useHiZ) {
                            instancing::InstanceGpuCuller::BindShadowHiZ(cascadeViews[i],light.input,*compute);
                        }
                        // The grouped kernel reads the shared cell budget from view zero and masks out near tiles itself.
                        cascadeViews[i].vegetation[2] = gpuView.vegetation[2];
                        if (light.input.preserveVegetationDetail) {
                            preserveDetailMask|=1u<<i;
                        }
                        auto& set=light.sets.back();
                        set.receipt=commands.size();
                        set.selection={compute->uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)],compute->uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)],i*commonView.counts[2]};
                        set.firstGroupedCascade=i==0;
                    }
                    // The directional variant reads one resident sphere and loops over the compacted light views.
                    cascadeViews[0].terrainDepth[2]=preserveDetailMask;
                    cascadeViews[0].terrainDepth[3]=cascadeCount;
                    ctx.resources.Update(compute->srvBuffers[srv::CULL_VIEW],cascadeViews.data(),cascadeCount*sizeof(InstanceView));
                    commands.push_back(std::move(*compute));
                }
            }
        }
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
    if (!state.ResourcesCurrent(ctx.resources) || ctx.renderInputs.get()!=scene.get()
        || state.policy!=PreparedInstanceShadowBatch::State::CapturePolicy(ctx)) {
        state.cpuReplay=true;
        commands.resize(firstCommand);
    }
    return result;
}

void SubmitInstanceShadowBatchView(RenderPassContext& ctx,const PreparedInstanceShadowBatch& batch,size_t viewIndex,
    std::span<const uint8_t> receipts,ResourceHandle<ConstantBufferTag> lightFrame)
{
    using namespace instancing;
    if (!batch.m_state || !batch.m_state->ResourcesCurrent(ctx.resources) || viewIndex>=batch.m_state->views.size()) {
        return;
    }
    const auto& state=*batch.m_state;
    const auto& view=state.views[viewIndex];
    auto plan = instancing::InstancePassPlan::Shadow(view.input.frustum, lightFrame);
    plan.shadowView = &view.input;
    if (state.cpuReplay || ctx.renderInputs.get()!=state.scene.get()
        || state.policy!=PreparedInstanceShadowBatch::State::CapturePolicy(ctx)) {
        plan.enableGpu = false;
        instancing::InstancePassExecutor(ctx, plan).Run();
        return;
    }
    const instancing::InstanceSetSubmitter submitter(ctx, *state.cache, plan, view.input.frustum, false);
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
