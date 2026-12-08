/// @file    CausticsPass.cpp
/// @brief   水面越しの投影コースティクスを HDR バッファへ加算合成するポストプロセスパス。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterCausticsPass.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "../GeometryPipelineRequests.hpp"
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::renderer {

namespace {

/// @brief 集光模様を受ける面の深度コピー先の記述子。作成 (Ensure) と PSO の要求が同じ値を使う。
constexpr RenderTargetDesc CAUSTICS_DEPTH_DESC = CameraDepthTargetDesc(0);

renderer::ResourceHandle<renderer::TextureTag> CreateProceduralCaustics(renderer::ResourceManager& resources)
{
    constexpr uint32_t size = 256;
    std::vector<uint8_t> pixels(static_cast<size_t>(size) * static_cast<size_t>(size) * 4u, 255u);

    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(size);
            const float v = static_cast<float>(y) / static_cast<float>(size);
            // A periodic cellular ridge mask concentrates additive light into thin connected lines rather than broad moving bands.
            /// @see https://developer.nvidia.com/gpugems/gpugems/part-i-natural-effects/chapter-2-rendering-water-caustics GPU Gems, additive projected caustic textures.
            constexpr int CELL_COUNT = 6;
            const float gridX = u * static_cast<float>(CELL_COUNT)
                + 0.3f * std::sin((2.0f * u + v) * math::TWO_PI)
                + 0.15f * std::sin((3.0f * v - u) * math::TWO_PI);
            const float gridY = v * static_cast<float>(CELL_COUNT)
                + 0.3f * std::sin((2.0f * v - u) * math::TWO_PI)
                + 0.15f * std::cos((3.0f * u + v) * math::TWO_PI);
            const int originX = static_cast<int>(std::floor(gridX));
            const int originY = static_cast<int>(std::floor(gridY));
            float first = 100.0f, second = 100.0f;
            for (int offsetY = -1; offsetY <= 1; ++offsetY) {
                for (int offsetX = -1; offsetX <= 1; ++offsetX) {
                    const int cellX = originX + offsetX;
                    const int cellY = originY + offsetY;
                    const uint32_t wrappedX = static_cast<uint32_t>((cellX + CELL_COUNT) % CELL_COUNT);
                    const uint32_t wrappedY = static_cast<uint32_t>((cellY + CELL_COUNT) % CELL_COUNT);
                    uint32_t hash = wrappedX * 1597334677u ^ wrappedY * 3812015801u ^ 0x9E3779B9u;
                    hash ^= hash >> 16u;
                    hash *= 2246822519u;
                    hash ^= hash >> 13u;
                    const float jitterX = 0.2f + 0.6f * static_cast<float>(hash & 65535u) / 65535.0f;
                    const float jitterY = 0.2f + 0.6f * static_cast<float>(hash >> 16u) / 65535.0f;
                    const float dx = static_cast<float>(cellX) + jitterX - gridX;
                    const float dy = static_cast<float>(cellY) + jitterY - gridY;
                    const float distance = dx * dx + dy * dy;
                    if (distance < first) {
                        second = first;
                        first = distance;
                    } else if (distance < second) {
                        second = distance;
                    }
                }
            }
            const float edgeDistance = std::sqrt(second) - std::sqrt(first);
            const float line = std::exp(-edgeDistance * 22.0f);
            const uint8_t value = static_cast<uint8_t>(math::Clamp01(line) * 255.0f);
            const size_t p = (static_cast<size_t>(y) * size + x) * 4u;
            pixels[p + 0] = value;
            pixels[p + 1] = value;
            pixels[p + 2] = value;
            pixels[p + 3] = 255u;
        }
    }

    // Minified caustic lines need a complete mip pyramid to avoid moire on distant and oblique receivers.
    /// @see https://www.pbr-book.org/4ed/Textures_and_Materials/Image_Texture PBRT v4, Image Texture Evaluation.
    DecodedTextureRGBA8 texture;
    texture.sourceWidth = texture.sourceHeight = size;
    texture.mips.push_back({size, size, std::move(pixels)});
    while (texture.mips.back().width > 1u || texture.mips.back().height > 1u) {
        texture.mips.push_back(DownsampleRGBA8Box2x(texture.mips.back()));
    }
    std::vector<TextureMipData> mips;
    if (!texture.ToMipData(mips)) {
        return {};
    }
    return resources.Textures().CreateWithMips(mips.data(), static_cast<uint32_t>(mips.size()));
}

/// @brief 水の集光模様が ResourceManager ごとに 1 つ持つ GPU 資源。
/// @note 寿命は ResourceManager::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Execute と PSO の要求は作られた資源を使うだけで、リセット世代は見ない。
struct CausticsResources final : IGpuResourceOwner {
    ResourceHandle<TextureTag> fallbackCaustics; ///< 模様のテクスチャが無いときに使う手続き生成の模様。
    ResourceHandle<ShaderTag> depthCopyShader; ///< HDR の深度を専用ターゲットへ写すシェーダー。
    ResourceHandle<ShaderTag> causticsShader; ///< 水面を通過する集光模様を加算描画するシェーダー。

    void CreateResources(ResourceManager& resources) override
    {
        fallbackCaustics = CreateProceduralCaustics(resources);
        depthCopyShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DepthCopy.hlsl");
        causticsShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Water/Caustics.hlsl");
    }

    void ReleaseResources(ResourceManager& resources) override
    {
        resources.Release(fallbackCaustics);
        // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
        fallbackCaustics = {};
        depthCopyShader = {};
        causticsShader = {};
    }
};

} // namespace

void ExecuteCausticsPass(RenderPassContext& ctx)
{
    const auto& owned = ctx.resources.Lifetime().AcquireOwnedSystem<CausticsResources>();
    if (!owned.causticsShader.IsValid() || !ctx.handles.causticsPSO.IsValid()) {
        return;
    }

    const auto& source = ctx.Environment().caustics;
    bool hasMediumCaustics = false;
    if (IsWaterMediumActive(ctx) && ctx.renderInputs) {
        const auto& bodies = ctx.handles.waterMediumBodies;
        hasMediumCaustics = std::any_of(bodies.begin(), bodies.end(),
            [&](const auto& body) {
                return body.waterInputIndex < ctx.renderInputs->View().water.size()
                    && ctx.renderInputs->View().water[body.waterInputIndex].medium.causticsEnabled;
            });
    }
    if (!source.enabled && !hasMediumCaustics) {
        return;
    }

    // 深度のコピー先はビューが持つ (理由は WaterPassHandles::causticsDepthRT を参照)。
    if (!ctx.handles.causticsDepthRT) {
        return;
    }
    renderer::SizedRenderTarget& s_causticsDepthRT = *ctx.handles.causticsDepthRT;

    const auto fallbackCaustics = owned.fallbackCaustics;
    const auto depthCopyShader = owned.depthCopyShader;
    if (!depthCopyShader.IsValid() || (!source.texture.IsValid() && !fallbackCaustics.IsValid())) {
        return;
    }

    (void)s_causticsDepthRT.Ensure(ctx.resources, ctx.width, ctx.height, CAUSTICS_DEPTH_DESC);

    renderer::ResourceHandle<renderer::TextureTag> causticsTex = fallbackCaustics;
    if (source.texture.IsValid()) {
        causticsTex = source.texture;
    }

    PostProcCB postData{};
    postData.customParameters[0] = source.intensity;
    postData.customParameters[1] = source.tiling;
    postData.customParameters[2] = source.surfaceY;
    postData.customParameters[3] = source.timeOffset;
    postData.causticsCenterX = source.centerX;
    postData.causticsCenterZ = source.centerZ;
    postData.causticsHalfExtentX = source.halfExtentX;
    postData.causticsHalfExtentZ = source.halfExtentZ;
    postData.causticsWaveAmp = source.waveAmp;
    postData.causticsWaveFreq = source.waveFreq;
    postData.causticsWaveSpeed = source.waveSpeed;
    postData.time = ctx.time;
    postData.underwaterOpticalMode = source.opticalEnabled ? 1.0f : 0.0f;
    const auto absorption = source.opticalEnabled ? source.absorption : math::Vector3{0.45f, 0.45f, 0.45f};
    const auto scattering = source.opticalEnabled ? source.scattering : math::Vector3{};
    postData.underwaterAbsorption[0] = absorption.x;
    postData.underwaterAbsorption[1] = absorption.y;
    postData.underwaterAbsorption[2] = absorption.z;
    postData.underwaterScattering[0] = scattering.x;
    postData.underwaterScattering[1] = scattering.y;
    postData.underwaterScattering[2] = scattering.z;
    postData.underwaterPhaseG = source.phaseG;
    postData.underwaterSurfaceY = source.surfaceY;
    postData.underwaterBottomY = -1000000.0f;
    postData.underwaterMaxDistance = source.maxDistance;
    postData.underwaterCenter[0] = source.centerX;
    postData.underwaterCenter[1] = source.centerZ;
    postData.underwaterHalfExtent[0] = source.halfExtentX;
    postData.underwaterHalfExtent[1] = source.halfExtentZ;
    postData.underwaterCosYaw = source.cosYaw;
    postData.underwaterSinYaw = source.sinYaw;
    postData.underwaterWaveAmplitude = source.waveAmp;
    postData.underwaterWaveFrequency = source.waveFreq;
    postData.underwaterWaveSpeed = source.waveSpeed;
    ctx.resources.Update(ctx.handles.postprocCB, &postData, sizeof(PostProcCB));

    // HDR の depth を専用 RT へコピーし、PS ではコピー後の SRV(t7) からワールド座標を復元する。hdrRT を RTV/DSV として加算先にしながら同じ depth を SRV で読むと DX11 の read/write 競合になる。
    ctx.commands.SetRenderTarget(s_causticsDepthRT, ctx.resources);
    ctx.commands.ClearDepth();
    if (depthCopyShader.IsValid()) {
        renderer::DrawCall depthDC;
        depthDC.shader = depthCopyShader;
        depthDC.pipelineState = ctx.handles.defaultPSO;
        depthDC.vertexCount = 3;
        depthDC.textures[srv::DEPTH] = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
        ctx.commands.Submit(depthDC, ctx.resources);
    }

    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), ctx.resources);

    renderer::DrawCall dc;
    dc.shader = owned.causticsShader;
    dc.pipelineState = ctx.handles.causticsPSO;
    dc.vertexCount = 3;
    dc.constantBuffers[cb::CAMERA] = ctx.handles.frameCB;
    dc.constantBuffers[cb::LIGHT] = ctx.handles.lightCB;
    dc.constantBuffers[cb::SHADOW] = ctx.handles.shadowCB;
    dc.constantBuffers[cb::POSTPROC] = ctx.handles.postprocCB;
    dc.constantBuffers[cb::ADVANCED_GRAPHICS] = ctx.handles.advancedGraphicsCB;
    if (IsWaterMediumActive(ctx) && ctx.handles.waterMediumTable.IsValid()
        && ctx.handles.waterMediumAtlasRT && ctx.handles.waterMediumAtlasRT->IsValid()) {
        dc.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = ctx.handles.waterMediumTable;
        dc.textures[srv::WATER_MEDIUM_ATLAS] = ctx.resources.RenderTargets().GetColorTexture(*ctx.handles.waterMediumAtlasRT, 0);
    }
    if (IsWaterInterfaceActive(ctx) && ctx.handles.waterInterfaceRT
        && ctx.handles.waterInterfaceRT->IsValid()) {
        dc.textures[srv::WATER_INTERFACE] = ctx.resources.RenderTargets().GetColorTexture(*ctx.handles.waterInterfaceRT, 0);
    }
    dc.textures[srv::CAUSTICS] = causticsTex;
    dc.textures[srv::DEPTH] = ctx.resources.RenderTargets().GetDepthTexture(s_causticsDepthRT);
    dc.textures[srv::SHADOW] = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
    ctx.commands.Submit(dc, ctx.resources);
}


void WaterCausticsPass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    builder.ReadWrite(resname::HDR).Read(resname::SHADOW_MAP);
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
    if (ctx.waterInterfacePlanned) {
        builder.Read(resname::WATER_INTERFACE).ReadBlackboardIfWritten(bbkey::WATER_INTERFACE_INVALIDATED);
    }
}

void WaterCausticsPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    const auto& h = ctx.handles;
    const auto& owned = ctx.resources.Lifetime().AcquireOwnedSystem<CausticsResources>();
    RequestDrawPipeline(sink, owned.causticsShader, h.causticsPSO, ctx.resourceRegistry.Target(resname::HDR));

    // 深度のコピー先はビューが持つ描画ターゲットで、最初の Execute の Ensure まで存在しない。
    // 資源を引かず、Ensure と同じ記述子から描画先の構成を明示して、初回フレームから要求する。
    PipelineRequest depthCopy;
    depthCopy.shader = owned.depthCopyShader;
    depthCopy.pipelineState = h.defaultPSO;
    depthCopy.layout = PipelineTargetLayout::FromDesc(CAUSTICS_DEPTH_DESC);
    sink.Add(depthCopy);
}

void WaterCausticsPass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteCausticsPass(ctx);
}
} // namespace fbzz::renderer
