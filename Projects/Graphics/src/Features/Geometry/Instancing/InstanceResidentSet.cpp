/// @file    InstanceResidentSet.cpp
/// @brief   配置物の常駐データの更新と、GPU 常駐バッファの予算管理・追い出し、描画用 GPU 資源の作成と解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceResidentSet.hpp"
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

namespace fbzz::renderer::instancing {
namespace {
bool SameMatrix(const math::Matrix4& a, const math::Matrix4& b)
{
    // 2 つの行列が、メモリ上でまったく同じかを比べる (誤差を許さない)。行列が変わったかの検出に使う。
    return std::memcmp(&a, &b, sizeof(a)) == 0;
}
bool SameVector(math::Vector3 a, math::Vector3 b)
{
    // 2 つのベクトルが、各成分とも完全に同じかを比べる (誤差を許さない)。
    return a.x == b.x && a.y == b.y && a.z == b.z;
}
constexpr std::array<const char*, INSTANCE_SHADER_COUNT> SHADER_PATHS{"Assets/Shaders/Pipeline/Deferred/GBufferResident.hlsl",
    "Assets/Shaders/Material/Surface/PBRResident.hlsl","Assets/Shaders/Pipeline/Shadow/ShadowResident.hlsl",
    "Assets/Shaders/Pipeline/Shadow/AlphaShadowResident.hlsl","Assets/Shaders/Pipeline/InstanceSelection.hlsl",
    "Assets/Shaders/Motion/VelocityResident.hlsl","Assets/Shaders/Pipeline/InstanceLodCull.cs.hlsl",
    "Assets/Shaders/Pipeline/Shadow/AlphaShadow.hlsl","Assets/Shaders/Pipeline/AlphaSelection.hlsl",
    "Assets/Shaders/Motion/VelocityAlpha.hlsl"}; ///< InstanceShaderSlot の順に並べたシェーダーのパス。
constexpr uint32_t FIRST_SHADER_RETRY_WAIT=60; ///< 読み込みに失敗したシェーダーを、最初に試し直すまでのフレーム数。
constexpr uint32_t LAST_SHADER_RETRY_WAIT=3600; ///< 試し直す間隔の上限 [フレーム]。壊れたソースを変換し直す待ちで、描画を何度も止めない。
constexpr float POSITIVE_INFINITY=std::numeric_limits<float>::infinity();
constexpr double MAX_FLOAT=static_cast<double>((std::numeric_limits<float>::max)());
/// @note AᵀA の最大絶対行和は最大伸長の二乗の上界。float の外向き 1 ULP で集計と格納の丸めを吸収する。
/// @see https://nhigham.com/2021/10/12/what-is-a-matrix-norm/ Higham, spectral-radius bound (1) and the A* A norm bound.
float Stretch(const math::Matrix4& world)
{
    // ワールド行列の左上 3x3 (回転・拡大縮小の部分) が、ベクトルを最大でどれだけ伸ばすかの上限を返す関数。配置の境界球の半径に掛けて、拡大縮小のある配置の外接球を求めるのに使う。
    // 行列の AᵀA の、各行の絶対値の和の最大値の平方根が、最大の伸びの上限になる。計算は double で行い、float へ戻すときは必ず大きい方へ丸める (境界を小さく見積もらないため)。値が有限でなければ無限大を返す。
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
    // 配置物の描画に使うシェーダーと定数バッファーを作る。シェーダーは、G-buffer・Forward・影・選択・速度などの常駐描画用と、GPU カリング用、個別描画用がある。
    LoadMissingShaders(resources);
    // 材質のパラメーター (96 バイト) と、風の時刻の定数バッファー。
    material=resources.Buffers().CreateConstant(96);
    windFrame=resources.Buffers().CreateConstant(sizeof(PostProcCB));
}

void InstanceResources::LoadMissingShaders(ResourceManager& resources)
{
    // 読み込めているものは触らず、無効なハンドルの所だけを読む。読めなかった最後のパスを、警告に使う。
    const char* unavailable=nullptr;
    for (size_t slot=0;slot<shaders.size();++slot) {
        if (!shaders[slot].IsValid()) {
            shaders[slot]=resources.Shaders().Load(SHADER_PATHS[slot]);
        }
        if (!shaders[slot].IsValid()) {
            unavailable=SHADER_PATHS[slot];
        }
    }
    std::erase_if(missingCustomShaders,[&](const auto& entry) {
        auto& shader=customForwardShaders[entry.first];
        shader=resources.Shaders().Load(entry.second);
        return shader.IsValid();
    });
    // 描画数が急に増えた理由をログから分かるようにする。試し直すたびには出さない。
    if (unavailable && shaderRetryWait==0) {
        FBZZ_LOG_WARN("Instance rendering: %s is unavailable; placements are drawn one by one until it loads",unavailable);
    }
    if (unavailable || !missingCustomShaders.empty()) {
        ScheduleShaderRetry(resources);
        return;
    }
    if (shaderRetryWait!=0) {
        FBZZ_LOG_INFO("Instance rendering: all shaders are available again; placements are instanced");
    }
    shaderRetryWait=0;
}

void InstanceResources::RetryMissingShaders(ResourceManager& resources)
{
    if (shaderRetryWait==0) {
        return;
    }
    if (resources.Shaders().Version()==shaderVersion && resources.Lifetime().FrameStamp()<shaderRetryFrame) {
        return;
    }
    LoadMissingShaders(resources);
}

void InstanceResources::ScheduleShaderRetry(const ResourceManager& resources)
{
    shaderRetryWait=shaderRetryWait==0 ? FIRST_SHADER_RETRY_WAIT : std::min(shaderRetryWait*2,LAST_SHADER_RETRY_WAIT);
    shaderRetryFrame=resources.Lifetime().FrameStamp()+shaderRetryWait;
    shaderVersion=resources.Shaders().Version();
}

void InstanceResources::ReleaseResources(ResourceManager& resources)
{
    // 作った GPU のバッファーを解放し、保持している状態 (常駐の配置元・予算の記録・風の時刻など) を初期状態に戻す。世代番号 (generation) を進めて、古いデータを使う側が、無効になったことに気づけるようにする。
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
    missingCustomShaders.clear();
    shaderRetryWait=0;
    shaderRetryFrame=0;
    shaderVersion=0;
    ++generation;
}

void InstanceResources::ReleaseResidentGpu(ResourceManager& resources,InstanceSource& source)
{
    // 配置元 1 つの GPU 常駐バッファーを解放し、使用量の合計から引く。
    const auto buffer=source.gpu;
    source.gpu={};
    residentGpuBytes-=source.gpuBytes;
    source.gpuBytes=0;
    resources.Release(buffer);
}

bool InstanceResources::MakeResidentGpuRoom(ResourceManager& resources,uint64_t requiredBytes,uint64_t frame)
{
    // 常駐バッファーの合計が予算 (256 MiB) を超えないよう、必要なバイト数の空きを作る関数。足りなければ、最近見られていない配置元から順に追い出す。それでも足りなければ false。
    constexpr uint64_t RESIDENT_GPU_BUDGET=256ull*1024*1024;
    if (residentGpuBytes+requiredBytes<=RESIDENT_GPU_BUDGET) {
        return true;
    }

    // 追い出す候補を、このフレームの最初の 1 回だけ作る。このフレームに準備した配置元や、新しく常駐した配置元は、使っている最中なので、候補に入れない。
    if (evictionFrame!=frame) {
        evictionFrame=frame;
        evictionOrder.clear();
        for (auto it=sources.begin();it!=sources.end();++it) {
            if (it->second.gpuBytes!=0 && it->second.preparedFrame!=frame) {
                evictionOrder.push_back(it);
            }
        }
        // 最後に見られたフレームが古いものを、配列の末尾に並べる。末尾から取り出すので、古いものから追い出される。
        std::sort(evictionOrder.begin(),evictionOrder.end(),[](const auto& a,const auto& b) {
            if (a->second.lastSeen!=b->second.lastSeen) {
                return a->second.lastSeen>b->second.lastSeen;
            }
            return a->first>b->first;
        });
    }
    // 古いものから 1 つずつ追い出し、空きができたら終わる。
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
    // 配置物の資源を取り出す入口の関数。フレームごとに 1 回、120 フレーム以上見られていない配置元を捨てて、常駐データの肥大化を防ぐ。
    auto& cache=manager.Lifetime().AcquireOwnedSystem<InstanceResources>();
    const uint64_t frame=manager.Lifetime().FrameStamp();
    if (cache.lastSweepFrame!=frame) {
        cache.lastSweepFrame=frame;
        cache.evictionFrame=UINT64_MAX;
        cache.evictionOrder.clear();
        cache.RetryMissingShaders(manager);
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
    // 入力が、保存している配置元と同じ (同じデータ・同じ版・同じ行列と境界) かを調べる。同じなら、位置データを更新し直さなくてよい。
    return data && data.get()==input.data.get() && data->revision==input.data->revision
        && SameMatrix(world,input.world)
        && SameVector(center,input.localBoundsCenter) && radius==input.localBoundsRadius;
}
void InstanceResources::UpdateWindFrame(ResourceManager& resources, float time)
{
    // 風の時刻の定数 (今の時刻と前フレームの時刻) を GPU へ書く。
    // 風の時刻はフレームごとに 1 度だけ進める。前フレームの時刻は、初回なら今の時刻で代用する。
    if (windStamp != resources.Lifetime().FrameStamp()) {
        previousWindTime = windStamp == UINT64_MAX ? time : windTime;
        windTime = time;
        windStamp = resources.Lifetime().FrameStamp();
    }
    PostProcCB constants{};
    constants.time = windTime;
    constants.customParameters[0] = previousWindTime;
    resources.Update(windFrame,&constants,sizeof(constants));
}

ResourceHandle<ShaderTag> InstanceResources::ForwardShader(ResourceManager& resources, const RenderMaterial& sourceMaterial)
{
    // Forward 描画で使う常駐シェーダーを返す。標準の材質は共通のもの、カスタムシェーダーの材質は、シェーダーのファイル名の拡張子の前に ".Resident" を足した専用のファイルを読み込んで使う。使えなければ空のハンドル。
    if (sourceMaterial.shaderCapabilities.SupportsGBuffer()) {
        return shaders[RESIDENT_FORWARD_SHADER];
    }
    if (!sourceMaterial.shaderCapabilities.SupportsResidentForward()
        || !IsOpaqueBlend(sourceMaterial.capabilities.blend)) {
        return {};
    }
    const auto* source = resources.Get(sourceMaterial.shader);
    if (!source || !source->GetPath().ends_with(".hlsl")) {
        return {};
    }
    const std::array key{sourceMaterial.shader.id, sourceMaterial.shader.gen};
    const auto [entry, inserted] = customForwardShaders.try_emplace(key);
    if (inserted) {
        std::string path = source->GetPath();
        path.insert(path.find_last_of('.'), ".Resident");
        entry->second = resources.Shaders().Load(path);
        // 読めなければ、標準のシェーダーと同じく後で試し直す。それまでは 1 個ずつの描画になる。
        if (!entry->second.IsValid()) {
            missingCustomShaders.emplace(key, std::move(path));
            // すでに予定があれば、そのときにまとめて試す。
            if (shaderRetryWait==0) {
                ScheduleShaderRetry(resources);
            }
        }
    }
    return entry->second;
}

namespace {
/// スロット番号の配列を昇順に並べて、重複を除く。
void SortUnique(std::vector<uint32_t>& slots)
{
    std::sort(slots.begin(),slots.end());
    slots.erase(std::unique(slots.begin(),slots.end()),slots.end());
}

/// 0 から count-1 までの全スロット番号で配列を埋める。全配置を更新するときに使う。
void FillAllSlots(std::vector<uint32_t>& slots,size_t count)
{
    slots.resize(count);
    for (size_t i=0;i<slots.size();++i) {
        slots[i]=static_cast<uint32_t>(i);
    }
}

/// 境界球の半径。有効でない配置は -1 にする。有効な配置は、元のモデルの境界球の半径に、拡大縮小の上限を掛けて求め、丸めで小さくならないよう大きい方へ丸める。
float OutwardBoundsRadius(float localRadius,const math::Matrix4& world,bool active)
{
    if (!active) {
        return -1;
    }
    // float 同士の積も外接境界を縮めないよう double で求め、格納時だけ外向きへ丸める。
    const double exactRadius=static_cast<double>(localRadius)*static_cast<double>(Stretch(world));
    float radius=!std::isfinite(exactRadius) || exactRadius<0 || exactRadius>MAX_FLOAT
        ? POSITIVE_INFINITY : static_cast<float>(exactRadius);
    if (static_cast<double>(radius)<exactRadius) {
        radius=std::nextafter(radius,POSITIVE_INFINITY);
    }
    return radius;
}

/// 有効な配置の境界球を、配置元全体の境界 (最小・最大の角と最大半径) へ足し込む。有限でない境界は finiteBounds を偽にする。
void AccumulateSourceBounds(InstanceSource& source,const math::Vector4& bounds)
{
    if (!std::isfinite(bounds.x) || !std::isfinite(bounds.y) || !std::isfinite(bounds.z) || !std::isfinite(bounds.w) || bounds.w<=0) {
        source.finiteBounds=false;
        return;
    }
    // 部分的な編集は全体の最大半径を大きくするだけで、他の有効な配置を隠すことはない。
    source.maxActiveRadius=std::max(source.maxActiveRadius,bounds.w);
    const math::Vector3 low{bounds.x-bounds.w,bounds.y-bounds.w,bounds.z-bounds.w};
    const math::Vector3 high{bounds.x+bounds.w,bounds.y+bounds.w,bounds.z+bounds.w};
    if (!source.hasBounds) {
        source.boundsMin=low;
        source.boundsMax=high;
        source.hasBounds=true;
        return;
    }
    source.boundsMin={std::min(source.boundsMin.x,low.x),std::min(source.boundsMin.y,low.y),std::min(source.boundsMin.z,low.z)};
    source.boundsMax={std::max(source.boundsMax.x,high.x),std::max(source.boundsMax.y,high.y),std::max(source.boundsMax.z,high.z)};
}

/// 配置 (スロット) 1 つの、ワールド行列・法線用の行列・前フレームの行列・境界球を計算して、行 (rows) に保存する。有効な配置の数と全体の境界、動いた配置の記録も更新する。
void UpdatePlacementRow(InstanceSource& source,const RenderInstanceInput& input,uint32_t slot,size_t previousCount,bool partial)
{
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
    // 配置のワールド行列。配置セットの行列に、配置ごとの位置・回転・拡大縮小を掛ける。
    const auto world=input.world*math::Matrix4::TRS(placement.position,math::Quaternion::FromEuler(placement.eulerRadians),placement.scale);
    // 前のデータと同じ ID の配置なら、前フレームの行列として前のものを使う (速度のため)。新しい配置なら、今の行列を使い、動いていない扱いにする。
    const bool sameId=slot<previousCount && source.data && source.data->placements[slot].id==placement.id;
    const auto old=sameId ? row.world : world;
    row.world=world;
    row.normal=math::Matrix4::InverseTransposeAffine(world);
    row.previousWorld=old;
    const auto center=world*math::Vector4{input.localBoundsCenter,1};
    row.bounds={center.x,center.y,center.z,OutwardBoundsRadius(input.localBoundsRadius,world,placement.active)};
    source.spheres[slot]=row.bounds;
    if (!placement.active) {
        return;
    }
    AccumulateSourceBounds(source,row.bounds);
    // 有効な配置で、行列が前と違えば、動いた配置として記録する。
    if (!SameMatrix(old,world)) {
        source.motionSlots.push_back(slot);
        source.moved=true;
    }
}

/// 入力が変わった配置元の、派生データ (空間分割や植生の区画など) を捨て、更新するスロットを決めて行を作り直す。
/// 部分更新なら編集された配置だけ、そうでなければ全配置を更新する。changed は更新するスロットの昇順の一覧になる。
void RebuildChangedRows(ResourceManager& resources,InstanceSource& source,const RenderInstanceInput& input,
    std::vector<uint32_t>& changed,bool partial)
{
    source.spatialSlots.clear();
    source.spatialNodes.clear();
    source.vegetationSlots.clear();
    source.vegetationCells.clear();
    source.vegetationPrepared=false;
    resources.Release(source.vegetationGpu);
    source.vegetationGpu = {};
    if (partial) {
        changed.insert(changed.end(),input.data->dirtySlots.begin(),input.data->dirtySlots.end());
    }
    else {
        FillAllSlots(changed,input.data->placements.size());
    }
    SortUnique(changed);
    const size_t previousCount=source.rows.size();
    if (!partial) {
        source.activeCount=0;
        source.hasBounds=false;
        source.finiteBounds=true;
        source.maxActiveRadius=0;
    }
    source.rows.resize(input.data->placements.size());
    source.spheres.resize(source.rows.size());
    for (uint32_t slot : changed) {
        UpdatePlacementRow(source,input,slot,previousCount,partial);
    }
    source.world=input.world;
    source.center=input.localBoundsCenter;
    source.radius=input.localBoundsRadius;
    source.data=input.data;
}

/// 連続したスロットを 1 つの範囲にまとめて、GPU のバッファーへ書き込む。転送の回数を減らすため。書き込みに失敗したら、GPU の常駐バッファーを捨てる。
void UploadChangedRows(ResourceManager& resources,RenderPassOutputs& out,InstanceResources& cache,InstanceSource& source,
    const std::vector<uint32_t>& changed)
{
    for (size_t i=0;i<changed.size();) {
        size_t end=i+1;
        while (end<changed.size() && changed[end]==changed[end-1]+1) {
            ++end;
        }
        const size_t bytes=(end-i)*sizeof(ResidentInstanceRecord), offset=changed[i]*sizeof(ResidentInstanceRecord);
        if (!resources.UpdateRegion(source.gpu,source.rows.data()+changed[i],bytes,offset)) {
            cache.ReleaseResidentGpu(resources,source);
            break;
        }
        out.stats.instanceUploadBytes+=bytes;
        i=end;
    }
}
} // namespace

InstanceSource* InstanceResources::PrepareSource(ResourceManager& resources, RenderPassOutputs& out,const RenderInstanceInput& input,
    const SubmitPendingFunction& submitPending)
{
    // 配置元 (1 セットの全配置の位置・境界) を準備し、変わった配置だけ GPU の常駐バッファーへ書き込む関数。1 フレームに同じ配置元を何度も準備しても、1 回しか更新しない。
    const uint64_t frame=resources.Lifetime().FrameStamp();
    auto& source=sources[input.identity];
    source.lastSeen=frame;
    const bool unchanged=source.Matches(input);
    // このフレームですでに準備済みなら、変わっていなければそのまま返す。変わっていたら、先に今までの描画を提出してから、作り直す。
    if (source.preparedFrame==frame) {
        if (unchanged) {
            if (input.vegetationBudget.enabled && !source.vegetationPrepared) {
                source.PrepareVegetationCells();
            }
            return &source;
        }
        // 同じフレームですでに使った分の描画を先に済ませてから、この配置元のデータを置き換える。
        if (!submitPending(source)) {
            return nullptr;
        }
    }
    // 前フレームに動いたスロットは、前フレームの行列 (previousWorld) を今の行列へそろえ、更新が必要なスロットとして加える。速度 (モーションベクター) の計算で、動いていないものを動いたと誤判定しないため。
    std::vector<uint32_t> changed=source.motionSlots;
    source.motionSlots.clear();
    source.moved=false;
    for (uint32_t slot : changed) {
        source.rows[slot].previousWorld=source.rows[slot].world;
    }
    // 部分更新か (編集された配置だけを更新できる状態か)。親の版が一致し、行列と境界が同じ場合は、変わった配置だけを更新し、そうでなければ全配置を更新する。
    const bool partial=source.data && input.data->parentRevision==source.data->revision && source.rows.size()<=input.data->placements.size()
        && SameMatrix(source.world,input.world) && SameVector(source.center,input.localBoundsCenter) && source.radius==input.localBoundsRadius;
    if (!unchanged) {
        RebuildChangedRows(resources,source,input,changed,partial);
    }
    if (input.vegetationBudget.enabled && !source.vegetationPrepared) {
        source.PrepareVegetationCells();
    }
    source.preparedFrame=frame;
    // GPU の常駐バッファーが無い、または要素数が足りなければ、作り直す。要素数は 64 から 2 倍ずつ増やして、配置数以上にする。予算に空きが作れなければ、警告を出して CPU で描く (GPU は使わない)。
    const auto* buffer=resources.Get(source.gpu);
    if (!source.rows.empty() && (!buffer || buffer->GetElementCount()<source.rows.size())) {
        ReleaseResidentGpu(resources,source);
        uint32_t capacity=64;
        while (capacity<source.rows.size()) {
            capacity*=2;
        }
        const uint64_t required=static_cast<uint64_t>(capacity)*sizeof(ResidentInstanceRecord);
        if (MakeResidentGpuRoom(resources,required,frame)) {
            source.gpu=resources.Buffers().CreateRWStructured(nullptr,capacity,sizeof(ResidentInstanceRecord));
            if (const auto* created=resources.Get(source.gpu)) {
                source.gpuBytes=created->GetSize();
                residentGpuBytes+=source.gpuBytes;
            }
        } else {
            FBZZ_LOG_WARN("Instance rendering: resident GPU budget exceeded; using CPU fallback");
        }
        FillAllSlots(changed,source.rows.size());
    }
    // 更新するスロット番号を、昇順に並べて、重複を除く。
    SortUnique(changed);
    if (resources.Get(source.gpu)) {
        UploadChangedRows(resources,out,*this,source,changed);
    }
    return &source;
}
} // namespace fbzz::renderer::instancing

namespace fbzz::renderer {
void ReleaseInstanceSceneResources(ResourceManager& resources, uint64_t sceneGeneration)
{
    auto* cache = resources.Lifetime().TryGetOwnedSystem<instancing::InstanceResources>();
    if (!cache) {
        return;
    }

    // 配置元は世代・実体番号の順に並ぶ。通常配置と最上位ビットを反転したプレビューの範囲だけを辿る。
    constexpr uint64_t PREVIEW_BIT = 1ull << 63;
    for (const uint64_t generation : {sceneGeneration, sceneGeneration ^ PREVIEW_BIT}) {
        auto current = cache->sources.lower_bound({generation, 0});
        if (current == cache->sources.end() || current->first[0] != generation) {
            continue;
        }

        // 追い出し候補は表のイテレータ、準備済みの影は配置元のポインターを持つ。要素を抜く前に失効させる。
        cache->evictionOrder.clear();
        cache->evictionFrame = UINT64_MAX;
        ++cache->generation;
        while (current != cache->sources.end() && current->first[0] == generation) {
            cache->ReleaseResidentGpu(resources, current->second);
            resources.Release(current->second.vegetationGpu);
            current = cache->sources.erase(current);
        }
    }
}
} // namespace fbzz::renderer
