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
/// LUT (色の対応表) の 1 辺の格子数。32x32x32 の 3D テクスチャで、R・G・B の各軸を 32 段階に区切って変換後の色を持つ。
constexpr uint32_t PROCEDURAL_LUT_SIZE = 32u;

uint64_t HashLutSettings(const renderer::LUTColorGradingSettings& settings)
{
    // 色調整の設定 (コントラスト・彩度・色相・色温度・色合い) から 64 ビットのハッシュ値を作る。
    // 設定が変わったときだけ LUT を作り直すため、前回の値と比べる目印にする。
    // 手順: 各値のビット列を FNV-1a (単純で速いハッシュ法) で混ぜていく。
    uint64_t hash = ::fbzz::util::FNV1A_64_OFFSET_BASIS;
    // 1 つの float 値のビット列を、ハッシュへ混ぜるラムダ (その場で定義する小さな関数)。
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
    // 色調整の設定から、32x32x32 の色変換 LUT (入力の色 -> 出力の色の対応表) を CPU で計算して作る。
    // 画面にどう効くか: Composite がこの表を引くだけで、色相・色温度・コントラスト・彩度の調整をまとめて適用できる。
    // 呼ばれる時期: 設定が変わったとき (Prepare から)。
    // 度からラジアンへ変換するための円周率。色相のずらし量は度で保存されている。
    constexpr float PI = 3.14159265358979323846f;
    const float angle = settings.hueShift * (PI / 180.0f);
    const float s = std::sin(angle);
    const float c = std::cos(angle);
    // 色相を回す 3x3 の行列 (RGB に掛けると色相が角度ぶん回る)。
    const float hue[3][3] = {
        { 0.299f + 0.701f*c + 0.168f*s, 0.587f - 0.587f*c + 0.330f*s, 0.114f - 0.114f*c - 0.497f*s },
        { 0.299f - 0.299f*c - 0.328f*s, 0.587f + 0.413f*c + 0.035f*s, 0.114f - 0.114f*c + 0.292f*s },
        { 0.299f - 0.300f*c + 1.250f*s, 0.587f - 0.588f*c - 1.050f*s, 0.114f + 0.886f*c - 0.203f*s },
    };
    // 色温度 (青っぽい-赤っぽい) と色合い (緑-マゼンタ) を、R・G・B の倍率に直したもの。0 未満にならないよう下限 0 で止める。
    const float balance[3] = {
        (std::max)(1.0f + settings.temperature * 0.08f - settings.tint * 0.03f, 0.0f),
        (std::max)(1.0f + settings.tint * 0.06f, 0.0f),
        (std::max)(1.0f - settings.temperature * 0.08f - settings.tint * 0.03f, 0.0f),
    };

    // 結果の入れ物。1 画素 = RGBA の 4 バイトで、全格子ぶんを確保する。
    std::vector<uint8_t> pixels(PROCEDURAL_LUT_SIZE * PROCEDURAL_LUT_SIZE * PROCEDURAL_LUT_SIZE * 4u);
    // 0〜1 の小数を 0〜255 の整数へ変換するラムダ (UNORM = 0〜1 に正規化した整数形式)。範囲外は 0〜1 に切り詰める。
    const auto toUnorm = [](float value) {
        return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    };
    // 格子の番号 (0〜31) を 0〜1 の色の値へ直すための分母。
    const float denominator = static_cast<float>(PROCEDURAL_LUT_SIZE - 1u);
    // R・G・B のすべての組み合わせを順に調べ、変換後の色を格子ごとに書く。メモリの並びは R が最も速く変わる順 (x=R, y=G, z=B)。
    for (uint32_t b = 0; b < PROCEDURAL_LUT_SIZE; ++b) {
        for (uint32_t g = 0; g < PROCEDURAL_LUT_SIZE; ++g) {
            for (uint32_t r = 0; r < PROCEDURAL_LUT_SIZE; ++r) {
                // この格子点に対応する入力色 (0〜1)。
                const float input[3] = { r / denominator, g / denominator, b / denominator };
                // 1. 色温度と色合いの倍率を掛ける。
                const float balanced[3] = {
                    input[0] * balance[0], input[1] * balance[1], input[2] * balance[2]
                };
                // 2. 色相を回す行列を掛ける。
                float color[3] = {
                    hue[0][0]*balanced[0] + hue[0][1]*balanced[1] + hue[0][2]*balanced[2],
                    hue[1][0]*balanced[0] + hue[1][1]*balanced[1] + hue[1][2]*balanced[2],
                    hue[2][0]*balanced[0] + hue[2][1]*balanced[1] + hue[2][2]*balanced[2],
                };
                for (float& channel : color) {
                    // 3. コントラスト: 中間の 0.5 を中心に、明暗の差を広げる (または縮める)。
                    channel = (channel - 0.5f) * (1.0f + settings.contrast) + 0.5f;
                }
                // 4. 彩度: 明るさ (輝度。人の目に合わせた R・G・B の重み付き和) を基準に、色の鮮やかさを増減する。
                const float luma = color[0] * 0.2126f + color[1] * 0.7152f + color[2] * 0.0722f;
                for (float& channel : color) {
                    channel = luma + (channel - luma) * settings.saturation;
                }

                // 結果を書き込む位置 (4 バイト単位)。
                const size_t index = ((static_cast<size_t>(b) * PROCEDURAL_LUT_SIZE + g) *
                                      PROCEDURAL_LUT_SIZE + r) * 4u;
                pixels[index + 0] = toUnorm(color[0]);
                pixels[index + 1] = toUnorm(color[1]);
                pixels[index + 2] = toUnorm(color[2]);
                // アルファ (不透明度) は常に 255 (不透明)。
                pixels[index + 3] = 255u;
            }
        }
    }
    return pixels;
}
}

void PostProcessResources::CreateResources(ResourceManager& resources)
{
    // ポストプロセス全体で使うシェーダー・定数バッファ・パイプライン設定 (PSO) を作る。
    // 呼ばれる時期: レンダラーの初期化時に 1 回。
    // シェーダーは、パスごとにファイル名を指定して読み込む (読み込み済みなら共有キャッシュから返る)。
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
    // LUT はまだ作っていないので、ハッシュを 0 に戻す。
    proceduralColorLutHash = 0u;
    // 自動露出のバッファはビュー単位 (ViewRenderTargets) で確保する。シェーダーだけ共有。
    // 自動露出のシェーダー。ヒストグラムの作成と平均の計算の 2 つ。
    exposureHistogramCS = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/ExposureHistogram.cs.hlsl");
    exposureAverageCS = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/ExposureAverage.cs.hlsl");
    // 定数バッファ (CPU から GPU へ値を渡す領域) を 2 つ作る。1 つは自動露出用、もう 1 つはポストプロセス共通。
    exposureCB = resources.Buffers().CreateConstant(sizeof(AutoExposureCB));
    postprocCB = resources.Buffers().CreateConstant(sizeof(PostProcCB));
    // taaPSO: OPAQUE — TAA は ping-pong バッファへ上書きするため α ブレンドは不要
    // PSO = 描画の設定 (ラスタライザ・ブレンド・深度) を 1 つにまとめた GPU のオブジェクト。
    taaPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_OFF
    });
    // lensFlarePSO: ADDITIVE — ゴーストはフレアを HDR バッファに加算合成する
    // レンズフレア用の PSO。深度は使わず、ブレンドは加算 (HDR に光を足す)。
    lensFlarePSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::ADDITIVE,
        renderer::DepthMode::DEPTH_OFF
    });
}

void PostProcessResources::ReleaseResources(ResourceManager& resources)
{
    // 作ったシェーダーのハンドル・PSO・バッファ・LUT を解放する。
    // 呼ばれる時期: レンダラーの終了時、またはデバイスを作り直すとき。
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
    // 毎フレームの前処理。LUT カラーグレーディングが有効なら、設定が変わったときだけ色変換 LUT (3D テクスチャ) を作り直す。
    // 変わらなければ何もしないので、毎フレーム呼んでも CPU の負荷は小さい。
    if (!settings.lutColorGrading.enabled) {
        return;
    }
    // 現在の設定のハッシュと、今ある LUT が生きているかを調べる。
    const uint64_t lutHash = HashLutSettings(settings.lutColorGrading);
    const bool lutResourceAlive = resources.Get(proceduralColorLut) != nullptr;
    if (lutResourceAlive && proceduralColorLutHash == lutHash) {
        return;
    }
    if (lutResourceAlive) {
        // 古い LUT を解放して、新しい設定で作り直す。
        resources.Release(proceduralColorLut);
    }
    const std::vector<uint8_t> pixels = GenerateProceduralColorLut(settings.lutColorGrading);
    // CPU で計算した画素を 3D テクスチャとして GPU に送る。
    proceduralColorLut = resources.Textures().Create3D(
        pixels.data(), PROCEDURAL_LUT_SIZE, PROCEDURAL_LUT_SIZE, PROCEDURAL_LUT_SIZE);
    proceduralColorLutHash = lutHash;
}

void PostProcessResources::Bind(RenderPassHandles& handles) const
{
    // 描画パスが使うハンドル (資源への参照番号) の共有表へ、このクラスが持つ資源を登録する。
    // パスは所有者を知らなくても、表から必要なシェーダーやバッファを取り出せる。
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
