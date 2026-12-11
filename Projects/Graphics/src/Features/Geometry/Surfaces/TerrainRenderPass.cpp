/// @file    TerrainRenderPass.cpp
/// @brief   地形の色・GBuffer 描画 (IRenderPass 実装)。影・深度先行・選択マスク・遮蔽用ラスタは別ファイル。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Features/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Features/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Features/Geometry/CullStatsRollback.hpp>
#include <Graphics/Features/Geometry/ForwardShadingBindings.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Constants/TerrainConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/State/IPipelineState.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <optional>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include "TerrainChunkCulling.hpp"
#include "TerrainDrawBinding.hpp"
#include "TerrainGpuResources.hpp"
#include "TerrainGpuSelection.hpp"
#include "TerrainLodSelection.hpp"
#include "TerrainMeshletView.hpp"
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>

namespace fbzz::renderer {

std::string_view TerrainGBufferPass::Name() const
{
    // パスの名前を返す。
    return passname::TERRAIN_GBUFFER;
}

std::string_view TerrainForwardPass::Name() const
{
    // パスの名前を返す。
    return passname::TERRAIN_FORWARD;
}

void TerrainGBufferPass::Setup(PassBuilder& builder) const
{
    // このパスが読む資源と書く資源を、フレームの描画の組み立て (レンダーグラフ) へ宣言する。宣言に基づいて、パスの実行順と資源の状態遷移が決まる。
    // 影と Cookie の束縛は GBuffer / Forward で分岐していない (Run の t13 / t28 / t31)。
    // Deferred でも申告から抜けないのは、依存辺が張られないと
    // «同じ GBuffer を書く DeferredGBuffer が先に走るから» という偶然でしか順序が保たれないため。
    // 影・点光源の影・ライトクッキーを読むと宣言する。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
    // GBuffer へ書けば DeferredLighting/GTAO/SSAO/SSR/ContactShadows に地形が含まれる。
    builder.ReadWrite(resname::GBUFFER).SetAutoTarget(resname::GBUFFER);
}

void TerrainForwardPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // 影・点光源の影・ライトクッキーを読み、HDR へ直接ライティング結果を描くと宣言する。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
    builder.ReadWrite(resname::HDR).SetAutoTarget(resname::HDR);
    if (plan.water.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

namespace {

/// 地形の描画コールに結び付ける、描画全体で共通の資源。
struct TerrainCallBindings {
    ResourceHandle<ShaderTag> shader;           ///< 色用 (Deferred は GBuffer 用) のシェーダー。
    ResourceHandle<PipelineStateTag> pipeline;  ///< 通常またはワイヤーフレームの PSO。
    ResourceHandle<ConstantBufferTag> cameraCB;         ///< カメラの定数バッファ。
    ResourceHandle<ConstantBufferTag> objectCB;         ///< 地形オブジェクトの定数バッファ。
    ResourceHandle<TextureTag> shadowDepth;     ///< 影の深度テクスチャ。
};

/// @brief 区画 1 つぶんの色描画コールを組み立てる (メッシュシェーダー・GPU 間接・ストリップの切り替えは呼び出し側)。
renderer::DrawCall MakeTerrainDrawCall(const GeometryDrawParts& parts, TerrainDrawMode mode, const TerrainCallBindings& bindings,
    const auto& input, const auto& chunk, int lod)
{
    renderer::DrawCall call;
    call.vertexBuffer  = chunk.vertexBuffer;
    call.indexBuffer   = chunk.indexBufferLOD[lod];
    call.shader        = bindings.shader;
    call.pipelineState = bindings.pipeline;
    call.indexCount    = chunk.indexCountLOD[lod];
    call.layer         = renderer::RenderLayer::OPAQUE_LAYER;
    call.topology      = renderer::PrimitiveTopology::TRIANGLE_LIST;

    // 定数バッファ (カメラ・オブジェクト・ライト・影・追加の描画設定) と、Forward のときの IBL (空の光を環境として使う照明) のテクスチャを結び付ける。
    call.constantBuffers[cb::CAMERA] = bindings.cameraCB;
    call.constantBuffers[cb::OBJECT] = bindings.objectCB;
    const ViewCore& core = parts.visibility.core;
    call.constantBuffers[cb::LIGHT] = core.Owner<CommonRenderResources>().lightCB;
    call.constantBuffers[cb::SHADOW] = core.Owner<ShadowResources>().shadowCB;
    // b8: 画面空間 AO / 接触影の強度。Forward の地形がこれを読む。
    call.constantBuffers[cb::ADVANCED_GRAPHICS] = parts.view.advancedGraphicsCB;
    BindForwardShadingResources(call, parts);
    if (mode == TerrainDrawMode::Forward) {
        call.textures[srv::IBL_IRRADIANCE] = parts.environment.iblIrradiance;
        call.textures[srv::IBL_PREFILTER] = parts.environment.iblPrefilter;
        call.textures[srv::IBL_BRDF_LUT] = core.Owner<SkyResources>().iblBrdfLut;
    }

    // 地形の質感の混ぜ方 (スプラット: 場所ごとに複数のテクスチャをどれだけ混ぜるか) の情報と、影の深度テクスチャを結び付ける。
    call.textures[srv::TERRAIN_SPLAT_INDICES]  = input.splatIndices;
    call.textures[srv::TERRAIN_SPLAT_WEIGHTS]  = input.splatWeights;
    call.textures[srv::TERRAIN_SHADOW] = bindings.shadowDepth;
    return call;
}

/// @brief 1 つの地形の区画を描くときの、地形ごとに決まる準備の結果。
struct TerrainChunkPass {
    const math::Frustum& frustum; ///< カメラの視錐台。
    TerrainMeshletView& meshView; ///< メッシュシェーダー用の視点 (描画のたびに束縛する)。
    const TerrainCallBindings& bindings; ///< 描画コールに共通で結び付ける資源。
    TerrainDrawMode mode = TerrainDrawMode::GBuffer; ///< GBuffer へ描くか Forward で描くか。
    bool gpu = false; ///< GPU 間接描画で描けるか。
    GpuGeometryDispatch& gpuDispatch; ///< GPU 間接描画の引数。
    ResourceHandle<ShaderTag> gpuShader; ///< GPU 間接描画のシェーダー。
};

// 地形の色描画で使う定数バッファ (カメラ用・オブジェクト用) が無ければ作る。
void EnsureTerrainConstantBuffers(ResourceManager& resources, TerrainRasterResources& terrainRaster)
{
    if (!resources.Get(terrainRaster.terrainCameraCB)) {
        terrainRaster.terrainCameraCB = resources.Buffers().CreateConstant(sizeof(PerFrameCB));
    }
    if (!resources.Get(terrainRaster.terrainObjectCB)) {
        terrainRaster.terrainObjectCB = resources.Buffers().CreateConstant(sizeof(TerrainObjectCB));
    }
}

// 1 つの地形の区画を順に処理する。統計に数え、視錐台の外ならカリング、手前の物に隠れていればカリングし、残った区画の描画コールを組み立てて提出する。
void DrawTerrainChunks(const GeometryDrawParts& parts, RenderPassOutputs& out, const TerrainChunkPass& pass, const auto& input)
{
    const ViewVisibility& visibility = parts.visibility;
    const auto& world = input.constants.worldMatrix;
    size_t patchIndex = 0;
    for (const auto& chunk : input.patches) {
        const size_t currentPatch = patchIndex++;
        // 地形チャンクはそれぞれ独立にカリングされる描画候補なので、
        // メッシュと同じ粒度で統計に数える。
        ++out.statsTotalObjects;
        // カメラの Frustum Culling を切っている間はチャンクも落とさない。
        // メッシュだけ全部出て地形だけ消えると、切り分けの道具として成立しない。
        if (visibility.culling.frustumCullingEnabled &&
            !IsTerrainChunkVisible(pass.frustum, world, chunk.aabbMin, chunk.aabbMax)) {
            ++out.statsFrustumCulled;
            if (!pass.gpu) {
                continue;
            }
        }

        if (IsViewAabbOccluded(visibility, world, chunk.aabbMin, chunk.aabbMax)) {
            ++out.statsOcclusionCulled;
            continue;
        }

        // カメラの距離から LOD を選ぶ。選んだ LOD のインデックスが 0 本 (全セルが穴) の区画は描かない。
        const int lod = terrain_lod_detail::SelectTerrainLOD(input, chunk, visibility.core.GetCamera().m_position);
        // 全セルが穴のチャンクはインデックスが 0 本。
        if (chunk.indexCountLOD[lod] == 0) {
            continue;
        }

        // 描画コールを組み立てる。頂点・インデックス・シェーダー・PSO・定数バッファ・テクスチャを設定する。
        renderer::DrawCall call = MakeTerrainDrawCall(parts, pass.mode, pass.bindings, input, chunk, lod);

        // メッシュシェーダーで描けるなら、その描画を提出する。描けなければ、GPU 間接描画かトライアングルストリップに切り替えて提出する。
        if (pass.meshView.Bind(visibility.core.Resources(), call)) {
            FBZZ_PROFILE_SCOPE("TerrainMeshlet::Submit");
            SubmitCounted(visibility.core, out, call);
        } else {
            if (pass.gpu) {
                BindTerrainGpu(call, input, pass.gpuDispatch, currentPatch, pass.gpuShader);
            }
            else {
                BindTerrainStrip(visibility.geometry, chunk, lod, call);
            }
            SubmitCounted(visibility.core, out, call);
        }
    }
}

/// @brief 地形を 1 つずつ描く。区画ごとに、視錐台と遮蔽でカリングし、LOD を選び、描画コールを組み立てて提出する。
void DrawTerrain(TerrainDrawMode mode, const GeometryPassInputs& in, RenderPassOutputs& out)
{
    // 地形を描く。区画 (チャンク) ごとに、視錐台と遮蔽でカリングし、LOD を選び、描画コールを組み立てて提出する。
    // フレームの描画の中で、不透明な物の描画と同じ時期に実行される。
    // 描き先の束縛は Setup の SetAutoTarget が済ませている。

    // Forward + GBuffer 前段では地形が GBuffer と Forward の 2 回走る。チャンクの統計は Forward 側だけで数える。
    // Forward 描画でも GBuffer の前段で地形が 2 回走る場合がある。統計が 2 倍にならないよう、GBuffer 側の統計は打ち消す。
    const GeometryDrawParts parts = in.Parts();
    const ViewVisibility& visibility = parts.visibility;
    const ViewCore& core = in.core;
    renderer::ResourceManager& resources           = core.Resources();
    const renderer::Camera&    camera              = core.GetCamera();

    std::optional<CullStatsRollback> rollback;
    if (mode == TerrainDrawMode::GBuffer && !core.Layout().isDeferred) {
        rollback.emplace(out);
    }

    auto& terrainRaster = resources.Lifetime().AcquireOwnedSystem<TerrainRasterResources>();
    PrepareTerrainColorPipelines(resources, terrainRaster);
    EnsureTerrainConstantBuffers(resources, terrainRaster);
    // Deferred: GBuffer 書き込みシェーダ。Forward: 自前ライティングシェーダ。
    const TerrainCallBindings bindings{
        mode == TerrainDrawMode::GBuffer ? terrainRaster.terrainGBufferShader : terrainRaster.terrainShader,
        visibility.plan.IsWireframe() ? terrainRaster.terrainWireframePSO : terrainRaster.terrainPSO,
        terrainRaster.terrainCameraCB, terrainRaster.terrainObjectCB,
        resources.RenderTargets().GetDepthTexture(core.Res().Target(resname::SHADOW_MAP))};
    const auto cameraCBH = bindings.cameraCB;
    const auto terrainCBH = bindings.objectCB;
    // TAA ジッターを地形にも乗せる。乗せないと地形だけ AA されないうえ、b0 経由で描く
    // 他の不透明物とサブピクセル単位でずれた深度になり、TAA の再投影が濁る。
    // ジッター (TAA のための微小なずれ) を含む射影行列とビュー射影行列を作る。
    const math::Matrix4 jitteredProj =
        MakeJitteredProjection(camera, core.Layout().taaJitterNdcX, core.Layout().taaJitterNdcY);
    const math::Matrix4 jitteredVP = jitteredProj * camera.GetViewMatrix();

    {
        // 他パスと同じ組み立てを使う。jitteredProj / jitteredVP と同じ式なので値は変わらない。
        // カメラの定数を、他のパスと同じ作り方で書き込む。
        const PerFrameCB camData =
            MakeCameraFrameCB(camera, core.Layout().taaJitterNdcX, core.Layout().taaJitterNdcY);
        resources.Update(cameraCBH, &camData, sizeof(camData));
    }

    // カメラの視錐台を作る。メッシュシェーダー経路で使うシェーダーは、使える状況のときだけ用意する。
    const math::Frustum frustum = math::Frustum::FromViewProjection(jitteredVP);
    if (!core.PassInputs().renderInputs) {
        return;
    }
    const bool terrainMeshlets = TerrainMeshletView::IsSupported(visibility);
    const auto variant = mode == TerrainDrawMode::GBuffer ? TerrainShaderVariant::GBUFFER : TerrainShaderVariant::COLOR;
    const auto meshShader = terrainMeshlets ? TerrainGpuResources::MeshletShader(resources, variant) : ResourceHandle<ShaderTag>{};
    // 地形ごとに、現在のビューのレイヤーに入っているものだけを描く。ワールド行列・法線用の逆転置行列・WVP 行列を、オブジェクトの定数として書き込む。
    for (const auto& input : core.PassInputs().renderInputs->View().terrains) {
        if (input.layer >= 32 || (core.CullingMask() & (1u << input.layer)) == 0) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        auto terrainCBData = input.constants;
        terrainCBData.worldInvTranspose = math::Matrix4::InverseTransposeAffine(world);
        terrainCBData.wvpMatrix = jitteredVP * world;
        resources.Update(terrainCBH, &terrainCBData, sizeof(terrainCBData));
        // メッシュシェーダー用の視点の定数を作る。GPU で LOD を選ぶ描画も、必要ならここで準備する。
        auto meshView = TerrainMeshletView::Make(meshShader, frustum, world, jitteredVP);
        // The depth prepass and CPU proof use the same indexed terrain LOD as the color pass.
        const auto gpuShader = !terrainMeshlets && UsesGpuIndirectTerrain(visibility.culling, visibility.geometry)
            ? TerrainGpuResources::GpuShader(resources, variant) : ResourceHandle<ShaderTag>{};
        GpuGeometryDispatch gpuDispatch;
        const bool gpu = resources.Get(gpuShader)
            && PrepareTerrainGpu(visibility, input, frustum, gpuDispatch);
        const TerrainChunkPass chunkPass{frustum, meshView, bindings, mode, gpu, gpuDispatch, gpuShader};
        DrawTerrainChunks(parts, out, chunkPass, input);
    }
}

} // namespace

void TerrainGBufferPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 地形を GBuffer へ描く。
    DrawTerrain(TerrainDrawMode::GBuffer, in, out);
}

void TerrainForwardPass::Run(PassResources&, const Inputs& in, RenderPassOutputs& out)
{
    // 地形を HDR へ描く。
    DrawTerrain(TerrainDrawMode::Forward, in, out);
}

FBZZ_DEFINE_PASS_WITH(TerrainGBufferPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(TerrainForwardPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
