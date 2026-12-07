/// @file    InstanceRenderPasses.cpp
/// @brief   GPU の配置を再利用し、ビューごとの可視 ID とメッシュ・材質・LOD 別の描画要求を作る。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Passes/Geometry/Instancing/InstanceRenderPasses.hpp>
#include "../GeometryPipelineRequests.hpp"
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/Renderer/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/Renderer/Visibility/GpuGeometrySelection.hpp>
#include <Graphics/Renderer/Commands/ComputeCall.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Pipeline/Culling/GpuHiZ.hpp>
#include <Graphics/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Pipeline/Culling/OcclusionCuller.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include "InstanceShadowBatch.hpp"
#include "../../../Renderer/Visibility/GpuCullDrawQueue.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <limits>
#include <optional>
#include <unordered_set>

namespace fbzz::renderer {
namespace {
enum class InstancePass { GBUFFER, FORWARD, SHADOW, SELECTION, VELOCITY, CAPTURE };

/// @brief InstanceResources::shaders と読み込みパス配列に共通する添字。
enum InstanceShaderSlot : size_t {
    RESIDENT_GBUFFER_SHADER,
    RESIDENT_FORWARD_SHADER,
    RESIDENT_SHADOW_SHADER,
    RESIDENT_ALPHA_SHADOW_SHADER,
    RESIDENT_SELECTION_SHADER,
    RESIDENT_VELOCITY_SHADER,
    INSTANCE_CULL_SHADER,
    DRAW_ALPHA_SHADOW_SHADER,
    DRAW_ALPHA_SELECTION_SHADER,
    DRAW_VELOCITY_SHADER,
    INSTANCE_SHADER_COUNT,
};

struct ResidentInstanceRecord {
    math::Matrix4 world; ///< このフレームのインスタンスからワールド空間への変換。
    math::Matrix4 normal; ///< 法線をワールド空間へ移すための逆転置行列。
    math::Matrix4 previousWorld; ///< 速度パスが使う前フレームのワールド変換。
    math::Vector4 bounds; ///< 全 LOD を覆うワールド空間の境界球。xyz は中心、w は半径 [m]。
};
static_assert(sizeof(ResidentInstanceRecord) == 208);

/// @brief InstanceLodCull.cs.hlsl のビュー入力と同じ配置の CPU 側データ。
struct InstanceView {
    std::array<math::Vector4, 6> planes{}; ///< ワールド空間の視錐台平面。xyz は法線、w は平面定数。
    math::Vector4 cameraProjection{}; ///< xyz はワールド空間のカメラ位置、w は縦方向の射影倍率 [px]。
    math::Vector4 metrics{}; ///< ビュー高さ [px]、近面とカリング距離 [m]、平行投影フラグ。
    math::Vector4 heights{}; ///< LOD ごとの切り替え画面高の比率。
    std::array<uint32_t, 4> counts{}; ///< 配置数、LOD 数、描画部品数、視錐台判定の有効フラグ。
    std::array<uint32_t, 4> firstParts{}; ///< LOD ごとの最初の描画部品の添字。部品がなければ UINT32_MAX。
    math::Vector4 forward{}; ///< xyz はカメラのワールド前方、w は影の投影サイズから LOD を選ぶ倍率。
    math::Vector4 culling{}; ///< 境界余白 [m]、小物カリング閾値、距離判定方式、CPU 遮蔽データの有効フラグ。
    math::Matrix4 terrainViewProjection{}; ///< 地形または影の Hi-Z を作ったビューのワールド空間からクリップ空間への変換。
    std::array<uint32_t, 4> terrainDepth{}; ///< xy は地形または影の Hi-Z 寸法 [px]。影の一括処理では z に詳細保持マスク、w にカスケード数を格納する。
    std::array<uint32_t, 4> vegetation{}; ///< xyz はセル当たりの描画・近距離・影の詳細度上限、w はパーティション済みセル数。
    std::array<uint32_t, 4> shadowViewport{}; ///< 影の深度テクスチャ内の左上 X・Y、領域の一辺 [px]、Reversed-Z フラグ。
};
static_assert(sizeof(InstanceView) == 320);
constexpr uint32_t TERRAIN_HIZ_SLOT=srv::TERRAIN_HIZ;
constexpr uint32_t VEGETATION_SLOTS=srv::VEGETATION_SLOTS;
constexpr uint32_t MIN_GPU_PLACEMENTS=64;
constexpr uint32_t INSTANCE_GROUP_SIZE=64;
constexpr uint32_t MAX_DISPATCH_X=65535;
constexpr uint32_t SHADOW_CASTER_CULLED=4;
struct InstanceBoundsNode {
    math::Vector3 low{}, high{};
    uint32_t first = 0, count = 0, left = 0, right = 0;
};
struct VegetationCell {
    math::Vector3 low, high;
    uint32_t first, count;
};
struct VegetationCandidates {
    uint32_t active = 0; ///< GPU で個別に可視性を調べる配置数。
    uint32_t frustum = 0; ///< 視錐台の外にある区画の配置数。
    uint32_t distance = 0; ///< 描画距離を超えた区画の配置数。
    uint32_t occluded = 0; ///< 現在のビューで区画全体が遮蔽された配置数。
    bool partitioned = false; ///< 候補数が区画単位で確定しているか。
};
struct InstanceSource {
    ResourceHandle<StructuredBufferTag> gpu;
    ResourceHandle<StructuredBufferTag> vegetationGpu;
    uint64_t gpuBytes=0;
    std::vector<ResidentInstanceRecord> rows;
    std::shared_ptr<const InstanceSetData> data;
    math::Matrix4 world=math::Matrix4::Identity();
    math::Vector3 center{};
    float radius=0;
    uint64_t preparedFrame=UINT64_MAX, lastSeen=0;
    std::vector<uint32_t> motionSlots;
    bool moved=false;
    uint32_t activeCount=0;
    math::Vector3 boundsMin{}, boundsMax{};
    float maxActiveRadius=0;
    bool hasBounds=false, finiteBounds=true;
    std::vector<uint32_t> spatialSlots;
    std::vector<InstanceBoundsNode> spatialNodes;
    std::vector<uint32_t> vegetationSlots;
    std::vector<VegetationCell> vegetationCells;
    bool vegetationPrepared=false;
};
/// @brief 配置物の描画が ResourceManager ごとに 1 つ持つ GPU 資源と常駐データ。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note generation は Reset のたびに進む。1 フレームの途中で資源が作り直されたかを、提出待ちの状態が見分けるために使う。
struct InstanceResources final : IGpuResourceOwner {
    uint64_t generation=0; ///< 解放のたびに進む世代。Reset をまたいだ提出待ちの状態を無効にする。
    using SourceMap=std::map<std::array<uint64_t,2>,InstanceSource>;
    SourceMap sources;
    uint64_t residentGpuBytes=0, lastSweepFrame=UINT64_MAX, evictionFrame=UINT64_MAX;
    std::vector<SourceMap::iterator> evictionOrder;
    std::array<ResourceHandle<ShaderTag>, INSTANCE_SHADER_COUNT> shaders{}; ///< InstanceShaderSlot で参照する描画・計算シェーダー。
    ResourceHandle<ShaderTag> cascadeCullShader;
    DynamicStructuredBufferPool views{1}, partLods{1}, cpuIds{64};
    DynamicStructuredBufferPool occlusion{OcclusionCuller::kGpuRows};
    DynamicRWStructuredBufferPool ids{64}, arguments{1};
    ResourceHandle<ConstantBufferTag> material;
    ResourceHandle<ConstantBufferTag> windFrame;
    uint64_t windStamp = UINT64_MAX;
    float windTime = 0.0f, previousWindTime = 0.0f;
    std::set<std::array<uint32_t,2>> warnedCustom;
    std::map<std::array<uint32_t,2>,ResourceHandle<ShaderTag>> customForwardShaders;

    void CreateResources(ResourceManager& resources) override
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

    void ReleaseResources(ResourceManager& resources) override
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
};
void ReleaseResidentGpu(ResourceManager& resources,InstanceResources& cache,InstanceSource& source)
{
    const auto buffer=source.gpu;
    source.gpu={};
    cache.residentGpuBytes-=source.gpuBytes;
    source.gpuBytes=0;
    resources.Release(buffer);
}

bool MakeResidentGpuRoom(ResourceManager& resources,InstanceResources& cache,uint64_t requiredBytes,uint64_t frame)
{
    constexpr uint64_t RESIDENT_GPU_BUDGET=256ull*1024*1024;
    if (cache.residentGpuBytes+requiredBytes<=RESIDENT_GPU_BUDGET) {
        return true;
    }

    // During this resource frame, newly resident or prepared sources only leave the eviction candidates.
    if (cache.evictionFrame!=frame) {
        cache.evictionFrame=frame;
        cache.evictionOrder.clear();
        for (auto it=cache.sources.begin();it!=cache.sources.end();++it) {
            if (it->second.gpuBytes!=0 && it->second.preparedFrame!=frame) {
                cache.evictionOrder.push_back(it);
            }
        }
        std::sort(cache.evictionOrder.begin(),cache.evictionOrder.end(),[](const auto& a,const auto& b) {
            if (a->second.lastSeen!=b->second.lastSeen) {
                return a->second.lastSeen>b->second.lastSeen;
            }
            return a->first>b->first;
        });
    }
    while (!cache.evictionOrder.empty()) {
        auto& oldest=cache.evictionOrder.back()->second;
        cache.evictionOrder.pop_back();
        if (oldest.gpuBytes==0 || oldest.preparedFrame==frame) {
            continue;
        }
        ReleaseResidentGpu(resources,cache,oldest);
        resources.Release(oldest.vegetationGpu);
        oldest.vegetationGpu={};
        if (cache.residentGpuBytes+requiredBytes<=RESIDENT_GPU_BUDGET) {
            return true;
        }
    }
    return false;
}

InstanceResources& Resources(ResourceManager& manager)
{
    auto& cache=manager.Lifetime().AcquireOwnedSystem<InstanceResources>();
    const uint64_t frame=manager.Lifetime().FrameStamp();
    if (cache.lastSweepFrame!=frame) {
        cache.lastSweepFrame=frame;
        cache.evictionFrame=UINT64_MAX;
        cache.evictionOrder.clear();
        for (auto it=cache.sources.begin();it!=cache.sources.end();) {
            if (frame<=it->second.lastSeen+120) { ++it; continue; }
            ReleaseResidentGpu(manager,cache,it->second);
            manager.Release(it->second.vegetationGpu);
            it=cache.sources.erase(it);
        }
    }
    return cache;
}
bool SameMatrix(const math::Matrix4& a,const math::Matrix4& b) { return std::memcmp(&a,&b,sizeof(a))==0; }
bool SameVector(math::Vector3 a,math::Vector3 b) { return a.x==b.x&&a.y==b.y&&a.z==b.z; }
bool MatchesSource(const InstanceSource& source,const RenderInstanceInput& input)
{
    return source.data && source.data.get()==input.data.get() && source.data->revision==input.data->revision
        && SameMatrix(source.world,input.world)
        && SameVector(source.center,input.localBoundsCenter) && source.radius==input.localBoundsRadius;
}
void UpdateWindFrame(RenderPassContext& ctx,InstanceResources& cache)
{
    if (cache.windStamp != ctx.resources.Lifetime().FrameStamp()) {
        cache.previousWindTime = cache.windStamp == UINT64_MAX ? ctx.time : cache.windTime;
        cache.windTime = ctx.time; cache.windStamp = ctx.resources.Lifetime().FrameStamp();
    }
    PostProcCB windFrame{}; windFrame.time = cache.windTime; windFrame.customParameters[0] = cache.previousWindTime;
    ctx.resources.Update(cache.windFrame,&windFrame,sizeof(windFrame));
}
float LeafWindStrength(const RenderMaterial& material)
{
    float strength = 0; std::memcpy(&strength, material.gbufferParams.data() + 68, sizeof(strength));
    return strength;
}
bool LeafAnimated(const RenderMaterial& material) { return LeafWindStrength(material)>0.0f; }
bool UsesAlphaShadow(const RenderMaterial& material)
{
    // Instance sets carry the normalized material buffer even when surface inputs have not been extracted.
    float alphaCutoff = 0;
    std::memcpy(&alphaCutoff, material.gbufferParams.data() + 64, sizeof(alphaCutoff));
    return alphaCutoff>0.0f || material.alphaCutoff>0.0f || LeafAnimated(material);
}

InstanceShaderSlot ResidentShaderSlot(InstancePass pass, const RenderMaterial& material)
{
    switch (pass) {
    case InstancePass::GBUFFER:
        return RESIDENT_GBUFFER_SHADER;
    case InstancePass::FORWARD:
    case InstancePass::CAPTURE:
        return RESIDENT_FORWARD_SHADER;
    case InstancePass::SELECTION:
        return RESIDENT_SELECTION_SHADER;
    case InstancePass::VELOCITY:
        return RESIDENT_VELOCITY_SHADER;
    default:
        return UsesAlphaShadow(material) ? RESIDENT_ALPHA_SHADOW_SHADER : RESIDENT_SHADOW_SHADER;
    }
}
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

void PrepareVegetationCells(InstanceSource& source)
{
    source.vegetationPrepared=true;
    if (!source.finiteBounds || !source.hasBounds) {
        return;
    }
    struct CellSlot {
        std::array<float,2> cell;
        uint32_t priority, slot;
    };
    constexpr float CELL_SIZE=128.0f;
    std::vector<CellSlot> sorted;
    sorted.reserve(source.activeCount);
    for (uint32_t slot=0;slot<source.rows.size();++slot) {
        const auto& row=source.rows[slot];
        if (row.bounds.w<0.0f) {
            continue;
        }
        const std::array cell{std::floor(row.world.m[0][3]/CELL_SIZE), std::floor(row.world.m[2][3]/CELL_SIZE)};
        if (!std::isfinite(cell[0]) || !std::isfinite(cell[1])) {
            return;
        }
        // 安定 ID の順位は視点や入力順を問わず、連番の配置を空間的に偏らせない。
        uint32_t priority=source.data->placements[slot].id;
        priority=(priority^(priority>>16u))*0x7feb352du;
        priority=(priority^(priority>>15u))*0x846ca68bu;
        priority^=priority>>16u;
        sorted.push_back({cell,priority,slot});
    }
    std::sort(sorted.begin(),sorted.end(),[](const auto& a,const auto& b) {
        if (a.cell!=b.cell) {
            return a.cell<b.cell;
        }
        if (a.priority!=b.priority) {
            return a.priority<b.priority;
        }
        return a.slot<b.slot;
    });
    source.vegetationSlots.reserve(sorted.size());
    const auto negative=[](float value) { return std::nextafter(value,-POSITIVE_INFINITY); };
    const auto positive=[](float value) { return std::nextafter(value,POSITIVE_INFINITY); };
    for (size_t i=0;i<sorted.size();++i) {
        const auto slot=sorted[i].slot;
        const auto& sphere=source.rows[slot].bounds;
        const math::Vector3 low{negative(sphere.x-sphere.w),negative(sphere.y-sphere.w),negative(sphere.z-sphere.w)};
        const math::Vector3 high{positive(sphere.x+sphere.w),positive(sphere.y+sphere.w),positive(sphere.z+sphere.w)};
        if (i==0 || sorted[i-1].cell!=sorted[i].cell) {
            source.vegetationCells.push_back({low,high,static_cast<uint32_t>(i),1});
        }
        else {
            auto& cell=source.vegetationCells.back();
            cell.low={std::min(cell.low.x,low.x),std::min(cell.low.y,low.y),std::min(cell.low.z,low.z)};
            cell.high={std::max(cell.high.x,high.x),std::max(cell.high.y,high.y),std::max(cell.high.z,high.z)};
            ++cell.count;
        }
        source.vegetationSlots.push_back(slot);
    }
}
template<typename SubmitPending>
InstanceSource* Source(RenderPassContext& ctx,InstanceResources& cache,const RenderInstanceInput& input,SubmitPending&& submitPending)
{
    const uint64_t frame=ctx.resources.Lifetime().FrameStamp();
    auto& source=cache.sources[input.identity]; source.lastSeen=frame;
    const bool unchanged=MatchesSource(source,input);
    if (source.preparedFrame==frame) {
        if (unchanged) {
            if (input.vegetationBudget.enabled && !source.vegetationPrepared) {
                PrepareVegetationCells(source);
            }
            return &source;
        }
        // Finish any same-frame use before replacing the resident data for this identity.
        if (!submitPending(source)) {
            return nullptr;
        }
    }
    std::vector<uint32_t> changed=source.motionSlots; source.motionSlots.clear(); source.moved=false;
    for (uint32_t slot : changed) {
        source.rows[slot].previousWorld=source.rows[slot].world;
    }
    const bool partial=source.data && input.data->parentRevision==source.data->revision && source.rows.size()<=input.data->placements.size()
        && SameMatrix(source.world,input.world) && SameVector(source.center,input.localBoundsCenter) && source.radius==input.localBoundsRadius;
    if (!unchanged) {
        source.spatialSlots.clear(); source.spatialNodes.clear();
        source.vegetationSlots.clear(); source.vegetationCells.clear(); source.vegetationPrepared=false;
        ctx.resources.Release(source.vegetationGpu); source.vegetationGpu={};
        if (partial) {
            changed.insert(changed.end(),input.data->dirtySlots.begin(),input.data->dirtySlots.end());
        }
        else { changed.resize(input.data->placements.size()); for (size_t i=0;i<changed.size();++i) changed[i]=static_cast<uint32_t>(i); }
        std::sort(changed.begin(),changed.end()); changed.erase(std::unique(changed.begin(),changed.end()),changed.end());
        const size_t previousCount=source.rows.size();
        if (!partial) { source.activeCount=0; source.hasBounds=false; source.finiteBounds=true; source.maxActiveRadius=0; }
        source.rows.resize(input.data->placements.size());
        for (uint32_t slot : changed) {
            const auto& placement=input.data->placements[slot]; auto& row=source.rows[slot];
            const bool previouslyActive=slot<previousCount && source.data && source.data->placements[slot].active;
            if (!partial) {
                source.activeCount+=placement.active ? 1u : 0u;
            }
            else if (placement.active!=previouslyActive) { if (placement.active) ++source.activeCount; else --source.activeCount; }
            const auto world=input.world*math::Matrix4::TRS(placement.position,math::Quaternion::FromEuler(placement.eulerRadians),placement.scale);
            const bool sameId=slot<previousCount && source.data && source.data->placements[slot].id==placement.id;
            const auto old=sameId ? row.world : world;
            row.world=world; row.normal=math::Matrix4::InverseTransposeAffine(world); row.previousWorld=old;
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
                    if (!source.hasBounds) { source.boundsMin=low; source.boundsMax=high; source.hasBounds=true; }
                    else {
                        source.boundsMin={std::min(source.boundsMin.x,low.x),std::min(source.boundsMin.y,low.y),std::min(source.boundsMin.z,low.z)};
                        source.boundsMax={std::max(source.boundsMax.x,high.x),std::max(source.boundsMax.y,high.y),std::max(source.boundsMax.z,high.z)};
                    }
                }
            }
            if (placement.active && !SameMatrix(old,world)) { source.motionSlots.push_back(slot); source.moved=true; }
        }
        source.world=input.world; source.center=input.localBoundsCenter; source.radius=input.localBoundsRadius; source.data=input.data;
    }
    if (input.vegetationBudget.enabled && !source.vegetationPrepared) {
        PrepareVegetationCells(source);
    }
    source.preparedFrame=frame;
    const auto* buffer=ctx.resources.Get(source.gpu);
    if (!source.rows.empty() && (!buffer || buffer->GetElementCount()<source.rows.size())) {
        ReleaseResidentGpu(ctx.resources,cache,source);
        uint32_t capacity=64;
        while (capacity<source.rows.size()) {
            capacity*=2;
        }
        const uint64_t required=static_cast<uint64_t>(capacity)*sizeof(ResidentInstanceRecord);
        if (MakeResidentGpuRoom(ctx.resources,cache,required,frame)) {
            source.gpu=ctx.resources.Buffers().CreateRWStructured(nullptr,capacity,sizeof(ResidentInstanceRecord));
            if (const auto* created=ctx.resources.Get(source.gpu)) {
                source.gpuBytes=created->GetSize();
                cache.residentGpuBytes+=source.gpuBytes;
            }
        } else {
            FBZZ_LOG_WARN("Instance rendering: resident GPU budget exceeded; using CPU fallback");
        }
        changed.resize(source.rows.size()); for (size_t i=0;i<changed.size();++i) changed[i]=static_cast<uint32_t>(i);
    }
    std::sort(changed.begin(),changed.end()); changed.erase(std::unique(changed.begin(),changed.end()),changed.end());
    if (!ctx.resources.Get(source.gpu)) {
        return &source;
    }
    for (size_t i=0;i<changed.size();) {
        size_t end=i+1; while (end<changed.size() && changed[end]==changed[end-1]+1) ++end;
        const size_t bytes=(end-i)*sizeof(ResidentInstanceRecord), offset=changed[i]*sizeof(ResidentInstanceRecord);
        if (!ctx.resources.UpdateRegion(source.gpu,source.rows.data()+changed[i],bytes,offset)) {
            ReleaseResidentGpu(ctx.resources,cache,source);
            break;
        }
        ctx.statsInstanceUploadBytes+=bytes; i=end;
    }
    return &source;
}
void SetFrustumPlanes(InstanceView& view,const math::Frustum& frustum)
{
    for (size_t i=0;i<view.planes.size();++i) {
        const auto& plane=frustum.GetPlane(static_cast<int>(i));
        view.planes[i]={plane.normal.x,plane.normal.y,plane.normal.z,plane.distance};
    }
}
float ShadowLodScale(const InstanceShadowView& light,bool vegetation)
{
    constexpr float SHADOW_LOD_TEXEL_SCALE=0.5f;
    return vegetation && light.directional && !light.preserveVegetationDetail
        && std::isfinite(light.texelWorldSize) && light.texelWorldSize>0.0f
        ? SHADOW_LOD_TEXEL_SCALE/light.texelWorldSize : 0.0f;
}
void ConfigureShadowLod(InstanceView& view, const InstanceShadowView& light, bool vegetation)
{
    if (light.preserveVegetationDetail) {
        view.vegetation[2] = 0;
    }
    view.forward.w=ShadowLodScale(light,vegetation);
}
/// @note The resident sphere includes all mesh LODs and wind displacement; visibility padding does not change its footprint.
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/virtual-shadow-maps-in-unreal-engine#improving-non-nanite-performance Epic, projected-size culling and mesh LOD.
uint32_t ShadowCasterMinimumLod(float shadowLodScale,const math::Vector4& sphere)
{
    if (!(shadowLodScale>0.0f) || !(sphere.w>0.0f) || !std::isfinite(sphere.w)
        || !std::isfinite(sphere.x) || !std::isfinite(sphere.y) || !std::isfinite(sphere.z)) {
        return 0;
    }
    const float diameter=(sphere.w*shadowLodScale)*4.0f;
    if (diameter<2.0f) {
        return SHADOW_CASTER_CULLED;
    }
    if (diameter<=8.0f) {
        return 3;
    }
    if (diameter<=40.0f) {
        return 2;
    }
    return diameter<=80.0f ? 1u : 0u;
}
uint32_t SourceShadowMinimumLod(const InstanceSource& source,float shadowLodScale)
{
    return source.finiteBounds ? ShadowCasterMinimumLod(shadowLodScale,{0,0,0,source.maxActiveRadius}) : 0u;
}
InstanceView View(const RenderPassContext& ctx,const RenderInstanceInput& input,const math::Frustum& frustum,bool shadow)
{
    InstanceView result;
    SetFrustumPlanes(result,frustum);
    const float scale=std::abs(ctx.camera.GetProjectionMatrix().m[1][1])*static_cast<float>(std::max(ctx.height,1u))*0.5f;
    result.cameraProjection={ctx.camera.m_position.x,ctx.camera.m_position.y,ctx.camera.m_position.z,scale};
    float distance=ctx.hasLayerCullDistances && ctx.cullLayerDistances[input.layer]>0 ? ctx.cullLayerDistances[input.layer] : ctx.cullMaxDistance;
    if (input.maxDistance>0) {
        distance=distance>0 ? std::min(distance,input.maxDistance) : input.maxDistance;
    }
    result.metrics={static_cast<float>(std::max(ctx.height,1u)),std::max(ctx.camera.m_near,0.001f),distance,
        ctx.camera.m_projection==ProjectionMode::Orthographic ? 1.0f : 0.0f};
    result.heights={input.lodHeights[0],input.lodHeights[1],input.lodHeights[2],input.lodHeights[3]};
    result.counts={static_cast<uint32_t>(input.data->placements.size()),input.lodCount,static_cast<uint32_t>(input.parts.size()),shadow||ctx.frustumCullingEnabled ? 1u : 0u};
    result.firstParts.fill(UINT32_MAX);
    const auto forward=ctx.camera.GetForward(); result.forward={forward.x,forward.y,forward.z,0};
    result.culling={std::max(ctx.cullingBoundsPadding,0.0f),shadow ? 0.0f : ctx.smallObjectScreenHeight,ctx.cullDistanceSpherical ? 0.0f : 1.0f,
        !shadow && IsViewOcclusionCurrent(ctx) ? 1.0f : 0.0f};
    if (input.vegetationBudget.enabled) {
        const auto& budget=input.vegetationBudget;
        result.vegetation=shadow ? std::array{0u,0u,budget.shadowDetailPerCell,0u}
            : std::array{budget.drawDetailPerCell,budget.nearDetailPerCell,0u,0u};
    }
    for (uint32_t i=0;i<input.parts.size();++i) {
        if (result.firstParts[input.parts[i].lod]==UINT32_MAX) {
            result.firstParts[input.parts[i].lod]=i;
        }
    }
    return result;
}
/// @note Partial edits only expand the cached union; retaining old extents cannot hide a live placement.
/// @see Docs/design/instanced-mesh.md
VisibilityResult BoundsVisibility(math::Vector3 lowBound,math::Vector3 highBound,const InstanceView& view,const math::Frustum& frustum)
{
    const auto center=lowBound*0.5f+highBound*0.5f;
    const float padding=view.culling.x;
    const auto extents=(highBound-lowBound)*0.5f+math::Vector3{padding,padding,padding};
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z)
        || !std::isfinite(extents.x) || !std::isfinite(extents.y) || !std::isfinite(extents.z)) {
        return VisibilityResult::VISIBLE;
    }
    if (view.counts[3] && !frustum.IntersectsAABB(center,extents)) {
        return VisibilityResult::FRUSTUM_CULLED;
    }
    if (view.metrics.z<=0) {
        return VisibilityResult::VISIBLE;
    }
    const math::Vector3 camera{view.cameraProjection.x,view.cameraProjection.y,view.cameraProjection.z};
    if (view.culling.z>0.5f) {
        const math::Vector3 forward{view.forward.x,view.forward.y,view.forward.z};
        const float reach=std::abs(forward.x)*extents.x+std::abs(forward.y)*extents.y+std::abs(forward.z)*extents.z;
        return math::Vector3::Dot(center-camera,forward)-reach>view.metrics.z
            ? VisibilityResult::DISTANCE_CULLED : VisibilityResult::VISIBLE;
    }
    const auto low=center-extents,high=center+extents;
    const math::Vector3 nearest{std::clamp(camera.x,low.x,high.x),std::clamp(camera.y,low.y,high.y),std::clamp(camera.z,low.z,high.z)};
    return (nearest-camera).Length()>view.metrics.z ? VisibilityResult::DISTANCE_CULLED : VisibilityResult::VISIBLE;
}
VisibilityResult SourceVisibility(const InstanceSource& source,const InstanceView& view,const math::Frustum& frustum)
{
    return source.hasBounds && source.finiteBounds
        ? BoundsVisibility(source.boundsMin,source.boundsMax,view,frustum) : VisibilityResult::VISIBLE;
}

VisibilityResult CellVisibility(const VegetationCell& cell,const InstanceView& view,std::span<const math::Frustum> frusta)
{
    for (const auto& frustum : frusta) {
        const auto visibility=BoundsVisibility(cell.low,cell.high,view,frustum);
        if (visibility!=VisibilityResult::FRUSTUM_CULLED) {
            return visibility;
        }
    }
    return VisibilityResult::FRUSTUM_CULLED;
}

bool IsVegetationCellOccluded(const VegetationCell& cell, float boundsPadding, const OcclusionCuller* occlusion)
{
    if (!occlusion) {
        return false;
    }

    // 個体の変形を含む区画全体が隠れた場合だけ、区画内の配置をまとめて除外する。
    const math::Vector3 padding{boundsPadding, boundsPadding, boundsPadding};
    return !occlusion->TestAabb(cell.low - padding, cell.high + padding);
}

VegetationCandidates PrepareVegetationDispatch(const InstanceSource& source,const InstanceView& view,
    std::span<const math::Frustum> frusta,std::vector<uint32_t>& parameters,const OcclusionCuller* occlusion)
{
    FBZZ_PROFILE_SCOPE("InstanceVisibility::VegetationCells");
    VegetationCandidates result;
    result.partitioned=true;
    const size_t maxGroups=source.vegetationCells.size()+(source.activeCount+INSTANCE_GROUP_SIZE-1)/INSTANCE_GROUP_SIZE;
    parameters.reserve(parameters.size()+3*maxGroups);
    for (const auto& cell : source.vegetationCells) {
        const auto visibility=CellVisibility(cell,view,frusta);
        if (visibility==VisibilityResult::FRUSTUM_CULLED) {
            result.frustum+=cell.count;
        }
        else if (visibility==VisibilityResult::DISTANCE_CULLED) {
            result.distance+=cell.count;
        }
        else if (IsVegetationCellOccluded(cell, view.culling.x, occlusion)) {
            result.occluded += cell.count;
        }
        else {
            result.active+=cell.count;
            for (uint32_t rank=0;rank<cell.count;rank+=INSTANCE_GROUP_SIZE) {
                parameters.push_back(cell.first+rank);
                parameters.push_back(std::min(INSTANCE_GROUP_SIZE,cell.count-rank));
                parameters.push_back(rank);
            }
        }
    }
    return result;
}

/// @note 葉の変位を含む常駐球を包む。個体・owner・モデル境界の変更時に破棄し、ビューの可視結果は保存しない。
void PrepareSpatialBounds(InstanceSource& source)
{
    if (!source.spatialNodes.empty()) {
        return;
    }
    for (uint32_t i = 0; i < source.rows.size(); ++i) {
        if (source.rows[i].bounds.w >= 0) {
            source.spatialSlots.push_back(i);
        }
    }
    if (source.spatialSlots.empty()) {
        return;
    }
    source.spatialNodes.reserve(source.spatialSlots.size() / 8 + 1);
    const auto build = [&](auto&& self,uint32_t first,uint32_t count) -> uint32_t {
        const uint32_t index = uint32_t(source.spatialNodes.size());
        InstanceBoundsNode node; node.first = first; node.count = count;
        for (uint32_t i = first; i < first + count; ++i) {
            const auto b = source.rows[source.spatialSlots[i]].bounds;
            const math::Vector3 low{std::nextafter(b.x - b.w,-INFINITY),std::nextafter(b.y - b.w,-INFINITY),std::nextafter(b.z - b.w,-INFINITY)};
            const math::Vector3 high{std::nextafter(b.x + b.w,INFINITY),std::nextafter(b.y + b.w,INFINITY),std::nextafter(b.z + b.w,INFINITY)};
            if (i == first) { node.low = low; node.high = high; }
            else {
                node.low = {std::min(node.low.x,low.x),std::min(node.low.y,low.y),std::min(node.low.z,low.z)};
                node.high = {std::max(node.high.x,high.x),std::max(node.high.y,high.y),std::max(node.high.z,high.z)};
            }
        }
        source.spatialNodes.push_back(node);
        if (count > 32) {
            // 最長軸上の中央で分割する。長さが等しい場合の軸の優先順位も固定しておく。
            const auto extents = node.high - node.low;
            int splitAxis = 0;
            if (extents.y > extents.x && extents.y > extents.z) {
                splitAxis = 1;
            } else if (extents.z > extents.x) {
                splitAxis = 2;
            }
            const auto coordinate = [&](uint32_t slot) {
                const auto& bounds = source.rows[slot].bounds;
                switch (splitAxis) {
                case 0: return bounds.x;
                case 1: return bounds.y;
                default: return bounds.z;
                }
            };
            const uint32_t half = count / 2;
            const auto begin = source.spatialSlots.begin() + first;
            std::nth_element(begin, begin + half, begin + count,
                [&](uint32_t a, uint32_t b) { return coordinate(a) < coordinate(b); });
            const auto left = self(self, first, half);
            const auto right = self(self, first + half, count - half);
            source.spatialNodes[index].left = left; source.spatialNodes[index].right = right;
        }
        return index;
    };
    build(build,0,uint32_t(source.spatialSlots.size()));
}
void CountRejected(RenderPassContext& ctx,VisibilityResult result,int count)
{
    switch (result) {
    case VisibilityResult::FRUSTUM_CULLED: ctx.statsFrustumCulled+=count; break;
    case VisibilityResult::DISTANCE_CULLED: ctx.statsDistanceCulled+=count; break;
    case VisibilityResult::SMALL_OBJECT_CULLED: ctx.statsSmallObjectCulled+=count; break;
    case VisibilityResult::VISIBLE: break;
    }
}
uint32_t CpuLod(const InstanceView& view,const math::Vector4& bounds)
{
    const auto distance=view.metrics.w>0.5f ? 1.0f
        : (math::Vector3{bounds.x,bounds.y,bounds.z}-math::Vector3{view.cameraProjection.x,view.cameraProjection.y,view.cameraProjection.z}).Length();
    const float height=2*bounds.w*view.cameraProjection.w/view.metrics.x
        /(view.metrics.w>0.5f ? 1.0f : std::max(distance-bounds.w,view.metrics.y));
    const std::array<float,4> heights{view.heights.x,view.heights.y,view.heights.z,view.heights.w};
    for (uint32_t i=0;i<view.counts[1];++i) {
        if (height>=heights[i]) {
            return i;
        }
    }
    return view.counts[1]-1;
}
uint32_t VegetationLod(const InstanceView& view,uint32_t lod,uint32_t rank,uint32_t minimumLod)
{
    const uint32_t last=view.counts[1]-1;
    const auto& limits=view.vegetation;
    lod=std::max(lod,std::min(minimumLod,last));
    // LOD3 can be a distant billboard. Leave it to the projected-size test for shadow casters.
    if (limits[2]!=0 && rank>=limits[2]) {
        return std::max(lod,std::min(2u,last));
    }
    if (limits[0]!=0 && rank>=limits[0]) {
        return std::max(lod,std::min(2u,last));
    }
    if (limits[1]!=0 && rank>=limits[1]) {
        return std::max(lod,std::min(1u,last));
    }
    return lod;
}
bool HasValidInput(const RenderPassContext& ctx,const RenderInstanceInput& input)
{
    if (!input.data) {
        return false;
    }

    // LOD 番号は固定長の GPU 配列に、レイヤー番号はビューのビットマスクに収まる必要がある。
    const bool validLodCount = input.lodCount > 0 && input.lodCount <= 4;
    if (!validLodCount) {
        return false;
    }
    if (input.layer >= 32) {
        return false;
    }
    if ((ctx.cullingMask & (1u << input.layer)) == 0) {
        return false;
    }

    const bool validPartCount = !input.parts.empty() && input.parts.size() <= 64;
    if (!validPartCount) {
        return false;
    }
    if (input.data->placements.size() > 1048576) {
        return false;
    }

    // 各 LOD に描画部品が存在することを確認してからカリングと描画を組み立てる。
    uint32_t lodMask = 0;
    for (const auto& part : input.parts) {
        if (part.lod>=input.lodCount) {
            return false;
        }
        lodMask |= 1u << part.lod;
    }
    return lodMask == (1u << input.lodCount) - 1u;
}
bool HasHiZMaterials(const RenderInstanceInput& input)
{
    bool hasOpaque=false;
    for (const auto& part : input.parts) {
        const auto& material=part.mesh.material;
        if (!material.shaderCapabilities.SupportsGBuffer()) {
            return false;
        }
        if (material.capabilities.blend!=BlendMode::OPAQUE_BLEND) {
            continue;
        }
        // A depth-biased receiver may rasterize nearer than its geometric bounds.
        if (material.depthBias!=0 || material.depthBiasSlope!=0.0f || !std::isfinite(LeafWindStrength(material))) {
            return false;
        }
        hasOpaque=true;
    }
    return hasOpaque;
}
bool IsTerrainHiZCandidate(const RenderInstanceInput& input)
{
    return !input.selectionOnly && input.data->placements.size()>=MIN_GPU_PLACEMENTS && HasHiZMaterials(input);
}
bool SupportsTerrainHiZMode(const RenderPassContext& ctx)
{
    const auto mode=ctx.settings.geometryDrawMode;
    return ctx.occlusionCullingEnabled && ctx.settings.bulkInstanceGpuCulling && ctx.settings.gpuInstancing
        && !ctx.settings.IsWireframe() && ctx.renderer.SupportsIndirectDraw()
        && (mode==GeometryDrawMode::GPU_INDIRECT || mode==GeometryDrawMode::MESH_SHADER);
}

bool HasShadowHiZBounds(const RenderInstanceInput& input)
{
    // A raster depth bias can move a caster nearer than its projected geometric bounds.
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/d3d10-graphics-programming-guide-output-merger-stage-depth-bias Depth Bias.
    return std::all_of(input.parts.begin(),input.parts.end(),[](const auto& part) {
        const auto& material=part.mesh.material;
        return material.shaderCapabilities.SupportsGBuffer() && material.depthBias==0
            && material.depthBiasSlope==0.0f && std::isfinite(LeafWindStrength(material));
    });
}

void BindShadowHiZ(InstanceView& view,const InstanceShadowView& light,ComputeCall& compute)
{
    if (!light.hierarchy.depths.IsValid()) {
        return;
    }
    view.terrainViewProjection=light.viewProjection;
    view.terrainDepth[0]=light.hierarchy.width;
    view.terrainDepth[1]=light.hierarchy.height;
    view.shadowViewport={light.viewportX,light.viewportY,light.viewportSize,light.hierarchy.reversedZ ? 1u : 0u};
    compute.srvBuffers[TERRAIN_HIZ_SLOT]=light.hierarchy.depths;
}
bool CanPrepareGpu(RenderPassContext& ctx,const InstanceResources& cache,const RenderInstanceInput& input,
    const InstanceSource& source,uint32_t slotCount)
{
    if (!ctx.settings.bulkInstanceGpuCulling || !ctx.settings.gpuInstancing || !ctx.renderer.SupportsIndirectDraw()
        || !ctx.resources.Get(source.gpu) || slotCount<MIN_GPU_PLACEMENTS || !ctx.resources.Get(cache.shaders[INSTANCE_CULL_SHADER])) {
        return false;
    }
    // Native Profiler measurements favor CPU-visible-ID instancing for small sets; explicit Indirect/Mesh mode keeps the GPU comparison available.
    if ((ctx.settings.geometryDrawMode==GeometryDrawMode::CPU
        || ctx.settings.geometryDrawMode==GeometryDrawMode::GPU_INSTANCE_INDIRECT) && slotCount<32768) {
        return false;
    }
    return std::all_of(input.parts.begin(),input.parts.end(),[](const auto& part) {
        return part.mesh.material.shaderCapabilities.SupportsGBuffer();
    });
}
std::optional<ComputeCall> PrepareGpuBuffers(RenderPassContext& ctx,InstanceResources& cache,const RenderInstanceInput& input,
    InstanceSource& source,InstanceView& view,std::span<const math::Frustum> frusta,ResourceHandle<ShaderTag> shader,
    VegetationCandidates* candidateCounts=nullptr, const OcclusionCuller* occlusion=nullptr)
{
    const uint32_t viewCount=static_cast<uint32_t>(frusta.size());
    std::vector<uint32_t> parameters;
    parameters.reserve(input.parts.size());
    for (const auto& part : input.parts) {
        parameters.push_back(part.lod);
    }
    const bool useCells = input.vegetationBudget.enabled || (occlusion && source.vegetationCells.size() > 1);
    if (useCells && !source.vegetationCells.empty()) {
        const auto candidates=PrepareVegetationDispatch(source,view,frusta,parameters,occlusion);
        if (candidates.active==0) {
            return {};
        }
        if (!ctx.resources.Get(source.vegetationGpu)) {
            source.vegetationGpu=ctx.resources.Buffers().CreateGpuLocalStructured(source.vegetationSlots.data(),
                static_cast<uint32_t>(source.vegetationSlots.size()),sizeof(uint32_t));
        }
        if (!ctx.resources.Get(source.vegetationGpu)) {
            return {};
        }
        if (candidateCounts) {
            *candidateCounts=candidates;
        }
        view.vegetation[3]=static_cast<uint32_t>((parameters.size()-input.parts.size())/3);
        view.counts[0]=candidates.active;
    }
    const uint32_t idsPerView=view.counts[0]*view.counts[1];
    std::vector<GpuGeometryIndexedArguments> initial;
    initial.reserve(input.parts.size()*viewCount);
    for (uint32_t viewIndex=0;viewIndex<viewCount;++viewIndex) {
        const uint32_t firstId=viewIndex*idsPerView;
        for (const auto& part : input.parts) {
            initial.push_back({firstId+part.lod*view.counts[0],part.mesh.Geometry().indexCount,0,0,0,0});
        }
    }
    const auto ids=cache.ids.Acquire(ctx.resources,static_cast<size_t>(idsPerView)*viewCount,sizeof(uint32_t));
    const auto args=cache.arguments.Acquire(ctx.resources,initial.size(),sizeof(GpuGeometryIndexedArguments));
    const auto viewBuffer=cache.views.Acquire(ctx.resources,viewCount,sizeof(InstanceView));
    const auto partsBuffer=cache.partLods.Acquire(ctx.resources,parameters.size(),sizeof(uint32_t));
    if (!ctx.resources.Get(ids)||!ctx.resources.Get(args)||!ctx.resources.Get(viewBuffer)||!ctx.resources.Get(partsBuffer)) {
        return {};
    }
    ctx.resources.Update(partsBuffer,parameters.data(),parameters.size()*sizeof(uint32_t));
    ctx.resources.Update(args,initial.data(),initial.size()*sizeof(GpuGeometryIndexedArguments));
    ComputeCall compute;
    compute.shader=shader;
    compute.srvBuffers[srv::CULL_CANDIDATES]=source.gpu; compute.srvBuffers[srv::CULL_VIEW]=viewBuffer; compute.srvBuffers[srv::INSTANCE_PART_LODS]=partsBuffer;
    compute.uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)] = ids;
    compute.uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)] = args;
    compute.dispatchX=(view.counts[0]+63)/64;
    if (view.vegetation[3]!=0) {
        compute.srvBuffers[VEGETATION_SLOTS]=source.vegetationGpu;
        compute.dispatchX=std::min(view.vegetation[3],MAX_DISPATCH_X);
        compute.dispatchY=(view.vegetation[3]+MAX_DISPATCH_X-1)/MAX_DISPATCH_X;
    }
    return compute;
}
std::optional<ComputeCall> PrepareGpu(RenderPassContext& ctx,InstanceResources& cache,const RenderInstanceInput& input,
    InstanceSource& source,InstanceView view,const math::Frustum& frustum,const GpuHiZ* hierarchy,const RenderInputs* scene,
    const math::Matrix4& viewProjection,VegetationCandidates& candidateCounts)
{
    if (!CanPrepareGpu(ctx,cache,input,source,view.counts[0])) {
        return {};
    }
    const auto* occlusion = view.culling.w > 0 && IsViewOcclusionCurrent(ctx) ? ctx.occlusionCuller : nullptr;
    auto compute=PrepareGpuBuffers(ctx,cache,input,source,view,std::span{&frustum,1},cache.shaders[INSTANCE_CULL_SHADER],&candidateCounts,occlusion);
    if (!compute) {
        return {};
    }
    const auto currentHiZ=[&] {
        return hierarchy && hierarchy->reversedZ && hierarchy->width==ctx.width && hierarchy->height==ctx.height
            && hierarchy->width!=0 && hierarchy->height!=0 && SupportsTerrainHiZMode(ctx)
            && ctx.resources.Get(hierarchy->depths) && ctx.renderInputs.get()==scene && IsViewOcclusionCurrent(ctx);
    };
    const bool useHiZ=hierarchy && HasHiZMaterials(input) && currentHiZ();
    if (useHiZ) {
        view.terrainViewProjection=viewProjection;
        view.terrainDepth={hierarchy->width,hierarchy->height,0,0};
        view.culling.w=0.0f;
        compute->srvBuffers[TERRAIN_HIZ_SLOT]=hierarchy->depths;
    } else if (view.culling.w > 0) {
        if (!IsViewOcclusionCurrent(ctx)) {
            return {};
        }
        if (!ctx.resources.Get(ctx.occlusionGpuRows)) {
            std::array<math::Vector4, OcclusionCuller::kGpuRows> rows;
            ctx.occlusionCuller->CopyGpuRows(rows);
            ctx.occlusionGpuRows=cache.occlusion.Acquire(ctx.resources,rows.size(),sizeof(math::Vector4));
            if (!ctx.resources.Get(ctx.occlusionGpuRows)) {
                return {};
            }
            ctx.resources.Update(ctx.occlusionGpuRows,rows.data(),sizeof(rows));
        }
        compute->srvBuffers[srv::INSTANCE_OCCLUSION]=ctx.occlusionGpuRows;
    }
    ctx.resources.Update(compute->srvBuffers[srv::CULL_VIEW],&view,sizeof(view));
    // Buffer allocation/update may pump a callback that retires the prepared snapshot or view.
    if (useHiZ ? !currentHiZ() : view.culling.w>0 && !IsViewOcclusionCurrent(ctx)) {
        return {};
    }
    return compute;
}
struct InstanceSetSelection {
    ResourceHandle<StructuredBufferTag> ids,arguments;
    uint32_t firstArgument=0;
    VegetationCandidates vegetation;
};
/// @brief 1 回の描画で共通のパス設定。対象の選別方法と、そのビューで必要な入力を組にする。
struct InstancePassPlan {
    using AcceptInput = bool (*)(const RenderInstanceInput&, bool, uint64_t);

    InstancePass pass; ///< シェーダーと描画状態を選ぶパス種別。
    AcceptInput acceptInput; ///< 構造検査済みの入力をこのパスで描くか決める。
    const GpuHiZ* hierarchy = nullptr; ///< カメラの遮蔽判定用の深度階層。
    const math::Frustum* lightFrustum = nullptr; ///< 影描画に使うライトの視錐台。
    ResourceHandle<ConstantBufferTag> lightFrame; ///< ライト視点で描くときのカメラ定数。
    const InstanceShadowView* shadowView = nullptr; ///< バッチ化した影ビューの LOD と投影条件。
    uint64_t excludedOwner = 0; ///< キャプチャに写り込ませない所有者の世代付き ID。
    std::span<const uint32_t> excludedIndices{}; ///< 同じシーンの鏡面または撮影車体に属する所有者の添字（昇順）。
    bool enableGpu = true; ///< このビューで GPU カリングを試みてよいか。

    bool UsesForwardShader() const
    {
        return pass == InstancePass::FORWARD || pass == InstancePass::CAPTURE;
    }

    ResourceHandle<ConstantBufferTag> CameraBuffer(const RenderPassContext& context) const
    {
        return pass == InstancePass::SHADOW ? lightFrame : context.handles.frameCB;
    }

    static bool All(const RenderInstanceInput&, bool, uint64_t) { return true; }
    static bool Selected(const RenderInstanceInput& input, bool, uint64_t) { return input.selected; }
    static bool ShadowCaster(const RenderInstanceInput& input, bool, uint64_t) { return input.castShadows; }
    static bool OutsideCaptureOwner(const RenderInstanceInput& input, bool, uint64_t owner)
    {
        return input.identity[1] != owner;
    }
    static bool Forward(const RenderInstanceInput& input, bool deferred, uint64_t)
    {
        if (!deferred) {
            return true;
        }
        // GBuffer に入らなかった部品が一つでもあれば Forward で処理する。
        for (const auto& part : input.parts) {
            if (!part.mesh.material.shaderCapabilities.SupportsGBuffer()) {
                return true;
            }
        }
        return false;
    }

    static InstancePassPlan Shadow(const math::Frustum& frustum, ResourceHandle<ConstantBufferTag> frame)
    {
        return {.pass = InstancePass::SHADOW, .acceptInput = ShadowCaster, .lightFrustum = &frustum, .lightFrame = frame};
    }
};

struct InstanceSubmission {
    RenderPassContext& ctx; ///< このビューの描画先と設定。
    InstanceResources& cache; ///< 現在の資源世代のインスタンスキャッシュ。
    const InstancePassPlan& plan; ///< この送信の間有効な描画方針。
    const math::Frustum& frustum; ///< カメラまたはライトの視錐台。
    bool countStatistics; ///< 主描画ビューの可視性統計を加算するか。
};

ResourceHandle<ShaderTag> ForwardInstanceShader(ResourceManager& resources, InstanceResources& cache,
    const RenderMaterial& material)
{
    if (material.shaderCapabilities.SupportsGBuffer()) {
        return cache.shaders[RESIDENT_FORWARD_SHADER];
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
    const auto [entry, inserted] = cache.customForwardShaders.try_emplace(key);
    if (inserted) {
        std::string path = source->GetPath();
        path.insert(path.find_last_of('.'), ".Resident");
        entry->second = resources.Shaders().Load(path);
    }
    return entry->second;
}

void SubmitSet(const InstanceSubmission& submission,const RenderInstanceInput& input,InstanceSource& source,
    const InstanceView& view,const InstanceSetSelection* selection,OcclusionCuller* occlusion)
{
    auto& [ctx, cache, plan, frustum, countStatistics] = submission;
    const auto pass = plan.pass;
    const auto* shadowView = plan.shadowView;
    const bool forwardPass = plan.UsesForwardShader();
    float cardWireframe = 0.0f;
    if (pass == InstancePass::FORWARD && ctx.settings.IsWireframe()) {
        cardWireframe = ctx.settings.IsUnlit() ? 2.0f : 1.0f;
    }
    const bool gpu=selection!=nullptr;
    const auto sourceMinimumLod=SourceShadowMinimumLod(source,view.forward.w);
    if (sourceMinimumLod==SHADOW_CASTER_CULLED) {
        return;
    }
    const auto firstPossibleLod=std::min(sourceMinimumLod,input.lodCount-1u);
    // GPU visibility stays on the GPU; unresolved candidates must not be reported as visible CPU objects.
    /// @see Docs/design/instanced-mesh.md カリング統計の完全性。
    if (gpu && countStatistics) {
        const auto& candidates=selection->vegetation;
        ctx.statsGpuVisibilityUnknownObjects+=static_cast<int>(candidates.partitioned ? candidates.active : source.activeCount);
        ctx.statsFrustumCulled+=static_cast<int>(candidates.frustum);
        ctx.statsDistanceCulled+=static_cast<int>(candidates.distance);
        ctx.statsOcclusionCulled += static_cast<int>(candidates.occluded);
    }
    std::array<std::vector<uint32_t>,4> visible;
    std::array<ResourceHandle<StructuredBufferTag>,4> cpuIds{};
    if (!gpu) {
        FBZZ_PROFILE_SCOPE("InstanceVisibility::CpuSelection");
        const auto select = [&](uint32_t i,uint32_t rank=0) {
            const auto& sphere=source.rows[i].bounds; if (sphere.w<0) return;
            const uint32_t minimumLod=ShadowCasterMinimumLod(view.forward.w,sphere);
            if (minimumLod==SHADOW_CASTER_CULLED) {
                return;
            }
            const float radius=sphere.w+view.culling.x;
            if (view.counts[3] && !frustum.IntersectsSphere({sphere.x,sphere.y,sphere.z},radius)) {
                if (countStatistics) {
                    CountRejected(ctx,VisibilityResult::FRUSTUM_CULLED,1);
                }
                return;
            }
            if (view.metrics.z>0 || view.culling.y>0) {
                const auto delta=math::Vector3{sphere.x-view.cameraProjection.x,sphere.y-view.cameraProjection.y,sphere.z-view.cameraProjection.z};
                const float distance=view.culling.z>0.5f ? math::Vector3::Dot(delta,{view.forward.x,view.forward.y,view.forward.z}) : delta.Length();
                if (view.metrics.z>0 && distance-radius>view.metrics.z) {
                    if (countStatistics) {
                        CountRejected(ctx,VisibilityResult::DISTANCE_CULLED,1);
                    }
                    return;
                }
                const float screenHeight=2*radius*view.cameraProjection.w/view.metrics.x/(view.metrics.w>0.5f ? 1.0f : std::max(distance,view.metrics.y));
                if (view.culling.y>0 && distance>0 && screenHeight<view.culling.y) {
                    if (countStatistics) {
                        CountRejected(ctx,VisibilityResult::SMALL_OBJECT_CULLED,1);
                    }
                    return;
                }
            }
            if (occlusion && !occlusion->TestAndRaster({sphere.x,sphere.y,sphere.z}, radius)) {
                if (countStatistics) {
                    ++ctx.statsOcclusionCulled;
                }
                return;
            }
            visible[VegetationLod(view,CpuLod(view,sphere),rank,minimumLod)].push_back(i);
        };
        const bool useCells = input.vegetationBudget.enabled || (occlusion && source.vegetationCells.size() > 1);
        if (useCells && !source.vegetationCells.empty()) {
            FBZZ_PROFILE_SCOPE("InstanceVisibility::VegetationCells");
            for (const auto& cell : source.vegetationCells) {
                const auto result=BoundsVisibility(cell.low,cell.high,view,frustum);
                if (result!=VisibilityResult::VISIBLE) {
                    if (countStatistics) {
                        CountRejected(ctx,result,static_cast<int>(cell.count));
                    }
                    continue;
                }
                if (IsVegetationCellOccluded(cell, view.culling.x, occlusion)) {
                    if (countStatistics) {
                        ctx.statsOcclusionCulled += static_cast<int>(cell.count);
                    }
                    continue;
                }
                for (uint32_t rank=0;rank<cell.count;++rank) {
                    select(source.vegetationSlots[cell.first+rank],rank);
                }
            }
            for (auto& ids : visible) {
                std::sort(ids.begin(),ids.end());
            }
        } else if (occlusion && source.activeCount >= 512 && source.hasBounds && source.finiteBounds) {
            PrepareSpatialBounds(source);
            const math::Vector3 padding{view.culling.x,view.culling.x,view.culling.x};
            const auto visit = [&](auto&& self,uint32_t index) -> void {
                const auto& node = source.spatialNodes[index];
                const auto result = BoundsVisibility(node.low,node.high,view,frustum);
                if (result != VisibilityResult::VISIBLE) {
                    if (countStatistics) {
                        CountRejected(ctx,result,int(node.count));
                    }
                    return;
                }
                if (!occlusion->TestAabb(node.low - padding,node.high + padding)) {
                    if (countStatistics) {
                        ctx.statsOcclusionCulled += int(node.count);
                    }
                    return;
                }
                if (node.left) { self(self,node.left); self(self,node.right); }
                else {
                    for (uint32_t i = node.first; i < node.first + node.count; ++i) {
                        select(source.spatialSlots[i]);
                    }
                }
            };
            visit(visit,0);
            constexpr uint32_t BITS_PER_WORD = std::numeric_limits<uint64_t>::digits;
            const size_t wordCount = (source.rows.size() + BITS_PER_WORD - 1) / BITS_PER_WORD;
            for (auto& ids : visible) {
                // 少数の可視個体に対して全スロットのビット列を走査するコストを避ける。
                if (ids.size() < BITS_PER_WORD || ids.size() < wordCount) {
                    std::sort(ids.begin(),ids.end());
                    continue;
                }
                // BVH の葉は各スロットを一度だけ列挙する。昇順を保ち、callback のない範囲で LOD 間の作業領域を再利用する。
                thread_local std::vector<uint64_t> words;
                words.assign(wordCount,0);
                for (uint32_t slot : ids) {
                    words[slot / BITS_PER_WORD] |= uint64_t{1} << (slot % BITS_PER_WORD);
                }
                size_t output = 0;
                for (size_t word = 0; word < wordCount; ++word) {
                    for (uint64_t bits = words[word]; bits != 0; bits &= bits - 1) {
                        ids[output++] = static_cast<uint32_t>(word * BITS_PER_WORD + std::countr_zero(bits));
                    }
                }
            }
        } else {
            for (uint32_t i=0;i<source.rows.size();++i) {
                select(i);
            }
        }
    }
    if (!gpu && ctx.settings.gpuInstancing && ctx.resources.Get(source.gpu)) {
        for (uint32_t lod=0;lod<input.lodCount;++lod) {
            if (!visible[lod].empty()) {
                cpuIds[lod]=cache.cpuIds.Acquire(ctx.resources,visible[lod].size(),sizeof(uint32_t));
                ctx.resources.Update(cpuIds[lod],visible[lod].data(),visible[lod].size()*sizeof(uint32_t));
            }
        }
    }
    for (uint32_t partIndex=0;partIndex<input.parts.size();++partIndex) {
        const auto& part=input.parts[partIndex]; const auto& material=part.mesh.material;
        if ((pass == InstancePass::FORWARD || pass == InstancePass::GBUFFER)
            && material.capabilities.blend != BlendMode::OPAQUE_BLEND) {
            continue;
        }
        const bool standard=material.shaderCapabilities.SupportsGBuffer();
        if (pass==InstancePass::GBUFFER && !standard) {
            continue;
        }
        if (forwardPass && ctx.isDeferred && standard) {
            continue;
        }
        if (gpu && part.lod<firstPossibleLod) {
            continue;
        }
        if (!gpu && visible[part.lod].empty()) {
            continue;
        }
        DrawCall draw; draw.vertexBuffer=part.mesh.Geometry().vertexBuffer; draw.indexBuffer=part.mesh.Geometry().indexBuffer;
        draw.indexCount=part.mesh.Geometry().indexCount; draw.vertexCount=part.mesh.Geometry().vertexCount;
        draw.pipelineState=pass==InstancePass::SHADOW || pass==InstancePass::CAPTURE
            ? GetOrCreateMaterialPSO(ctx.resources,BlendMode::OPAQUE_BLEND,material.doubleSided,material.depthBias,material.depthBiasSlope,false)
            : MaterialPipeline(ctx,material);
        draw.constantBuffers[cb::CAMERA] = plan.CameraBuffer(ctx);
        draw.constantBuffers[cb::OBJECT]=ctx.handles.objectCB; draw.constantBuffers[cb::ADVANCED_GRAPHICS]=ctx.handles.advancedGraphicsCB;
        draw.constantBuffers[cb::POSTPROC]=cache.windFrame;
        PerObjectCB identity{};
        identity.objectParams.y = cardWireframe;
        ctx.resources.Update(ctx.handles.objectCB,&identity,sizeof(identity));
        for (size_t i=0;i<material.textures.size();++i) {
            draw.textures[i]=material.textures[i];
        }
        ctx.resources.Update(cache.material,material.gbufferParams.data(),material.gbufferParams.size());
        draw.constantBuffers[cb::MATERIAL]=cache.material;
        draw.shader = cache.shaders[ResidentShaderSlot(pass, material)];
        if (forwardPass) {
            draw.shader = ForwardInstanceShader(ctx.resources, cache, material);
            if (!standard && !ctx.resources.Get(draw.shader)
                && cache.warnedCustom.insert({material.shader.id,material.shader.gen}).second) {
                const auto* sourceShader = ctx.resources.Get(material.shader);
                FBZZ_LOG_WARN("Instance rendering: individual forward draws for %s",
                    sourceShader ? sourceShader->GetPath().c_str() : "unavailable shader");
            }
            draw.constantBuffers[cb::MATERIAL]=material.paramsBuffer; draw.constantBuffers[cb::LIGHT]=ctx.handles.lightCB; draw.constantBuffers[cb::SHADOW]=ctx.handles.shadowCB;
            if (pass != InstancePass::CAPTURE) {
                BindForwardShadingResources(draw, ctx);
                draw.textures[srv::SHADOW] = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
            }
            draw.textures[srv::IBL_IRRADIANCE]=ctx.handles.iblIrradiance; draw.textures[srv::IBL_PREFILTER]=ctx.handles.iblPrefilter; draw.textures[srv::IBL_BRDF_LUT]=ctx.handles.iblBrdfLut;
            if (pass==InstancePass::CAPTURE) {
                draw.constantBuffers[cb::SHADOW]=ctx.handles.reflectionProbeCaptureShadowCB;
                BindForwardShadingResources(draw,ctx,true);draw.constantBuffers[cb::PUNCTUAL_SHADOW]=ctx.handles.reflectionProbeCapturePunctualCB;
                for (uint32_t slot : {8u,16u,17u,18u,23u,24u,28u,31u}) {
                    draw.textures[slot]={};
                }
                // 鏡などの面撮影は、通常のメッシュと同じく主ビューの IBL と画面空間の項を切った b8 で照らす。
                if (ctx.surfaceCaptureAdvancedCB.IsValid()) {
                    draw.constantBuffers[cb::ADVANCED_GRAPHICS]=ctx.surfaceCaptureAdvancedCB;
                    draw.textures[srv::IBL_IRRADIANCE]=ctx.handles.iblIrradiance;
                    draw.textures[srv::IBL_PREFILTER]=ctx.handles.iblPrefilter;
                    draw.textures[srv::IBL_BRDF_LUT]=ctx.handles.iblBrdfLut;
                }
            }
        }
        if (pass==InstancePass::VELOCITY) {
            draw.textures[srv::DEPTH]=ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
        }
        const bool instanced=ctx.resources.Get(source.gpu) && ctx.resources.Get(draw.shader)
            && (gpu || ctx.resources.Get(cpuIds[part.lod]));
        if (instanced) {
            draw.instanceBuffer=source.gpu; draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)]=gpu ? selection->ids : cpuIds[part.lod];
            draw.instanceCount=gpu ? view.counts[0] : static_cast<uint32_t>(visible[part.lod].size());
            if (gpu) { draw.indirectArguments=selection->arguments; draw.indirectArgumentOffset=(selection->firstArgument+partIndex)*sizeof(GpuGeometryIndexedArguments); draw.indirectInstanceOffset=true; }
        }
        const bool clustered = ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER
            && !ctx.settings.IsWireframe() && ctx.renderer.SupportsMeshShaders() && LeafAnimated(material)
            && part.mesh.Geometry().clusterLod && (pass == InstancePass::GBUFFER || (pass == InstancePass::SHADOW && shadowView));
        if (clustered && (instanced || source.activeCount <= 32u)) {
            const auto jittered = pass == InstancePass::SHADOW ? shadowView->viewProjection
                : MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY).viewProjection;
            const auto clusterVp = pass == InstancePass::SHADOW ? jittered : ctx.camera.GetGpuViewProjection();
            const MeshletClusterView clusterView{clusterVp,
                pass == InstancePass::SHADOW ? shadowView->viewportSize : ctx.width,
                pass == InstancePass::SHADOW ? shadowView->viewportSize : ctx.height};
            const auto meshPass = pass == InstancePass::GBUFFER ? MeshletDrawPass::GBUFFER
                : UsesAlphaShadow(material) ? MeshletDrawPass::SHADOW_MASKED : MeshletDrawPass::SHADOW;
            if (instanced) {
                const auto argumentIndex = gpu ? selection->firstArgument + partIndex : UINT32_MAX;
                const MeshletClusterInstances instances{source.gpu, draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)], draw.indirectArguments,
                    argumentIndex, draw.instanceCount};
                if (TrySubmitInstancedClusterDraw(ctx, jittered, clusterView, part.mesh, meshPass, draw, instances)) {
                    continue;
                }
            } else {
                auto prototype = draw;
                if (pass == InstancePass::GBUFFER) {
                    prototype.shader = ctx.handles.gbufferShader;
                } else {
                    prototype.shader = UsesAlphaShadow(material) ? cache.shaders[DRAW_ALPHA_SHADOW_SHADER] : ctx.handles.shadowShader;
                }
                for (uint32_t slot : visible[part.lod]) {
                    PerObjectCB object{};
                    object.world = source.rows[slot].world;
                    object.worldInvTranspose = source.rows[slot].normal;
                    ctx.resources.Update(ctx.handles.objectCB, &object, sizeof(object));
                    auto meshDraw = prototype;
                    if (TryPrepareMeshletDraw(ctx.resources, ctx.renderer, jittered, object.world,
                            meshPass, part.mesh, false, meshDraw, ctx.frustumCullingEnabled, false, &clusterView)) {
                        SubmitMeshletDraw(ctx, meshDraw, meshPass);
                    } else if (pass == InstancePass::SHADOW) {
                        SubmitCountedShadow(ctx, prototype);
                    }
                    else {
                        SubmitCounted(ctx, prototype);
                    }
                }
                continue;
            }
        }
        if (instanced) {
            if (pass==InstancePass::SHADOW) {
                SubmitCountedShadow(ctx,draw);
            }
            else if (forwardPass && !standard) {
                FBZZ_PROFILE_SCOPE("InstanceDraw::CustomResidentForward");
                SubmitCounted(ctx,draw);
            } else {
                SubmitCounted(ctx,draw);
            }
        } else {
            // インスタンシングが使えないときは、同じパスの個別描画用シェーダーを選ぶ。
            switch (pass) {
            case InstancePass::GBUFFER:
                draw.shader = ctx.handles.gbufferShader;
                break;
            case InstancePass::FORWARD:
            case InstancePass::CAPTURE:
                draw.shader = material.shader;
                break;
            case InstancePass::VELOCITY:
                draw.shader = cache.shaders[DRAW_VELOCITY_SHADER];
                break;
            case InstancePass::SHADOW:
                draw.shader = UsesAlphaShadow(material) ? cache.shaders[DRAW_ALPHA_SHADOW_SHADER] : ctx.handles.shadowShader;
                break;
            default:
                draw.shader = cache.shaders[DRAW_ALPHA_SELECTION_SHADER];
                break;
            }
            for (uint32_t slot : visible[part.lod]) {
                PerObjectCB object{}; object.world=source.rows[slot].world;
                object.worldInvTranspose=pass==InstancePass::VELOCITY ? source.rows[slot].previousWorld : source.rows[slot].normal;
                object.objectParams.y = cardWireframe;
                ctx.resources.Update(ctx.handles.objectCB,&object,sizeof(object));
                if (pass==InstancePass::SHADOW) {
                    SubmitCountedShadow(ctx,draw);
                } else {
                    SubmitCounted(ctx,draw);
                }
            }
        }
    }
}
void Execute(RenderPassContext& ctx, const InstancePassPlan& plan)
{
    const InstancePass pass = plan.pass;
    const auto scene=ctx.renderInputs;
    if (!scene || scene->View().instances.empty()) {
        return;
    }
    auto& cache=Resources(ctx.resources);
    const auto resourceGeneration=cache.generation;
    const auto resourceFrame=ctx.resources.Lifetime().FrameStamp();
    const auto resourcesCurrent=[&] {
        return cache.generation==resourceGeneration && ctx.resources.Lifetime().FrameStamp()==resourceFrame;
    };
    UpdateWindFrame(ctx,cache);
    auto frame=MakeCameraFrameCB(ctx.camera,ctx.taaJitterNdcX,ctx.taaJitterNdcY);
    const bool forwardPass = plan.UsesForwardShader();
    if (pass==InstancePass::CAPTURE) {
        frame.projection=ctx.camera.GetProjectionMatrix();frame.viewProjection=frame.projection*frame.view;
        frame.invViewProjection=math::Matrix4::Inverse(frame.viewProjection);
    }
    const auto cameraFrustum=math::Frustum::FromViewProjection(ctx.camera.GetGpuViewProjection());
    const auto& frustum=plan.lightFrustum ? *plan.lightFrustum : cameraFrustum;
    const bool countStatistics=pass==InstancePass::GBUFFER || (pass==InstancePass::FORWARD && !ctx.isDeferred);
    const auto* preparedCuller=ctx.occlusionPreparedCuller;
    const auto cullerVersion=ctx.occlusionPreparedCullerVersion;
    const auto occlusionFrame=ctx.occlusionPreparedResourceFrame;
    const auto occlusionEpoch=ctx.occlusionPreparedResourceEpoch;
    const auto sameOcclusionPublication=[&] {
        return ctx.renderInputs.get()==scene.get() && ctx.occlusionPreparedCuller==preparedCuller
            && ctx.occlusionPreparedCullerVersion==cullerVersion && ctx.occlusionPreparedResourceFrame==occlusionFrame
            && ctx.occlusionPreparedResourceEpoch==occlusionEpoch;
    };
    const auto occlusionCurrent=[&] { return sameOcclusionPublication() && IsViewOcclusionCurrent(ctx); };
    if (pass!=InstancePass::SHADOW) {
        ctx.resources.Update(ctx.handles.frameCB,&frame,sizeof(frame));
    }
    const InstanceSubmission submission{ctx, cache, plan, frustum, countStatistics};
    const auto submit=[&](const RenderInstanceInput& input,InstanceSource& source,const InstanceView& view,
        const ComputeCall* selection,const VegetationCandidates& vegetation) {
        if (selection) {
            const InstanceSetSelection selected{selection->uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)],selection->uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)],0,vegetation};
            SubmitSet(submission,input,source,view,&selected,nullptr);
        } else {
            auto* occlusion=view.culling.w>0 && occlusionCurrent() ? ctx.occlusionCuller : nullptr;
            SubmitSet(submission,input,source,view,nullptr,occlusion);
        }
    };
    struct PendingSet {
        const RenderInstanceInput* input;
        InstanceSource* source;
        InstanceView view;
        size_t selection;
        VegetationCandidates vegetation;
    };
    constexpr size_t NO_SELECTION=SIZE_MAX;
    std::vector<PendingSet> pending;
    std::vector<ComputeCall> dispatches;
    const auto usesOcclusion=[](const ComputeCall& call) {
        return call.srvBuffers[TERRAIN_HIZ_SLOT].IsValid() || call.srvBuffers[srv::INSTANCE_OCCLUSION].IsValid();
    };
    const auto submitPending=[&] {
        if (!resourcesCurrent()) {
            return false;
        }
        if (dispatches.empty()) {
            return true;
        }
        const bool needsProof=std::any_of(dispatches.begin(),dispatches.end(),usesOcclusion);
        std::vector<uint8_t> recorded(dispatches.size());
        if (!needsProof || occlusionCurrent()) {
            const bool hasHiZ=std::any_of(dispatches.begin(),dispatches.end(),[](const auto& call) {
                return call.srvBuffers[TERRAIN_HIZ_SLOT].IsValid();
            });
            if (hasHiZ) {
                FBZZ_PROFILE_SCOPE("InstanceVisibility::GpuTerrainHiZ");
                gpu_cull_detail::TryDispatchSequence(ctx.renderer,ctx.resources,dispatches,recorded);
            } else {
                gpu_cull_detail::TryDispatchSequence(ctx.renderer,ctx.resources,dispatches,recorded);
            }
        }
        for (const auto& set : pending) {
            // A retired resource frame cannot receive either the indirect draw or its fallback.
            if (!resourcesCurrent()) {
                return false;
            }
            const ComputeCall* selection=nullptr;
            if (set.selection!=NO_SELECTION && recorded[set.selection]) {
                const auto& call=dispatches[set.selection];
                // The dispatch wait and earlier draw setup can pump callbacks that retire the view proof.
                if (!usesOcclusion(call) || occlusionCurrent()) {
                    selection=&call;
                }
                if (selection && call.srvBuffers[TERRAIN_HIZ_SLOT].IsValid()) {
                    FBZZ_PROFILE_SCOPE("InstanceVisibility::GpuTerrainHiZSubmitted");
                }
            }
            submit(*set.input,*set.source,set.view,selection,set.vegetation);
        }
        dispatches.clear();
        pending.clear();
        return resourcesCurrent();
    };
    for (const auto& input : scene->View().instances) {
        if (input.selectionOnly && pass != InstancePass::SELECTION) {
            continue;
        }
        if (!HasValidInput(ctx, input)) {
            continue;
        }
        if (!plan.acceptInput(input, ctx.isDeferred, plan.excludedOwner)) {
            continue;
        }
        if (!plan.excludedIndices.empty() && std::binary_search(plan.excludedIndices.begin(), plan.excludedIndices.end(),
            static_cast<uint32_t>(input.identity[1]))) {
            continue;
        }
        if (!resourcesCurrent()) {
            return;
        }
        auto* preparedSource=Source(ctx,cache,input,[&](const InstanceSource&) { return submitPending(); });
        if (!preparedSource || !resourcesCurrent()) {
            return;
        }
        auto& source=*preparedSource;
        if (countStatistics) {
            ctx.statsTotalObjects+=static_cast<int>(source.activeCount);
        }
        if (source.activeCount==0) {
            continue;
        }
        if (pass==InstancePass::VELOCITY && !source.moved && std::none_of(input.parts.begin(),input.parts.end(),
            [](const auto& part) { return LeafAnimated(part.mesh.material); })) {
            continue;
        }
        auto view=View(ctx,input,frustum,pass==InstancePass::SHADOW);
        if (plan.shadowView) {
            ConfigureShadowLod(view, *plan.shadowView, input.vegetationBudget.enabled);
        }
        if (pass==InstancePass::SELECTION) {
            view.culling.w=0;
        }
        if (SourceShadowMinimumLod(source,view.forward.w)==SHADOW_CASTER_CULLED) {
            continue;
        }
        const auto sourceVisibility=SourceVisibility(source,view,frustum);
        if (sourceVisibility!=VisibilityResult::VISIBLE) {
            if (countStatistics) {
                CountRejected(ctx,sourceVisibility,static_cast<int>(source.activeCount));
            }
            continue;
        }
        if (view.culling.w>0 && source.hasBounds && source.finiteBounds && sameOcclusionPublication()
            && IsViewAabbOccluded(ctx,math::Matrix4::Identity(),source.boundsMin,source.boundsMax)) {
            if (countStatistics) {
                ctx.statsOcclusionCulled+=static_cast<int>(source.activeCount);
            }
            continue;
        }
        // 詳細度の上限を指定していない草木も、初めて遮蔽を調べるときに区画境界を作る。
        if (view.culling.w > 0 && !source.vegetationPrepared && source.activeCount >= MIN_GPU_PLACEMENTS) {
            const bool hasFoliage = std::any_of(input.parts.begin(), input.parts.end(),
                [](const auto& part) { return UsesAlphaShadow(part.mesh.material); });
            if (hasFoliage) {
                PrepareVegetationCells(source);
            }
        }

        bool residentShaders=true;
        for (const auto& part : input.parts) {
            const auto& material = part.mesh.material;
            if (forwardPass) {
                if (pass == InstancePass::FORWARD && (material.capabilities.blend != BlendMode::OPAQUE_BLEND
                    || (ctx.isDeferred && material.shaderCapabilities.SupportsGBuffer()))) {
                    continue;
                }
                residentShaders = residentShaders && ctx.resources.Get(ForwardInstanceShader(ctx.resources, cache, material));
                continue;
            }
            const InstanceShaderSlot shaderSlot = ResidentShaderSlot(pass, material);
            residentShaders = residentShaders && ctx.resources.Get(cache.shaders[shaderSlot]);
        }
        VegetationCandidates vegetation;
        auto selection=plan.enableGpu && residentShaders
            ? PrepareGpu(ctx,cache,input,source,view,frustum,plan.hierarchy,scene.get(),frame.viewProjection,vegetation) : std::nullopt;
        if (selection) {
            pending.push_back({&input,&source,view,dispatches.size(),vegetation});
            dispatches.push_back(std::move(*selection));
        } else if (!dispatches.empty()) {
            pending.push_back({&input,&source,view,NO_SELECTION});
        }
        else {
            submit(input,source,view,nullptr,{});
        }
    }
    submitPending();
}
} // namespace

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
        InstanceSource* source;
        InstanceView view;
    };
    struct PendingSet {
        size_t sourceIndex;
        size_t receipt=SIZE_MAX;
        InstanceSetSelection selection;
        bool firstGroupedCascade=false;
    };
    struct LightView {
        InstanceShadowView input;
        std::vector<PendingSet> sets;
    };
    std::shared_ptr<const RenderInputs> scene;
    InstanceResources* cache=nullptr;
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
    static const InstanceResources::SourceMap NO_SOURCES;
    const auto* ownedCache=context.resources.Lifetime().TryGetOwnedSystem<InstanceResources>();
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
        if (entry==sources.end() || entry->second.preparedFrame>frame || !MatchesSource(entry->second,input)) {
            return eligible;
        }
        const auto& source=entry->second;
        if (source.activeCount==0) {
            continue;
        }
        const auto commonView=View(context,input,views.front().frustum,true);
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
    PreparedInstanceShadowBatch result;
    const auto scene=ctx.renderInputs;
    if (!scene || scene->View().instances.empty() || views.empty()) {
        return result;
    }
    auto& cache=Resources(ctx.resources);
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
    UpdateWindFrame(ctx,cache);

    // 同一フレームの配置差し替え時だけ、提出待ちの参照を索引化する。
    std::optional<std::unordered_set<const InstanceSource*>> admittedSources;
    for (const auto& input : scene->View().instances) {
        if (!state.ResourcesCurrent(ctx.resources)) {
            break;
        }
        if (input.selectionOnly || !input.castShadows || !HasValidInput(ctx,input)) {
            continue;
        }
        auto* source=Source(ctx,cache,input,[&](const InstanceSource& currentSource) {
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
        const auto commonView=View(ctx,input,views.front().frustum,true);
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
        if (!CanPrepareGpu(ctx,cache,input,*source,commonView.counts[0])) {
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
                auto compute=PrepareGpuBuffers(ctx,cache,input,*source,gpuView,std::span{frusta}.first(cascadeCount),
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
                            BindShadowHiZ(cascadeViews[i],light.input,*compute);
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
            auto compute=PrepareGpuBuffers(ctx,cache,input,*source,view,std::span{&light.input.frustum,1},cache.shaders[INSTANCE_CULL_SHADER]);
            if (!compute) {
                continue;
            }
            if (useHiZ) {
                BindShadowHiZ(view,light.input,*compute);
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
    if (!batch.m_state || !batch.m_state->ResourcesCurrent(ctx.resources) || viewIndex>=batch.m_state->views.size()) {
        return;
    }
    const auto& state=*batch.m_state;
    const auto& view=state.views[viewIndex];
    auto plan = InstancePassPlan::Shadow(view.input.frustum, lightFrame);
    plan.shadowView = &view.input;
    if (state.cpuReplay || ctx.renderInputs.get()!=state.scene.get()
        || state.policy!=PreparedInstanceShadowBatch::State::CapturePolicy(ctx)) {
        plan.enableGpu = false;
        Execute(ctx, plan);
        return;
    }
    const InstanceSubmission submission{ctx, *state.cache, plan, view.input.frustum, false};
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
        SubmitSet(submission,*entry.input,*entry.source,selectionView,recorded ? &work.selection : nullptr,nullptr);
    }
}

namespace {
/// @brief 配置物の 1 パスぶんの PSO 要求を、SubmitSet の部品ごとの分岐と同じ条件で集める。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と描画先の登録簿。
/// @param[in] pass 要求するパスの種類。
/// @param[in] targets 描画先。無効なハンドルは読み飛ばす。
void RequestInstancePipelines(PipelineRequestSink& sink, const RenderPassContext& ctx, InstancePass pass,
    std::span<const ResourceHandle<RenderTargetTag>> targets)
{
    if (!ctx.renderInputs || ctx.renderInputs->View().instances.empty()) {
        return;
    }
    auto& cache = ctx.resources.Lifetime().AcquireOwnedSystem<InstanceResources>();
    const bool forwardPass = pass == InstancePass::FORWARD;
    const bool shadowPass = pass == InstancePass::SHADOW;
    const bool capturePass = pass == InstancePass::CAPTURE;
    const bool meshlets = ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && !ctx.settings.IsWireframe()
        && ctx.renderer.SupportsMeshShaders();
    const auto request = [&](ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state) {
        for (const auto target : targets) {
            if (target.IsValid()) {
                RequestDrawPipeline(sink, shader, state, target);
            }
        }
    };
    for (const auto& input : ctx.renderInputs->View().instances) {
        if (!HasValidInput(ctx, input)) {
            continue;
        }
        if (shadowPass ? !InstancePassPlan::ShadowCaster(input, ctx.isDeferred, 0)
                       : forwardPass && !InstancePassPlan::Forward(input, ctx.isDeferred, 0)) {
            continue;
        }
        for (const auto& part : input.parts) {
            const auto& material = part.mesh.material;
            if ((pass == InstancePass::FORWARD || pass == InstancePass::GBUFFER)
                && material.capabilities.blend != BlendMode::OPAQUE_BLEND) {
                continue;
            }
            const bool standard = material.shaderCapabilities.SupportsGBuffer();
            if ((pass == InstancePass::GBUFFER && !standard) || (forwardPass && ctx.isDeferred && standard)) {
                continue;
            }
            // 撮影は専用の文脈 (Forward 経路) で描くので、要求側の経路には依らず全部品を上位集合として要求する。
            const auto state = shadowPass || capturePass
                ? GetOrCreateMaterialPSO(ctx.resources, BlendMode::OPAQUE_BLEND, material.doubleSided, material.depthBias,
                                         material.depthBiasSlope, false)
                : MaterialPipeline(ctx, material);
            // 常駐データで描くシェーダーと、インスタンシングが使えないときの個別描画のシェーダー。
            ResourceHandle<ShaderTag> resident = cache.shaders[ResidentShaderSlot(pass, material)];
            ResourceHandle<ShaderTag> individual;
            switch (pass) {
            case InstancePass::GBUFFER:
                individual = ctx.handles.gbufferShader;
                break;
            case InstancePass::FORWARD:
            case InstancePass::CAPTURE:
                resident = ForwardInstanceShader(ctx.resources, cache, material);
                individual = material.shader;
                break;
            case InstancePass::VELOCITY:
                individual = cache.shaders[DRAW_VELOCITY_SHADER];
                break;
            default:
                individual = UsesAlphaShadow(material) ? cache.shaders[DRAW_ALPHA_SHADOW_SHADER] : ctx.handles.shadowShader;
                break;
            }
            request(resident, state);
            request(individual, state);
            // 葉の揺れを持つクラスター LOD は、メッシュシェーダー経路で描く (SubmitSet の clustered と同じ条件)。
            const bool clustered = meshlets && LeafAnimated(material) && part.mesh.Geometry().clusterLod
                && (pass == InstancePass::GBUFFER || shadowPass);
            if (!clustered) {
                continue;
            }
            const auto meshPass = pass == InstancePass::GBUFFER ? MeshletDrawPass::GBUFFER
                : UsesAlphaShadow(material) ? MeshletDrawPass::SHADOW_MASKED : MeshletDrawPass::SHADOW;
            for (const auto target : targets) {
                RequestMeshletPipeline(sink, ctx.resources, meshPass, state, target);
            }
        }
    }
}
} // namespace

void RequestInstanceGBufferPipelines(PipelineRequestSink& sink, const RenderPassContext& context)
{
    const std::array targets{context.resourceRegistry.Target(resname::GBUFFER)};
    RequestInstancePipelines(sink, context, InstancePass::GBUFFER, targets);
}
void RequestInstanceForwardPipelines(PipelineRequestSink& sink, const RenderPassContext& context)
{
    const std::array targets{context.resourceRegistry.Target(resname::HDR)};
    RequestInstancePipelines(sink, context, InstancePass::FORWARD, targets);
}
void RequestInstanceVelocityPipelines(PipelineRequestSink& sink, const RenderPassContext& context)
{
    const std::array targets{context.resourceRegistry.Target(resname::VELOCITY)};
    RequestInstancePipelines(sink, context, InstancePass::VELOCITY, targets);
}
void RequestInstanceShadowPipelines(PipelineRequestSink& sink, const RenderPassContext& context,
    std::span<const ResourceHandle<RenderTargetTag>> targets)
{
    RequestInstancePipelines(sink, context, InstancePass::SHADOW, targets);
}
void RequestInstanceCapturePipelines(PipelineRequestSink& sink, const RenderPassContext& context,
    ResourceHandle<RenderTargetTag> target)
{
    const std::array targets{target};
    RequestInstancePipelines(sink, context, InstancePass::CAPTURE, targets);
}

bool HasTerrainHiZInstanceCandidates(const RenderPassContext& context)
{
    if (!context.renderInputs || !SupportsTerrainHiZMode(context)) {
        return false;
    }
    return std::any_of(context.renderInputs->View().instances.begin(),context.renderInputs->View().instances.end(),[&](const auto& input) {
        return HasValidInput(context,input) && IsTerrainHiZCandidate(input);
    });
}
void ExecuteInstanceGBuffer(RenderPassContext& context)
{
    Execute(context, {.pass = InstancePass::GBUFFER, .acceptInput = InstancePassPlan::All});
}
void ExecuteInstanceForward(RenderPassContext& context)
{
    Execute(context, {.pass = InstancePass::FORWARD, .acceptInput = InstancePassPlan::Forward});
}
void ExecuteInstanceGBuffer(RenderPassContext& context,const GpuHiZ& hierarchy)
{
    Execute(context, {.pass = InstancePass::GBUFFER, .acceptInput = InstancePassPlan::All, .hierarchy = &hierarchy});
}
void ExecuteInstanceForward(RenderPassContext& context,const GpuHiZ& hierarchy)
{
    Execute(context, {.pass = InstancePass::FORWARD, .acceptInput = InstancePassPlan::Forward, .hierarchy = &hierarchy});
}
void ExecuteInstanceSelection(RenderPassContext& context)
{
    Execute(context, {.pass = InstancePass::SELECTION, .acceptInput = InstancePassPlan::Selected});
}
void ExecuteInstanceVelocity(RenderPassContext& context)
{
    Execute(context, {.pass = InstancePass::VELOCITY, .acceptInput = InstancePassPlan::All});
}
void ExecuteInstanceCapture(RenderPassContext& ctx,const Camera& camera,uint32_t resolution,uint32_t excludedIndex,
                            uint32_t excludedGeneration, std::span<const uint32_t> excludedIndices)
{
    RenderPassContext capture{{ctx.lighting},{ctx.renderer,ctx.resources,camera,ctx.settings,ctx.outputRT,ctx.cullingMask,ctx.handles}};
    capture.renderInputs=ctx.renderInputs;capture.resourceRegistry=ctx.resourceRegistry;capture.height=resolution;
    capture.width = static_cast<uint32_t>(std::max(1.0f, std::round(camera.m_aspect * static_cast<float>(resolution))));
    capture.time=ctx.time;capture.frameStamp=ctx.frameStamp;
    const auto owner = (static_cast<uint64_t>(excludedGeneration) << 32) | excludedIndex;
    Execute(capture, {.pass = InstancePass::CAPTURE, .acceptInput = InstancePassPlan::OutsideCaptureOwner,
                      .excludedOwner = owner, .excludedIndices = excludedIndices});
}
void SubmitInstanceShadows(RenderPassContext& ctx,const math::Frustum& frustum,ResourceHandle<ConstantBufferTag> frame)
{
    Execute(ctx, InstancePassPlan::Shadow(frustum, frame));
}
} // namespace fbzz::renderer
