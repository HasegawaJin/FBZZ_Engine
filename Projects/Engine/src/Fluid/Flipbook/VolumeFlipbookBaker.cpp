/// @file    VolumeFlipbookBaker.cpp
/// @brief   ボリューム → Flipbook / MV アトラスのベイク状態機械の実装。
/// @author  Hasegawa Jin
/// @date    2026-09-11
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Engine/Fluid/Flipbook/VolumeFlipbookBaker.hpp>

#include <Engine/Asset/Flipbook/BakeFingerprint.hpp>
#include <Engine/Fluid/Baking/FluidBakeBudget.hpp>
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>
#include <Engine/Fluid/Rendering/FluidRenderMath.hpp>
#include <Fluid/Stepping/FluidStepping.hpp>

#include "../../Asset/Flipbook/Atlas/FlipbookImageIO.hpp"

#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Util/Files/EngineAssetPath.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Graphics/Frame/View/Lighting/ColorTemperature.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <objbase.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>

/// @note 焼きの入力は流体のレシピそのもの。この翻訳単位には fluid という名の局所変数
/// @note       (気体か液体かの判定) があり、fluid:: 修飾と食い違うのでここだけ名前を持ち込む。
using namespace fbzz::fluid;

namespace fbzz::asset {
namespace {

constexpr const char* kFillShaderPath = "Assets/Shaders/Bake/VolumeFlipbook/VolumeFill.cs.hlsl";
constexpr const char* kRaymarchShaderPath = "Assets/Shaders/Bake/VolumeFlipbook/VolumeRaymarch.hlsl";
constexpr std::uint32_t kMaxAtlasDimension = 16384;
constexpr std::size_t kMaxAtlasPixels = 16u * 1024u * 1024u;
constexpr float kDegreesToRadians = 3.14159265358979f / 180.0f;
/// @note タイル外周のこの幅 [px] に α がこれ以上あれば «縁にかかっている» とみなす。
constexpr std::uint32_t kEdgeBandPixels = 2;
constexpr float kEdgeAlphaThreshold = 0.02f;

constexpr std::uint32_t kDisplayRaw = 0;
constexpr std::uint32_t kDisplayColor = 1;
constexpr std::uint32_t kDisplayAlpha = 2;

/// @note ComputeCall::srvBuffers の添字 = レジスタ番号 (VolumeFill.cs.hlsl の gPuffs)。
constexpr std::size_t kPuffBufferSlot = renderer::srv::VOLUME_PUFFS;
/// @note VolumeUpload.cs.hlsl の gMediumIn / gVelocityIn (どちらも kComputeStructuredBufferSlots)。
constexpr std::size_t kFluidMediumSlot = renderer::srv::VOLUME_MEDIUM_UPLOAD;
constexpr std::size_t kFluidVelocitySlot = renderer::srv::VOLUME_VELOCITY_UPLOAD;
/// @note CPU の流体は上げすぎると 1 コマに数秒かかる (96³ ≈ 88 万セル)。GPU は 3D テクスチャの VRAM で決まる
/// @note (ソルバーが 13 枚 + ここで 2 枚。RGBA16F の 160³ で合計 ≈ 490 MB)。
constexpr int kMaxFluidResolution = 96;
constexpr int kMaxVolumeResolution = 160;
constexpr int kMaxSupersampling = 3;
/// @note RT に横へ並べるタイルの数: [色 | 速度 | 6-way Positive | 6-way Negative]。
constexpr std::uint32_t kRaymarchTiles = 6;
constexpr const char* kUploadShaderPath = "Assets/Shaders/Bake/VolumeFlipbook/VolumeUpload.cs.hlsl";

/// @note VolumeUpload.cs.hlsl の cbuffer と 1:1。
struct alignas(16) UploadConstants {
    std::uint32_t resolution; ///< ボリュームの 1 辺のボクセル数。
    std::uint32_t pad[3]; ///< 16 バイト境界へ揃える予約。
};
static_assert(sizeof(math::Vector4) == 16, "VolumeUpload.cs.hlsl reads this as a StructuredBuffer of float4.");

/// @note VolumeRaymarch.hlsl の cbuffer と 1:1。
struct alignas(16) RaymarchConstants {
    float camRight[3]; ///< カメラの右方向 (ワールド空間)。
    float halfExtent; ///< 投影範囲の半幅 [bake 単位]。
    float camUp[3]; ///< カメラの上方向 (ワールド空間)。
    std::uint32_t tileSize; ///< 1 タイルの 1 辺 [px]。
    float camForward[3]; ///< カメラの前方向 (ワールド空間)。
    std::uint32_t raySteps; ///< 視線方向の積分の刻み数。
    float toLight[3]; ///< 光源へ向かう単位ベクトル。
    std::uint32_t shadowSteps; ///< 影の積分の刻み数。
    float lightColor[3]; ///< 光の色。
    float extinction; ///< 媒質の消散係数。
    float ambient[3]; ///< 環境光の色。
    float emissionIntensity; ///< 発光の強さ。
    std::uint32_t displayMode; ///< 0 ならベイク用の生値、1 ならプレビュー (色)、2 ならプレビュー (α)。
    float anisotropy; ///< 散乱の異方性。
    float previewMotionScale; ///< プレビューでの速度の見え方の倍率。
    std::uint32_t background; ///< プレビューの背景。0 が暗、1 が明、2 がチェッカー。
    float exposure; ///< 露出。
    float liquidThreshold; ///< 液体と判定する割合のしきい値。
    float liquidSoftness; ///< 液体の表面のぼかし幅。
    float liquidExtinction; ///< 液体の消散係数。
    float liquidSpecular; ///< 液体の鏡面の強さ。
    float liquidGloss; ///< 液体の鏡面の鋭さ。
    float liquidFresnelF0; ///< 液体のフレネル反射の垂直入射値 F0。
    float voxelSize; ///< 1 ボクセルの幅 [bake 単位]。
    float albedoRamp[kVolumeRampStops][4];
    float emissionRamp[kVolumeRampStops][4];
    std::uint32_t sixWay; ///< 1 なら 6 方向ライトマップをタイル 2 と 3 に描く。
    std::uint32_t octaves; ///< 多重散乱の段数。1 は単散乱。
    std::uint32_t blackbody; ///< 1 なら発光の色を黒体放射で決める。
    std::uint32_t frameIndex; ///< 標本位置のずれをコマごとに変えるためのコマ番号。
    float skyOcclusion; ///< 環境光を上の煙が遮る割合。
    float detailStrength; ///< 格子より細かい起伏の強さ。0 で無効。
    float detailScale; ///< 起伏の空間スケール。
    float detailPeriod; ///< 起伏を流れに乗せて入れ替える周期 [s]。
    float time; ///< このコマの時刻 [s]。
    float kelvinMin; ///< 黒体放射の色の下限の色温度 [K]。これより冷たい所もこの温度の色にする。
    float kelvinMax; ///< 温度 1 に当たる色温度 [K]。
    std::uint32_t distortion; ///< 1 なら色の代わりに歪みマップの生値を描く。
    float distortionScale; ///< 歪みのプレビューの符号化にだけ使う倍率。
    std::uint32_t fireEmission; ///< 1 なら Fire の放射を密度と独立して積分する。
    float fireEmissionExtinction; ///< Fire の 6 方向マスクと速度の重みに使う係数。放射には掛けない。
    float distortionPad; ///< 16 バイト境界へ揃える予約。
    float blackbodyLutMaxKelvin; ///< 黒体放射の色テーブルが表す色温度の上限 [K]。
    float blackbodyLutPad[3]; ///< 16 バイト境界へ揃える予約。
    float blackbodyColorLut[kFluidFireColorLutSamples][4];
};
static_assert(sizeof(RaymarchConstants) == 4448, "Must match the cbuffer in VolumeRaymarch.hlsl.");

/// @note WIC (PNG の書き出し) は呼び出しスレッドで COM が初期化されている必要がある。
struct ComScope {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED); ///< CoInitializeEx の結果。成功したときだけ CoUninitialize を対にする。
    ~ComScope()
    {
        if (SUCCEEDED(result)) {
            CoUninitialize();
        }
    }
};

/// @brief 1 枚のアトラスを PNG と DDS (と各 .meta) で書くときの設定。
struct AtlasFileSpec {
    const char* stem; ///< 出力のベース名へ付ける接尾辞 (拡張子の前)。
    TextureType type; ///< .meta に書くテクスチャ種別。
    TextureCompression pngCompression; ///< PNG の .meta に書く圧縮。
    TextureCompression ddsCompression; ///< DDS の .meta に書く圧縮。
    AlphaMode alpha; ///< .meta に書くアルファの扱い。
    FlipbookMipContent mips; ///< DDS のミップを作るときの画素の意味。
    detail::FlipbookDdsCompression codec; ///< DDS の圧縮方式。
};

/// @brief base + stem の PNG・.meta・DDS・.meta を順に書く。1 つでも失敗したら止めて false (理由は error)。
bool WriteAtlasFiles(const std::filesystem::path& base, const AtlasFileSpec& spec,
                     const std::vector<std::uint8_t>& pixels, const detail::FlipbookAtlasSize& size,
                     const std::atomic<bool>* cancel, std::string& error)
{
    // 1 枚のアトラスを PNG と DDS で書く。呼ばれるスレッド: WriteOutputs を走らせているエンコード用のワーカー (std::async のスレッド)。
    // pixels はベイカーが持つアトラスのバッファへの const 参照。ワーカーが読んでいる間、メインスレッドは書き換えない (Encoding 状態の間は IsBusy で他の操作を断っている)。
    // cancel は DDS の圧縮が途中で止まれるようにするためのフラグ。メインスレッドが立てる。
    const auto path = [&](const char* extension) {
        return std::filesystem::path(base.string() + spec.stem + extension);
    };
    return detail::SavePngRgba8(path(".png"), size.width, size.height, pixels, error)
        && detail::SaveTextureMeta(path(".png"), spec.type, spec.pngCompression, spec.alpha, false, error)
        && detail::SaveFlipbookDds(path(".dds"), size, pixels, { spec.mips, spec.codec, cancel }, error)
        && detail::SaveFlipbookMeta(path(".dds"), spec.type, spec.ddsCompression, spec.alpha, error);
}

void Store(float (&out)[3], const math::Vector3& v)
{
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
}

std::uint8_t ToUnorm8(float value)
{
    return static_cast<std::uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
}

/// @note 位置は [0,1] に収め、前の点より手前へ戻らないよう揃える (シェーダーは昇順を前提に区間を探す)。
float RampPosition(const VolumeColorRamp& ramp, int index, float previous)
{
    return (std::max)(previous, std::clamp(ramp.stops[static_cast<std::size_t>(index)].position, 0.0f, 1.0f));
}

void StoreRamp(float (&out)[kVolumeRampStops][4], const VolumeColorRamp& ramp)
{
    float previous = 0.0f;
    for (int i = 0; i < kVolumeRampStops; ++i) {
        const VolumeRampStop& stop = ramp.stops[static_cast<std::size_t>(i)];
        previous = RampPosition(ramp, i, previous);
        out[i][0] = (std::max)(stop.color.x, 0.0f);
        out[i][1] = (std::max)(stop.color.y, 0.0f);
        out[i][2] = (std::max)(stop.color.z, 0.0f);
        out[i][3] = previous;
    }
}

/// @brief 1 回のレイマーチごとに変わる値 (タイル・解像度・表示・時刻・コマ番号・表示専用カメラ)。
struct RaymarchFrame {
    std::uint32_t tileSize; ///< 1 タイルの 1 辺 [px]。
    std::uint32_t volumeResolution; ///< ボリュームの 1 辺のボクセル数。
    std::uint32_t displayMode; ///< 0 ならベイク用の生値、1 ならプレビュー (色)、2 ならプレビュー (α)。
    std::uint32_t background; ///< プレビューの背景。0 が暗、1 が明、2 がチェッカー。
    float time; ///< このコマの時刻 [s]。
    std::uint32_t frameIndex; ///< 標本位置のずれをコマごとに変えるためのコマ番号。
    const VolumeFlipbookCamera* cameraOverride; ///< 非 null ならベイク設定の撮影基底の代わりに使う表示専用カメラ。
};

RaymarchConstants BuildRaymarchConstants(const VolumeFlipbookBakeSettings& settings, const RaymarchFrame& frame,
                                          const FluidFireColorLut& fireColorLut)
{
    VolumeFlipbookCamera camera = ComputeVolumeFlipbookCamera(settings);
    if (frame.cameraOverride != nullptr) {
        camera.right = frame.cameraOverride->right;
        camera.up = frame.cameraOverride->up;
        camera.forward = frame.cameraOverride->forward;
    }
    RaymarchConstants constants{};
    Store(constants.camRight, camera.right);
    Store(constants.camUp, camera.up);
    Store(constants.camForward, camera.forward);
    Store(constants.toLight, camera.toLight);
    Store(constants.lightColor, settings.lightColor);
    Store(constants.ambient, settings.ambient);
    StoreRamp(constants.albedoRamp, settings.albedoRamp);
    StoreRamp(constants.emissionRamp, settings.emissionRamp);
    constants.liquidThreshold = (std::max)(settings.liquid.threshold, 0.0f);
    // 0 だと smoothstep の両端が一致して割り算が壊れる。
    constants.liquidSoftness = (std::max)(settings.liquid.softness, 0.005f);
    constants.liquidExtinction = (std::max)(settings.liquid.extinction, 0.0f);
    constants.liquidSpecular = (std::max)(settings.liquid.specular, 0.0f);
    constants.liquidGloss = std::clamp(settings.liquid.gloss, 1.0f, 2048.0f);
    constants.liquidFresnelF0 = std::clamp(settings.liquid.fresnelF0, 0.0f, 1.0f);
    constants.voxelSize = 2.0f / static_cast<float>((std::max)(frame.volumeResolution, 1u));
    constants.halfExtent = (std::max)(settings.halfExtent, 0.05f);
    constants.tileSize = frame.tileSize;
    constants.raySteps = static_cast<std::uint32_t>(std::clamp(settings.raySteps, 8, 512));
    constants.shadowSteps = static_cast<std::uint32_t>(std::clamp(settings.shadowSteps, 1, 64));
    constants.extinction = (std::max)(settings.extinction, 0.0f);
    constants.emissionIntensity = (std::max)(settings.emissionIntensity, 0.0f);
    constants.exposure = (std::max)(settings.exposure, 1.0e-3f);
    constants.displayMode = frame.displayMode;
    constants.anisotropy = std::clamp(settings.anisotropy, -0.95f, 0.95f);
    // 1 秒でタイルの 1/4 動く速さを色の振り切りにする。見て分かる程度の目安でよい。
    constants.previewMotionScale = 2.0f;
    constants.background = frame.background;
    constants.sixWay = settings.sixWayLightmaps && !settings.distortion ? 1u : 0u;
    constants.distortion = settings.distortion ? 1u : 0u;
    constants.distortionScale = (std::max)(settings.distortionScale, 0.0f);
    constants.fireEmission = settings.fireEmission ? 1u : 0u;
    constants.fireEmissionExtinction = (std::max)(settings.fireEmissionExtinction, 0.0f);
    constants.octaves = static_cast<std::uint32_t>(std::clamp(settings.scatteringOctaves, 1, 8));
    constants.blackbody = settings.blackbodyEmission ? 1u : 0u;
    constants.frameIndex = frame.frameIndex;
    constants.skyOcclusion = std::clamp(settings.skyOcclusion, 0.0f, 1.0f);
    constants.detailStrength = (std::max)(settings.detailStrength, 0.0f);
    constants.detailScale = (std::max)(settings.detailScale, 0.1f);
    constants.detailPeriod = (std::max)(settings.detailPeriod, 0.05f);
    constants.time = frame.time;
    constants.kelvinMin = std::clamp(settings.blackbodyMinKelvin, 500.0f, 15000.0f);
    constants.kelvinMax = (std::max)(std::clamp(settings.blackbodyMaxKelvin, 500.0f, 15000.0f), constants.kelvinMin);
    constants.blackbodyLutMaxKelvin = fireColorLut.MaxKelvin();
    for (std::size_t i = 0; i < kFluidFireColorLutSamples; ++i) {
        const math::Vector3& chroma = fireColorLut.Samples()[i];
        constants.blackbodyColorLut[i][0] = chroma.x;
        constants.blackbodyColorLut[i][1] = chroma.y;
        constants.blackbodyColorLut[i][2] = chroma.z;
        constants.blackbodyColorLut[i][3] = 0.0f;
    }
    return constants;
}

math::Vector4 Lerp4(const math::Vector4& from, const math::Vector4& to, float t)
{
    return { from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t, from.z + (to.z - from.z) * t,
             from.w + (to.w - from.w) * t };
}

/// @note xyz が «w の覆いの中身» の値。覆いの無い側の値 (空の場所の 0) を持ち込まないよう、覆いで重み付けする。
math::Vector4 LerpStraight(const math::Vector4& from, const math::Vector4& to, float t)
{
    const float fromWeight = from.w * (1.0f - t);
    const float toWeight = to.w * t;
    const float coverage = fromWeight + toWeight;
    if (coverage <= 1.0e-6f) {
        return Lerp4(from, to, t);
    }
    const float inverse = 1.0f / coverage;
    return { (from.x * fromWeight + to.x * toWeight) * inverse, (from.y * fromWeight + to.y * toWeight) * inverse,
             (from.z * fromWeight + to.z * toWeight) * inverse, coverage };
}

/// @note GPU のソルバー (気体 / 液体) を frame コマ目まで追いつかせる。1 Tick に進められる分だけ進め、届いたら true。
template <typename Solver>
bool CatchUpGpuSolver(Solver& solver, renderer::IRenderer& renderer, renderer::ResourceManager& resources, int frame)
{
    solver.BeginTick();
    while (solver.SolvedFrame() < frame && solver.StepFrame(renderer, resources)) {}
    return solver.SolvedFrame() >= frame;
}

bool LoadRecipeByPath(const std::string& path, FluidRecipe& recipe, std::string& outError)
{
    const std::string file = path.empty() ? std::string{} : AssetManager::ResolveAssetPath(path);
    std::string loadError;
    if (file.empty() || !LoadFluidRecipe(file, recipe, &loadError)) {
        outError = "Cannot load the .fluid: " + path;
        if (!loadError.empty()) {
            outError += " (" + loadError + ")";
        }
        return false;
    }
    return true;
}

bool LoadBakeRecipe(const VolumeFlipbookBakeSettings& settings, FluidRecipe& recipe, std::string& outError)
{
    return LoadRecipeByPath(settings.fluidRecipePath, recipe, outError);
}

}

math::Vector3 EvaluateVolumeRamp(const VolumeColorRamp& ramp, float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    float previous = RampPosition(ramp, 0, 0.0f);
    if (t <= previous) {
        return ramp.stops[0].color;
    }
    for (int i = 1; i < kVolumeRampStops; ++i) {
        const float position = RampPosition(ramp, i, previous);
        if (t <= position) {
            const float f = std::clamp((t - previous) / (std::max)(position - previous, 1.0e-5f), 0.0f, 1.0f);
            return math::Vector3::Lerp(ramp.stops[static_cast<std::size_t>(i - 1)].color,
                                       ramp.stops[static_cast<std::size_t>(i)].color, f);
        }
        previous = position;
    }
    return ramp.stops[kVolumeRampStops - 1].color;
}

VolumeColorRamp EvenVolumeRamp(const math::Vector3& c0, const math::Vector3& c1,
                               const math::Vector3& c2, const math::Vector3& c3)
{
    VolumeColorRamp ramp;
    ramp.stops = { VolumeRampStop{ c0, 0.0f }, VolumeRampStop{ c1, 1.0f / 3.0f },
                   VolumeRampStop{ c2, 2.0f / 3.0f }, VolumeRampStop{ c3, 1.0f } };
    return ramp;
}

VolumeColorRamp UniformVolumeRamp(const math::Vector3& color)
{
    return EvenVolumeRamp(color, color, color, color);
}

VolumeColorRamp DefaultFireRamp()
{
    return EvenVolumeRamp({ 0.0f, 0.0f, 0.0f }, { 0.9f, 0.08f, 0.01f }, { 1.0f, 0.45f, 0.06f }, { 1.0f, 0.9f, 0.6f });
}

VolumeFlipbookCamera ComputeVolumeFlipbookCamera(const VolumeFlipbookBakeSettings& settings)
{
    // DirectX の左手系: yaw 0 で +Z を向き、+X が画面右。
    const float yaw = settings.cameraYawDegrees * kDegreesToRadians;
    const float lightYaw = settings.lightYawDegrees * kDegreesToRadians;
    const float lightPitch = settings.lightPitchDegrees * kDegreesToRadians;

    VolumeFlipbookCamera camera;
    camera.forward = { std::sin(yaw), 0.0f, std::cos(yaw) };
    camera.up = math::Vector3::UP;
    camera.right = math::Vector3::Cross(math::Vector3::UP, camera.forward);
    camera.toLight = math::Vector3{ std::cos(lightPitch) * std::sin(lightYaw), std::sin(lightPitch),
                                    -std::cos(lightPitch) * std::cos(lightYaw) }
                         .NormalizedOr(math::Vector3::UP);
    return camera;
}

bool VolumeBakeLoops(const VolumeFlipbookBakeSettings& settings)
{
    if (settings.sourceKind == VolumeSourceKind::Analytic) {
        return VolumeSourceLoops(settings.source);
    }
    return settings.fluidLoop;
}

int VolumeLoopOverlapFrames(const VolumeFlipbookBakeSettings& settings)
{
    if (settings.sourceKind != VolumeSourceKind::Fluid || !settings.fluidLoop) {
        return 0;
    }
    // Begin と同じ範囲へ丸めてから数える (焼く前の見積もりと実際の焼きで数がずれないように)。
    const int frames = std::clamp(settings.source.frameCount, 2, 256);
    return fluid::FluidLoopOverlapFrames(frames, true, settings.fluidLoopBlendFraction);
}

float VolumeLoopKeepWeight(int index, int overlap)
{
    return fluid::FluidLoopKeepWeight(index, overlap);
}

math::Vector4 EncodeVolumeDistortion(math::Vector2 screenVelocity, float coverage, float scale)
{
    return EncodeFluidDistortion(screenVelocity, coverage, scale);
}

VolumeFramingReport AnalyzeVolumeFraming(const VolumeFlipbookBakeSettings& settings)
{
    VolumeFramingReport report;
    // 流体の形は解くまで分からない。構図はプレビューで確かめてもらう。
    if (settings.sourceKind == VolumeSourceKind::Fluid) {
        report.frameIssues.assign(static_cast<std::size_t>(std::clamp(settings.source.frameCount, 1, 256)), 0);
        return report;
    }
    const int frames = std::clamp(settings.source.frameCount, 1, 256);
    const float frameDt = (std::max)(settings.source.frameDt, 1.0e-4f);
    const float halfExtent = (std::max)(settings.halfExtent, 0.05f);
    const VolumeFlipbookCamera camera = ComputeVolumeFlipbookCamera(settings);
    const std::vector<VolumePuff> puffs = BuildVolumePuffs(settings.source);
    const float start = ResolveVolumeStartTime(settings.source);

    report.frameIssues.assign(static_cast<std::size_t>(frames), 0);
    for (int frame = 0; frame < frames; ++frame) {
        const float time = start + static_cast<float>(frame) * frameDt;
        std::uint8_t issues = 0;
        const std::uint32_t live = CountLiveVolumePuffs(puffs, time);
        report.maxLivePuffs = (std::max)(report.maxLivePuffs, live);
        if (live > kVolumeFillMaxPuffs) {
            issues |= kFramingTooManyPuffs;
        }
        for (const VolumeBound& bound : CollectVisibleVolumeBounds(puffs, settings.noise, time)) {
            const math::Vector3& c = bound.center;
            const float r = bound.radius;
            if ((std::max)({ std::fabs(c.x), std::fabs(c.y), std::fabs(c.z) }) + r > 1.0f) {
                issues |= kFramingCutByVolumeBox;
            }
            const float screenX = std::fabs(math::Vector3::Dot(c, camera.right));
            const float screenY = std::fabs(math::Vector3::Dot(c, camera.up));
            if ((std::max)(screenX, screenY) + r > halfExtent) {
                issues |= kFramingCutByTileEdge;
            }
        }
        report.frameIssues[static_cast<std::size_t>(frame)] = issues;
        if (issues & kFramingCutByVolumeBox) {
            ++report.boxCutFrames;
        }
        if (issues & kFramingCutByTileEdge) {
            ++report.tileCutFrames;
        }
        if (issues & kFramingTooManyPuffs) {
            ++report.overflowFrames;
        }
    }
    return report;
}

bool VolumeFlipbookBaker::EnsureGpu(renderer::ResourceManager& resources, std::uint32_t volumeResolution,
                                    std::uint32_t tileSize, std::string& outError)
{
    BindGpuOwner(resources);

    if (!m_fillShader.IsValid()) {
        m_fillShader = resources.Shaders().Load(util::path_util::ToUtf8(util::ResolveEngineAssetPath(kFillShaderPath)));
    }
    if (!m_raymarchShader.IsValid()) {
        m_raymarchShader = resources.Shaders().Load(util::path_util::ToUtf8(util::ResolveEngineAssetPath(kRaymarchShaderPath)));
    }
    if (!m_fillShader.IsValid() || !m_raymarchShader.IsValid()) {
        outError = "Cannot load the bake shaders (Assets/Shaders/Bake/VolumeFlipbook).";
        return false;
    }
    if (!m_pipeline.IsValid()) {
        m_pipeline = resources.Pipelines().Create({ renderer::RasterizerMode::SOLID_NOCULL,
                                                     renderer::BlendMode::OPAQUE_BLEND,
                                                     renderer::DepthMode::DEPTH_OFF });
    }
    if (!m_fillConstants.IsValid()) {
        m_fillConstants = resources.Buffers().CreateConstant(sizeof(VolumeFillHeader));
    }
    if (!m_raymarchConstants.IsValid()) {
        m_raymarchConstants = resources.Buffers().CreateConstant(sizeof(RaymarchConstants));
    }
    if (!m_pipeline.IsValid() || !m_fillConstants.IsValid() || !m_raymarchConstants.IsValid()) {
        outError = "Cannot create the bake pipeline or constant buffer.";
        return false;
    }
    for (auto& buffer : m_puffBuffers) {
        if (!buffer.IsValid()) {
            buffer = resources.Buffers().CreateStructured(nullptr, kVolumeFillMaxPuffs, sizeof(VolumeFillPuffGpu));
        }
        if (!buffer.IsValid()) {
            outError = "Cannot create the StructuredBuffer for puffs.";
            return false;
        }
    }

    if (m_volumeResolution != volumeResolution) {
        m_medium.Reset();
        m_velocity.Reset();
        m_medium = resources.RenderTargets().CreateComputeTexture3D(volumeResolution, volumeResolution, volumeResolution);
        m_velocity = resources.RenderTargets().CreateComputeTexture3D(volumeResolution, volumeResolution, volumeResolution);
        m_volumeResolution = volumeResolution;
    }
    if (!m_medium.IsValid() || !m_velocity.IsValid()) {
        m_volumeResolution = 0;
        outError = "This backend does not support writable 3D textures.";
        return false;
    }

    if (m_tileSize != tileSize) {
        m_target.Reset();
        m_target = resources.RenderTargets().Create(tileSize * kRaymarchTiles, tileSize,
                                                renderer::RenderTargetDesc{ 1, renderer::Format::RGBA16F, false });
        m_tileSize = tileSize;
        m_previewTile = 0;
    }
    if (!m_target.IsValid()) {
        m_tileSize = 0;
        outError = "Cannot create the bake render target.";
        return false;
    }
    return true;
}

bool VolumeFlipbookBaker::Begin(const VolumeFlipbookBakeSettings& settings,
                                renderer::ResourceManager& resources, std::string& outError)
{
    if (IsBusy()) {
        outError = "A bake is already running.";
        return false;
    }
    BindGpuOwner(resources);
    // 焼きとプレビューで CPU のソルバーが 2 本同時に回ると、焼きが取り分を奪われて倍近く遅くなる。
    m_fluidPreview.Cancel();
    if (!ApplyBakeSettings(settings, outError)) {
        return false;
    }
    FluidRecipe recipe;
    if (m_settings.sourceKind == VolumeSourceKind::Fluid && !LoadBakeRecipe(m_settings, recipe, outError)) {
        return false;
    }
    if (!SelectBakeSolver(resources, recipe, outError) || !OpenBakeSource(recipe, outError)
        || !PrepareBakeAtlas(resources, outError)) {
        return false;
    }
    ResetBakeState();
    return true;
}

bool VolumeFlipbookBaker::ApplyBakeSettings(const VolumeFlipbookBakeSettings& settings, std::string& outError)
{
    m_settings = settings;
    m_settings.source.frameCount = std::clamp(settings.source.frameCount, 2, 256);
    m_settings.source.frameDt = std::clamp(settings.source.frameDt, 1.0f / 240.0f, 1.0f);
    m_settings.volumeResolution = std::clamp(settings.volumeResolution, 16, kMaxVolumeResolution);
    m_settings.tileSize = std::clamp(settings.tileSize, 32, 1024);
    if (m_settings.outputDirectory.empty()) {
        outError = "There is no output destination.";
        return false;
    }
    // 歪みマップは色の代わりに焼くもので、6 方向の陰影は意味を持たない。
    if (m_settings.distortion) {
        m_settings.sixWayLightmaps = false;
    }
    return true;
}

void VolumeFlipbookBaker::ReleasePreviewForGpuBake(renderer::ResourceManager& resources)
{
    // 焼いている間はプレビュー用の格子と粒子を返す (160³ だと 2 つで 600 MB 近くになる)。
    m_fluidGpuPreview.Release(resources);
    m_liquidGpuPreview.Release(resources);
    m_previewOpen.reset();
    m_previewFailed.reset();
    m_previewResolution = 0;
    m_previewUsesGpu = false;
    m_previewGpuLiquid = false;
}

bool VolumeFlipbookBaker::SelectBakeSolver(renderer::ResourceManager& resources, const FluidRecipe& recipe,
                                           std::string& outError)
{
    const bool fluid = m_settings.sourceKind == VolumeSourceKind::Fluid;
    const bool liquid = fluid && IsLiquidKind(recipe.kind);
    m_bakeUsesGpu = false;
    m_bakeGpuLiquid = false;
    m_gpuFallbackNote.clear();
    if (!fluid || m_settings.fluidSolver == VolumeFluidSolver::Cpu) {
        return true;
    }
    std::string gpuError;
    const bool ready = liquid
        ? m_liquidGpuBake.Initialize(resources, recipe, m_settings.volumeResolution, m_settings.source.frameDt,
                                     recipe.render.liquidRadiusScale, gpuError)
        : m_fluidGpuBake.Initialize(resources, recipe, m_settings.volumeResolution, m_settings.source.frameDt,
                                    m_settings.fluidDensityScale, gpuError);
    if (ready) {
        m_bakeUsesGpu = true;
        m_bakeGpuLiquid = liquid;
        ReleasePreviewForGpuBake(resources);
        return true;
    }
    if (liquid) {
        m_liquidGpuBake.Release(resources);
    }
    else {
        m_fluidGpuBake.Release(resources);
    }
    const std::string name = liquid ? "The GPU liquid solver" : "The GPU gas solver";
    const std::string reason = gpuError.empty() ? std::string("unknown reason") : gpuError;
    // solver = "gpu" は «GPU で解けたときだけ焼く» という指定。黙って CPU へ落とすと、
    // 同じ .fluid が環境によって別の絵になり、指紋も食い違う。落としてよいのは auto だけ。
    if (m_settings.fluidSolver == VolumeFluidSolver::Gpu) {
        outError = name + " could not be initialized (" + reason
            + "). To bake on the CPU instead, set [bake] solver to \"auto\".";
        return false;
    }
    m_gpuFallbackNote = name + " is unavailable, so the CPU solver was used (" + reason + ")";
    return true;
}

bool VolumeFlipbookBaker::OpenBakeSource(const FluidRecipe& recipe, std::string& outError)
{
    const bool fluid = m_settings.sourceKind == VolumeSourceKind::Fluid;
    if (fluid && !m_bakeUsesGpu) {
        m_settings.volumeResolution = (std::min)(m_settings.volumeResolution, kMaxFluidResolution);
        return m_fluidBake.Open(recipe, m_settings.volumeResolution, m_settings.source.frameDt,
                                m_settings.fluidDensityScale, outError);
    }
    if (!fluid && FindVolumeSource(m_settings.source.preset) == nullptr) {
        outError = "The source is not registered: " + m_settings.source.preset;
        return false;
    }
    return true;
}

bool VolumeFlipbookBaker::PrepareBakeAtlas(renderer::ResourceManager& resources, std::string& outError)
{
    const bool fluid = m_settings.sourceKind == VolumeSourceKind::Fluid;
    m_grid = ComputeFlipbookGrid(m_settings.source.frameCount, m_settings.columns);
    const auto tile = static_cast<std::uint32_t>(m_settings.tileSize);
    m_atlasWidth = tile * static_cast<std::uint32_t>(m_grid.columns);
    m_atlasHeight = tile * static_cast<std::uint32_t>(m_grid.rows);
    if (m_atlasWidth > kMaxAtlasDimension || m_atlasHeight > kMaxAtlasDimension
        || static_cast<std::size_t>(m_atlasWidth) * m_atlasHeight > kMaxAtlasPixels) {
        outError = "The atlas is too large (" + std::to_string(m_atlasWidth) + "x" + std::to_string(m_atlasHeight)
            + "; the maximum is 16384px per side and 16M pixels in total).";
        return false;
    }
    if (!ValidateFluidBakeBudget(EstimateVolumeBakeBudget(m_settings),
                                 std::filesystem::path(m_settings.outputDirectory), outError)) {
        return false;
    }
    // 縮める前の RT は 4 タイル並びなので、横幅が上限を超えない倍率までに抑える。
    m_supersampling = static_cast<std::uint32_t>(std::clamp(m_settings.supersampling, 1, kMaxSupersampling));
    while (m_supersampling > 1 && tile * m_supersampling * kRaymarchTiles > kMaxAtlasDimension) {
        --m_supersampling;
    }
    m_outputTile = tile;
    if (!EnsureGpu(resources, static_cast<std::uint32_t>(m_settings.volumeResolution), tile * m_supersampling, outError)) {
        return false;
    }
    if (fluid && !m_bakeUsesGpu
        && !EnsureFluidGpu(resources, static_cast<std::uint32_t>(m_settings.volumeResolution), outError)) {
        return false;
    }
    return true;
}

void VolumeFlipbookBaker::ResetBakeState()
{
    const bool fluid = m_settings.sourceKind == VolumeSourceKind::Fluid;
    const std::size_t pixelCount = static_cast<std::size_t>(m_atlasWidth) * m_atlasHeight;
    m_colorAtlas.assign(pixelCount * 4, 0);
    if (m_settings.distortion) {
        m_motion = {};
        m_coverage = {};
    } else {
        m_motion.assign(pixelCount, math::Vector2::ZERO);
        m_coverage.assign(pixelCount, 0.0f);
    }
    m_loopOverlap = VolumeLoopOverlapFrames(m_settings);
    m_loopHead.clear();
    m_loopHead.resize(static_cast<std::size_t>(m_loopOverlap));
    if (fluid) {
        m_puffs.clear();
    }
    else {
        m_puffs = BuildVolumePuffs(m_settings.source);
    }
    if (m_settings.sixWayLightmaps) {
        m_sixWayPositive.assign(pixelCount * 4, 0);
        m_sixWayNegative.assign(pixelCount * 4, 0);
        m_sixWayAlbedoColor.assign(pixelCount * 4, 0);
        m_sixWayEmissionColor.assign(pixelCount * 4, 0);
    } else {
        m_sixWayPositive = {};
        m_sixWayNegative = {};
        m_sixWayAlbedoColor = {};
        m_sixWayEmissionColor = {};
    }
    m_clippedTexels = 0;
    m_edgeTouchFrames = 0;
    m_frameIndex = 0;
    m_result = {};
    m_baked = {};
    m_hasBaked = false;
    // 0 コマ目を裏で解き始める。Tick は解けたコマだけを記録する。
    if (fluid && !m_bakeUsesGpu) {
        m_fluidBake.Request(0);
    }
    m_motionBytes = {};
    m_previewTile = 0;
    m_state = VolumeFlipbookBakeState::Recording;
}

void VolumeFlipbookBaker::RecordFrame(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                       const VolumeFlipbookBakeSettings& settings,
                                       const std::vector<VolumePuff>& puffs, const RaymarchView& view, float time)
{
    PackVolumeFill(puffs, settings.noise, m_volumeResolution, time, settings.source.frameDt, m_fill);
    resources.Update(m_fillConstants.Get(), &m_fill.header, sizeof(m_fill.header));
    const auto puffBuffer = m_puffBuffers[m_puffRing].Get();
    m_puffRing = (m_puffRing + 1) % kPuffBufferRing;
    if (!m_fill.puffs.empty()) {
        resources.Update(puffBuffer, m_fill.puffs.data(), m_fill.puffs.size() * sizeof(VolumeFillPuffGpu));
    }

    renderer::ComputeCall compute;
    compute.shader = m_fillShader;
    compute.constantBuffers[renderer::cb::VOLUME_FILL] = m_fillConstants;
    compute.srvBuffers[kPuffBufferSlot] = puffBuffer;
    compute.uavOutputs[renderer::uav::VOLUME_MEDIUM] = m_medium;
    compute.uavOutputs[renderer::uav::VOLUME_VELOCITY] = m_velocity;
    compute.dispatchX = compute.dispatchY = compute.dispatchZ = (m_volumeResolution + 3) / 4;
    renderer.Dispatch(compute, resources);

    RecordRaymarch(renderer, resources, settings, view, time);
}

void VolumeFlipbookBaker::RecordRaymarch(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                           const VolumeFlipbookBakeSettings& settings, const RaymarchView& view,
                                           float time)
{
    const float requestedLutMaxKelvin = settings.blackbodyLutMaxKelvin > 0.0f
        ? settings.blackbodyLutMaxKelvin
        : (std::max)(std::clamp(settings.blackbodyMaxKelvin, 500.0f, 15000.0f), 500.0f) * 4.0f;
    if (std::fabs(m_fireColorLut.MaxKelvin() - requestedLutMaxKelvin) > 1.0e-3f) {
        m_fireColorLut.Reset(requestedLutMaxKelvin);
    }
    const RaymarchFrame frame{ m_tileSize, m_volumeResolution, view.displayMode, view.background, time,
                               m_jitterFrame++, view.cameraOverride };
    const RaymarchConstants raymarch = BuildRaymarchConstants(settings, frame, m_fireColorLut);
    resources.Update(m_raymarchConstants.Get(), &raymarch, sizeof(raymarch));

    renderer.SetRenderTarget(m_target, resources);
    renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
    renderer::DrawCall draw;
    draw.shader = m_raymarchShader;
    draw.pipelineState = m_pipeline;
    draw.vertexCount = 3;
    draw.constantBuffers[renderer::cb::VOLUME_RAYMARCH] = m_raymarchConstants;
    draw.textures[renderer::srv::VOLUME_MEDIUM] = m_medium;
    draw.textures[renderer::srv::VOLUME_VELOCITY] = m_velocity;
    renderer.Submit(draw, resources);
    // DX12 は別の RT へ切り替えたときに初めて RT をシェーダー読み取り状態へ戻す。
    // 読み戻しと ImGui 表示はその状態を前提にしている。
    renderer.SetRenderTarget({}, resources);
}

bool VolumeFlipbookBaker::EnsureFluidGpu(renderer::ResourceManager& resources, std::uint32_t resolution,
                                         std::string& outError)
{
    if (!m_uploadShader.IsValid()) {
        m_uploadShader = resources.Shaders().Load(util::path_util::ToUtf8(util::ResolveEngineAssetPath(kUploadShaderPath)));
    }
    if (!m_uploadConstants.IsValid()) {
        m_uploadConstants = resources.Buffers().CreateConstant(sizeof(UploadConstants));
    }
    if (!m_uploadShader.IsValid() || !m_uploadConstants.IsValid()) {
        outError = "Cannot load the fluid transfer shader (Assets/Shaders/Bake/VolumeFlipbook/VolumeUpload.cs.hlsl).";
        return false;
    }
    if (m_fluidResolution != resolution) {
        for (auto* ring : { &m_fluidMediumBuffers, &m_fluidVelocityBuffers }) {
            for (auto& buffer : *ring) {
                buffer.Reset();
                buffer = {};
            }
        }
        m_fluidResolution = 0;
    }
    const std::uint32_t cells = resolution * resolution * resolution;
    for (std::size_t i = 0; i < kPuffBufferRing; ++i) {
        if (!m_fluidMediumBuffers[i].IsValid()) {
            m_fluidMediumBuffers[i] = resources.Buffers().CreateStructured(nullptr, cells, sizeof(math::Vector4));
        }
        if (!m_fluidVelocityBuffers[i].IsValid()) {
            m_fluidVelocityBuffers[i] = resources.Buffers().CreateStructured(nullptr, cells, sizeof(math::Vector4));
        }
        if (!m_fluidMediumBuffers[i].IsValid() || !m_fluidVelocityBuffers[i].IsValid()) {
            outError = "Cannot create the StructuredBuffer for the fluid.";
            return false;
        }
    }
    m_fluidResolution = resolution;
    return true;
}

void VolumeFlipbookBaker::ReleaseFluidGpu(renderer::ResourceManager&)
{
    // 所有ラッパーが作成元とハンドル世代を照合して返却する。
    m_fluidMediumBuffers = {};
    m_fluidVelocityBuffers = {};
    m_fluidRing = 0;
    m_fluidResolution = 0;
    m_uploadConstants = {};
    m_uploadShader = {};
}

void VolumeFlipbookBaker::RecordFluidFrame(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                            const VolumeFlipbookBakeSettings& settings, const PackedFluidVolume& volume,
                                            const RaymarchView& view, float time)
{
    const auto resolution = static_cast<std::uint32_t>((std::max)(volume.resolution, 0));
    const std::size_t cells = static_cast<std::size_t>(resolution) * resolution * resolution;
    if (resolution == 0 || resolution != m_volumeResolution || resolution != m_fluidResolution
        || volume.medium.size() != cells || volume.velocity.size() != cells) {
        return;
    }

    const UploadConstants constants{ resolution, { 0u, 0u, 0u } };
    resources.Update(m_uploadConstants.Get(), &constants, sizeof(constants));
    const auto medium = m_fluidMediumBuffers[m_fluidRing].Get();
    const auto velocity = m_fluidVelocityBuffers[m_fluidRing].Get();
    m_fluidRing = (m_fluidRing + 1) % kPuffBufferRing;
    resources.Update(medium, volume.medium.data(), cells * sizeof(math::Vector4));
    resources.Update(velocity, volume.velocity.data(), cells * sizeof(math::Vector4));

    renderer::ComputeCall compute;
    compute.shader = m_uploadShader;
    compute.constantBuffers[renderer::cb::VOLUME_UPLOAD] = m_uploadConstants;
    compute.srvBuffers[kFluidMediumSlot] = medium;
    compute.srvBuffers[kFluidVelocitySlot] = velocity;
    compute.uavOutputs[renderer::uav::VOLUME_MEDIUM] = m_medium;
    compute.uavOutputs[renderer::uav::VOLUME_VELOCITY] = m_velocity;
    compute.dispatchX = compute.dispatchY = compute.dispatchZ = (resolution + 3) / 4;
    renderer.Dispatch(compute, resources);
    RecordRaymarch(renderer, resources, settings, view, time);
}

void VolumeFlipbookBaker::RecordPreview(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                        const VolumeFlipbookBakeSettings& settings, float time,
                                        const VolumePreviewOptions& options)
{
    if (IsBusy()) {
        return;
    }
    BindGpuOwner(resources);
    PreviewFrame preview;
    preview.tile = static_cast<std::uint32_t>(std::clamp(settings.tileSize, 32, 1024));
    preview.view.displayMode = options.view == VolumePreviewView::Alpha ? kDisplayAlpha : kDisplayColor;
    preview.view.background = static_cast<std::uint32_t>(options.background);
    preview.view.cameraOverride = options.cameraOverride.has_value() ? &*options.cameraOverride : nullptr;
    if (settings.sourceKind != VolumeSourceKind::Fluid) {
        RecordAnalyticPreview(renderer, resources, settings, preview, time);
        return;
    }
    if (!UpdatePreviewRequest(resources, settings, options)) {
        return;
    }
    RecordFluidPreview(renderer, resources, settings, preview, time);
}

void VolumeFlipbookBaker::FailPreview(const std::string& message)
{
    m_result = {};
    m_result.message = message;
    m_previewPending = false;
    m_previewTile = 0;
}

void VolumeFlipbookBaker::RecordAnalyticPreview(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                                const VolumeFlipbookBakeSettings& settings,
                                                const PreviewFrame& preview, float time)
{
    m_previewPending = false;
    std::string error;
    const auto resolution = static_cast<std::uint32_t>(std::clamp(settings.volumeResolution, 16, kMaxVolumeResolution));
    if (!EnsureGpu(resources, resolution, preview.tile, error)) {
        FailPreview(error);
        return;
    }
    const std::vector<VolumePuff> puffs = BuildVolumePuffs(settings.source);
    RecordFrame(renderer, resources, settings, puffs, preview.view, ResolveVolumeStartTime(settings.source) + time);
    m_previewTile = preview.tile;
}

bool VolumeFlipbookBaker::UpdatePreviewRequest(renderer::ResourceManager& resources,
                                               const VolumeFlipbookBakeSettings& settings,
                                               const VolumePreviewOptions& options)
{
    // 要求を書く前に解けたコマを受け取る。FluidVolumeStream::Busy() は結果を受け取るまで
    // 下がらないため、ここで受け取らないと下の «解いている間は開き直しを待つ» が
    // いつまでも解けなくなる。
    PackedFluidVolume polled;
    if (m_fluidPreview.Poll(polled)) {
        m_fluidPreviewVolume = std::move(polled);
    }

    // 解き直しが要る設定 (解き方・レシピ・解像度・コマの間隔・濃さ) が変わったら開き直す。
    // ここは «要求を書く» だけで、実際に開き直すのは ApplyPendingPreviewSwitch。開き直しは
    // «閉じて解き直す» なので、当てる瞬間を呼び手 (再生の切れ目) が選べないと絵が途中で
    // 飛ぶため分ける。当てられるのは焼いていない・CPU の解きが畳まれている・ゲートが
    // 開いているときだけで、それ以外のフレームは前のソルバーのコマを出したまま次へ回す。
    FluidPreviewKey key;
    key.solver = settings.fluidSolver;
    key.path = settings.fluidRecipePath;
    key.resolution = settings.volumeResolution;
    key.frameDt = settings.source.frameDt;
    key.densityScale = settings.fluidDensityScale;
    // ディスクのレシピを見る呼び出し (recipe = nullptr) の鍵を変えないよう、渡されたときだけ
    // 版数を混ぜる。開き直す頻度は «今編集している中身» を見ているときだけ上がる。
    key.revision = options.recipe != nullptr ? options.recipeRevision : 0;
    m_previewRequested = key;

    if (!HasPendingPreviewSwitch()) {
        return true;
    }
    // 何も開いていないなら «前のソルバーの絵» が無いので、ゲートに関わらず今開く。
    if (!m_previewSwitchAllowed && m_previewOpen.has_value()) {
        return true;
    }
    // Close() は走っている CPU の解きが終わるまで止まる。スライダーを掴んでいる間は
    // 毎フレーム版数が変わるので、そのたびに 1 コマ分 (数百 ms) 待つとエディターごと
    // 固まるため、待たずに畳むよう伝えるだけにして前のコマを映したまま次へ回す。
    if (m_fluidPreview.Busy()) {
        m_fluidPreview.Cancel();
        m_previewPending = true;
        return false;
    }
    std::string error;
    if (!ApplyPendingPreviewSwitch(resources, options.recipe, error)) {
        m_previewFailed = key;
        FailPreview(error);
        return false;
    }
    m_previewFailed.reset();
    return true;
}

void VolumeFlipbookBaker::RecordFluidPreview(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                             const VolumeFlipbookBakeSettings& settings, PreviewFrame preview,
                                             float time)
{
    if (!m_previewOpen.has_value() || m_previewResolution == 0) {
        m_previewPending = false;
        return;
    }
    // 開いているものの刻みで数える。切り替え待ちの間は要求側の値がもう別物になっている。
    preview.frameDt = (std::max)(m_previewOpen->frameDt, 1.0e-4f);
    std::string error;
    if (!EnsureGpu(resources, m_previewResolution, preview.tile, error)
        || (!m_previewUsesGpu && !EnsureFluidGpu(resources, m_previewResolution, error))) {
        FailPreview(error);
        return;
    }

    preview.frame = std::clamp(static_cast<int>(time / preview.frameDt), 0, (std::max)(settings.source.frameCount, 1) - 1);
    if (m_previewUsesGpu) {
        DriveGpuPreview(renderer, resources, settings, preview);
        return;
    }
    DriveCpuPreview(renderer, resources, settings, preview);
}

void VolumeFlipbookBaker::DriveGpuPreview(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                          const VolumeFlipbookBakeSettings& settings, const PreviewFrame& preview)
{
    const auto drive = [&](auto& solver) {
        if (!solver.IsReady()) {
            m_previewPending = false;
            return;
        }
        // GPU は速いので、手前へ戻るときは最初から解き直す (1 Tick に数コマずつ追いつく)。
        if (preview.frame < solver.SolvedFrame()) {
            solver.Restart();
        }
        m_previewPending = !CatchUpGpuSolver(solver, renderer, resources, preview.frame);
        // ソルバーの格子と書き込み先のボリュームは別々に作る。食い違ったまま書くと範囲外になる
        // (CPU 経路の RecordFluidFrame は同じ確認を持っている。GPU 経路にだけ無かった)。
        if (solver.Resolution() != static_cast<int>(m_volumeResolution)) {
            m_previewPending = false;
            return;
        }
        if (solver.SolvedFrame() >= 0) {
            solver.WriteVolumes(renderer, resources, m_medium, m_velocity);
            RecordRaymarch(renderer, resources, settings, preview.view,
                           static_cast<float>(solver.SolvedFrame()) * preview.frameDt);
            m_previewTile = preview.tile;
            m_previewStale = false;
        }
    };
    if (m_previewGpuLiquid) {
        drive(m_liquidGpuPreview);
    }
    else {
        drive(m_fluidGpuPreview);
    }
}

void VolumeFlipbookBaker::DriveCpuPreview(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                          const VolumeFlipbookBakeSettings& settings, const PreviewFrame& preview)
{
    if (!m_fluidPreview.Busy() && m_fluidPreviewVolume.frame != preview.frame) {
        m_fluidPreview.Request(preview.frame);
    }
    m_previewPending = m_fluidPreview.Busy();
    if (m_fluidPreviewVolume.frame >= 0) {
        RecordFluidFrame(renderer, resources, settings, m_fluidPreviewVolume, preview.view,
                         static_cast<float>(m_fluidPreviewVolume.frame) * preview.frameDt);
        m_previewTile = preview.tile;
        m_previewStale = false;
    }
}

bool VolumeFlipbookBaker::ApplyPendingPreviewSwitch(renderer::ResourceManager& resources, const FluidRecipe* recipe,
                                                    std::string& outError)
{
    if (!m_previewRequested.has_value()) {
        return true;
    }
    const FluidPreviewKey key = *m_previewRequested;

    // 開き直しの途中で失敗しても «前のものが開いたまま» には戻せない。先に «何も開いていない» へ倒し、
    // 最後まで通ったときだけ m_previewOpen を書く。
    m_previewOpen.reset();
    m_fluidPreview.Close();
    m_fluidPreviewVolume = {};
    m_previewResolution = 0;
    m_previewUsesGpu = false;
    m_previewGpuLiquid = false;
    m_gpuFallbackNote.clear();
    m_previewNote.clear();
    m_previewNoteFailure = false;
    // RT に残っているのは前のソルバーの絵。新しいコマを描くまで読み戻させない。
    m_previewTile = 0;
    m_previewStale = true;

    // 開けなかった報せは «絵が出ていない»。フォールバックの報せと同じ口で出すと区別できない。
    const auto openFailed = [this, &outError]() {
        m_previewNote = outError;
        m_previewNoteFailure = true;
        return false;
    };

    // レシピはここでだけ読む (気体か液体かで解き方と解像度の上限が決まる)。
    FluidRecipe loaded;
    const FluidRecipe* active = recipe;
    if (active == nullptr) {
        if (!LoadRecipeByPath(key.path, loaded, outError)) {
            return openFailed();
        }
        active = &loaded;
    }
    const float frameDt = (std::max)(key.frameDt, 1.0e-4f);
    int resolution = std::clamp(key.resolution, 16, kMaxVolumeResolution);
    // 気体は解像度が変わらなければ 3D テクスチャ (160³ で 300 MB) をそのまま使い回し、
    // 場を 0 に戻すだけで済む。液体は湧かせ方がレシピで決まるので粒子バッファだけ作り直すが、
    // シェーダー・定数・並べ替えの段は残る。Release を挟むとどちらも全部を確保し直すことになり、
    // 1 手編集するたびに VRAM が波打つため、同じ種類のソルバーは Release せず Initialize し直す。
    if (key.solver != VolumeFluidSolver::Cpu && !OpenGpuPreviewSolver(resources, *active, key, resolution, outError)) {
        return openFailed();
    }
    if (!m_previewUsesGpu) {
        m_fluidGpuPreview.Release(resources);
        m_liquidGpuPreview.Release(resources);
        resolution = std::clamp(key.resolution, 16, kMaxFluidResolution);
        if (!m_fluidPreview.Open(*active, resolution, frameDt, key.densityScale, outError)) {
            return openFailed();
        }
    }
    m_previewResolution = static_cast<std::uint32_t>(resolution);
    m_previewOpen = key;
    return true;
}

bool VolumeFlipbookBaker::OpenGpuPreviewSolver(renderer::ResourceManager& resources, const FluidRecipe& active,
                                               const FluidPreviewKey& key, int resolution, std::string& outError)
{
    const bool liquid = IsLiquidKind(active.kind);
    const float frameDt = (std::max)(key.frameDt, 1.0e-4f);
    std::string gpuError;
    if (liquid) {
        m_fluidGpuPreview.Release(resources);
        m_previewUsesGpu = m_liquidGpuPreview.Initialize(resources, active, resolution, frameDt,
                                                         active.render.liquidRadiusScale, gpuError);
        if (!m_previewUsesGpu) {
            m_liquidGpuPreview.Release(resources);
        }
    } else {
        m_liquidGpuPreview.Release(resources);
        m_previewUsesGpu = m_fluidGpuPreview.Initialize(resources, active, resolution, frameDt,
                                                        key.densityScale, gpuError);
        if (!m_previewUsesGpu) {
            m_fluidGpuPreview.Release(resources);
        }
    }
    if (!m_previewUsesGpu) {
        const std::string name = liquid ? "The GPU liquid solver" : "The GPU gas solver";
        const std::string reason = gpuError.empty() ? std::string("unknown reason") : gpuError;
        // solver = "gpu" なら焼きも通らない。ここだけ CPU の絵を出すと «見えたのに焼けない» になる。
        if (key.solver == VolumeFluidSolver::Gpu) {
            outError = name + " could not be initialized (" + reason
                + "). To preview on the CPU instead, set [bake] solver to \"auto\".";
            return false;
        }
        // 焼きと同じく CPU へ落とす。失敗ではないので描画は続け、理由だけ結果の欄に残す。
        // 気体はここで諦めていたので、一度こけると再起動まで 3D プレビューが戻らなかった。
        m_gpuFallbackNote = name + " is unavailable, so the CPU solver will be used (" + reason + ")";
        m_previewNote = m_gpuFallbackNote;
        m_result = {};
        m_result.message = m_gpuFallbackNote;
    }
    m_previewGpuLiquid = m_previewUsesGpu && liquid;
    return true;
}

void VolumeFlipbookBaker::AllowPreviewSwitch(bool allow) noexcept
{
    m_previewSwitchAllowed = allow;
}

bool VolumeFlipbookBaker::HasPendingPreviewSwitch() const noexcept
{
    if (!m_previewRequested.has_value()) {
        return false;
    }
    // 一度こけた要求は «待ち» ではない。要求が変われば比較が外れて、もう一度試される。
    if (m_previewFailed.has_value() && *m_previewFailed == *m_previewRequested) {
        return false;
    }
    return !m_previewOpen.has_value() || !(*m_previewOpen == *m_previewRequested);
}

bool VolumeFlipbookBaker::IsPreviewStale() const noexcept
{
    return m_previewStale;
}

const std::string& VolumeFlipbookBaker::PreviewNote() const noexcept
{
    return m_previewNote;
}

bool VolumeFlipbookBaker::PreviewNoteIsFailure() const noexcept
{
    return m_previewNoteFailure;
}

bool VolumeFlipbookBaker::ReadbackPreview(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                          std::vector<std::uint8_t>& outRgba8, std::uint32_t& outWidth,
                                          std::uint32_t& outHeight)
{
    // 作成時と異なるリソース世代のターゲットは使えない。
    if (m_resourceOwner != resources.GetInstanceId() || !m_epoch.IsCurrent(resources)) {
        return false;
    }
    if (IsBusy() || m_previewPending) {
        return false;
    }

    // 取り込むのは現在のタイル寸法で完成したプレビューだけ。
    if (!m_target.IsValid() || m_previewTile == 0 || m_previewTile != m_tileSize) {
        return false;
    }

    const std::uint32_t tile = m_previewTile;
    std::vector<float> capture;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    if (!renderer.CaptureRenderTargetToLinearRGBA(m_target, resources, capture, width, height)
        || width != tile * kRaymarchTiles || height != tile
        || capture.size() < static_cast<std::size_t>(width) * height * 4) {
        return false;
    }

    // プレビューは等倍で描き、RT には表示用の色 (露出・背景との合成・ガンマ込み) が入っている。
    // 縮めも色の変換も要らず、左端の色タイルを 8bit へ落とすだけでよい。
    outRgba8.resize(static_cast<std::size_t>(tile) * tile * 4);
    for (std::uint32_t y = 0; y < tile; ++y) {
        for (std::uint32_t x = 0; x < tile; ++x) {
            const float* texel = &capture[(static_cast<std::size_t>(y) * width + x) * 4];
            std::uint8_t* out = &outRgba8[(static_cast<std::size_t>(y) * tile + x) * 4];
            out[0] = ToUnorm8(texel[0]);
            out[1] = ToUnorm8(texel[1]);
            out[2] = ToUnorm8(texel[2]);
            out[3] = 255;
        }
    }
    outWidth = tile;
    outHeight = tile;
    return true;
}

/// @brief 読み戻した撮影 RT (タイルが横に並ぶ) の見方。
struct VolumeFlipbookBaker::CaptureSource {
    const std::vector<float>& pixels; ///< 読み戻した RGBA (リニア)。
    std::uint32_t width; ///< RT の幅 [px]。
    std::uint32_t rtTile; ///< RT 上のタイル 1 枚の一辺 [px] (出力タイル × 超解像)。
    std::uint32_t ss; ///< 超解像の倍率。
    bool distortion; ///< 歪みマップを焼くか。
    bool sixWay; ///< 6 方向ライトマップを焼くか。

    /// @brief tile 枚目のタイルの (px, py) の画素。
    [[nodiscard]] const float* Texel(std::uint32_t tile, std::uint32_t px, std::uint32_t py) const
    {
        return &pixels[(static_cast<std::size_t>(py) * width + tile * rtTile + px) * 4];
    }
};

/// @brief 出力 1 画素へ縮める ss×ss 個のサンプルの合計。
/// @note 色は事前乗算なのでそのまま平均し、速度・歪みの向きは «見えている量» の重みで、6 方向の Positive は被覆率で重み付けする。
struct VolumeFlipbookBaker::TexelSums {
    float color[4] = {}; ///< 色 (歪みでは RG を α で重み付けした合計と α の合計)。
    float motion[2] = {}; ///< 速度を重み付けした合計。
    float motionWeight = 0.0f; ///< 速度の重みの合計。
    float positive[4] = {}; ///< 6 方向 Positive (被覆率で重み付けした RGB と被覆率の合計)。
    float negative[4] = {}; ///< 6 方向 Negative の合計。
    float albedoColor[4] = {}; ///< 6 方向のアルベド色 (被覆率で重み付けした RGB と被覆率の合計)。
    float emissionColor[4] = {}; ///< 6 方向の発光色の合計。

    /// @brief 超解像後の画素 (px, py) を 1 つ足す。
    void AddSample(const CaptureSource& source, std::uint32_t px, std::uint32_t py)
    {
        const float* c = source.Texel(0, px, py);
        if (source.distortion) {
            color[0] += c[0] * c[3];
            color[1] += c[1] * c[3];
            color[3] += c[3];
        } else {
            for (int i = 0; i < 4; ++i) {
                color[i] += c[i];
            }
            const float* m = source.Texel(1, px, py);
            motion[0] += m[0] * m[2];
            motion[1] += m[1] * m[2];
            motionWeight += m[2];
        }
        if (source.sixWay) {
            AddSixWaySample(source, px, py);
        }
    }

    /// @brief 6 方向ライトマップ 4 枚の画素 (px, py) を足す。
    void AddSixWaySample(const CaptureSource& source, std::uint32_t px, std::uint32_t py)
    {
        const float* p = source.Texel(2, px, py);
        const float* n = source.Texel(3, px, py);
        const float* a = source.Texel(4, px, py);
        const float* e = source.Texel(5, px, py);
        for (int i = 0; i < 3; ++i) {
            positive[i] += p[i] * p[3];
        }
        positive[3] += p[3];
        for (int i = 0; i < 4; ++i) {
            negative[i] += n[i];
        }
        for (int i = 0; i < 3; ++i) {
            albedoColor[i] += a[i] * a[3];
        }
        albedoColor[3] += a[3];
        for (int i = 0; i < 4; ++i) {
            emissionColor[i] += e[i];
        }
    }

    /// @brief 出力画素 (x, y) に対応する ss×ss 個のサンプルをすべて足す。
    void AddBlock(const CaptureSource& source, std::uint32_t x, std::uint32_t y)
    {
        for (std::uint32_t sy = 0; sy < source.ss; ++sy) {
            for (std::uint32_t sx = 0; sx < source.ss; ++sx) {
                AddSample(source, x * source.ss + sx, y * source.ss + sy);
            }
        }
    }
};

bool VolumeFlipbookBaker::CaptureFrame(renderer::IRenderer& renderer, renderer::ResourceManager& resources)
{
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    const std::uint32_t rtTile = m_outputTile * m_supersampling;
    if (!renderer.CaptureRenderTargetToLinearRGBA(m_target, resources, m_capture, width, height)
        || width != rtTile * kRaymarchTiles || height != rtTile
        || m_capture.size() < static_cast<std::size_t>(width) * height * 4) {
        Fail("Frame " + std::to_string(m_frameIndex) + " could not be read back from the GPU.");
        return false;
    }

    const CaptureSource source{ m_capture, width, rtTile, m_supersampling, m_settings.distortion,
                                m_settings.sixWayLightmaps };
    CapturedTile captured = MakeCapturedTile();
    const bool touchesEdge = DownsampleCapture(source, captured);
    RouteCapturedTile(captured, touchesEdge);
    ++m_frameIndex;
    return true;
}

VolumeFlipbookBaker::CapturedTile VolumeFlipbookBaker::MakeCapturedTile() const
{
    const std::size_t tilePixels = static_cast<std::size_t>(m_outputTile) * m_outputTile;
    CapturedTile captured;
    captured.color.assign(tilePixels, math::Vector4::ZERO);
    if (!m_settings.distortion) {
        captured.motion.assign(tilePixels, math::Vector2::ZERO);
        captured.coverage.assign(tilePixels, 0.0f);
    }
    if (m_settings.sixWayLightmaps) {
        captured.sixWayPositive.assign(tilePixels, math::Vector4::ZERO);
        captured.sixWayNegative.assign(tilePixels, math::Vector4::ZERO);
        captured.sixWayAlbedoColor.assign(tilePixels, math::Vector4::ZERO);
        captured.sixWayEmissionColor.assign(tilePixels, math::Vector4::ZERO);
    }
    return captured;
}

bool VolumeFlipbookBaker::DownsampleCapture(const CaptureSource& source, CapturedTile& captured) const
{
    bool touchesEdge = false;
    for (std::uint32_t y = 0; y < m_outputTile; ++y) {
        const bool edgeRow = y < kEdgeBandPixels || y + kEdgeBandPixels >= m_outputTile;
        for (std::uint32_t x = 0; x < m_outputTile; ++x) {
            // supersampling 倍で描いた ss×ss 画素を 1 画素へ縮める。
            TexelSums sums;
            sums.AddBlock(source, x, y);
            const std::size_t index = static_cast<std::size_t>(y) * m_outputTile + x;
            StoreCapturedTexel(sums, index, captured);
            if (source.sixWay) {
                StoreSixWayTexel(sums, index, captured);
            }
            const bool edgeColumn = x < kEdgeBandPixels || x + kEdgeBandPixels >= m_outputTile;
            if ((edgeRow || edgeColumn) && captured.color[index].w > kEdgeAlphaThreshold) {
                touchesEdge = true;
            }
        }
    }
    return touchesEdge;
}

void VolumeFlipbookBaker::StoreCapturedTexel(const TexelSums& sums, std::size_t index, CapturedTile& captured) const
{
    const float inverseSamples = 1.0f / static_cast<float>(m_supersampling * m_supersampling);
    if (m_settings.distortion) {
        const float inverseCoverage = sums.color[3] > 1.0e-5f ? 1.0f / sums.color[3] : 0.0f;
        captured.color[index] = { sums.color[0] * inverseCoverage, sums.color[1] * inverseCoverage, 0.0f,
                                  sums.color[3] * inverseSamples };
        return;
    }
    captured.color[index] = { sums.color[0] * inverseSamples, sums.color[1] * inverseSamples,
                              sums.color[2] * inverseSamples, sums.color[3] * inverseSamples };
    // 速度 [タイル UV/秒] × 1 コマの時間 = コマ間の移動量 [タイル UV]
    const float frameDt = m_settings.source.frameDt;
    const float inverseWeight = sums.motionWeight > 1.0e-5f ? 1.0f / sums.motionWeight : 0.0f;
    captured.motion[index] = TileUvToAtlasUv(
        { sums.motion[0] * inverseWeight * frameDt, sums.motion[1] * inverseWeight * frameDt }, m_grid);
    captured.coverage[index] = sums.motionWeight * inverseSamples;
}

void VolumeFlipbookBaker::StoreSixWayTexel(const TexelSums& sums, std::size_t index, CapturedTile& captured) const
{
    const float inverseSamples = 1.0f / static_cast<float>(m_supersampling * m_supersampling);
    const float inverseCoverage = sums.positive[3] > 1.0e-5f ? 1.0f / sums.positive[3] : 0.0f;
    captured.sixWayPositive[index] = { sums.positive[0] * inverseCoverage, sums.positive[1] * inverseCoverage,
                                       sums.positive[2] * inverseCoverage, sums.positive[3] * inverseSamples };
    captured.sixWayNegative[index] = { sums.negative[0] * inverseSamples, sums.negative[1] * inverseSamples,
                                       sums.negative[2] * inverseSamples, sums.negative[3] * inverseSamples };
    const float albedoCoverage = sums.albedoColor[3] > 1.0e-5f ? 1.0f / sums.albedoColor[3] : 0.0f;
    captured.sixWayAlbedoColor[index] = { sums.albedoColor[0] * albedoCoverage,
        sums.albedoColor[1] * albedoCoverage, sums.albedoColor[2] * albedoCoverage,
        sums.albedoColor[3] * inverseSamples };
    captured.sixWayEmissionColor[index] = { sums.emissionColor[0] * inverseSamples,
        sums.emissionColor[1] * inverseSamples, sums.emissionColor[2] * inverseSamples,
        sums.emissionColor[3] * inverseSamples };
}

void VolumeFlipbookBaker::RouteCapturedTile(CapturedTile& captured, bool touchesEdge)
{
    const bool distortion = m_settings.distortion;
    const int frame = m_frameIndex;
    if (frame < m_grid.frameCount && touchesEdge) {
        ++m_edgeTouchFrames;
    }
    if (frame < m_loopOverlap && frame < m_grid.frameCount) {
        m_loopHead[static_cast<std::size_t>(frame)] = std::move(captured);
    } else if (frame >= m_grid.frameCount) {
        // 最終コマの続き。先頭の同じ番のコマへ混ぜる (最終コマ → 0 コマ目の継ぎ目がこれで消える)。
        const int head = frame - m_grid.frameCount;
        if (head < static_cast<int>(m_loopHead.size())) {
            CapturedTile& target = m_loopHead[static_cast<std::size_t>(head)];
            BlendLoopTile(target, captured, VolumeLoopKeepWeight(head, m_loopOverlap), distortion);
            CommitTile(head, target);
            target = {};
        }
    } else {
        CommitTile(frame, captured);
    }
}

void VolumeFlipbookBaker::BlendLoopTile(CapturedTile& head, const CapturedTile& tail, float keep, bool distortion)
{
    if (head.color.size() != tail.color.size()) {
        return;
    }
    for (std::size_t i = 0; i < head.color.size(); ++i) {
        head.color[i] = distortion ? LerpStraight(tail.color[i], head.color[i], keep)
                                   : Lerp4(tail.color[i], head.color[i], keep);
    }
    if (head.motion.size() == tail.motion.size() && head.coverage.size() == tail.coverage.size()
        && head.motion.size() == head.coverage.size()) {
        for (std::size_t i = 0; i < head.motion.size(); ++i) {
            // 変位は «見えている側» の動きを取る。片方が空の画素で平均すると動きが半分に鈍る。
            const float tailWeight = tail.coverage[i] * (1.0f - keep);
            const float headWeight = head.coverage[i] * keep;
            const float weight = tailWeight + headWeight;
            head.motion[i] = weight > 1.0e-6f
                ? (tail.motion[i] * tailWeight + head.motion[i] * headWeight) * (1.0f / weight)
                : math::Vector2::Lerp(tail.motion[i], head.motion[i], keep);
            head.coverage[i] = weight;
        }
    }
    if (head.sixWayPositive.size() == tail.sixWayPositive.size()
        && head.sixWayNegative.size() == tail.sixWayNegative.size()
        && head.sixWayAlbedoColor.size() == tail.sixWayAlbedoColor.size()
        && head.sixWayEmissionColor.size() == tail.sixWayEmissionColor.size()) {
        for (std::size_t i = 0; i < head.sixWayPositive.size(); ++i) {
            head.sixWayPositive[i] = LerpStraight(tail.sixWayPositive[i], head.sixWayPositive[i], keep);
        }
        for (std::size_t i = 0; i < head.sixWayNegative.size(); ++i) {
            head.sixWayNegative[i] = Lerp4(tail.sixWayNegative[i], head.sixWayNegative[i], keep);
        }
        for (std::size_t i = 0; i < head.sixWayAlbedoColor.size(); ++i) {
            head.sixWayAlbedoColor[i] = LerpStraight(tail.sixWayAlbedoColor[i], head.sixWayAlbedoColor[i], keep);
        }
        for (std::size_t i = 0; i < head.sixWayEmissionColor.size(); ++i) {
            head.sixWayEmissionColor[i] = Lerp4(tail.sixWayEmissionColor[i], head.sixWayEmissionColor[i], keep);
        }
    }
}

void VolumeFlipbookBaker::CommitTile(int frame, const CapturedTile& tile)
{
    const std::size_t tilePixels = static_cast<std::size_t>(m_outputTile) * m_outputTile;
    if (tile.color.size() < tilePixels) {
        return;
    }
    const bool distortion = m_settings.distortion;
    const bool motion = !distortion && tile.motion.size() >= tilePixels && tile.coverage.size() >= tilePixels
        && !m_motion.empty();
    const bool sixWay = m_settings.sixWayLightmaps && tile.sixWayPositive.size() >= tilePixels
        && tile.sixWayNegative.size() >= tilePixels;
    const float exposure = (std::max)(m_settings.exposure, 1.0e-3f);
    const FlipbookTileOrigin origin = TileOriginPx(frame, m_grid, m_outputTile, m_outputTile);
    for (std::uint32_t y = 0; y < m_outputTile; ++y) {
        for (std::uint32_t x = 0; x < m_outputTile; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * m_outputTile + x;
            const std::size_t atlasIndex = static_cast<std::size_t>(origin.y + y) * m_atlasWidth + (origin.x + x);
            std::uint8_t* out = &m_colorAtlas[atlasIndex * 4];
            const math::Vector4& color = tile.color[index];
            if (distortion) {
                const math::Vector4 encoded =
                    EncodeVolumeDistortion({ color.x, color.y }, color.w, m_settings.distortionScale);
                out[0] = ToUnorm8(encoded.x);
                out[1] = ToUnorm8(encoded.y);
                out[2] = ToUnorm8(encoded.z);
                out[3] = ToUnorm8(encoded.w);
            } else {
                math::Vector4 outputColor = color;
                if (m_settings.glowEmission) {
                    const float inverseAlpha = color.w > 1.0e-5f ? 1.0f / color.w : 0.0f;
                    outputColor.x *= inverseAlpha;
                    outputColor.y *= inverseAlpha;
                    outputColor.z *= inverseAlpha;
                }
                const EncodedColorTexel texel = EncodeColorTexel(outputColor, exposure);
                out[0] = texel.r;
                out[1] = texel.g;
                out[2] = texel.b;
                out[3] = texel.a;
                if (texel.clipped) {
                    ++m_clippedTexels;
                }
            }
            if (motion) {
                m_motion[atlasIndex] = tile.motion[index];
                m_coverage[atlasIndex] = tile.coverage[index];
            }
            if (sixWay) {
                const math::Vector4& p = tile.sixWayPositive[index];
                const math::Vector4& n = tile.sixWayNegative[index];
                const math::Vector4& albedo = tile.sixWayAlbedoColor[index];
                const math::Vector4& emission = tile.sixWayEmissionColor[index];
                std::uint8_t* positive = &m_sixWayPositive[atlasIndex * 4];
                std::uint8_t* negative = &m_sixWayNegative[atlasIndex * 4];
                std::uint8_t* albedoColor = &m_sixWayAlbedoColor[atlasIndex * 4];
                std::uint8_t* emissionColor = &m_sixWayEmissionColor[atlasIndex * 4];
                positive[0] = ToUnorm8(p.x);
                positive[1] = ToUnorm8(p.y);
                positive[2] = ToUnorm8(p.z);
                positive[3] = ToUnorm8(p.w);
                negative[0] = ToUnorm8(n.x);
                negative[1] = ToUnorm8(n.y);
                negative[2] = ToUnorm8(n.z);
                negative[3] = ToUnorm8(n.w);
                const EncodedColorTexel albedoTexel = EncodeColorTexel(albedo, 1.0f);
                albedoColor[0] = albedoTexel.r;
                albedoColor[1] = albedoTexel.g;
                albedoColor[2] = albedoTexel.b;
                albedoColor[3] = ToUnorm8(albedo.w);
                const EncodedColorTexel emissionTexel = EncodeColorTexel(emission, exposure);
                emissionColor[0] = emissionTexel.r;
                emissionColor[1] = emissionTexel.g;
                emissionColor[2] = emissionTexel.b;
                emissionColor[3] = 255;
            }
        }
    }
}

void VolumeFlipbookBaker::Finish()
{
    m_fluidBake.Close();
    m_loopHead = {};
    if (m_settings.distortion) {
        // 歪みマップは MV を焼かない (ファイルにも書かない)。比較プレビューは MV の Atlas を要るので、
        // «動かない» 中央値だけを渡す。
        m_outputStrength = 0.0f;
        const std::size_t pixelCount = static_cast<std::size_t>(m_atlasWidth) * m_atlasHeight;
        m_motionBytes.assign(pixelCount * 4, 0);
        for (std::size_t i = 0; i < pixelCount; ++i) {
            m_motionBytes[i * 4 + 0] = 128;
            m_motionBytes[i * 4 + 1] = 128;
            m_motionBytes[i * 4 + 3] = 255;
        }
    } else {
        DilateMotion(m_motion, m_coverage, {m_atlasWidth, m_atlasHeight, m_grid, m_outputTile, m_outputTile}, m_settings.dilateIterations);
        m_outputStrength = ComputeRecommendedStrength(m_motion, 1.0f / static_cast<float>(m_atlasWidth));

        m_motionBytes.assign(m_motion.size() * 4, 0);
        for (std::size_t i = 0; i < m_motion.size(); ++i) {
            const EncodedMotionVector encoded = EncodeMotionVector(m_motion[i], m_outputStrength);
            m_motionBytes[i * 4 + 0] = encoded.r;
            m_motionBytes[i * 4 + 1] = encoded.g;
            m_motionBytes[i * 4 + 2] = 0;
            m_motionBytes[i * 4 + 3] = 255;
        }
    }

    const std::filesystem::path directory(m_settings.outputDirectory);
    std::error_code directoryError;
    std::filesystem::create_directories(directory, directoryError);
    if (directoryError) {
        Fail("Cannot create the output directory: " + directory.string());
        return;
    }
    // 上書きが既定 (.fluid から焼く経路)。空きを探して _001 を足すと、同じレシピを焼き直すたびに
    // 別のファイルが増え、.mat が指す先と食い違う — AI が «焼いた → 出た絵を見る» を回せなくなる。
    // 人が «別名で残したい» と言ったときだけ空きを探す。
    m_outputBase = m_settings.overwriteOutputs
        ? directory / std::filesystem::path(m_settings.baseName)
        : detail::FindAvailableBase(directory, m_settings.baseName,
                                    { ".png", ".dds", "_mv.png", "_mv.dds", "_6wayP.png", "_6wayP.dds",
                                      "_6wayN.png", "_6wayN.dds", "_6wayC.png", "_6wayC.dds",
                                      "_6wayE.png", "_6wayE.dds" });
    if (m_outputBase.empty()) {
        Fail("Cannot find an unused output file name.");
        return;
    }
    // BC7 の圧縮は Atlas の大きさ次第で数十秒かかる。エディターを止めないよう裏で書き、Tick が受け取る。
    // 書いている間 (Encoding) は IsBusy なので、Atlas のバッファには誰も触らない。
    m_state = VolumeFlipbookBakeState::Encoding;
    // 書き出しを始める前に、前回の中止要求と所要時間を初期化する。ワーカーを起動する (std::async) より前に書くので、ワーカーが古い true を読むことは無い。スレッドの起動が、それまでのこのスレッドの書き込みを新しいスレッドから見える状態にする (happens-before)。
    // 用語: happens-before とは、「A の書き込みが B の読み取りより先に起き、B から A が見える」ことを保証する関係。
    m_encodeCancel.store(false, std::memory_order_relaxed);
    m_colorEncodeSeconds.store(0.0f, std::memory_order_relaxed);
    m_motionEncodeSeconds.store(0.0f, std::memory_order_relaxed);
    m_sixWayEncodeSeconds.store(0.0f, std::memory_order_relaxed);
    // 書き出しを別スレッドで始める。std::launch::async は「必ず新しいスレッドで今すぐ動かす」指定 (省くと遅延実行になり得る)。
    // ラムダは this を持つ。this (ベイカー) が先に消えると、ワーカーが解放済みのメモリを読むので、Release とデストラクターは必ず m_encodeJob.wait() してから進む。
    // base は値のコピー (m_outputBase を直接参照しない)。ワーカーが走っている間にメインスレッドが m_outputBase を書き換えても影響を受けない。
    // 結果は future に入る。受け取るのは Tick の TickEncoding (完了の確認) と TickCancelling。
    // @see https://en.cppreference.com/w/cpp/thread/async std::async
    m_encodeJob = std::async(std::launch::async, [this, base = m_outputBase]() { return WriteOutputs(base); });
}

std::string VolumeFlipbookBaker::WriteOutputs(const std::filesystem::path& base) const
{
    // アトラスをファイルへ書き出す本体。BC7 圧縮は数十秒かかるので、Editor を止めないよう別スレッドで走る。
    // 呼ばれるスレッド: Finish (下の std::async) が起動した専用スレッド。メインスレッドは Tick で future を覗くだけで、この間アトラスのバッファ (m_colorAtlas・m_motionBytes・m_sixWay*) には触らない。
    // const にしてあるのは、ワーカーがベイカーの設定やバッファを「読むだけ」で書かないことを型で示すため。例外が、結果の秒数を載せる mutable な atomic (m_*EncodeSeconds) で、これはメインスレッドが後で読む。
    // 戻り値は文字列で、空なら成功、空でなければエラー文 (または "Canceled.")。future を通してメインスレッドへ渡り、渡った時点でワーカーは終わっている。
    // 中止の確認。m_encodeCancel はメインスレッドの Cancel() が true にする。
    // 合図だけを運び、前後で他のデータを受け渡さないので memory_order_relaxed (原子性だけ必要) で足りる。気付くのが少し遅れても、次の確認点か DDS のタイルごとの確認で止まる。
    // 用語: メモリオーダーとは、atomic 操作の前後にある他のメモリ書き込みを、他のスレッドへどの順で見せるかの指定。
    // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
    const auto cancelled = [this]() { return m_encodeCancel.load(std::memory_order_relaxed); };
    if (cancelled()) {
        return "Canceled.";
    }
    // このワーカーで COM を初期化する (WIC が PNG を書くのに要る)。COM の初期化は呼び出しスレッドごとなので、メインスレッドで済んでいても、新しいスレッドでは自分で初期化する必要がある。
    const ComScope com;
    const detail::FlipbookAtlasSize size{ m_atlasWidth, m_atlasHeight, m_outputTile, m_outputTile };
    std::string error;
    // PNG は Git で保持できる編集原本、DDS はコマを跨がないミップ付き出力。PNG があればマテリアルはそちらを参照する。
    // Glow は Additive ブレンドがアルファを掛けるためストレート色、それ以外の色は事前乗算で持つ。
    // 薄い炎は RGB > α になり、Straight では表せない (Explosion プリセットと同じ扱い)。
    // 歪みマップは 2D の Distortion と同じく Data・ストレート・素直なミップ (sRGB で読むと 0.5 の «曲げない» がずれる)。
    const bool distortion = m_settings.distortion;
    const TextureType colorType = distortion ? TextureType::Data : TextureType::Color;
    const AlphaMode colorAlpha = distortion || m_settings.glowEmission
        ? AlphaMode::Straight : AlphaMode::Premultiplied;
    const FlipbookMipContent colorMips = distortion ? FlipbookMipContent::Plain
        : m_settings.glowEmission ? FlipbookMipContent::StraightSrgb : FlipbookMipContent::PremultipliedSrgb;
    const auto colorStarted = std::chrono::steady_clock::now();
    const AtlasFileSpec colorSpec{ "", colorType, TextureCompression::Auto, TextureCompression::BC7, colorAlpha,
                                   colorMips, detail::FlipbookDdsCompression::BC7 };
    if (!WriteAtlasFiles(base, colorSpec, m_colorAtlas, size, &m_encodeCancel, error)) {
        return error.empty() ? std::string("Failed to write the output.") : error;
    }
    // 色アトラスのエンコード時間を公開する。書き手はこのワーカー、読み手は後でメインスレッド (FillResultMetrics)。
    // 表示用の値で、他のデータの可視性を担わないので relaxed で足りる。メインスレッドが読むのは、future の get() でワーカーの完了を確認した後なので、書き込みは必ず見える (future が happens-before を作る)。
    m_colorEncodeSeconds.store(std::chrono::duration<float>(
        std::chrono::steady_clock::now() - colorStarted).count(), std::memory_order_relaxed);
    if (cancelled()) {
        return "Canceled.";
    }
    if (distortion) {
        return {};
    }
    const auto motionStarted = std::chrono::steady_clock::now();
    const AtlasFileSpec motionSpec{ "_mv", TextureType::Data, TextureCompression::BC5, TextureCompression::BC5,
                                    AlphaMode::None, FlipbookMipContent::Plain, detail::FlipbookDdsCompression::BC5 };
    if (!WriteAtlasFiles(base, motionSpec, m_motionBytes, size, &m_encodeCancel, error)) {
        return error.empty() ? std::string("Failed to write the output.") : error;
    }
    m_motionEncodeSeconds.store(std::chrono::duration<float>(
        std::chrono::steady_clock::now() - motionStarted).count(), std::memory_order_relaxed);
    if (cancelled()) {
        return "Canceled.";
    }
    if (!m_settings.sixWayLightmaps) {
        return {};
    }

    const auto sixWayStarted = std::chrono::steady_clock::now();
    // 6 方向ライトマップ (4 枚) を同じワーカーで続けて書く。ここも各枚の DDS 圧縮の途中で cancel を確認する。
    const bool sixWayOk = WriteSixWayAtlases(base, error);
    m_sixWayEncodeSeconds.store(std::chrono::duration<float>(
        std::chrono::steady_clock::now() - sixWayStarted).count(), std::memory_order_relaxed);
    if (cancelled()) {
        return "Canceled.";
    }
    return sixWayOk ? std::string{} : (error.empty() ? std::string("Cannot write the 6-way map.") : error);
}

bool VolumeFlipbookBaker::WriteSixWayAtlases(const std::filesystem::path& base, std::string& error) const
{
    const detail::FlipbookAtlasSize size{ m_atlasWidth, m_atlasHeight, m_outputTile, m_outputTile };
    // 6 方向マップは色ではなく明るさ (データ)。sRGB で読むと重みの中間調がずれる。
    const AtlasFileSpec specs[] = {
        { "_6wayP", TextureType::Data, TextureCompression::BC7, TextureCompression::BC7, AlphaMode::Straight,
          FlipbookMipContent::CoverageWeighted, detail::FlipbookDdsCompression::BC7 },
        { "_6wayN", TextureType::Data, TextureCompression::BC7, TextureCompression::BC7, AlphaMode::Straight,
          FlipbookMipContent::Plain, detail::FlipbookDdsCompression::BC7 },
        { "_6wayC", TextureType::Color, TextureCompression::Auto, TextureCompression::BC7, AlphaMode::Straight,
          FlipbookMipContent::CoverageWeighted, detail::FlipbookDdsCompression::BC7 },
        { "_6wayE", TextureType::Color, TextureCompression::Auto, TextureCompression::BC7, AlphaMode::None,
          FlipbookMipContent::Plain, detail::FlipbookDdsCompression::BC7 },
    };
    const std::vector<std::uint8_t>* const atlases[] = { &m_sixWayPositive, &m_sixWayNegative, &m_sixWayAlbedoColor,
                                                         &m_sixWayEmissionColor };
    for (std::size_t i = 0; i < std::size(specs); ++i) {
        if (!WriteAtlasFiles(base, specs[i], *atlases[i], size, &m_encodeCancel, error)) {
            return false;
        }
    }
    return true;
}

void VolumeFlipbookBaker::FinishOutputs()
{
    FillResultPaths();
    FillResultMetrics();
    BuildResultMessage();
    m_state = VolumeFlipbookBakeState::Finished;
    StoreBakedFlipbook();
}

void VolumeFlipbookBaker::FillResultPaths()
{
    const auto path = [&](const char* suffix) { return std::filesystem::path(m_outputBase.string() + suffix); };
    m_result.success = true;
    m_result.colorPath = path(".dds").string();
    if (!m_settings.distortion) {
        m_result.motionPath = path("_mv.dds").string();
    }
    if (m_settings.sixWayLightmaps) {
        m_result.sixWayPositivePath = path("_6wayP.dds").string();
        m_result.sixWayNegativePath = path("_6wayN.dds").string();
        m_result.sixWayAlbedoColorPath = path("_6wayC.dds").string();
        m_result.sixWayEmissionColorPath = path("_6wayE.dds").string();
        const math::Vector3 hottest = m_settings.blackbodyEmission
            ? (m_settings.fireEmission
                ? m_fireColorLut.Chroma(m_settings.blackbodyMaxKelvin)
                : renderer::ColorFromTemperature(m_settings.blackbodyMaxKelvin))
            : EvaluateVolumeRamp(m_settings.emissionRamp, 1.0f);
        const math::Vector3 emission = hottest * (std::max)(m_settings.emissionIntensity, 0.0f);
        m_result.sixWayEmissionColor = emission;
    }
}

void VolumeFlipbookBaker::FillResultMetrics()
{
    // 結果の統計値を集める。呼ばれるスレッド: メインスレッド (FinishOutputs から)。
    // エンコード時間の 3 つの atomic は、ワーカーが書いた値をここで読む。読むのは future の get() が返った後 (ワーカー終了後) なので、並行して書かれることは無く、relaxed で足りる。
    m_result.frameCount = m_grid.frameCount;
    m_result.columns = m_grid.columns;
    m_result.rows = m_grid.rows;
    m_result.recommendedStrength = m_outputStrength;
    m_result.colorEncodeSeconds = m_colorEncodeSeconds.load(std::memory_order_relaxed);
    m_result.motionEncodeSeconds = m_motionEncodeSeconds.load(std::memory_order_relaxed);
    m_result.sixWayEncodeSeconds = m_sixWayEncodeSeconds.load(std::memory_order_relaxed);
    // 歪みマップは色ではないので明るさを戻す倍率は要らない (2D の Distortion と同じ 1)。
    m_result.suggestedEmissiveScale = m_settings.distortion ? 1.0f : 1.0f / (std::max)(m_settings.exposure, 1.0e-3f);
    m_result.edgeTouchFrames = m_edgeTouchFrames;
    // 指紋は «人が見る絵» から取る。ここまで来ていれば Atlas はまだ手元にある (m_baked へ移すのは後)。
    BakeFingerprint fingerprint;
    fingerprint.Add(m_colorAtlas);
    fingerprint.Add(m_motionBytes);
    fingerprint.Add(m_sixWayPositive);
    fingerprint.Add(m_sixWayNegative);
    fingerprint.Add(m_sixWayAlbedoColor);
    fingerprint.Add(m_sixWayEmissionColor);
    m_result.fingerprint = fingerprint.Finish();
    m_result.solverUsed = m_bakeUsesGpu ? "gpu" : "cpu";
    m_result.fallbackReason = m_gpuFallbackNote;
    const std::size_t bakedTexels = static_cast<std::size_t>(m_outputTile) * m_outputTile * m_grid.frameCount;
    m_result.clippedFraction = bakedTexels > 0
        ? static_cast<float>(m_clippedTexels) / static_cast<float>(bakedTexels) : 0.0f;
}

void VolumeFlipbookBaker::BuildResultMessage()
{
    char summary[192]{};
    if (m_settings.distortion) {
        std::snprintf(summary, sizeof(summary), "%d frames / %dx%d / distortion map (no MV or 6-way)", m_grid.frameCount,
                      m_grid.columns, m_grid.rows);
    }
    else {
        std::snprintf(summary, sizeof(summary), "%d frames / %dx%d / Motion Strength %.4f / clipped %.1f%%",
                      m_grid.frameCount, m_grid.columns, m_grid.rows, m_outputStrength,
                      m_result.clippedFraction * 100.0f);
    }
    m_result.message = summary;
    if (m_loopOverlap > 0) {
        m_result.message += " / Loop (the last " + std::to_string(m_loopOverlap) + " frames were blended into the start)";
    }
    m_result.message += " / Encode color " + std::to_string(m_colorEncodeSeconds.load(std::memory_order_relaxed))
        + " s, MV " + std::to_string(m_motionEncodeSeconds.load(std::memory_order_relaxed))
        + " s, 6-way " + std::to_string(m_sixWayEncodeSeconds.load(std::memory_order_relaxed)) + " s";
    if (!m_gpuFallbackNote.empty()) {
        m_result.message += " — " + m_gpuFallbackNote;
    }
    if (m_result.clippedFraction > 0.02f) {
        m_result.message += " - lowering Exposure preserves the gradation";
    }
    if (m_edgeTouchFrames > 0) {
        m_result.message += " — " + std::to_string(m_edgeTouchFrames)
            + " frames have smoke touching the tile edge (widen Framing)";
    }
}

void VolumeFlipbookBaker::StoreBakedFlipbook()
{
    m_baked.colorRgba8 = std::move(m_colorAtlas);
    m_baked.motionRgba8 = std::move(m_motionBytes);
    m_baked.atlasWidth = m_atlasWidth;
    m_baked.atlasHeight = m_atlasHeight;
    m_baked.tileSize = m_outputTile;
    m_baked.grid = m_grid;
    m_baked.motionStrength = m_outputStrength;
    m_baked.frameDt = m_settings.source.frameDt;
    m_baked.loop = VolumeBakeLoops(m_settings);
    m_hasBaked = true;
    ReleaseCpuBuffers();
}

bool VolumeFlipbookBaker::TakeBakedFlipbook(BakedVolumeFlipbook& out)
{
    if (!m_hasBaked) {
        return false;
    }
    out = std::move(m_baked);
    m_baked = {};
    m_hasBaked = false;
    return true;
}

void VolumeFlipbookBaker::Tick(renderer::IRenderer& renderer, renderer::ResourceManager& resources)
{
    if (IsBusy() && (m_resourceOwner != resources.GetInstanceId() || !m_epoch.IsCurrent(resources))) {
        Fail("The GPU owner or Reset generation changed. Restart the bake.");
        return;
    }
    if (m_state == VolumeFlipbookBakeState::Cancelling) {
        TickCancelling();
        return;
    }
    if (m_state == VolumeFlipbookBakeState::Encoding) {
        TickEncoding();
        return;
    }
    if (m_state == VolumeFlipbookBakeState::AwaitingCapture) {
        if (!CaptureFrame(renderer, resources)) {
            return;
        }
        if (m_frameIndex >= TotalFrames()) {
            Finish();
            return;
        }
        m_state = VolumeFlipbookBakeState::Recording;
    }
    if (m_state != VolumeFlipbookBakeState::Recording) {
        return;
    }
    RecordNextFrame(renderer, resources);
}

void VolumeFlipbookBaker::TickCancelling()
{
    // 中止処理中の毎フレームの進行。呼ばれるスレッド: メインスレッドのみ (Tick から)。
    // ワーカー (エンコードや CPU の流体計算) は途中で強制停止できないので、中止の合図を出した後、ここで毎フレーム「終わったか」を見て、終わってからバッファを解放する。ワーカーが読んでいるバッファを先に解放すると、使用中のメモリを壊す。
    // どちらかのワーカーが走っている間は return して次のフレームを待つ (ポーリング)。待ちを起こす仕組みは無く、ワーカーが終わって future が ready になったのを、次にここへ来たときに見つける。
    // 待ち時間 0 の wait_for は「終わっているか」の確認だけで、眠らない。メインスレッドで get() を呼ぶと、ワーカーが終わるまで UI が止まる。
    // 終わっていれば get() で結果を受け取って future を空にする。中止中なので、結果 (エラー文) は使わず捨てる。
    if (m_encodeJob.valid() && m_encodeJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        (void)m_encodeJob.get();
    } else if (m_encodeJob.valid()) {
        return;
    }
    if (m_fluidBake.Busy()) {
        PackedFluidVolume discarded;
        (void)m_fluidBake.Poll(discarded);
        if (m_fluidBake.Busy()) {
            return;
        }
    }
    // 流体ベイクのワーカーも終わった (Busy でない) ので、Close で後始末をする。Close は走っているジョブがあれば待つが、ここへ来た時点で無いので待たずに済む。
    m_fluidBake.Close();
    m_state = VolumeFlipbookBakeState::Idle;
    m_result = {};
    m_result.message = "Canceled.";
    ReleaseCpuBuffers();
}

void VolumeFlipbookBaker::TickEncoding()
{
    // 書き出し中の毎フレームの進行。呼ばれるスレッド: メインスレッドのみ (Tick から)。
    // ワーカーの完了をポーリングし、終われば結果を受け取って、成功なら FinishOutputs、失敗なら Fail へ進む。書き出しの間、状態は Encoding のままで、アトラスのバッファはワーカーだけが読む。
    if (m_encodeJob.valid() && m_encodeJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        // ready を確認済みなので get() は待たずに戻る。ワーカーが書いた結果 (エラー文) と、ワーカー内で行われた全ての書き込み (秒数の atomic など) が、このスレッドから見える。
        // ワーカー内で例外が出ていたら、get() がここへ再送する。WriteOutputs は失敗を文字列で返す作りで、通常は投げない。
        const std::string error = m_encodeJob.get();
        if (error.empty()) {
            FinishOutputs();
        }
        else {
            Fail(error);
        }
    }
}

void VolumeFlipbookBaker::RecordNextFrame(renderer::IRenderer& renderer, renderer::ResourceManager& resources)
{
    std::string error;
    if (!EnsureGpu(resources, static_cast<std::uint32_t>(m_settings.volumeResolution), m_outputTile * m_supersampling,
                   error)) {
        Fail(error);
        return;
    }
    const float frameTime = static_cast<float>(m_frameIndex) * m_settings.source.frameDt;
    if (m_settings.sourceKind == VolumeSourceKind::Fluid && m_bakeUsesGpu) {
        RecordGpuFluidFrame(renderer, resources, frameTime);
        return;
    }
    if (m_settings.sourceKind == VolumeSourceKind::Fluid) {
        RecordCpuFluidFrame(renderer, resources, frameTime);
        return;
    }
    const float time = ResolveVolumeStartTime(m_settings.source)
        + static_cast<float>(m_frameIndex) * m_settings.source.frameDt;
    RecordFrame(renderer, resources, m_settings, m_puffs, { kDisplayRaw, 0 }, time);
    m_state = VolumeFlipbookBakeState::AwaitingCapture;
}

void VolumeFlipbookBaker::RecordGpuFluidFrame(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                              float frameTime)
{
    // GPU は 1 Tick に数コマまで進める。warmup もこの追いつきの中で済む。
    const bool solved = m_bakeGpuLiquid ? CatchUpGpuSolver(m_liquidGpuBake, renderer, resources, m_frameIndex)
                                        : CatchUpGpuSolver(m_fluidGpuBake, renderer, resources, m_frameIndex);
    if (!solved) {
        return;
    }
    if (m_bakeGpuLiquid) {
        m_liquidGpuBake.WriteVolumes(renderer, resources, m_medium, m_velocity);
    }
    else {
        m_fluidGpuBake.WriteVolumes(renderer, resources, m_medium, m_velocity);
    }
    RecordRaymarch(renderer, resources, m_settings, { kDisplayRaw, 0 }, frameTime);
    m_state = VolumeFlipbookBakeState::AwaitingCapture;
}

void VolumeFlipbookBaker::RecordCpuFluidFrame(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                              float frameTime)
{
    // 解けたコマだけを記録する。解けていなければ Recording のまま次のフレームを待つ。
    PackedFluidVolume volume;
    if (!m_fluidBake.Poll(volume)) {
        if (!m_fluidBake.Busy()) {
            m_fluidBake.Request(m_frameIndex);
        }
        return;
    }
    if (volume.frame != m_frameIndex) {
        m_fluidBake.Request(m_frameIndex);
        return;
    }
    // 次のコマを先に解き始めてから GPU へ載せる (CPU の解きと GPU の描画・読み戻しを重ねる)。
    if (m_frameIndex + 1 < TotalFrames()) {
        m_fluidBake.Request(m_frameIndex + 1);
    }
    std::string error;
    if (!EnsureFluidGpu(resources, m_volumeResolution, error)) {
        Fail(error);
        return;
    }
    RecordFluidFrame(renderer, resources, m_settings, volume, { kDisplayRaw, 0 }, frameTime);
    m_state = VolumeFlipbookBakeState::AwaitingCapture;
}

void VolumeFlipbookBaker::ReleaseCpuBuffers()
{
    // 数十 MB になるので、使い終わったら手放す。
    m_colorAtlas = {};
    m_sixWayPositive = {};
    m_sixWayNegative = {};
    m_sixWayAlbedoColor = {};
    m_sixWayEmissionColor = {};
    m_motionBytes = {};
    m_motion = {};
    m_coverage = {};
    m_capture = {};
    m_loopHead = {};
}

void VolumeFlipbookBaker::Fail(std::string message)
{
    m_fluidBake.Close();
    m_result = {};
    m_result.message = std::move(message);
    m_result.solverUsed = m_bakeUsesGpu ? "gpu" : "cpu";
    m_result.fallbackReason = m_gpuFallbackNote;
    m_state = VolumeFlipbookBakeState::Failed;
    ReleaseCpuBuffers();
}

void VolumeFlipbookBaker::Cancel()
{
    // ベイクの中止を要求する。呼ばれるスレッド: メインスレッドのみ (UI のボタン、Release、デストラクター)。
    // 状態ごとに止め方が違う。(1) 書き出し中: ワーカーが Atlas を読んでいるので、m_encodeCancel を立てて Cancelling へ移し、バッファの解放は TickCancelling が完了を確認した後に任せる。(2) CPU 流体の計算中: ストリームの Cancel で合図を出す。(3) それ以外: ワーカーが走っていないので、その場で片付ける。
    if (!IsBusy()) {
        return;
    }
    // 書き出し中は worker が Atlas を読んでいる。Tick で完了を確認してから解放する。
    if (m_state == VolumeFlipbookBakeState::Encoding
        || (m_state == VolumeFlipbookBakeState::Cancelling && m_encodeJob.valid())) {
        // ワーカーへ中止の合図を送る。ワーカー側の読み取り (WriteOutputs の cancelled と DDS のタイル圧縮) は relaxed。合図だけで他のデータを渡さないので relaxed で足りる。
        m_encodeCancel.store(true, std::memory_order_relaxed);
        m_state = VolumeFlipbookBakeState::Cancelling;
        return;
    }
    if (m_state == VolumeFlipbookBakeState::Cancelling) {
        m_fluidBake.Cancel();
        return;
    }
    if (m_settings.sourceKind == VolumeSourceKind::Fluid && !m_bakeUsesGpu && m_fluidBake.Busy()) {
        m_fluidBake.Cancel();
        m_state = VolumeFlipbookBakeState::Cancelling;
        m_result = {};
        m_result.message = "Canceling";
        return;
    }
    m_encodeJob = {};
    m_fluidBake.Close();
    m_state = VolumeFlipbookBakeState::Idle;
    m_result = {};
    m_result.message = "Canceled.";
    ReleaseCpuBuffers();
}

void VolumeFlipbookBaker::BindGpuOwner(renderer::ResourceManager& resources)
{
    if (m_resourceOwner == resources.GetInstanceId() && m_epoch.IsCurrent(resources)) {
        return;
    }
    Release(resources);
    m_resourceOwner = resources.GetInstanceId();
    m_epoch = resources.Lifetime().CurrentEpoch();
}

void VolumeFlipbookBaker::Release(renderer::ResourceManager& resources)
{
    // GPU リソースと CPU バッファを解放する。呼ばれるスレッド: メインスレッド (ResourceManager の世代が変わったとき、デストラクター前など)。
    // 先に Cancel してから、エンコードのワーカーの完了を wait で待つ。ワーカーはアトラスのバッファと this を読んでいるので、待たずに解放すると、使用中のメモリを壊す。
    // wait は完了まで眠る (起こすのはワーカーの終了)。中止の合図を出してあるので、DDS 圧縮はタイル単位で止まり、待ち時間は短い。
    Cancel();
    if (m_encodeJob.valid()) {
        // ワーカーの完了を待つ。この待ちが終わるまで、アトラスのバッファと this を解放してはいけない。
        m_encodeJob.wait();
    }
    m_encodeJob = {};
    m_fluidBake.Close();
    m_state = VolumeFlipbookBakeState::Idle;
    ReleaseCpuBuffers();
    m_fluidPreview.Close();
    m_fluidPreviewVolume = {};
    m_previewOpen.reset();
    m_previewRequested.reset();
    m_previewFailed.reset();
    m_previewResolution = 0;
    m_previewStale = false;
    m_previewNote.clear();
    m_previewNoteFailure = false;
    m_previewPending = false;
    m_previewTile = 0;
    ReleaseFluidGpu(resources);
    m_fluidGpuBake.Release(resources);
    m_fluidGpuPreview.Release(resources);
    m_liquidGpuBake.Release(resources);
    m_liquidGpuPreview.Release(resources);
    m_bakeUsesGpu = false;
    m_bakeGpuLiquid = false;
    m_previewUsesGpu = false;
    m_previewGpuLiquid = false;
    m_baked = {};
    m_hasBaked = false;
    // 所有ラッパーが作成元とハンドル世代を照合して返却する。
    m_puffBuffers = {};
    m_puffRing = 0;
    m_fill = {};
    m_medium = {};
    m_velocity = {};
    m_target = {};
    m_fillConstants = {};
    m_raymarchConstants = {};
    m_pipeline = {};
    m_fillShader = {};
    m_raymarchShader = {};
    m_volumeResolution = 0;
    m_tileSize = 0;
}

VolumeFlipbookBaker::~VolumeFlipbookBaker()
{
    // 破棄。呼ばれるスレッド: メインスレッド。
    // エンコードのワーカーは this を持つので、完了を待ってから破棄に進む。std::async が返した future のデストラクターも、実は完了まで待つ (他の future と違う点) が、ここでは明示的に待ち、順序をはっきりさせている。
    // 順序: (1) Cancel で止める → (2) ワーカーの完了を待つ → (3) 流体ベイクのストリームを閉じる。この後メンバーが破棄されるが、ワーカーはすでに終わっているので安全。
    Cancel();
    if (m_encodeJob.valid()) {
        m_encodeJob.wait();
    }
    m_fluidBake.Close();
}

}
