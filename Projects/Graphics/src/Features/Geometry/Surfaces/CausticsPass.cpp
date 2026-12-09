/// @file    CausticsPass.cpp
/// @brief   水面越しの投影コースティクスを HDR バッファへ加算合成するポストプロセスパス。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterCausticsPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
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
    // コースティクス (水面で屈折した光が、水底などに作る明るい網目模様) のテクスチャを、プログラムで計算して作る。模様のテクスチャが指定されていないときの代わりに使う。
    // 256 × 256 の画像を作り、ミップマップ (解像度を半分ずつにした縮小画像の列) を付けて GPU へ送る。
    constexpr uint32_t size = 256;
    std::vector<uint8_t> pixels(static_cast<size_t>(size) * static_cast<size_t>(size) * 4u, 255u);

    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(size);
            const float v = static_cast<float>(y) / static_cast<float>(size);
            // 周期的なセル模様 (ワーリーノイズ: 格子の各セルに乱数で点を置き、画素から最も近い点までの距離で作る模様) の「境目」を明るくすると、加算する光が、広い帯ではなく、細くつながった線に集まる。
            /// @see https://developer.nvidia.com/gpugems/gpugems/part-i-natural-effects/chapter-2-rendering-water-caustics GPU Gems, additive projected caustic textures.
            constexpr int CELL_COUNT = 6;
            // 画素の位置を、6 × 6 のセルの格子へ写す。正弦波で位置を少しゆがめて、セルの形が規則的になりすぎないようにする。
            const float gridX = u * static_cast<float>(CELL_COUNT)
                + 0.3f * std::sin((2.0f * u + v) * math::TWO_PI)
                + 0.15f * std::sin((3.0f * v - u) * math::TWO_PI);
            const float gridY = v * static_cast<float>(CELL_COUNT)
                + 0.3f * std::sin((2.0f * v - u) * math::TWO_PI)
                + 0.15f * std::cos((3.0f * u + v) * math::TWO_PI);
            // 画素の周りの 3 × 3 のセルを調べ、セルごとに、ハッシュ (番号から作る擬似乱数) で点の位置を決め、画素から最も近い点 (first) と 2 番目に近い点 (second) までの距離を求める。セル番号を CELL_COUNT で折り返すので、画像の端がつながる (タイルとして並べても継ぎ目が出ない)。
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
                    // 点の位置は、セルの端から 0.2 の余白を取って 0.2 から 0.8 の範囲に置く。点同士が極端に近づくのを防ぐため。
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
            // 2 番目と 1 番目の距離の差が小さい場所が、セルの境目。差が小さいほど明るくなるように、指数関数 (exp) で変換する。係数 22 が大きいほど、線は細くなる。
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

    // 縮小されて見えるコースティクスの細い線は、ミップマップを最後まで作らないと、遠くや斜めの面でモアレ (しま模様のちらつき) が出る。
    /// @see https://www.pbr-book.org/4ed/Textures_and_Materials/Image_Texture PBRT v4, Image Texture Evaluation.
    // 元の画像から、箱型フィルター (2 × 2 の平均) で縮小した画像を、1 × 1 になるまで作り、GPU へ送る形式に直す。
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

// 水の媒質のどれかがコースティクスを有効にしているかを返す。水の媒質が使われていないとき、または描画入力が無いときは false。
bool HasMediumCaustics(const RenderViewInputs& ctx)
{
    if (!IsWaterMediumActive(ctx) || !ctx.renderInputs) {
        return false;
    }
    const auto& bodies = ctx.handles.waterMediumBodies;
    return std::any_of(bodies.begin(), bodies.end(),
        [&](const auto& body) {
            return body.waterInputIndex < ctx.renderInputs->View().water.size()
                && ctx.renderInputs->View().water[body.waterInputIndex].medium.causticsEnabled;
        });
}

// コースティクスの設定 (強さ・繰り返し・水面の高さ・範囲・波・水中の光の吸収と散乱) を、シェーダーの定数へ詰める。光学の設定が無いときは、吸収を 0.45 の一定値にし、散乱は無しにする。
PostProcCB BuildCausticsConstants(const RenderCausticsInput& source, float time)
{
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
    postData.time = time;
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
    return postData;
}

// HDR の深度を、専用のテクスチャへ複製する。ピクセルシェーダーは複製を読んで、ワールド座標を復元する。HDR を書き込み先 (加算先) にしながら、同じ深度を読むと、読み取りと書き込みが競合するため。
void CopyDepthForCaustics(const RenderViewInputs& ctx, ResourceHandle<ShaderTag> depthCopyShader,
                          SizedRenderTarget& causticsDepthRT)
{
    ctx.commands.SetRenderTarget(causticsDepthRT, ctx.resources);
    ctx.commands.ClearDepth();
    if (depthCopyShader.IsValid()) {
        renderer::DrawCall depthDC;
        depthDC.shader = depthCopyShader;
        depthDC.pipelineState = ctx.handles.defaultPSO;
        depthDC.vertexCount = 3;
        depthDC.textures[srv::DEPTH] = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
        ctx.commands.Submit(depthDC, ctx.resources);
    }
}

// 描き込み先を HDR へ戻し、コースティクスの描画コールを組み立てて提出する。カメラ・ライト・影の定数と、水の媒質・境界・模様・深度・影のテクスチャを結び付ける。
void DrawCausticsFullscreen(const RenderViewInputs& ctx, ResourceHandle<ShaderTag> causticsShader,
                            ResourceHandle<TextureTag> causticsTex, SizedRenderTarget& causticsDepthRT)
{
    ctx.commands.SetRenderTarget(ctx.Res().Target(resname::HDR), ctx.resources);

    renderer::DrawCall dc;
    dc.shader = causticsShader;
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
    dc.textures[srv::DEPTH] = ctx.resources.RenderTargets().GetDepthTexture(causticsDepthRT);
    dc.textures[srv::SHADOW] = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
    ctx.commands.Submit(dc, ctx.resources);
}

} // namespace

void ExecuteCausticsPass(const RenderViewInputs& ctx)
{
    // コースティクスのパス。水中の光の模様を、HDR バッファへ加算して描く。全画面の三角形で描き、画素ごとに、深度からワールド座標を復元して、水面を通った光が当たるかを計算する。
    const auto& owned = ctx.resources.Lifetime().AcquireOwnedSystem<CausticsResources>();
    if (!owned.causticsShader.IsValid() || !ctx.handles.causticsPSO.IsValid()) {
        return;
    }

    // コースティクスが有効 (環境の設定、または水中の媒質のどちらか) でなければ、何もしない。
    const auto& source = ctx.Environment().caustics;
    if (!source.enabled && !HasMediumCaustics(ctx)) {
        return;
    }

    // 深度の複製先は、ビューが持つ作業用のテクスチャ。無ければ描かない。
    if (!ctx.handles.causticsDepthRT) {
        return;
    }
    renderer::SizedRenderTarget& s_causticsDepthRT = *ctx.handles.causticsDepthRT;

    const auto fallbackCaustics = owned.fallbackCaustics;
    const auto depthCopyShader = owned.depthCopyShader;
    if (!depthCopyShader.IsValid() || (!source.texture.IsValid() && !fallbackCaustics.IsValid())) {
        return;
    }

    // 複製先のテクスチャを、画面と同じ大きさに用意する。使う模様は、環境で指定されたものがあればそれを、無ければ代わりの模様を使う。
    (void)s_causticsDepthRT.Ensure(ctx.resources, ctx.width, ctx.height, CAUSTICS_DEPTH_DESC);

    renderer::ResourceHandle<renderer::TextureTag> causticsTex = fallbackCaustics;
    if (source.texture.IsValid()) {
        causticsTex = source.texture;
    }

    // コースティクスの設定を、シェーダーの定数へ詰めて書き込む。
    PostProcCB postData = BuildCausticsConstants(source, ctx.time);
    ctx.resources.Update(ctx.handles.postprocCB, &postData, sizeof(PostProcCB));

    CopyDepthForCaustics(ctx, depthCopyShader, s_causticsDepthRT);
    DrawCausticsFullscreen(ctx, owned.causticsShader, causticsTex, s_causticsDepthRT);
}


void WaterCausticsPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // HDR を読み書きし、影を読むことを宣言する。水の媒質や境界が計画されているときは、そのテクスチャの読み取りも宣言する。
    builder.ReadWrite(resname::HDR).Read(resname::SHADOW_MAP);
    if (ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
    if (ctx.waterInterfacePlanned) {
        builder.Read(resname::WATER_INTERFACE).ReadBlackboardIfWritten(bbkey::WATER_INTERFACE_INVALIDATED);
    }
}

void WaterCausticsPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // コースティクスの描画と、深度の複製で使う PSO を要求する。
    const auto& h = ctx.handles;
    const auto& owned = ctx.resources.Lifetime().AcquireOwnedSystem<CausticsResources>();
    RequestDrawPipeline(sink, owned.causticsShader, h.causticsPSO, ctx.resourceRegistry.Target(resname::HDR));

    // 深度の複製先は、ビューが持つ描画ターゲットで、最初の Execute の Ensure まで存在しない。資源を引かず、同じ記述子から描画先の構成を指定して、最初のフレームから要求する。
    PipelineRequest depthCopy;
    depthCopy.shader = owned.depthCopyShader;
    depthCopy.pipelineState = h.defaultPSO;
    depthCopy.layout = PipelineTargetLayout::FromDesc(CAUSTICS_DEPTH_DESC);
    sink.Add(depthCopy);
}

void WaterCausticsPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // コースティクスの描画を実行する。
    ExecuteCausticsPass(ctx);
}
} // namespace fbzz::renderer
