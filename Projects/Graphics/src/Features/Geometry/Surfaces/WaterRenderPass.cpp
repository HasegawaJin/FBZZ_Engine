/// @file    WaterRenderPass.cpp
/// @brief   抽出済みの水面を HDR へ描くフォワード透過パス (WaterRenderPass)。屈折用コピー・描画順・本描画・波頭のしぶきを順に行う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterDrawResources.hpp"
#include "WaterMediumViewState.hpp"
#include "WaterPatchDraw.hpp"
#include "WaterSceneCapture.hpp"
#include "../GeometryPipelineRequests.hpp"
#include "../../../RHI/Commands/GpuCullDrawQueue.hpp"
#include <Graphics/Features/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Features/Geometry/ForwardShadingBindings.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/WaterConstantsCB.hpp>
#include <Graphics/Frame/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <vector>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
namespace fbzz::renderer {
namespace {
/// @brief 描画するビュー内の水面のうち、少なくとも 1 つが視錐台に入るか。
/// @param[in] ctx 描画パスの文脈。カメラ・錐台カリング設定・無効化した水域を読む。
/// @param[in] scene このパスが固定した水面入力。
/// @note カリング錐台はジッター無しのまま。半ピクセルのために可視判定を揺らす意味がない。
bool IsAnyWaterVisibleInView(RenderViewInputs& ctx, const RenderInputs& scene)
{
    // 視錐台を作る。ジッター (TAA の微小なずれ) は付けない。半ピクセルのために、可視判定を揺らす意味がないため。
    // このビューで、水面が 1 つでも視錐台に入っているかを返す。1 つも見えないなら、水面のパス全体を省ける。
    const math::Frustum frustum = math::Frustum::FromViewProjection(ctx.camera.GetGpuViewProjection());
    for (const auto& input : scene.View().water) {
        if (WaterMediumViewState(ctx).IsOwnerDisabled(input.medium.stableOwnerKey)) {
            continue;
        }
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        auto low = input.aabbMin, high = input.aabbMax;
        math::Vector2 outerMin, outerMax;
        // 遠方の海がある水面は、描く範囲が水平線の向こうまで広がるので、その範囲の箱で判定する。
        if (ResolveWaterHorizonRectangle(input, ctx.camera, outerMin, outerMax)) {
            low.x = outerMin.x;
            low.z = outerMin.y;
            high.x = outerMax.x;
            high.z = outerMax.y;
        }
        if (!ctx.frustumCullingEnabled
            || WaterPatchVisitor::IsAabbVisible(frustum, input.constants.worldMatrix, low, high, input.margin)) {
            return true;
        }
    }
    return false;
}

/// @brief 水面入力を描く順序。海に接続した川と、川の接続を受ける海を先に合成する。
/// @note 公開済みの水中媒質の順序と番号は変えず、描画の順序だけを入れ替える。
class WaterForwardDrawOrder {
public:
    /// @param[in] water 描く水面入力の並び。
    explicit WaterForwardDrawOrder(const std::vector<RenderWaterInput>& water)
        : m_receivingOceanIndex(static_cast<uint32_t>(water.size()))
        , m_inputCount(static_cast<uint32_t>(water.size()))
    {
        // 水面の一覧から、描画順を決める。水平線で受け取る側 (接続のある海) を先頭にする並びと、川の接続を受ける海を先頭にする並びを、必要なときだけ用意する。
        if (std::any_of(water.begin(), water.end(), [](const RenderWaterInput& entry) {
                return entry.horizonReceiverKey != 0;
            })) {
            m_connectedDrawOrder.reserve(water.size());
            for (uint32_t i = 0; i < water.size(); ++i) {
                if (water[i].farOceanEnabled) {
                    m_connectedDrawOrder.push_back(i);
                }
            }
            for (uint32_t i = 0; i < water.size(); ++i) {
                if (!water[i].farOceanEnabled) {
                    m_connectedDrawOrder.push_back(i);
                }
            }
        }
        if (std::any_of(water.begin(), water.end(), [](const RenderWaterInput& entry) {
                return entry.constants.riverHorizonCaps[0].z > 0.0f || entry.constants.riverHorizonCaps[1].z > 0.0f;
            })) {
            const auto ocean = std::find_if(water.begin(), water.end(),
                [](const RenderWaterInput& entry) { return entry.farOceanEnabled; });
            m_receivingOceanIndex = static_cast<uint32_t>(ocean - water.begin());
        }
    }

    /// @brief drawIndex 番目に描く水面入力の番号。
    [[nodiscard]] uint32_t InputIndexAt(uint32_t drawIndex) const
    {
        // 川の接続を受ける海を先に合成する。公開済みの水中の媒質の順序と番号は変えない。
        if (!m_connectedDrawOrder.empty()) {
            return m_connectedDrawOrder[drawIndex];
        }
        if (m_receivingOceanIndex < m_inputCount) {
            if (drawIndex == 0) {
                return m_receivingOceanIndex;
            }
            if (drawIndex <= m_receivingOceanIndex) {
                return drawIndex - 1;
            }
        }
        return drawIndex;
    }

    /// @brief 川の接続を受ける海の入力番号。無ければ水面入力数。
    [[nodiscard]] uint32_t ReceivingOceanIndex() const { return m_receivingOceanIndex; }

private:
    std::vector<uint32_t> m_connectedDrawOrder; ///< 海に接続した水面を先にした描画順。接続が無ければ空。
    uint32_t m_receivingOceanIndex = 0; ///< 川の接続を受ける海の入力番号。無ければ水面入力数。
    uint32_t m_inputCount = 0; ///< 水面入力数。
};

/// @brief 波頭のしぶき (WaterCrestSpray) を、水面の深度がすべて書かれたあとに owner ごとに描く。
/// @param[in,out] ctx 描画パスの文脈。
/// @param[in] scene このパスが固定した水面入力。
/// @param[in] handles 水面描画資源。
/// @param[in] owners しぶきを描く水面入力の番号。
/// @param[in] mediumBodyByWater 水面入力の番号から水中アトラスの水域番号への対応。無ければ 0xFFFFFFFF。
/// @param[in] lightCB ライト定数バッファ。
/// @param[in] mediumAtlasTexture 水中アトラスのテクスチャ。
/// @note すべての水面が深度を書いてから、透過のしぶきが深度を試験する。
/// @note 手続き的なインスタンス格子は WaterCrestSpray.hlsl と一致させる。
void DrawWaterCrestSpray(RenderViewInputs& ctx, RenderPassOutputs& out, const RenderInputs& scene, const WaterDrawResources& handles,
    const std::vector<uint32_t>& owners, const std::vector<uint32_t>& mediumBodyByWater,
    ResourceHandle<ConstantBufferTag> lightCB, ResourceHandle<TextureTag> mediumAtlasTexture)
{
    // しぶきは、1 つの水面につき、21 × 21 の格子状に並んだインスタンスとして描く。格子の幅は、WaterCrestSpray.hlsl の手続き的な配置と一致させる。
    // 波頭のしぶき (波の先端が砕けて飛ぶ水滴) を描く。すべての水面が深度を書いた後に描く。半透明のしぶきが、書き終わった深度に対して正しく隠れるようにするため。
    constexpr uint32_t CREST_SPRAY_GRID_WIDTH = 21;
    ResourceManager& resources = ctx.resources;
    for (const uint32_t inputIndex : owners) {
        const auto& input = scene.View().water[inputIndex];
        const bool hasExclusions = !input.medium.exclusions.empty();
        auto constants = input.constants;
        // 水面の定数を書き換えて、しぶき用の設定にする。切り取り領域を持つ水面は、水域の番号を渡す。
        constants.farOceanParams = {1.0f, 0.0f, input.farOceanRippleFadeDistance,
            hasExclusions ? static_cast<float>(mediumBodyByWater[inputIndex] + 1u) : 0.0f};
        resources.Update(handles.waterCB, &constants, sizeof(constants));
        DrawCall call;
        call.shader = handles.crestSprayShader;
        call.pipelineState = handles.crestSprayPSO;
        // 描画コールを組み立てる。頂点は 3 つで、インスタンスの数が格子の数。頂点シェーダー側で位置を作るので、頂点バッファは持たない。
        call.vertexCount = 3;
        call.instanceCount = CREST_SPRAY_GRID_WIDTH * CREST_SPRAY_GRID_WIDTH;
        call.layer = RenderLayer::TRANSPARENT_LAYER;
        call.constantBuffers[cb::CAMERA] = handles.cameraCB;
        call.constantBuffers[cb::WATER] = handles.waterCB;
        call.constantBuffers[cb::LIGHT] = lightCB;
        call.textures[srv::WATER_FOAM] = input.foam;
        if (hasExclusions) {
            call.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = ctx.handles.waterMediumTable;
            call.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlasTexture;
        }
        SubmitCounted(ctx, out, call);
    }
}
}

/// @name IRenderPass

std::string_view WaterRenderPass::Name() const
{
    // パスの名前を返す。
    return "WaterForward";
}

void WaterRenderPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // このパスが読む資源と書く資源を、フレームの描画の組み立て (レンダーグラフ) へ宣言する。HDR を読み書きし、影・ライトクッキーを読む。申告しないと、影やクッキーを作るパスより先に実行されてしまう。
    // 屈折用の色・深度の複製は、このパスの中で作って使い切るので、他のパスには見えない。描き込み先の自動設定 (SetAutoTarget) は使わず、Execute の中で自分で切り替える。
    // 平行光の影 (t9) に加え、BindForwardShadingResources が Spot/Point の影 (t28) と
    // Cookie (t31) を束縛する。申告しないと Shadow / LightCookie より先に走ってよいことになる。
    //
    // 屈折用のシーンカラー / 深度のコピーはこのパスの中で作って読み切る作業用で、
    // 他のパスからは見えない。元の HDR は下の ReadWrite で押さえてある。
    // SetAutoTarget は呼ばない。屈折用のコピーを作る間に束縛を 3 回切り替えるので、
    // 描き先は Execute の中で自分で張る。
    builder.ReadWrite(resname::HDR).Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}
void WaterRenderPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 水面の描画で使う PSO を要求する。標準の水面シェーダー、材質が指定した外観のシェーダー (水面の頂点の取り決めを満たす物だけ)、波頭のしぶき、屈折用の複製の描画が対象。
    if (!ctx.renderInputs || ctx.renderInputs->View().water.empty()) {
        return;
    }
    auto& resources = ctx.resources;
    const auto& handles = GetWaterDrawResources(resources);
    const auto hdr = ctx.resourceRegistry.Target(resname::HDR);
    // ワイヤーフレーム表示かどうかで、PSO を切り替える。
    const auto surfaceState = ctx.settings.IsWireframe() ? handles.wireframePSO : handles.waterPSO;
    WaterDrawResources::RequestSurfacePipeline(sink, ctx, handles.waterShader, surfaceState, hdr);
    for (const auto& input : ctx.renderInputs->View().water) {
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0 || !input.shader.IsValid()) {
            continue;
        }
        // 外観のシェーダーは、水面の頂点契約を満たすものだけが使われる。満たさなければ標準の水面シェーダーへ戻る。
        if (resources.Shaders().GetCapabilities(input.shader).SupportsWaterGeometry()) {
            WaterDrawResources::RequestSurfacePipeline(sink, ctx, input.shader, surfaceState, hdr);
        }
    }
    if (!ctx.settings.IsWireframe() && hdr.IsValid()) {
        RequestDrawPipeline(sink, handles.crestSprayShader, handles.crestSprayPSO, hdr);
    }
    // 屈折用のシーン色・深度のコピー先は、ビューが持つ作業 RT として Execute の中で初めて作られる。
    RequestDrawPipelineWithLayout(sink, handles.copyColorShader, ctx.handles.postprocPSO,
        PipelineTargetLayout::FromDesc(RenderTargetDesc{}));
    RequestDrawPipelineWithLayout(sink, handles.depthCopyShader, ctx.handles.defaultPSO,
        PipelineTargetLayout::FromDesc(CameraDepthTargetDesc(0)));
}

void WaterRenderPass::Execute(PassResources&, RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 資源のコールバックが描画データを差し替えても、この関数が使う水面の参照が無効にならないよう、先に持ち主を手元で握っておく。
    // 水面ごとに、波・泡・さざ波・影・IBL・水中の媒質などを結び付けて、パッチ (区画) ごとに提出する。最後に、波頭のしぶきを描く。
    const auto sceneOwner = ctx.renderInputs;
    renderer::IRenderContext& renderer = ctx.commands;
    renderer::ResourceManager& resources = ctx.resources;
    const renderer::RenderSettings* settings = &ctx.settings;
    const auto lightCB = ctx.handles.lightCB;
    const auto shadowDepthTexture = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
    const auto shadowCB = ctx.handles.shadowCB;
    auto& handles = GetWaterDrawResources(resources);

    // 描画用の行列だけ TAA ジッターを乗せる。乗せないと水面だけ AA が効かず、
    // b0 経由で描く不透明物とサブピクセルずれた深度になって TAA の再投影が濁る。
    // カメラの定数を、TAA のジッター付きで書く。付けないと、水面だけアンチエイリアスが効かず、不透明物とサブピクセルでずれた深度になって、TAA の再投影が濁る。
    handles.UpdateCamera(ctx);

    if (!sceneOwner) {
        return;
    }
    // 見える水面が無ければ、背後の景色の複製も含め、何もしないで終わる。
    if (!IsAnyWaterVisibleInView(ctx, *sceneOwner)) {
        return;
    }
    // 水面の背後の景色 (色と深度) を、専用のテクスチャへ複製する。
    WaterSceneCapture sceneCapture;
    if (!sceneCapture.Capture(ctx, handles)) {
        return;
    }
    const auto sceneColor = sceneCapture.Color();
    const auto sceneDepth = sceneCapture.Depth();
    const WaterMediumBindings mediumBindings = WaterMediumBindings::Resolve(ctx);
    const bool mediumBindingsReady = mediumBindings.ready;
    const auto mediumAtlasTexture = mediumBindings.atlasTexture;
    // 水面の番号から、水中の媒質のアトラスの水域の番号への対応表を作る。対応が無い水面は 0xFFFFFFFF にする。
    std::vector<uint32_t> mediumBodyByWater(sceneOwner->View().water.size(), 0xFFFFFFFFu);
    if (mediumBindingsReady) {
        for (uint32_t bodyIndex = 0u; bodyIndex < ctx.handles.waterMediumBodies.size(); ++bodyIndex) {
            const uint32_t inputIndex = ctx.handles.waterMediumBodies[bodyIndex].waterInputIndex;
            if (inputIndex < mediumBodyByWater.size()) {
                mediumBodyByWater[inputIndex] = bodyIndex;
            }
        }
    }

    renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);

    // しぶきの GameObject は WaterSystem (UpdateWaterSplashes) が作って消す。描画中にシーンを書き換えると、後続のパスが持つエミッターがすり替わってしまう。

    // 波紋の輪の寿命は WaterSystem が進める。ここで進めると、シーンビューとゲームビューで 2 回進み、ビューを 2 つ開いた瞬間に波紋が倍速で消えてしまう。

    const bool crestSprayEnabled = !settings->IsWireframe() && handles.crestSprayShader.IsValid()
        && handles.crestSprayPSO.IsValid();
    std::vector<uint32_t> crestSprayOwners;
    // 水面を描く順序を決める。
    const WaterForwardDrawOrder drawOrder(sceneOwner->View().water);
    const uint32_t receivingOceanIndex = drawOrder.ReceivingOceanIndex();
    bool receivingOceanDrawn = false;
    // 水面ごとに描く。無効にされた水域と、現在のビューに属さない水面は飛ばす。
    for (uint32_t drawIndex = 0u; drawIndex < sceneOwner->View().water.size(); ++drawIndex) {
        const uint32_t inputIndex = drawOrder.InputIndexAt(drawIndex);
        const auto& input = sceneOwner->View().water[inputIndex];
        if (WaterMediumViewState(ctx).IsOwnerDisabled(input.medium.stableOwnerKey)) {
            continue;
        }
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        // 水面ごとの効果の設定と、水域ごとの外観の設定 (最大 32 件) を、定数バッファへ書く。
        resources.Update(handles.effectCB, &input.effects, sizeof(input.effects));
        if (!input.zoneMaterials.empty()) {
            std::array<WaterMaterialBlendTarget, 32> profiles{};
            std::copy(input.zoneMaterials.begin(), input.zoneMaterials.end(), profiles.begin());
            resources.Update(handles.zoneAppearanceCB, profiles.data(), sizeof(profiles));
        }
        const auto depthTex = sceneDepth;
        const auto colorTex = sceneColor.IsValid() ? sceneColor : handles.black;
        const auto rippleTex = input.ripple.IsValid() ? input.ripple : handles.neutralRipple;
        // 使うシェーダーを決める。材質が指定した外観のシェーダーが、水面の頂点の取り決めを満たさないときは、標準の水面シェーダーに戻す。
        const auto requestedShader = input.shader.IsValid() ? input.shader : handles.waterShader;
        const bool acceptsAppearance = resources.Shaders().GetCapabilities(requestedShader).SupportsWaterGeometry();
        // CPU の水面の問い合わせ・選択・媒質の形は、プロジェクト独自の頂点処理には追従できない。そのため、取り決めを満たさないシェーダーは使わない。
        const auto activeShader = acceptsAppearance ? requestedShader : handles.waterShader;
        if (!acceptsAppearance && input.shader.IsValid()) {
            const uint64_t key = (static_cast<uint64_t>(requestedShader.gen) << 32) | requestedShader.id;
            if (handles.rejectedGeometryWarnings.insert(key).second) {
                const auto* shader = resources.Get(requestedShader);
                FBZZ_LOG_WARN("Water shader '%s' requires water_surface_v1 + water_v1; using shared Water geometry and legacy appearance. Custom vertex displacement is not synchronized with CPU surface queries.",
                    shader ? shader->GetPath().c_str() : "<unavailable>");
            }
        }
        const bool standardWaterShader = acceptsAppearance
            || resources.Shaders().GetCapabilities(handles.waterShader).SupportsWaterGeometry();
        const uint32_t bodyIndex = mediumBodyByWater[inputIndex];
        const bool hasExclusions = !input.medium.exclusions.empty();
        const auto linkedRivers = mediumBindingsReady ? WaterMediumViewState(ctx).ResolveHorizonRiverMedia(input, *sceneOwner) : math::Vector4{};
        // この水面で、水中の媒質 (表とアトラス) をシェーダーへ渡すかを決める。切り取り領域があるとき、遠方の海とつながるとき、遠方の海の光学の設定があるときに渡す。
        const bool bindOwnerMedium = mediumBindingsReady && bodyIndex != 0xFFFFFFFFu
            && (hasExclusions || input.horizonReceiverKey != 0
                || (input.farOceanEnabled && input.constants.opticalParams.x > 0.5f));
        if (hasExclusions && !bindOwnerMedium) {
            continue;
        }
        // 波頭のしぶきを描く対象か。遠方の海があり、波の泡・反射・波の方向の数などの条件を満たし、標準の外観を使っているときだけ。
        const bool crestSprayEligible = crestSprayEnabled && input.farOceanEnabled && input.constants.opticalParams.x > 0.5f
            && input.constants.crestFoamParams.z > 0.001f && input.constants.reflectParams.w > 0.1f
            && std::count_if(std::begin(input.constants.waveDir), std::end(input.constants.waveDir),
                [](const math::Vector4& wave) { return wave.w > 0.5f; }) >= 2
            && handles.IsDefaultAppearance(resources, requestedShader);
        bool drewHorizon = false;
        // 水面のパッチごとの描画を受け取り、定数を調整して描画コールを組み立てて提出する。
        VisitWaterPatchDraws(input, ctx, out,
            {.countStatistics = true, .enableInstances = standardWaterShader, .enableGpuGeometry = standardWaterShader,
             .allowStrip = activeShader == handles.waterShader},
            [&](auto vertexBuffer, const WaterRasterIndices& indices, WaterCB cb, auto instanceBuffer, uint32_t instanceCount, const WaterGpuDraw& gpu) {
            if (!receivingOceanDrawn) {
                cb.riverHorizonCaps[0] = {};
                cb.riverHorizonCaps[1] = {};
            }
            if (inputIndex == receivingOceanIndex) {
                receivingOceanDrawn = true;
            }
            drewHorizon |= cb.farOceanParams.x > 0.5f;
            cb.horizonLinkedRiverMedia = bindOwnerMedium ? linkedRivers : math::Vector4{};
            if (!ctx.handles.iblPrefilter.IsValid()) {
                cb.reflectParams.x = 0.0f;
            }
            // 水域の番号の符号で、シェーダーに切り取りの有無を伝える。負の値は、カメラが居る媒質だけを使い、画素ごとの切り取り判定を行わない。
            cb.farOceanParams.w = bindOwnerMedium
                ? (hasExclusions ? 1.0f : -1.0f) * static_cast<float>(bodyIndex + 1u) : 0.0f;
            resources.Update(handles.waterCB, &cb, sizeof(cb));
            renderer::DrawCall call;
            call.vertexBuffer = vertexBuffer;
            indices.Apply(call);
            call.shader       = activeShader;
            call.pipelineState = settings->IsWireframe() ? handles.wireframePSO : handles.waterPSO;
            call.instanceBuffer = instanceBuffer;
            call.instanceCount = instanceCount;
            call.layer        = renderer::RenderLayer::TRANSPARENT_LAYER;
            call.constantBuffers[cb::CAMERA] = handles.cameraCB;
            call.constantBuffers[cb::WATER] = handles.waterCB;
            call.constantBuffers[cb::MATERIAL] = acceptsAppearance && input.appearanceParameters.IsValid()
                ? input.appearanceParameters : handles.effectCB;
            call.constantBuffers[cb::LIGHT] = lightCB;
            call.constantBuffers[cb::SHADOW] = shadowCB;
            call.constantBuffers[cb::ADVANCED_GRAPHICS] = ctx.handles.advancedGraphicsCB;
            if (!input.zoneMaterials.empty()) {
                call.constantBuffers[cb::WATER_ZONE_APPEARANCE] = handles.zoneAppearanceCB;
            }
            BindForwardShadingResources(call, ctx);
            if (bindOwnerMedium) {
                call.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = ctx.handles.waterMediumTable;
                call.textures[srv::WATER_MEDIUM_ATLAS] = mediumAtlasTexture;
            }
            // 旧式のシェーダーは、テクスチャのスロット t0・t1・t2・t7 を使うことがある。外観のテクスチャを、そのスロットへ渡す。プロジェクトの 8 スロットはすべて bindless の番号でも使える。
            if (acceptsAppearance) {
                for (const uint32_t slot : {srv::ALBEDO, srv::NORMAL, srv::METALLIC_ROUGH, srv::DEPTH}) {
                    call.textures[slot] = input.appearanceTextures[slot];
                }
            }
            call.textures[srv::WATER_FOAM]  = input.foam;
            // さざ波タイル (全水面で共有)
            call.textures[srv::WATER_DETAIL_NOISE]  = input.detailNoise;
            call.textures[srv::WATER_SCENE_DEPTH]  = depthTex;
            call.textures[srv::WATER_SCENE_COLOR]  = colorTex;
            call.textures[srv::WATER_RIPPLE]  = rippleTex;
            call.textures[srv::WATER_SHADOW]  = shadowDepthTexture;
            // TEX_IBL_PREFILTER: 空反射
            call.textures[srv::IBL_PREFILTER] = ctx.handles.iblPrefilter;
            // 速度場 (水の流れを焼き込んだ 3D テクスチャ) のアトラスは、場が 1 枚も無くても必ず結び付ける。DX12 の空のディスクリプターは 2D テクスチャとして扱われるので、3D のスロットを空にすると次元が食い違うため。
            call.textures[srv::VELOCITY_FIELD] = input.velocityField;
            // GPU が視錐台カリングした結果があれば、間接描画で描く。結果が使えないときの代わりの描画コール (fallback) も渡す。無ければ通常の描画コールを提出し、束ねた数を統計に記録する。
            if (gpu.indirect.indirectArguments.IsValid()) {
                const auto fallback = call;
                call.indirectArguments = gpu.indirect.indirectArguments;
                call.indirectArgumentOffset = gpu.indirect.indirectArgumentOffset;
                call.indirectCommandCount = gpu.indirect.candidateCount;
                call.indirectInstanceOffset = true;
                // 共有の定数・コンピュート・描画の順序を、ほかの透明な水面のグループとの間でも保つ。
                gpu_cull_detail::SubmitCullDraw(renderer, resources, gpu.compute, call, fallback);
                ++out.statsDrawCalls;
                out.statsVertexCount += DrawCallVertexCount(call);
                out.statsTriangleCount += static_cast<int>(static_cast<uint64_t>(indices.count / 3u) * gpu.visibleInstancesForStatistics);
            } else {
                SubmitCounted(ctx, out, call);
                if (instanceCount > 1u) {
                    ++out.statsInstancedBatches;
                    out.statsInstancedDrawsSaved += static_cast<int>(instanceCount) - 1;
                }
            }
        });
        if (crestSprayEligible && drewHorizon) {
            crestSprayOwners.push_back(inputIndex);
        }
    }

    // 最後に、波頭のしぶきを描く。
    DrawWaterCrestSpray(ctx, out, *sceneOwner, handles, crestSprayOwners, mediumBodyByWater, lightCB, mediumAtlasTexture);
}

}
