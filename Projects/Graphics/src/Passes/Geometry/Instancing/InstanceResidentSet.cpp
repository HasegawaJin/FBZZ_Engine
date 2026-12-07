/// @file    InstanceResidentSet.cpp
/// @brief   配置物の常駐データの更新と、GPU 常駐バッファの予算管理・追い出し、描画用 GPU 資源の作成と解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceResidentSet.hpp"
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Resources/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

namespace fbzz::renderer::instancing {
namespace {
bool SameMatrix(const math::Matrix4& a,const math::Matrix4& b) { return std::memcmp(&a,&b,sizeof(a))==0; }
bool SameVector(math::Vector3 a,math::Vector3 b) { return a.x==b.x&&a.y==b.y&&a.z==b.z; }
constexpr float POSITIVE_INFINITY=std::numeric_limits<float>::infinity();
constexpr double MAX_FLOAT=static_cast<double>((std::numeric_limits<float>::max)());
/// @note AᵀA の最大絶対行和は最大伸長の二乗の上界。float の外向き 1 ULP で集計と格納の丸めを吸収する。
/// @see https://nhigham.com/2021/10/12/what-is-a-matrix-norm/ Higham, spectral-radius bound (1) and the A* A norm bound.
float Stretch(const math::Matrix4& world)
{
    for (int row=0;row<3;++row) {
        for (int col=0;col<3;++col) {
            if (!std::isfinite(world.m[row][col])) {
                return POSITIVE_INFINITY;
            }
        }
    }
    double maximumRowSum=0;
    for (int a=0;a<3;++a) {
        double rowSum=0;
        for (int b=0;b<3;++b) {
            double gram=0;
            for (int row=0;row<3;++row) {
                gram+=static_cast<double>(world.m[row][a])*static_cast<double>(world.m[row][b]);
            }
            rowSum+=std::abs(gram);
        }
        maximumRowSum=std::max(maximumRowSum,rowSum);
    }
    const double stretch=std::sqrt(maximumRowSum);
    if (stretch>MAX_FLOAT) {
        return POSITIVE_INFINITY;
    }
    return stretch>0 ? std::nextafter(static_cast<float>(stretch),POSITIVE_INFINITY) : 0;
}
} // namespace

void InstanceResources::CreateResources(ResourceManager& resources)
{
    constexpr std::array<const char*, INSTANCE_SHADER_COUNT> paths{"Assets/Shaders/Pipeline/Deferred/GBufferResident.hlsl",
        "Assets/Shaders/Material/Surface/PBRResident.hlsl","Assets/Shaders/Pipeline/Shadow/ShadowResident.hlsl",
        "Assets/Shaders/Pipeline/Shadow/AlphaShadowResident.hlsl","Assets/Shaders/Pipeline/InstanceSelection.hlsl",
        "Assets/Shaders/Motion/VelocityResident.hlsl","Assets/Shaders/Pipeline/InstanceLodCull.cs.hlsl",
        "Assets/Shaders/Pipeline/Shadow/AlphaShadow.hlsl","Assets/Shaders/Pipeline/AlphaSelection.hlsl","Assets/Shaders/Motion/VelocityAlpha.hlsl"};
    for (size_t i=0;i<paths.size();++i) {
        shaders[i]=resources.Shaders().Load(paths[i]);
    }
    material=resources.Buffers().CreateConstant(96);
    windFrame=resources.Buffers().CreateConstant(sizeof(PostProcCB));
}

void InstanceResources::ReleaseResources(ResourceManager& resources)
{
    for (const auto& [identity, source] : sources) {
        resources.Release(source.gpu);
        resources.Release(source.vegetationGpu);
    }
    resources.Release(material);
    resources.Release(windFrame);
    views.ReleaseAll(resources);
    partLods.ReleaseAll(resources);
    cpuIds.ReleaseAll(resources);
    occlusion.ReleaseAll(resources);
    ids.ReleaseAll(resources);
    arguments.ReleaseAll(resources);
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    sources.clear();
    residentGpuBytes=0;
    lastSweepFrame=UINT64_MAX;
    evictionFrame=UINT64_MAX;
    evictionOrder.clear();
    shaders={};
    cascadeCullShader={};
    material={};
    windFrame={};
    windStamp=UINT64_MAX;
    windTime=0.0f;
    previousWindTime=0.0f;
    warnedCustom.clear();
    customForwardShaders.clear();
    ++generation;
}

void InstanceResources::ReleaseResidentGpu(ResourceManager& resources,InstanceSource& source)
{
    const auto buffer=source.gpu;
    source.gpu={};
    residentGpuBytes-=source.gpuBytes;
    source.gpuBytes=0;
    resources.Release(buffer);
}

bool InstanceResources::MakeResidentGpuRoom(ResourceManager& resources,uint64_t requiredBytes,uint64_t frame)
{
    constexpr uint64_t RESIDENT_GPU_BUDGET=256ull*1024*1024;
    if (residentGpuBytes+requiredBytes<=RESIDENT_GPU_BUDGET) {
        return true;
    }

    // During this resource frame, newly resident or prepared sources only leave the eviction candidates.
    if (evictionFrame!=frame) {
        evictionFrame=frame;
        evictionOrder.clear();
        for (auto it=sources.begin();it!=sources.end();++it) {
            if (it->second.gpuBytes!=0 && it->second.preparedFrame!=frame) {
                evictionOrder.push_back(it);
            }
        }
        std::sort(evictionOrder.begin(),evictionOrder.end(),[](const auto& a,const auto& b) {
            if (a->second.lastSeen!=b->second.lastSeen) {
                return a->second.lastSeen>b->second.lastSeen;
            }
            return a->first>b->first;
        });
    }
    while (!evictionOrder.empty()) {
        auto& oldest=evictionOrder.back()->second;
        evictionOrder.pop_back();
        if (oldest.gpuBytes==0 || oldest.preparedFrame==frame) {
            continue;
        }
        ReleaseResidentGpu(resources,oldest);
        resources.Release(oldest.vegetationGpu);
        oldest.vegetationGpu={};
        if (residentGpuBytes+requiredBytes<=RESIDENT_GPU_BUDGET) {
            return true;
        }
    }
    return false;
}

InstanceResources& InstanceResources::Acquire(ResourceManager& manager)
{
    auto& cache=manager.Lifetime().AcquireOwnedSystem<InstanceResources>();
    const uint64_t frame=manager.Lifetime().FrameStamp();
    if (cache.lastSweepFrame!=frame) {
        cache.lastSweepFrame=frame;
        cache.evictionFrame=UINT64_MAX;
        cache.evictionOrder.clear();
        for (auto it=cache.sources.begin();it!=cache.sources.end();) {
            if (frame<=it->second.lastSeen+120) {
                ++it;
                continue;
            }
            cache.ReleaseResidentGpu(manager,it->second);
            manager.Release(it->second.vegetationGpu);
            it=cache.sources.erase(it);
        }
    }
    return cache;
}
bool InstanceSource::Matches(const RenderInstanceInput& input) const
{
    return data && data.get()==input.data.get() && data->revision==input.data->revision
        && SameMatrix(world,input.world)
        && SameVector(center,input.localBoundsCenter) && radius==input.localBoundsRadius;
}
void InstanceResources::UpdateWindFrame(RenderPassContext& ctx)
{
    // 風の時刻はフレームごとに 1 度だけ進める。前フレームの時刻は、初回なら今の時刻で代用する。
    if (windStamp != ctx.resources.Lifetime().FrameStamp()) {
        previousWindTime = windStamp == UINT64_MAX ? ctx.time : windTime;
        windTime = ctx.time;
        windStamp = ctx.resources.Lifetime().FrameStamp();
    }
    PostProcCB constants{};
    constants.time = windTime;
    constants.customParameters[0] = previousWindTime;
    ctx.resources.Update(windFrame,&constants,sizeof(constants));
}

ResourceHandle<ShaderTag> InstanceResources::ForwardShader(ResourceManager& resources, const RenderMaterial& material)
{
    if (material.shaderCapabilities.SupportsGBuffer()) {
        return shaders[RESIDENT_FORWARD_SHADER];
    }
    if (!material.shaderCapabilities.SupportsResidentForward()
        || material.capabilities.blend != BlendMode::OPAQUE_BLEND) {
        return {};
    }
    const auto* source = resources.Get(material.shader);
    if (!source || !source->GetPath().ends_with(".hlsl")) {
        return {};
    }
    const std::array key{material.shader.id, material.shader.gen};
    const auto [entry, inserted] = customForwardShaders.try_emplace(key);
    if (inserted) {
        std::string path = source->GetPath();
        path.insert(path.find_last_of('.'), ".Resident");
        entry->second = resources.Shaders().Load(path);
    }
    return entry->second;
}

InstanceSource* InstanceResources::PrepareSource(RenderPassContext& ctx,const RenderInstanceInput& input,
    const SubmitPendingFunction& submitPending)
{
    const uint64_t frame=ctx.resources.Lifetime().FrameStamp();
    auto& source=sources[input.identity];
    source.lastSeen=frame;
    const bool unchanged=source.Matches(input);
    if (source.preparedFrame==frame) {
        if (unchanged) {
            if (input.vegetationBudget.enabled && !source.vegetationPrepared) {
                source.PrepareVegetationCells();
            }
            return &source;
        }
        // Finish any same-frame use before replacing the resident data for this identity.
        if (!submitPending(source)) {
            return nullptr;
        }
    }
    std::vector<uint32_t> changed=source.motionSlots;
    source.motionSlots.clear();
    source.moved=false;
    for (uint32_t slot : changed) {
        source.rows[slot].previousWorld=source.rows[slot].world;
    }
    const bool partial=source.data && input.data->parentRevision==source.data->revision && source.rows.size()<=input.data->placements.size()
        && SameMatrix(source.world,input.world) && SameVector(source.center,input.localBoundsCenter) && source.radius==input.localBoundsRadius;
    if (!unchanged) {
        source.spatialSlots.clear();
        source.spatialNodes.clear();
        source.vegetationSlots.clear();
        source.vegetationCells.clear();
        source.vegetationPrepared=false;
        ctx.resources.Release(source.vegetationGpu); source.vegetationGpu={};
        if (partial) {
            changed.insert(changed.end(),input.data->dirtySlots.begin(),input.data->dirtySlots.end());
        }
        else {
            changed.resize(input.data->placements.size());
            for (size_t i=0;i<changed.size();++i) {
                changed[i]=static_cast<uint32_t>(i);
            }
        }
        std::sort(changed.begin(),changed.end());
        changed.erase(std::unique(changed.begin(),changed.end()),changed.end());
        const size_t previousCount=source.rows.size();
        if (!partial) {
            source.activeCount=0;
            source.hasBounds=false;
            source.finiteBounds=true;
            source.maxActiveRadius=0;
        }
        source.rows.resize(input.data->placements.size());
        for (uint32_t slot : changed) {
            const auto& placement=input.data->placements[slot];
            auto& row=source.rows[slot];
            const bool previouslyActive=slot<previousCount && source.data && source.data->placements[slot].active;
            if (!partial) {
                source.activeCount+=placement.active ? 1u : 0u;
            }
            else if (placement.active!=previouslyActive) {
                if (placement.active) {
                    ++source.activeCount;
                } else {
                    --source.activeCount;
                }
            }
            const auto world=input.world*math::Matrix4::TRS(placement.position,math::Quaternion::FromEuler(placement.eulerRadians),placement.scale);
            const bool sameId=slot<previousCount && source.data && source.data->placements[slot].id==placement.id;
            const auto old=sameId ? row.world : world;
            row.world=world;
            row.normal=math::Matrix4::InverseTransposeAffine(world);
            row.previousWorld=old;
            const auto center=world*math::Vector4{input.localBoundsCenter,1};
            float radius=-1;
            if (placement.active) {
                // float 同士の積も外接境界を縮めないよう double で求め、格納時だけ外向きへ丸める。
                const double exactRadius=static_cast<double>(input.localBoundsRadius)*static_cast<double>(Stretch(world));
                radius=!std::isfinite(exactRadius) || exactRadius<0 || exactRadius>MAX_FLOAT
                    ? POSITIVE_INFINITY : static_cast<float>(exactRadius);
                if (static_cast<double>(radius)<exactRadius) {
                    radius=std::nextafter(radius,POSITIVE_INFINITY);
                }
            }
            row.bounds={center.x,center.y,center.z,radius};
            if (placement.active) {
                if (!std::isfinite(row.bounds.x) || !std::isfinite(row.bounds.y)
                    || !std::isfinite(row.bounds.z) || !std::isfinite(row.bounds.w) || row.bounds.w<=0) {
                    source.finiteBounds=false;
                }
                else {
                    // A partial edit only grows the aggregate radius and cannot hide another active row.
                    source.maxActiveRadius=std::max(source.maxActiveRadius,radius);
                    const math::Vector3 low{center.x-row.bounds.w,center.y-row.bounds.w,center.z-row.bounds.w};
                    const math::Vector3 high{center.x+row.bounds.w,center.y+row.bounds.w,center.z+row.bounds.w};
                    if (!source.hasBounds) {
                        source.boundsMin=low;
                        source.boundsMax=high;
                        source.hasBounds=true;
                    }
                    else {
                        source.boundsMin={std::min(source.boundsMin.x,low.x),std::min(source.boundsMin.y,low.y),std::min(source.boundsMin.z,low.z)};
                        source.boundsMax={std::max(source.boundsMax.x,high.x),std::max(source.boundsMax.y,high.y),std::max(source.boundsMax.z,high.z)};
                    }
                }
            }
            if (placement.active && !SameMatrix(old,world)) {
                source.motionSlots.push_back(slot);
                source.moved=true;
            }
        }
        source.world=input.world;
        source.center=input.localBoundsCenter;
        source.radius=input.localBoundsRadius;
        source.data=input.data;
    }
    if (input.vegetationBudget.enabled && !source.vegetationPrepared) {
        source.PrepareVegetationCells();
    }
    source.preparedFrame=frame;
    const auto* buffer=ctx.resources.Get(source.gpu);
    if (!source.rows.empty() && (!buffer || buffer->GetElementCount()<source.rows.size())) {
        ReleaseResidentGpu(ctx.resources,source);
        uint32_t capacity=64;
        while (capacity<source.rows.size()) {
            capacity*=2;
        }
        const uint64_t required=static_cast<uint64_t>(capacity)*sizeof(ResidentInstanceRecord);
        if (MakeResidentGpuRoom(ctx.resources,required,frame)) {
            source.gpu=ctx.resources.Buffers().CreateRWStructured(nullptr,capacity,sizeof(ResidentInstanceRecord));
            if (const auto* created=ctx.resources.Get(source.gpu)) {
                source.gpuBytes=created->GetSize();
                residentGpuBytes+=source.gpuBytes;
            }
        } else {
            FBZZ_LOG_WARN("Instance rendering: resident GPU budget exceeded; using CPU fallback");
        }
        changed.resize(source.rows.size());
        for (size_t i=0;i<changed.size();++i) {
            changed[i]=static_cast<uint32_t>(i);
        }
    }
    std::sort(changed.begin(),changed.end());
    changed.erase(std::unique(changed.begin(),changed.end()),changed.end());
    if (!ctx.resources.Get(source.gpu)) {
        return &source;
    }
    for (size_t i=0;i<changed.size();) {
        size_t end=i+1;
        while (end<changed.size() && changed[end]==changed[end-1]+1) {
            ++end;
        }
        const size_t bytes=(end-i)*sizeof(ResidentInstanceRecord), offset=changed[i]*sizeof(ResidentInstanceRecord);
        if (!ctx.resources.UpdateRegion(source.gpu,source.rows.data()+changed[i],bytes,offset)) {
            ReleaseResidentGpu(ctx.resources,source);
            break;
        }
        ctx.statsInstanceUploadBytes+=bytes;
        i=end;
    }
    return &source;
}
} // namespace fbzz::renderer::instancing
