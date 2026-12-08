/// @file    PostProcessResources.cpp
/// @brief   PostProcessResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <vector>

namespace fbzz::renderer {
namespace {
constexpr uint32_t PROCEDURAL_LUT_SIZE = 32u;

uint64_t HashLutSettings(const renderer::LUTColorGradingSettings& settings)
{
    uint64_t hash = ::fbzz::util::FNV1A_64_OFFSET_BASIS;
    const auto append = [&](float value) {
        hash ^= std::bit_cast<uint32_t>(value);
        hash *= ::fbzz::util::FNV1A_64_PRIME;
    };
    append(settings.contrast);
    append(settings.saturation);
    append(settings.hueShift);
    append(settings.temperature);
    append(settings.tint);
    return hash;
}

/// @brief RendererがサンプルするLDR RGB座標と同じ順序で32^3 RGBA8 LUTを生成する。
/// @note x=R, y=G, z=B、xが最速で並ぶD3D11 Texture3Dのメモリ配置にする。
std::vector<uint8_t> GenerateProceduralColorLut(const renderer::LUTColorGradingSettings& settings)
{
    constexpr float PI = 3.14159265358979323846f;
    const float angle = settings.hueShift * (PI / 180.0f);
    const float s = std::sin(angle);
    const float c = std::cos(angle);
    const float hue[3][3] = {
        { 0.299f + 0.701f*c + 0.168f*s, 0.587f - 0.587f*c + 0.330f*s, 0.114f - 0.114f*c - 0.497f*s },
        { 0.299f - 0.299f*c - 0.328f*s, 0.587f + 0.413f*c + 0.035f*s, 0.114f - 0.114f*c + 0.292f*s },
        { 0.299f - 0.300f*c + 1.250f*s, 0.587f - 0.588f*c - 1.050f*s, 0.114f + 0.886f*c - 0.203f*s },
    };
    const float balance[3] = {
        (std::max)(1.0f + settings.temperature * 0.08f - settings.tint * 0.03f, 0.0f),
        (std::max)(1.0f + settings.tint * 0.06f, 0.0f),
        (std::max)(1.0f - settings.temperature * 0.08f - settings.tint * 0.03f, 0.0f),
    };

    std::vector<uint8_t> pixels(PROCEDURAL_LUT_SIZE * PROCEDURAL_LUT_SIZE * PROCEDURAL_LUT_SIZE * 4u);
    const auto toUnorm = [](float value) {
        return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    };
    const float denominator = static_cast<float>(PROCEDURAL_LUT_SIZE - 1u);
    for (uint32_t b = 0; b < PROCEDURAL_LUT_SIZE; ++b) {
        for (uint32_t g = 0; g < PROCEDURAL_LUT_SIZE; ++g) {
            for (uint32_t r = 0; r < PROCEDURAL_LUT_SIZE; ++r) {
                const float input[3] = { r / denominator, g / denominator, b / denominator };
                const float balanced[3] = {
                    input[0] * balance[0], input[1] * balance[1], input[2] * balance[2]
                };
                float color[3] = {
                    hue[0][0]*balanced[0] + hue[0][1]*balanced[1] + hue[0][2]*balanced[2],
                    hue[1][0]*balanced[0] + hue[1][1]*balanced[1] + hue[1][2]*balanced[2],
                    hue[2][0]*balanced[0] + hue[2][1]*balanced[1] + hue[2][2]*balanced[2],
                };
                for (float& channel : color) {
                    channel = (channel - 0.5f) * (1.0f + settings.contrast) + 0.5f;
                }
                const float luma = color[0] * 0.2126f + color[1] * 0.7152f + color[2] * 0.0722f;
                for (float& channel : color) {
                    channel = luma + (channel - luma) * settings.saturation;
                }

                const size_t index = ((static_cast<size_t>(b) * PROCEDURAL_LUT_SIZE + g) *
                                      PROCEDURAL_LUT_SIZE + r) * 4u;
                pixels[index + 0] = toUnorm(color[0]);
                pixels[index + 1] = toUnorm(color[1]);
                pixels[index + 2] = toUnorm(color[2]);
                pixels[index + 3] = 255u;
            }
        }
    }
    return pixels;
}
}

void PostProcessResources::CreateResources(ResourceManager& resources)
{
    compositeShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/Composite.hlsl");
    ssaoShader = resources.Shaders().Load("Assets/Shaders/PostProcess/AmbientOcclusion/SSAO.cs.hlsl");
    ssaoBlurShader = resources.Shaders().Load("Assets/Shaders/PostProcess/AmbientOcclusion/SSAOBlur.cs.hlsl");
    bloomDownShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Bloom/BloomDownsample.cs.hlsl");
    bloomUpShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Bloom/BloomUpsample.cs.hlsl");
    customComposeShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Custom/CustomCompose.hlsl");
    fxaaShader = resources.Shaders().Load("Assets/Shaders/PostProcess/AntiAliasing/FXAA.hlsl");
    upscaleShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Upscale/Upscale.hlsl");
    downscaleShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Upscale/Downscale.hlsl");
    gtaoShader = resources.Shaders().Load("Assets/Shaders/PostProcess/AmbientOcclusion/GTAO.cs.hlsl");
    gtaoBlurShader = resources.Shaders().Load("Assets/Shaders/PostProcess/AmbientOcclusion/GTAOBlur.cs.hlsl");
    ssrShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Reflections/SSR.cs.hlsl");
    ssrResolveShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Reflections/SSRResolve.hlsl");
    volumetricShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Lighting/VolumetricLight.cs.hlsl");
    contactShadowShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Shadow/ContactShadows.cs.hlsl");
    taaShader = resources.Shaders().Load("Assets/Shaders/PostProcess/AntiAliasing/TAA.hlsl");
    motionBlurShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Motion/MotionBlur.cs.hlsl");
    lensFlareShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Flare/LensFlare.hlsl");
    proceduralColorLutHash = 0u;
    // 自動露出のバッファはビュー単位 (ViewRenderTargets) で確保する。シェーダーだけ共有。
    exposureHistogramCS = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/ExposureHistogram.cs.hlsl");
    exposureAverageCS = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/ExposureAverage.cs.hlsl");
    exposureCB = resources.Buffers().CreateConstant(sizeof(AutoExposureCB));
    postprocCB = resources.Buffers().CreateConstant(sizeof(PostProcCB));
    // taaPSO: OPAQUE — TAA は ping-pong バッファへ上書きするため α ブレンドは不要
    taaPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_OFF
    });
    // lensFlarePSO: ADDITIVE — ゴーストはフレアを HDR バッファに加算合成する
    lensFlarePSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::ADDITIVE,
        renderer::DepthMode::DEPTH_OFF
    });
}

void PostProcessResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    compositeShader = {};
    ssaoShader = {};
    ssaoBlurShader = {};
    bloomDownShader = {};
    bloomUpShader = {};
    customComposeShader = {};
    fxaaShader = {};
    upscaleShader = {};
    downscaleShader = {};
    gtaoShader = {};
    gtaoBlurShader = {};
    ssrShader = {};
    ssrResolveShader = {};
    volumetricShader = {};
    contactShadowShader = {};
    taaShader = {};
    ReleaseHandle(resources, taaPSO);
    motionBlurShader = {};
    lensFlareShader = {};
    ReleaseHandle(resources, lensFlarePSO);
    exposureHistogramCS = {};
    exposureAverageCS = {};
    ReleaseHandle(resources, exposureCB);
    ReleaseHandle(resources, postprocCB);
    for (auto& state : customPassPSO) {
        ReleaseHandle(resources, state);
    }
    ReleaseHandle(resources, proceduralColorLut);
    proceduralColorLutHash = 0;
}

void PostProcessResources::Prepare(ResourceManager& resources, const RenderSettings& settings)
{
    if (!settings.lutColorGrading.enabled) {
        return;
    }
    const uint64_t lutHash = HashLutSettings(settings.lutColorGrading);
    const bool lutResourceAlive = resources.Get(proceduralColorLut) != nullptr;
    if (lutResourceAlive && proceduralColorLutHash == lutHash) {
        return;
    }
    if (lutResourceAlive) {
        resources.Release(proceduralColorLut);
    }
    const std::vector<uint8_t> pixels = GenerateProceduralColorLut(settings.lutColorGrading);
    proceduralColorLut = resources.Textures().Create3D(
        pixels.data(), PROCEDURAL_LUT_SIZE, PROCEDURAL_LUT_SIZE, PROCEDURAL_LUT_SIZE);
    proceduralColorLutHash = lutHash;
}

void PostProcessResources::Bind(RenderPassHandles& handles) const
{
    handles.compositeShader = compositeShader;
    handles.ssaoShader = ssaoShader;
    handles.ssaoBlurShader = ssaoBlurShader;
    handles.bloomDownShader = bloomDownShader;
    handles.bloomUpShader = bloomUpShader;
    handles.customComposeShader = customComposeShader;
    handles.fxaaShader = fxaaShader;
    handles.upscaleShader = upscaleShader;
    handles.downscaleShader = downscaleShader;
    handles.gtaoShader = gtaoShader;
    handles.gtaoBlurShader = gtaoBlurShader;
    handles.ssrShader = ssrShader;
    handles.ssrResolveShader = ssrResolveShader;
    handles.volumetricShader = volumetricShader;
    handles.contactShadowShader = contactShadowShader;
    handles.taaShader = taaShader;
    handles.taaPSO = taaPSO;
    handles.motionBlurShader = motionBlurShader;
    handles.lensFlareShader = lensFlareShader;
    handles.lensFlarePSO = lensFlarePSO;
    handles.exposureHistogramCS = exposureHistogramCS;
    handles.exposureAverageCS = exposureAverageCS;
    handles.exposureCB = exposureCB;
    handles.postprocCB = postprocCB;
    handles.proceduralColorLut = proceduralColorLut;
}

} // namespace fbzz::renderer
