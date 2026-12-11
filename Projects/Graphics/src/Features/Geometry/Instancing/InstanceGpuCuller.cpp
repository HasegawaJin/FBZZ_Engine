/// @file    InstanceGpuCuller.cpp
/// @brief   配置物の GPU カリングの実装。可視 ID・間接描画引数・ビュー入力のバッファと Dispatch を用意する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceGpuCuller.hpp"
#include "InstanceInputRules.hpp"
#include "InstanceVisibility.hpp"
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Visibility/GpuGeometrySelection.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <algorithm>
#include <array>
#include <cstdint>

namespace fbzz::renderer::instancing {
VegetationCandidates InstanceGpuCuller::PrepareVegetationDispatch(const InstanceSource& source,const InstanceView& view,
    std::span<const math::Frustum> frusta,std::vector<uint32_t>& parameters,const OcclusionCuller* occlusion)
{
    // 植生の区画ごとに、GPU のカリング (見える配置の選別) へ渡す起動パラメーターを作る関数。区画が視錐台・距離・遮蔽で外れたら、起動させずに統計だけを数える。
    // 見える区画は、64 個 (INSTANCE_GROUP_SIZE) ずつの組 (最初の番号、個数、区画内の順位) に分けて parameters へ足す。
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

void InstanceGpuCuller::BindShadowHiZ(InstanceView& view,const InstanceShadowView& light,ComputeCall& compute)
{
    // 影のカリングで使う Hi-Z (深度の階層。奥の物体が隠れているかの判定用) を、コンピュート呼び出しへ束縛する関数。Hi-Z が無ければ何もしない。
    if (!light.hierarchy.depths.IsValid()) {
        return;
    }
    view.terrainViewProjection=light.viewProjection;
    view.terrainDepth[0]=light.hierarchy.width;
    view.terrainDepth[1]=light.hierarchy.height;
    view.shadowViewport={light.viewportX,light.viewportY,light.viewportSize,light.hierarchy.reversedZ ? 1u : 0u};
    compute.srvBuffers[TERRAIN_HIZ_SLOT]=light.hierarchy.depths;
}
bool InstanceGpuCuller::CanPrepare(const RenderInstanceInput& input,const InstanceSource& source,uint32_t slotCount) const
{
    // GPU カリングを使ってよい条件を調べる関数。設定が有効で、GPU が間接描画 (GPU が決めた個数で描く命令) に対応し、必要なバッファーとシェーダーがあり、配置数が下限以上で、全部品が標準の材質であること。
    if (!m_ctx.settings.geometry.bulkInstanceGpuCulling || !m_ctx.settings.geometry.gpuInstancing || !m_ctx.info.SupportsIndirectDraw()
        || !m_ctx.resources.Get(source.gpu) || slotCount<MIN_GPU_PLACEMENTS || !m_ctx.resources.Get(m_cache.shaders[INSTANCE_CULL_SHADER])) {
        return false;
    }
    // 配置が少ないセットは、CPU で可視の ID を選ぶ方が速いという計測結果 (Native Profiler での測定) があるので、描画モードが CPU か GPU_INSTANCE_INDIRECT のときは、32768 個未満で GPU カリングを使わない。それ以外のモード (GPU_INDIRECT・メッシュシェーダーなど) では、下限を超えていれば使える。
    if ((m_ctx.settings.geometry.drawMode==GeometryDrawMode::CPU
        || m_ctx.settings.geometry.drawMode==GeometryDrawMode::GPU_INSTANCE_INDIRECT) && slotCount<32768) {
        return false;
    }
    return std::all_of(input.parts.begin(),input.parts.end(),[](const auto& part) {
        return part.mesh.material.shaderCapabilities.SupportsGBuffer();
    });
}
std::optional<ComputeCall> InstanceGpuCuller::PrepareBuffers(const RenderInstanceInput& input,InstanceSource& source,
    InstanceView& view,std::span<const math::Frustum> frusta,ResourceHandle<ShaderTag> shader,
    const CullExtras& extras)
{
    const auto [candidateCounts, occlusion] = extras;
    // GPU カリング用のバッファー (可視 ID・間接描画の引数・ビュー入力・LOD の表) を用意し、コンピュート呼び出しを組み立てる関数。準備できなければ空を返す。
    const uint32_t viewCount=static_cast<uint32_t>(frusta.size());
    // LOD の表。部品ごとの LOD 番号を並べる。植生の区画を使う場合は、後ろに区画の起動パラメーターを足す。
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
        if (!m_ctx.resources.Get(source.vegetationGpu)) {
            source.vegetationGpu=m_ctx.resources.Buffers().CreateGpuLocalStructured(source.vegetationSlots.data(),
                static_cast<uint32_t>(source.vegetationSlots.size()),sizeof(uint32_t));
        }
        if (!m_ctx.resources.Get(source.vegetationGpu)) {
            return {};
        }
        if (candidateCounts) {
            *candidateCounts=candidates;
        }
        view.vegetation[3]=static_cast<uint32_t>((parameters.size()-input.parts.size())/3);
        view.counts[0]=candidates.active;
    }
    // 1 ビューあたりの可視 ID の数は、配置数 x LOD 数。
    const uint32_t idsPerView=view.counts[0]*view.counts[1];
    // 間接描画の引数の初期値。部品ごとに、描くインデックス数と、可視 ID の読み出し開始位置を持つ。GPU がカリングで、描く個数 (インスタンス数) を書き込む。
    std::vector<GpuGeometryIndexedArguments> initial;
    initial.reserve(input.parts.size()*viewCount);
    for (uint32_t viewIndex=0;viewIndex<viewCount;++viewIndex) {
        const uint32_t firstId=viewIndex*idsPerView;
        for (const auto& part : input.parts) {
            initial.push_back({firstId+part.lod*view.counts[0],part.mesh.Geometry().indexCount,0,0,0,0});
        }
    }
    // バッファーをキャッシュ (プール) から借りる。借りられないものがあれば、準備を中止する。
    const auto ids=m_cache.ids.Acquire(m_ctx.resources,static_cast<size_t>(idsPerView)*viewCount,sizeof(uint32_t));
    const auto args=m_cache.arguments.Acquire(m_ctx.resources,initial.size(),sizeof(GpuGeometryIndexedArguments));
    const auto viewBuffer=m_cache.views.Acquire(m_ctx.resources,viewCount,sizeof(InstanceView));
    const auto partsBuffer=m_cache.partLods.Acquire(m_ctx.resources,parameters.size(),sizeof(uint32_t));
    if (!m_ctx.resources.Get(ids)||!m_ctx.resources.Get(args)||!m_ctx.resources.Get(viewBuffer)||!m_ctx.resources.Get(partsBuffer)) {
        return {};
    }
    // LOD の表と、間接描画の引数の初期値を GPU のバッファーへ書く。
    m_ctx.resources.Update(partsBuffer,parameters.data(),parameters.size()*sizeof(uint32_t));
    m_ctx.resources.Update(args,initial.data(),initial.size()*sizeof(GpuGeometryIndexedArguments));
    // コンピュート呼び出しを組み立てる。入力 (SRV) は、配置の候補・ビュー・LOD の表。出力 (UAV) は、可視 ID と間接描画の引数。
    ComputeCall compute;
    compute.shader=shader;
    compute.srvBuffers[srv::CULL_CANDIDATES]=source.gpu;
    compute.srvBuffers[srv::CULL_VIEW]=viewBuffer;
    compute.srvBuffers[srv::INSTANCE_PART_LODS]=partsBuffer;
    compute.uavBuffers[StructuredUavIndex(uav::CULL_VISIBLE)] = ids;
    compute.uavBuffers[StructuredUavIndex(uav::CULL_ARGUMENTS)] = args;
    // 64 スレッドで 1 グループ。配置数を 64 で割って切り上げた数のグループを起動する。
    compute.dispatchX=(view.counts[0]+63)/64;
    // 植生の区画を使うときは、区画のスロット表を渡し、グループ数を区画のパラメーターの数にする。X 方向の上限を超える分は Y 方向へ折り返す。
    if (view.vegetation[3]!=0) {
        compute.srvBuffers[VEGETATION_SLOTS]=source.vegetationGpu;
        compute.dispatchX=std::min(view.vegetation[3],MAX_DISPATCH_X);
        compute.dispatchY=(view.vegetation[3]+MAX_DISPATCH_X-1)/MAX_DISPATCH_X;
    }
    return compute;
}
bool InstanceGpuCuller::IsHiZCurrent(const HiZSource& hiz) const
{
    // Hi-Z がまだ使えるか (画面サイズが同じ、シーンが同じなど) を調べる。
    const GpuHiZ* hierarchy=hiz.hierarchy;
    return hierarchy && hierarchy->reversedZ && hierarchy->width==m_ctx.width && hierarchy->height==m_ctx.height
        && hierarchy->width!=0 && hierarchy->height!=0 && SupportsTerrainHiZMode(m_ctx)
        && m_ctx.resources.Get(hierarchy->depths) && m_ctx.renderInputs.get()==hiz.scene && IsViewOcclusionCurrent(ViewVisibility{m_ctx});
}
bool InstanceGpuCuller::BindOcclusion(ComputeCall& compute,InstanceView& view,const HiZSource& hiz,bool useHiZ)
{
    // Hi-Z を使う場合は、Hi-Z を作ったビューの行列と大きさをビュー入力へ書き、CPU の遮蔽判定は切る。
    if (useHiZ) {
        view.terrainViewProjection=hiz.viewProjection;
        view.terrainDepth={hiz.hierarchy->width,hiz.hierarchy->height,0,0};
        view.culling.w=0.0f;
        compute.srvBuffers[TERRAIN_HIZ_SLOT]=hiz.hierarchy->depths;
        return true;
    }
    // Hi-Z を使わず、CPU の遮蔽データがないときは、そのまま続ける。
    if (view.culling.w <= 0) {
        return true;
    }
    // CPU の遮蔽データがあるときは、それを GPU へ送って使う。送るバッファーが無ければ作る。
    if (!IsViewOcclusionCurrent(ViewVisibility{m_ctx})) {
        return false;
    }
    if (!m_ctx.resources.Get(m_out.occlusionGpuRows)) {
        std::array<math::Vector4, OcclusionCuller::kGpuRows> rows;
        m_ctx.occlusionCuller->CopyGpuRows(rows);
        m_out.occlusionGpuRows=m_cache.occlusion.Acquire(m_ctx.resources,rows.size(),sizeof(math::Vector4));
        if (!m_ctx.resources.Get(m_out.occlusionGpuRows)) {
            return false;
        }
        m_ctx.resources.Update(m_out.occlusionGpuRows,rows.data(),sizeof(rows));
    }
    compute.srvBuffers[srv::INSTANCE_OCCLUSION]=m_out.occlusionGpuRows;
    return true;
}
std::optional<ComputeCall> InstanceGpuCuller::Prepare(const RenderInstanceInput& input,InstanceSource& source,
    InstanceView view,const math::Frustum& frustum,const HiZSource& hiz,VegetationCandidates& candidateCounts)
{
    // GPU カリングを実行する準備をする入口の関数。バッファーを作り、遮蔽の方法 (Hi-Z か CPU の遮蔽データ) を選んで束縛し、ビュー入力を書き込む。使えなければ空を返し、呼び出し側は CPU で選ぶ。
    if (!CanPrepare(input,source,view.counts[0])) {
        return {};
    }
    const auto* occlusion = view.culling.w > 0 && IsViewOcclusionCurrent(ViewVisibility{m_ctx}) ? m_ctx.occlusionCuller : nullptr;
    auto compute=PrepareBuffers(input,source,view,std::span{&frustum,1},m_cache.shaders[INSTANCE_CULL_SHADER],{&candidateCounts,occlusion});
    if (!compute) {
        return {};
    }
    const bool useHiZ=hiz.hierarchy && HasHiZMaterials(input) && IsHiZCurrent(hiz);
    if (!BindOcclusion(*compute,view,hiz,useHiZ)) {
        return {};
    }
    m_ctx.resources.Update(compute->srvBuffers[srv::CULL_VIEW],&view,sizeof(view));
    // バッファーの確保や更新の途中でコールバックが走り、準備したシーンやビューが無効になることがある。Hi-Z や遮蔽データが、まだ使えるかを、最後にもう一度確かめる。
    if (useHiZ ? !IsHiZCurrent(hiz) : view.culling.w>0 && !IsViewOcclusionCurrent(ViewVisibility{m_ctx})) {
        return {};
    }
    return compute;
}
} // namespace fbzz::renderer::instancing
