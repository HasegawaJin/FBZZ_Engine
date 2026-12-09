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
bool IsAnyWaterVisibleInView(const RenderViewInputs& ctx, const RenderInputs& scene)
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

/// @brief 水面パス全体で共有する値。水面ごとの描画と、最後のしぶきの描画が読む。
struct WaterPassState {
    const RenderInputs& scene;                          ///< このパスが固定した水面入力。
    ResourceHandle<ConstantBufferTag> lightCB;          ///< ライト定数バッファ。
    ResourceHandle<ConstantBufferTag> shadowCB;         ///< 影の定数バッファ。
    ResourceHandle<TextureTag> shadowDepth;             ///< 平行光の影の深度テクスチャ。
    ResourceHandle<TextureTag> sceneColor;              ///< 水面の背後の景色 (色)。無効なら黒で代用する。
    ResourceHandle<TextureTag> sceneDepth;              ///< 水面の背後の景色 (深度)。
    ResourceHandle<TextureTag> mediumAtlas;             ///< 水中アトラスのテクスチャ。
    std::vector<uint32_t> mediumBodyByWater;            ///< 水面入力の番号から水中アトラスの水域番号への対応。無ければ 0xFFFFFFFF。
    bool mediumReady = false;                           ///< 水中媒質の束縛が使えるか。
    bool crestSprayEnabled = false;                     ///< 波頭のしぶきを描ける設定か。
    uint32_t receivingOceanIndex = 0;                   ///< 川の接続を受ける海の入力番号。
    bool receivingOceanDrawn = false;                   ///< 川の接続を受ける海をすでに描いたか。
};

/// @brief 波頭のしぶき (WaterCrestSpray) を、水面の深度がすべて書かれたあとに owner ごとに描く。
/// @param[in,out] ctx 描画パスの文脈。
/// @param[in] handles 水面描画資源。
/// @param[in] pass 水面パス全体で共有する値。水面入力・水域の対応・ライト・水中アトラスを読む。
/// @param[in] owners しぶきを描く水面入力の番号。
/// @note すべての水面が深度を書いてから、透過のしぶきが深度を試験する。
/// @note 手続き的なインスタンス格子は WaterCrestSpray.hlsl と一致させる。
void DrawWaterCrestSpray(const RenderViewInputs& ctx, RenderPassOutputs& out, const WaterDrawResources& handles,
    const WaterPassState& pass, const std::vector<uint32_t>& owners)
{
    // しぶきは、1 つの水面につき、21 × 21 の格子状に並んだインスタンスとして描く。格子の幅は、WaterCrestSpray.hlsl の手続き的な配置と一致させる。
    // 波頭のしぶき (波の先端が砕けて飛ぶ水滴) を描く。すべての水面が深度を書いた後に描く。半透明のしぶきが、書き終わった深度に対して正しく隠れるようにするため。
    constexpr uint32_t CREST_SPRAY_GRID_WIDTH = 21;
    ResourceManager& resources = ctx.resources;
    for (const uint32_t inputIndex : owners) {
        const auto& input = pass.scene.View().water[inputIndex];
        const bool hasExclusions = !input.medium.exclusions.empty();
        auto constants = input.constants;
        // 水面の定数を書き換えて、しぶき用の設定にする。切り取り領域を持つ水面は、水域の番号を渡す。
        constants.farOceanParams = {1.0f, 0.0f, input.farOceanRippleFadeDistance,
            hasExclusions ? static_cast<float>(pass.mediumBodyByWater[inputIndex] + 1u) : 0.0f};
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
        call.constantBuffers[cb::LIGHT] = pass.lightCB;
        call.textures[srv::WATER_FOAM] = input.foam;
        if (hasExclusions) {
            call.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = ctx.handles.waterMediumTable;
            call.textures[srv::WATER_MEDIUM_ATLAS] = pass.mediumAtlas;
        }
        SubmitCounted(ctx, out, call);
    }
}

/// @brief 水面の番号から、水中の媒質のアトラスの水域の番号への対応表を作る。対応が無い水面は 0xFFFFFFFF にする。
/// @param[in] ctx 描画パスの入力。水中の媒質の水域一覧を読む。
/// @param[in] waterCount 水面入力の数。
/// @param[in] ready 水中媒質の束縛が使えるか。使えなければ全部 0xFFFFFFFF のまま。
std::vector<uint32_t> BuildMediumBodyTable(const RenderViewInputs& ctx, size_t waterCount, bool ready)
{
    std::vector<uint32_t> table(waterCount, 0xFFFFFFFFu);
    if (!ready) {
        return table;
    }
    for (uint32_t bodyIndex = 0u; bodyIndex < ctx.handles.waterMediumBodies.size(); ++bodyIndex) {
        const uint32_t inputIndex = ctx.handles.waterMediumBodies[bodyIndex].waterInputIndex;
        if (inputIndex < table.size()) {
            table[inputIndex] = bodyIndex;
        }
    }
    return table;
}

/// @brief 水面を描く対象か (無効にされた水域・現在のビューに属さない水面は対象外)。
bool IsWaterInputDrawable(const RenderViewInputs& ctx, const RenderWaterInput& input)
{
    if (WaterMediumViewState(ctx).IsOwnerDisabled(input.medium.stableOwnerKey)) {
        return false;
    }
    return input.layer < 32 && (ctx.cullingMask & (1u << input.layer)) != 0;
}

/// @brief 水面ごとの効果の設定と、水域ごとの外観の設定 (最大 32 件) を、定数バッファへ書く。
void UploadWaterInputBuffers(ResourceManager& resources, WaterDrawResources& handles, const RenderWaterInput& input)
{
    resources.Update(handles.effectCB, &input.effects, sizeof(input.effects));
    if (input.zoneMaterials.empty()) {
        return;
    }
    std::array<WaterMaterialBlendTarget, 32> profiles{};
    std::copy(input.zoneMaterials.begin(), input.zoneMaterials.end(), profiles.begin());
    resources.Update(handles.zoneAppearanceCB, profiles.data(), sizeof(profiles));
}

/// @brief 水面が使うシェーダーの選択結果。
struct WaterShaderChoice {
    ResourceHandle<ShaderTag> requested;  ///< 材質が指定した (指定が無ければ標準の) シェーダー。
    ResourceHandle<ShaderTag> active;     ///< 実際に使うシェーダー。
    bool acceptsAppearance = false;       ///< 指定シェーダーが水面の頂点の取り決めを満たすか。
    bool standard = false;                ///< 標準の水面ジオメトリ (インスタンス・GPU 選択) を使えるか。
};

/// @brief 使うシェーダーを決める。材質が指定した外観のシェーダーが、水面の頂点の取り決めを満たさないときは、標準の水面シェーダーに戻して警告を出す。
/// @note CPU の水面の問い合わせ・選択・媒質の形は、プロジェクト独自の頂点処理には追従できない。そのため、取り決めを満たさないシェーダーは使わない。
WaterShaderChoice ChooseWaterShader(ResourceManager& resources, WaterDrawResources& handles, const RenderWaterInput& input)
{
    WaterShaderChoice choice;
    choice.requested = input.shader.IsValid() ? input.shader : handles.waterShader;
    choice.acceptsAppearance = resources.Shaders().GetCapabilities(choice.requested).SupportsWaterGeometry();
    choice.active = choice.acceptsAppearance ? choice.requested : handles.waterShader;
    if (!choice.acceptsAppearance && input.shader.IsValid()) {
        const uint64_t key = (static_cast<uint64_t>(choice.requested.gen) << 32) | choice.requested.id;
        if (handles.rejectedGeometryWarnings.insert(key).second) {
            const auto* shader = resources.Get(choice.requested);
            FBZZ_LOG_WARN("Water shader '%s' requires water_surface_v1 + water_v1; using shared Water geometry and legacy appearance. Custom vertex displacement is not synchronized with CPU surface queries.",
                shader ? shader->GetPath().c_str() : "<unavailable>");
        }
    }
    choice.standard = choice.acceptsAppearance
        || resources.Shaders().GetCapabilities(handles.waterShader).SupportsWaterGeometry();
    return choice;
}

/// @brief 波頭のしぶきを描く対象か。遠方の海があり、波の泡・反射・波の方向の数などの条件を満たし、標準の外観を使っているときだけ。
bool IsCrestSprayEligible(ResourceManager& resources, WaterDrawResources& handles, const WaterPassState& pass,
    const RenderWaterInput& input, const WaterShaderChoice& shader)
{
    return pass.crestSprayEnabled && input.farOceanEnabled && input.constants.opticalParams.x > 0.5f
        && input.constants.crestFoamParams.z > 0.001f && input.constants.reflectParams.w > 0.1f
        && std::count_if(std::begin(input.constants.waveDir), std::end(input.constants.waveDir),
            [](const math::Vector4& wave) { return wave.w > 0.5f; }) >= 2
        && handles.IsDefaultAppearance(resources, shader.requested);
}

/// @brief 1 つの水面入力のパッチを描くための、共有値のまとまり。
struct WaterInputDrawer {
    const RenderViewInputs& ctx;                  ///< 描画パスの入力。
    RenderPassOutputs& out;                 ///< 描画パスの出力 (統計)。
    WaterDrawResources& handles;            ///< 水面描画資源。
    WaterPassState& pass;                   ///< 水面パス全体で共有する値。
    const RenderWaterInput& input;          ///< 描く水面入力。
    const WaterShaderChoice& shader;        ///< 選んだシェーダー。
    uint32_t inputIndex;                    ///< 水面入力の番号。
    uint32_t bodyIndex;                     ///< 水中アトラスの水域番号。
    bool hasExclusions;                     ///< 切り取り領域を持つか。
    bool bindOwnerMedium;                   ///< この水面で水中の媒質をシェーダーへ渡すか。
    math::Vector4 linkedRivers;             ///< 遠方の海につながる川の媒質。
    bool drewHorizon = false;               ///< 水平線の遠景を描いたか。

    /// 定数 cb を、このパッチ用に調整する (川の接続・媒質・IBL・切り取りの有無)。
    void AdjustConstants(WaterCB& cb)
    {
        if (!pass.receivingOceanDrawn) {
            cb.riverHorizonCaps[0] = {};
            cb.riverHorizonCaps[1] = {};
        }
        if (inputIndex == pass.receivingOceanIndex) {
            pass.receivingOceanDrawn = true;
        }
        drewHorizon |= cb.farOceanParams.x > 0.5f;
        cb.horizonLinkedRiverMedia = bindOwnerMedium ? linkedRivers : math::Vector4{};
        if (!ctx.handles.iblPrefilter.IsValid()) {
            cb.reflectParams.x = 0.0f;
        }
        // 水域の番号の符号で、シェーダーに切り取りの有無を伝える。負の値は、カメラが居る媒質だけを使い、画素ごとの切り取り判定を行わない。
        cb.farOceanParams.w = bindOwnerMedium
            ? (hasExclusions ? 1.0f : -1.0f) * static_cast<float>(bodyIndex + 1u) : 0.0f;
    }

    /// 描画コールへ、シェーダー・定数バッファ・テクスチャを結び付ける。
    void Bind(DrawCall& call) const
    {
        call.shader = shader.active;
        call.pipelineState = ctx.settings.IsWireframe() ? handles.wireframePSO : handles.waterPSO;
        call.layer = RenderLayer::TRANSPARENT_LAYER;
        call.constantBuffers[cb::CAMERA] = handles.cameraCB;
        call.constantBuffers[cb::WATER] = handles.waterCB;
        call.constantBuffers[cb::MATERIAL] = shader.acceptsAppearance && input.appearanceParameters.IsValid()
            ? input.appearanceParameters : handles.effectCB;
        call.constantBuffers[cb::LIGHT] = pass.lightCB;
        call.constantBuffers[cb::SHADOW] = pass.shadowCB;
        call.constantBuffers[cb::ADVANCED_GRAPHICS] = ctx.handles.advancedGraphicsCB;
        if (!input.zoneMaterials.empty()) {
            call.constantBuffers[cb::WATER_ZONE_APPEARANCE] = handles.zoneAppearanceCB;
        }
        BindForwardShadingResources(call, ctx);
        if (bindOwnerMedium) {
            call.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = ctx.handles.waterMediumTable;
            call.textures[srv::WATER_MEDIUM_ATLAS] = pass.mediumAtlas;
        }
        // 旧式のシェーダーは、テクスチャのスロット t0・t1・t2・t7 を使うことがある。外観のテクスチャを、そのスロットへ渡す。プロジェクトの 8 スロットはすべて bindless の番号でも使える。
        if (shader.acceptsAppearance) {
            for (const uint32_t slot : {srv::ALBEDO, srv::NORMAL, srv::METALLIC_ROUGH, srv::DEPTH}) {
                call.textures[slot] = input.appearanceTextures[slot];
            }
        }
        call.textures[srv::WATER_FOAM] = input.foam;
        call.textures[srv::WATER_DETAIL_NOISE] = input.detailNoise;  // さざ波タイル (全水面で共有)
        call.textures[srv::WATER_SCENE_DEPTH] = pass.sceneDepth;
        call.textures[srv::WATER_SCENE_COLOR] = pass.sceneColor.IsValid() ? pass.sceneColor : handles.black;
        call.textures[srv::WATER_RIPPLE] = input.ripple.IsValid() ? input.ripple : handles.neutralRipple;
        call.textures[srv::WATER_SHADOW] = pass.shadowDepth;
        call.textures[srv::IBL_PREFILTER] = ctx.handles.iblPrefilter;  // 空反射
        // 速度場 (水の流れを焼き込んだ 3D テクスチャ) のアトラスは、場が 1 枚も無くても必ず結び付ける。DX12 の空のディスクリプターは 2D テクスチャとして扱われるので、3D のスロットを空にすると次元が食い違うため。
        call.textures[srv::VELOCITY_FIELD] = input.velocityField;
    }

    /// 描画コールを提出する。GPU が視錐台カリングした結果があれば間接描画 (結果が使えないときの fallback 付き)、無ければ通常の描画で、束ねた数を統計に記録する。
    void Submit(DrawCall& call, const WaterRasterIndices& indices, uint32_t instanceCount, const WaterGpuDraw& gpu)
    {
        if (!gpu.indirect.indirectArguments.IsValid()) {
            SubmitCounted(ctx, out, call);
            if (instanceCount > 1u) {
                ++out.statsInstancedBatches;
                out.statsInstancedDrawsSaved += static_cast<int>(instanceCount) - 1;
            }
            return;
        }
        const auto fallback = call;
        call.indirectArguments = gpu.indirect.indirectArguments;
        call.indirectArgumentOffset = gpu.indirect.indirectArgumentOffset;
        call.indirectCommandCount = gpu.indirect.candidateCount;
        call.indirectInstanceOffset = true;
        // 共有の定数・コンピュート・描画の順序を、ほかの透明な水面のグループとの間でも保つ。
        gpu_cull_detail::SubmitCullDraw(ctx.commands, ctx.resources, gpu.compute, call, fallback);
        ++out.statsDrawCalls;
        out.statsVertexCount += DrawCallVertexCount(call);
        out.statsTriangleCount += static_cast<int>(static_cast<uint64_t>(indices.count / 3u) * gpu.visibleInstancesForStatistics);
    }
};

/// @brief 水面入力 1 つを描く。波頭のしぶきを後で描く対象なら true を返す。
/// @param[in,out] ctx 描画パスの入力。
/// @param[in,out] out 描画パスの出力。
/// @param[in,out] handles 水面描画資源。
/// @param[in,out] pass 水面パス全体で共有する値。
/// @param[in] inputIndex 水面入力の番号。
bool DrawWaterInput(const RenderViewInputs& ctx, RenderPassOutputs& out, WaterDrawResources& handles, WaterPassState& pass,
    uint32_t inputIndex)
{
    ResourceManager& resources = ctx.resources;
    const auto& input = pass.scene.View().water[inputIndex];
    UploadWaterInputBuffers(resources, handles, input);
    const WaterShaderChoice shader = ChooseWaterShader(resources, handles, input);
    const uint32_t bodyIndex = pass.mediumBodyByWater[inputIndex];
    const bool hasExclusions = !input.medium.exclusions.empty();
    // この水面で、水中の媒質 (表とアトラス) をシェーダーへ渡すかを決める。切り取り領域があるとき、遠方の海とつながるとき、遠方の海の光学の設定があるときに渡す。
    const bool bindOwnerMedium = pass.mediumReady && bodyIndex != 0xFFFFFFFFu
        && (hasExclusions || input.horizonReceiverKey != 0
            || (input.farOceanEnabled && input.constants.opticalParams.x > 0.5f));
    if (hasExclusions && !bindOwnerMedium) {
        return false;
    }
    const auto linkedRivers = pass.mediumReady ? WaterMediumViewState(ctx).ResolveHorizonRiverMedia(input, pass.scene) : math::Vector4{};
    const bool crestSprayEligible = IsCrestSprayEligible(resources, handles, pass, input, shader);
    WaterInputDrawer drawer{ctx, out, handles, pass, input, shader, inputIndex, bodyIndex, hasExclusions, bindOwnerMedium, linkedRivers};
    // 水面のパッチごとの描画を受け取り、定数を調整して描画コールを組み立てて提出する。
    VisitWaterPatchDraws(input, ctx, out,
        {.countStatistics = true, .enableInstances = shader.standard, .enableGpuGeometry = shader.standard,
         .allowStrip = shader.active == handles.waterShader},
        [&](auto vertexBuffer, const WaterRasterIndices& indices, WaterCB cb, auto instanceBuffer, uint32_t instanceCount, const WaterGpuDraw& gpu) {
        drawer.AdjustConstants(cb);
        resources.Update(handles.waterCB, &cb, sizeof(cb));
        DrawCall call;
        call.vertexBuffer = vertexBuffer;
        indices.Apply(call);
        call.instanceBuffer = instanceBuffer;
        call.instanceCount = instanceCount;
        drawer.Bind(call);
        drawer.Submit(call, indices, instanceCount, gpu);
    });
    return crestSprayEligible && drawer.drewHorizon;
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

void WaterRenderPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // 資源のコールバックが描画データを差し替えても、この関数が使う水面の参照が無効にならないよう、先に持ち主を手元で握っておく。
    // 水面ごとに、波・泡・さざ波・影・IBL・水中の媒質などを結び付けて、パッチ (区画) ごとに提出する。最後に、波頭のしぶきを描く。
    const auto sceneOwner = ctx.renderInputs;
    ResourceManager& resources = ctx.resources;
    auto& handles = GetWaterDrawResources(resources);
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
    const WaterMediumBindings mediumBindings = WaterMediumBindings::Resolve(ctx);
    const auto& water = sceneOwner->View().water;
    // 水面ごとに描くための共有値。描画順は、海に接続した川と、川の接続を受ける海を先に合成する。
    const WaterForwardDrawOrder drawOrder(water);
    WaterPassState pass{*sceneOwner, ctx.handles.lightCB, ctx.handles.shadowCB,
        resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP)),
        sceneCapture.Color(), sceneCapture.Depth(), mediumBindings.atlasTexture,
        BuildMediumBodyTable(ctx, water.size(), mediumBindings.ready), mediumBindings.ready,
        !ctx.settings.IsWireframe() && handles.crestSprayShader.IsValid() && handles.crestSprayPSO.IsValid(),
        drawOrder.ReceivingOceanIndex()};
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    // しぶきの GameObject は WaterSystem (UpdateWaterSplashes) が作って消す。波紋の輪の寿命も WaterSystem が進める。
    // ここでシーンを書き換えたり波紋を進めたりすると、後続のパスのエミッターがすり替わる・ビューを 2 つ開いた瞬間に波紋が倍速で消える。
    std::vector<uint32_t> crestSprayOwners;
    // 水面ごとに描く。無効にされた水域と、現在のビューに属さない水面は飛ばす。
    for (uint32_t drawIndex = 0u; drawIndex < water.size(); ++drawIndex) {
        const uint32_t inputIndex = drawOrder.InputIndexAt(drawIndex);
        if (!IsWaterInputDrawable(ctx, water[inputIndex])) {
            continue;
        }
        if (DrawWaterInput(ctx, out, handles, pass, inputIndex)) {
            crestSprayOwners.push_back(inputIndex);
        }
    }
    // 最後に、波頭のしぶきを描く。
    DrawWaterCrestSpray(ctx, out, handles, pass, crestSprayOwners);
}

}
