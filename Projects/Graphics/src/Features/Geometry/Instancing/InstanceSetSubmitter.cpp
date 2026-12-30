/// @file    InstanceSetSubmitter.cpp
/// @brief   配置物 1 セットの描画の送信の実装。部品ごとの DrawCall を組み立て、通常・間接・メッシュシェーダーの経路で送る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceSetSubmitter.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include "../RenderScenePassHelpers.hpp"
#include "InstanceLodRules.hpp"
#include "InstanceMaterialRules.hpp"
#include "InstanceVisibility.hpp"
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Visibility/GpuGeometrySelection.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Features/Geometry/MaterialPipelines.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/Geometry/ForwardShadingBindings.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>

namespace fbzz::renderer::instancing {
namespace {
/// @brief 部品の色の倍率を、物体の定数 (PerObjectCB::objectTint) が持つ「1 からの差」へ直す。
math::Vector4 TintOffset(const RenderInstancePart& part)
{
    return {part.tint.x - 1.0f, part.tint.y - 1.0f, part.tint.z - 1.0f, 0.0f};
}
} // namespace

void InstanceSetSubmitter::Submit(const RenderInstanceInput& input,InstanceSource& source,const InstanceView& view,
    const InstanceSetSelection* selection,OcclusionCuller* occlusion) const
{
    // 配置物 1 セットの描画を送る関数。GPU カリングの結果があればそれを使い、無ければ CPU で見える配置を選ぶ。そのあと、部品ごとに描画命令を作って送る。
    const ViewVisibility& visibility = m_parts.visibility;
    const ViewCore& core = visibility.core;
    const InstancePassPlan& plan = m_plan;
    const bool countStatistics = m_countStatistics;
    const auto pass = plan.pass;
    // ワイヤーフレーム表示のときの、板状 (カード) の部品の表示の指定。Forward のパスだけで使い、ライティングなし (Unlit) の表示かで値を変える。
    float cardWireframe = 0.0f;
    if (pass == InstancePass::FORWARD && visibility.plan.IsWireframe()) {
        cardWireframe = visibility.plan.IsUnlit() ? 2.0f : 1.0f;
    }
    const bool gpu=selection!=nullptr;
    // 影のとき、配置元の最も大きい球でも小さすぎて影を落とさないなら、何も描かない。
    const auto sourceMinimumLod=SourceShadowMinimumLod(source,view.forward.w);
    if (sourceMinimumLod==SHADOW_CASTER_CULLED) {
        return;
    }
    // 影の LOD の下限 (transition.w) も VegetationLod と同じ順に効かせ、選ばれることのない LOD の描画を GPU へ積まない。
    const auto firstPossibleLod=std::min(std::max(sourceMinimumLod,static_cast<uint32_t>(view.transition.w)),input.lodCount-1u);
    // GPU カリングの結果は GPU の中にあり、CPU は見える数を知らない。主描画ビューの統計は、CountGpuSelection で数える (Stats を要求しているときだけ CPU で見積もる)。
    std::optional<InstanceCpuSelector::LodCounts> estimated;
    if (gpu && countStatistics) {
        estimated=CountGpuSelection(input,source,view,*selection,occlusion);
    }
    InstanceCpuSelector::VisibleInstances visible;
    std::array<ResourceHandle<StructuredBufferTag>,4> cpuIds{};
    // GPU カリングを使わない場合は、CPU で見える配置を選ぶ。
    if (!gpu) {
        visible = InstanceCpuSelector(m_out,{input,source,view,m_frustum,occlusion,countStatistics}).Select();
    }
    // GPU のインスタンスバッファーがあるなら、LOD ごとの見える配置の番号を、バッファーにして GPU へ書く。シェーダーが、この番号の表で配置を引く。
    if (!gpu && visibility.geometry.gpuInstancing && m_resources.Get(source.gpu)) {
        for (uint32_t lod=0;lod<input.lodCount;++lod) {
            if (!visible[lod].empty()) {
                cpuIds[lod]=m_cache.cpuIds.Acquire(m_resources,visible[lod].size(),sizeof(uint32_t));
                m_resources.Update(cpuIds[lod],visible[lod].data(),visible[lod].size()*sizeof(uint32_t));
            }
        }
    }
    const SetDraw set{input,source,view,selection,visible,estimated,cpuIds,firstPossibleLod,cardWireframe};
    // 部品ごとに描画を送る。
    for (uint32_t partIndex=0;partIndex<input.parts.size();++partIndex) {
        DrawPart(set,partIndex);
    }
}

std::optional<InstanceCpuSelector::LodCounts> InstanceSetSubmitter::CountGpuSelection(const RenderInstanceInput& input,
    InstanceSource& source,const InstanceView& view,const InstanceSetSelection& selection,OcclusionCuller* occlusion) const
{
    // GPU が可視判定したセットの統計を数える関数。GPU の結果 (見えた数) は CPU へ読み戻さない方針なので、CPU は見える数を知らない。
    // Stats を要求していないフレームは、区画でまとめて外した分だけを棄却数に足し、残りを「可視かどうか不明な数」として別に数える。見える物として数えない。
    // @see Docs/design/instanced-mesh.md カリング統計の完全性。
    RenderPassOutputs& out = m_out;
    if (!m_parts.visibility.culling.cullingStatsRequested) {
        const auto& candidates=selection.vegetation;
        out.stats.gpuVisibilityUnknownObjects+=static_cast<int>(candidates.partitioned ? candidates.active : source.activeCount);
        out.stats.frustumCulled+=static_cast<int>(candidates.frustum);
        out.stats.distanceCulled+=static_cast<int>(candidates.distance);
        out.stats.occlusionCulled += static_cast<int>(candidates.occluded);
        return std::nullopt;
    }
    // Stats を要求しているフレームは、描画の CPU 選別と同じ関数で数え直す。視錐台・距離・極小物・CPU 深度の遮蔽で外れた数が棄却数へ入る (区画や境界階層でまとめて外せる分はまとめて数える)。
    // 通常のメッシュの GPU 視錐台判定 (view-culling.md §10) と同じく、棄却数の欄には CPU の見積もりが入る。
    const InstanceCpuSelectorTarget target{input,source,view,m_frustum,occlusion,true,selection.occlusionOnGpuHiZ};
    const auto counts=InstanceCpuSelector(out,target).Count();
    out.stats.gpuVisibilityEstimatedObjects+=static_cast<int>(source.activeCount);
    // Hi-Z の遮蔽は GPU の深度で決まり、CPU では見積もれない。視錐台などを通った数は、隠れているかが未確定のまま残す。
    if (selection.occlusionOnGpuHiZ) {
        out.stats.gpuVisibilityUnknownObjects+=static_cast<int>(counts.placements);
    }
    return counts.drawn;
}

void InstanceSetSubmitter::DrawPart(const SetDraw& set,uint32_t partIndex) const
{
    // 部品 1 つ (1 つのメッシュの 1 つの LOD) の描画命令を組み立てて送る関数。インスタンス描画 (同じメッシュを 1 回の命令で多数描く) ができるなら、GPU 側の配置データを使う。できなければ、配置ごとに 1 回ずつ描く。
    const ViewVisibility& visibility = m_parts.visibility;
    const ViewCore& core = visibility.core;
    const InstancePassPlan& plan = m_plan;
    const auto pass = plan.pass;
    const auto& part=set.input.parts[partIndex];
    if (!ShouldDrawPart(set,part)) {
        return;
    }
    // 基本の描画命令を作る。メッシュの頂点とインデックス、PSO、カメラ・物体・拡張グラフィックス・風の定数、材質のテクスチャを設定する。
    DrawCall draw=MakeBaseDraw(set,part);
    // Forward 系のパスでは、材質専用のシェーダーと、ライト・影・IBL (空の光) の束縛を足す。
    if (plan.UsesForwardShader()) {
        BindForwardInputs(draw,part);
    }
    if (pass==InstancePass::VELOCITY) {
        draw.textures[srv::DEPTH]=m_resources.RenderTargets().GetDepthTexture(core.Res().Target(resname::HDR));
    }
    const bool instanced=BindInstancing(set,part,partIndex,draw);
    if (TrySubmitClusterPart(set,part,partIndex,draw,instanced)) {
        return;
    }
    if (!instanced) {
        SubmitIndividually(set,part,draw);
        return;
    }
    // インスタンス描画を送り、統計を数える。GPU の選別では、描く個数は GPU が決めるので、CountInstancedDraw が数え方を変える。
    if (plan.UsesForwardShader() && !part.mesh.material.shaderCapabilities.SupportsGBuffer()) {
        FBZZ_PROFILE_SCOPE("InstanceDraw::CustomResidentForward");
        core.Commands().Submit(draw,core.Resources());
        CountInstancedDraw(set,part,draw);
        return;
    }
    core.Commands().Submit(draw,core.Resources());
    CountInstancedDraw(set,part,draw);
}

void InstanceSetSubmitter::CountInstancedDraw(const SetDraw& set,const RenderInstancePart& part,const DrawCall& draw) const
{
    // CPU で選んだときは、描く個数 (instanceCount) が見えた配置の数そのものなので、そのまま数える。
    const bool shadow=m_plan.pass==InstancePass::SHADOW;
    if (!set.selection) {
        AccumulateDrawStats(m_out,shadow,draw);
        return;
    }
    // GPU で選んだときは、instanceCount は配置の総数 (GPU が書く個数の上限) なので掛けない。Stats のために CPU で数えた個数があれば、その LOD の個数で数える。
    std::optional<uint32_t> known;
    if (set.estimated) {
        known=(*set.estimated)[part.lod];
    }
    AccumulateGpuSizedDrawStats(m_out,shadow,draw,known);
}

bool InstanceSetSubmitter::ShouldDrawPart(const SetDraw& set,const RenderInstancePart& part) const
{
    // このパスで描かない部品は飛ばす。Forward と G-buffer は不透明のみ。G-buffer は標準の材質のみ。Deferred のときの Forward は、標準でない材質のみ。GPU カリングのときは、影の最小 LOD より細かい LOD は描かない。CPU のときは、見える配置が無い LOD は描かない。
    const auto pass=m_plan.pass;
    const auto& material=part.mesh.material;
    if ((pass == InstancePass::FORWARD || pass == InstancePass::GBUFFER)
        && !IsOpaqueBlend(material.capabilities.blend)) {
        return false;
    }
    const bool standard=material.shaderCapabilities.SupportsGBuffer();
    if (pass==InstancePass::GBUFFER && !standard) {
        return false;
    }
    if (m_plan.UsesForwardShader() && m_parts.visibility.core.Layout().isDeferred && standard) {
        return false;
    }
    // 動いていない配置物では、葉が揺れる部品だけが深度から求まらない動きを持つ。幹などの速度は、読む側が深度から求める。
    if (pass==InstancePass::VELOCITY && !set.source.moved && !LeafAnimated(material)) {
        return false;
    }
    const bool gpu=set.selection!=nullptr;
    if (gpu && part.lod<set.firstPossibleLod) {
        return false;
    }
    if (!gpu && set.visible[part.lod].empty()) {
        return false;
    }
    return true;
}

DrawCall InstanceSetSubmitter::MakeBaseDraw(const SetDraw& set,const RenderInstancePart& part) const
{
    const ViewVisibility& visibility = m_parts.visibility;
    const ViewCore& core = visibility.core;
    InstanceResources& cache = m_cache;
    const auto pass = m_plan.pass;
    const auto& material=part.mesh.material;
    DrawCall draw;
    draw.vertexBuffer=part.mesh.Geometry().vertexBuffer;
    draw.indexBuffer=part.mesh.Geometry().indexBuffer;
    draw.indexCount=part.mesh.Geometry().indexCount;
    draw.vertexCount=part.mesh.Geometry().vertexCount;
    // 配置物は LOD を個体ごとに選び、混ぜる途中の画素の残し方は可視 ID が持つので、objectParams.x は 0。切り抜きと風がない影では
    // ピクセルシェーダーと材質の転送を省き、両面設定と深度バイアスを維持する。
    const bool depthOnly = pass == InstancePass::SHADOW && !UsesAlphaShadow(material);
    if (depthOnly) {
        draw.pipelineState = GetOrCreateOpaqueShadowPSO(m_resources, material.doubleSided,
            material.depthBias, material.depthBiasSlope);
    } else if (pass == InstancePass::SHADOW || pass == InstancePass::CAPTURE) {
        draw.pipelineState = GetOrCreateMaterialPSO(m_resources, BlendMode::OPAQUE_BLEND, material.doubleSided,
            material.depthBias, material.depthBiasSlope, renderer::MaterialFillMode::SOLID);
    } else {
        draw.pipelineState = MaterialPipeline(visibility, material);
    }
    draw.constantBuffers[cb::CAMERA] = m_plan.CameraBuffer(core);
    draw.constantBuffers[cb::OBJECT]=core.Owner<CommonRenderResources>().objectCB;
    draw.constantBuffers[cb::ADVANCED_GRAPHICS]=m_parts.view.advancedGraphicsCB;
    draw.constantBuffers[cb::POSTPROC]=cache.windFrame;
    // インスタンス描画では、位置は配置のバッファーから読むので、物体の定数は単位 (何もしない) にする。ワイヤーフレームの指定と、部品の色の倍率だけを入れる。
    PerObjectCB identity{};
    identity.objectParams.y = set.cardWireframe;
    identity.objectTint = TintOffset(part);
    m_resources.Update(core.Owner<CommonRenderResources>().objectCB,&identity,sizeof(identity));
    if (!depthOnly) {
        for (size_t index = 0; index < material.textures.size(); ++index) {
            draw.textures[index] = material.textures[index];
        }
        m_resources.Update(cache.material, material.gbufferParams.data(), material.gbufferParams.size());
        draw.constantBuffers[cb::MATERIAL] = cache.material;
        draw.constantBuffers[cb::LIGHT] = core.Owner<CommonRenderResources>().lightCB;
    }
    // 常駐データを読んで描くシェーダー。
    draw.shader = cache.shaders[ResidentShaderSlot(pass, material)];
    return draw;
}

void InstanceSetSubmitter::BindForwardInputs(DrawCall& draw,const RenderInstancePart& part) const
{
    // 材質専用のシェーダーと、ライト・影・IBL (空の光) の束縛を足す。標準でない材質で、常駐のシェーダーが用意できなければ、個別描画になるので、一度だけ警告を出す。
    const ViewVisibility& visibility = m_parts.visibility;
    const ViewCore& core = visibility.core;
    InstanceResources& cache = m_cache;
    const auto& material=part.mesh.material;
    const bool standard=material.shaderCapabilities.SupportsGBuffer();
    draw.shader = cache.ForwardShader(m_resources, material);
    if (!standard && !m_resources.Get(draw.shader)
        && cache.warnedCustom.insert({material.shader.id,material.shader.gen}).second) {
        const auto* sourceShader = m_resources.Get(material.shader);
        FBZZ_LOG_WARN("Instance rendering: individual forward draws for %s",
            sourceShader ? sourceShader->GetPath().c_str() : "unavailable shader");
    }
    draw.constantBuffers[cb::MATERIAL]=material.paramsBuffer;
    draw.constantBuffers[cb::LIGHT]=core.Owner<CommonRenderResources>().lightCB;
    draw.constantBuffers[cb::SHADOW]=core.Owner<ShadowResources>().shadowCB;
    if (m_plan.pass == InstancePass::CAPTURE) {
        // 撮影のパスは、通常のメッシュの撮影と同じ束縛 (撮影用の影・メインビューのテクスチャを外す・面撮影の IBL) を使う。
        BindProbeCaptureLightingResources(draw, m_parts);
        return;
    }
    BindForwardShadingResources(draw, m_parts);
    draw.textures[srv::SHADOW] = m_resources.RenderTargets().GetDepthTexture(core.Res().Target(resname::SHADOW_MAP));
    draw.textures[srv::IBL_IRRADIANCE]=m_parts.environment.iblIrradiance;
    draw.textures[srv::IBL_PREFILTER]=m_parts.environment.iblPrefilter;
    draw.textures[srv::IBL_BRDF_LUT]=core.Owner<SkyResources>().iblBrdfLut;
}

bool InstanceSetSubmitter::BindInstancing(const SetDraw& set,const RenderInstancePart& part,uint32_t partIndex,DrawCall& draw) const
{
    const ViewVisibility& visibility = m_parts.visibility;
    const ViewCore& core = visibility.core;
    const auto* selection = set.selection;
    const bool gpu = selection != nullptr;
    // インスタンス描画ができるか。GPU 側の配置のバッファーとシェーダーがそろい、CPU で選んだときは、見える配置の番号のバッファーもあること。
    const bool instanced=m_resources.Get(set.source.gpu) && m_resources.Get(draw.shader)
        && (gpu || m_resources.Get(set.cpuIds[part.lod]));
    // インスタンス描画の設定。配置のバッファーと、見える配置の番号を渡す。GPU カリングのときは、間接描画の引数 (描く個数を GPU が書き込んだバッファー) の位置も指定する。
    if (instanced) {
        draw.instanceBuffer=set.source.gpu;
        draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)]=gpu ? selection->ids : set.cpuIds[part.lod];
        draw.instanceCount=gpu ? set.view.counts[0] : static_cast<uint32_t>(set.visible[part.lod].size());
        if (gpu) {
            draw.indirectArguments=selection->arguments;
            draw.indirectArgumentOffset=(selection->firstArgument+partIndex)*sizeof(GpuGeometryIndexedArguments);
            draw.indirectInstanceOffset=true;
        }
    }
    return instanced;
}

bool InstanceSetSubmitter::TrySubmitClusterPart(const SetDraw& set,const RenderInstancePart& part,uint32_t partIndex,
    const DrawCall& draw,bool instanced) const
{
    const ViewVisibility& visibility = m_parts.visibility;
    const ViewCore& core = visibility.core;
    RenderPassOutputs& out = m_out;
    InstanceResources& cache = m_cache;
    const auto pass = m_plan.pass;
    const auto* shadowView = m_plan.shadowView;
    const auto* selection = set.selection;
    const auto& source = set.source;
    const auto& material=part.mesh.material;
    // クラスター LOD (メッシュを小さな塊に分けて、塊ごとに細かさを選ぶ方式) で描くか。メッシュシェーダーのモード、G-buffer または影のパス、葉が揺れる材質、クラスター LOD のあるメッシュのときだけ。
    const bool clustered = visibility.geometry.drawMode == GeometryDrawMode::MESH_SHADER
        && !visibility.plan.IsWireframe() && core.Info().SupportsMeshShaders() && LeafAnimated(material)
        && part.mesh.Geometry().clusterLod && (pass == InstancePass::GBUFFER || (pass == InstancePass::SHADOW && shadowView));
    // クラスター LOD の描画は、インスタンス描画の場合と、配置が 32 個以下の場合に限る。
    if (!clustered || !(instanced || source.activeCount <= 32u)) {
        return false;
    }
    // 見えるかの判定 (メッシュレットの視錐台・Hi-Z) に使う行列。影なら光源の行列、そうでなければ判定ビューの行列。
    const auto cullViewProjection = pass == InstancePass::SHADOW ? shadowView->viewProjection
        : visibility.culling.cullingView.viewProjection;
    // クラスターの細かさの選択 (見え方) に使うビューの行列と大きさ。影ならライトの行列と影の大きさ、そうでなければ描くカメラのものを使う。
    const auto clusterVp = pass == InstancePass::SHADOW ? cullViewProjection : core.GetCamera().GetGpuViewProjection();
    const MeshletClusterView clusterView{clusterVp,
        pass == InstancePass::SHADOW ? shadowView->viewportSize : core.Layout().width,
        pass == InstancePass::SHADOW ? shadowView->viewportSize : core.Layout().height};
    const auto meshPass = pass == InstancePass::GBUFFER ? MeshletDrawPass::GBUFFER
        : UsesAlphaShadow(material) ? MeshletDrawPass::SHADOW_MASKED : MeshletDrawPass::SHADOW;
    if (instanced) {
        const bool gpu = selection != nullptr;
        const auto argumentIndex = gpu ? selection->firstArgument + partIndex : UINT32_MAX;
        const MeshletClusterInstances instances{source.gpu, draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)], draw.indirectArguments,
            argumentIndex, draw.instanceCount};
        const math::Matrix4 identity = math::Matrix4::Identity();
        const MeshletDrawRequest request{cullViewProjection, identity, meshPass, part.mesh, false, visibility.culling.frustumCullingEnabled,
            false, &clusterView, nullptr, &instances};
        if (!TrySubmitInstancedClusterDraw(core, request, draw)) {
            return false;
        }
        CountInstancedDraw(set, part, draw);
        return true;
    }
    // インスタンス描画が使えない場合は、配置ごとに、物体の定数を書いて、クラスターのメッシュを 1 つずつ描く。クラスターで描けなかったら、通常の描画を送る。
    auto prototype = draw;
    if (pass == InstancePass::GBUFFER) {
        prototype.shader = core.Owner<DeferredResources>().gbufferShader;
    } else {
        prototype.shader = UsesAlphaShadow(material) ? cache.shaders[DRAW_ALPHA_SHADOW_SHADER] : core.Owner<ShadowResources>().shadowShader;
    }
    for (uint32_t visible : set.visible[part.lod]) {
        const uint32_t slot = VisibleInstanceSlot(visible);
        PerObjectCB object{};
        object.world = source.rows[slot].world;
        object.worldInvTranspose = source.rows[slot].normal;
        object.objectParams.x = VisibleInstanceFade(visible);
        object.objectTint = TintOffset(part);
        m_resources.Update(core.Owner<CommonRenderResources>().objectCB, &object, sizeof(object));
        auto meshDraw = prototype;
        const MeshletDrawRequest meshRequest{cullViewProjection, object.world, meshPass, part.mesh, false,
            visibility.culling.frustumCullingEnabled, false, &clusterView};
        if (TryPrepareMeshletDraw(m_resources, core.Info(), core.ResourceOps(), meshRequest, meshDraw)) {
            SubmitMeshletDraw(core, out, meshDraw, meshPass);
        } else if (pass == InstancePass::SHADOW) {
            SubmitCountedShadow(core, out, prototype);
        }
        else {
            SubmitCounted(core, out, prototype);
        }
    }
    return true;
}

void InstanceSetSubmitter::SubmitIndividually(const SetDraw& set,const RenderInstancePart& part,DrawCall& draw) const
{
    const ViewVisibility& visibility = m_parts.visibility;
    const ViewCore& core = visibility.core;
    RenderPassOutputs& out = m_out;
    const auto pass = m_plan.pass;
    const auto& material=part.mesh.material;
    const auto& source = set.source;
    // インスタンシングが使えないときは、同じパスの個別描画用シェーダーを選ぶ。
    switch (pass) {
    case InstancePass::GBUFFER:
        draw.shader = core.Owner<DeferredResources>().gbufferShader;
        break;
    case InstancePass::FORWARD:
    case InstancePass::CAPTURE:
        draw.shader = material.shader;
        break;
    case InstancePass::VELOCITY:
        draw.shader = m_cache.shaders[DRAW_VELOCITY_SHADER];
        break;
    case InstancePass::SHADOW:
        draw.shader = UsesAlphaShadow(material) ? m_cache.shaders[DRAW_ALPHA_SHADOW_SHADER] : core.Owner<ShadowResources>().shadowShader;
        break;
    default:
        draw.shader = m_cache.shaders[DRAW_ALPHA_SELECTION_SHADER];
        break;
    }
    // 見える配置を 1 つずつ、物体の定数 (ワールド行列と、法線用の行列。速度のパスでは前フレームの行列。LOD を混ぜる途中の画素の残し方) を書いて、描く。
    for (uint32_t visible : set.visible[part.lod]) {
        const uint32_t slot = VisibleInstanceSlot(visible);
        PerObjectCB object{};
        object.world = source.rows[slot].world;
        object.worldInvTranspose=pass==InstancePass::VELOCITY ? source.rows[slot].previousWorld : source.rows[slot].normal;
        object.objectParams.x = VisibleInstanceFade(visible);
        object.objectParams.y = set.cardWireframe;
        object.objectTint = TintOffset(part);
        m_resources.Update(core.Owner<CommonRenderResources>().objectCB,&object,sizeof(object));
        if (pass==InstancePass::SHADOW) {
            SubmitCountedShadow(core, out,draw);
        } else {
            SubmitCounted(core, out,draw);
        }
    }
}
} // namespace fbzz::renderer::instancing
