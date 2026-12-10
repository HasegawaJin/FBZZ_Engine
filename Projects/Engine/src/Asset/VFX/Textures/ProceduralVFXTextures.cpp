/// @file    ProceduralVFXTextures.cpp
/// @brief   VFX向けFlipbookテクスチャのCPUプロシージャル生成実装。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#include <Engine/Asset/VFX/Textures/ProceduralVFXTextures.hpp>

#include "../../Flipbook/Atlas/FlipbookImageIO.hpp"

#include <Engine/Asset/Texture/TextureAsset.hpp>

#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::asset {
namespace {

constexpr float PI = 3.14159265358979323846f;

/// CPU生成中の8bit RGBA画像と、安全な正規化値書き込みをまとめる。
struct RgbaImage {
    int width = 0; ///< 画像の幅 [px]。
    int height = 0; ///< 画像の高さ [px]。
    std::vector<std::uint8_t> pixels; ///< RGBA8 の画素。行優先で width × height × 4 バイト。

    /// 0～1の各チャンネルをクランプして8bit画素へ格納する。
    void Set(int x, int y, float r, float g, float b, float a)
    {
        const std::size_t index = (static_cast<std::size_t>(y) * width + x) * 4;
        pixels[index + 0] = static_cast<std::uint8_t>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f);
        pixels[index + 1] = static_cast<std::uint8_t>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
        pixels[index + 2] = static_cast<std::uint8_t>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f);
        pixels[index + 3] = static_cast<std::uint8_t>(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
    }
};

/// 1 画素の生成結果。0～1 の RGBA。
struct PixelColor {
    float r = 0.0f; ///< 赤。
    float g = 0.0f; ///< 緑。
    float b = 0.0f; ///< 青。
    float a = 0.0f; ///< アルファ。
};

/// Distortionの2次元ベクトル計算だけに使う軽量値型。
struct Float2 {
    float x = 0.0f; ///< X 成分。
    float y = 0.0f; ///< Y 成分。
};

/// エッジを滑らかに補間し、プロシージャル形状のジャギーを抑える。
float SmoothStep(float edge0, float edge1, float value)
{
    if (edge0 == edge1) {
        return value < edge0 ? 0.0f : 1.0f;
    }
    const float t = math::Clamp01((value - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

/// Seedと格子座標から再現可能な疑似乱数を作る整数ハッシュ。
std::uint32_t Hash(std::uint32_t value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}

/// 2次元格子座標を0～1の決定論的乱数へ変換する。
float Hash01(int x, int y, std::uint32_t seed)
{
    const std::uint32_t ux = static_cast<std::uint32_t>(x);
    const std::uint32_t uy = static_cast<std::uint32_t>(y);
    return static_cast<float>(Hash(ux * 0x9e3779b9u ^ uy * 0x85ebca6bu ^ seed) & 0x00ffffffu)
        / static_cast<float>(0x01000000u);
}

/// 格子乱数を滑らかに補間した2次元Value Noiseを返す。
float ValueNoise(float x, float y, std::uint32_t seed)
{
    const int ix = static_cast<int>(std::floor(x));
    const int iy = static_cast<int>(std::floor(y));
    const float fx = x - static_cast<float>(ix);
    const float fy = y - static_cast<float>(iy);
    const float sx = fx * fx * (3.0f - 2.0f * fx);
    const float sy = fy * fy * (3.0f - 2.0f * fy);
    const float a = Hash01(ix, iy, seed);
    const float b = Hash01(ix + 1, iy, seed);
    const float c = Hash01(ix, iy + 1, seed);
    const float d = Hash01(ix + 1, iy + 1, seed);
    const float top = a + (b - a) * sx;
    const float bottom = c + (d - c) * sx;
    return top + (bottom - top) * sy;
}

/// 複数オクターブを合成して煙・炎・クレーターの中周波ディテールを作る。
float Fbm(float x, float y, std::uint32_t seed, int octaves = 5)
{
    float value = 0.0f;
    float amplitude = 0.5f;
    float weight = 0.0f;
    for (int octave = 0; octave < octaves; ++octave) {
        value += ValueNoise(x, y, seed + static_cast<std::uint32_t>(octave) * 1013u) * amplitude;
        weight += amplitude;
        x = x * 2.03f + 17.1f;
        y = y * 2.03f - 11.7f;
        amplitude *= 0.5f;
    }
    return weight > 0.0f ? value / weight : 0.0f;
}

/// 低周波ノイズで座標を歪めて、単純な格子感のない流体状ノイズを返す。
float WarpedNoise(float x, float y, float time, const ProceduralFlipbookSettings& settings,
                  std::uint32_t seed)
{
    const float scale = (std::max)(settings.noiseScale, 0.01f);
    const float warpX = Fbm(x * scale + time * 0.73f, y * scale - time * 0.31f, seed + 19u) - 0.5f;
    const float warpY = Fbm(x * scale - time * 0.27f, y * scale + time * 0.61f, seed + 43u) - 0.5f;
    return Fbm((x + warpX * settings.warpStrength) * scale,
               (y + warpY * settings.warpStrength) * scale - time, seed + 71u);
}

using detail::FindAvailableBase;
using detail::SaveTextureMeta;

bool SavePng(const RgbaImage& source, const std::filesystem::path& path, std::string& outError)
{
    return detail::SavePngRgba8(path, static_cast<std::uint32_t>(source.width),
                                static_cast<std::uint32_t>(source.height), source.pixels, outError);
}

/// 膨張・上昇・散逸するグレースケール煙の1画素を生成する。
void GenerateSmokePixel(float x, float y, float time, const ProceduralFlipbookSettings& settings,
                        std::uint32_t seed, PixelColor& out)
{
    const float rise = time * 0.42f;
    const float radiusX = 0.28f + time * 0.34f;
    const float radiusY = 0.25f + time * 0.46f;
    const float px = x / radiusX;
    const float py = (y + rise - 0.18f) / radiusY;
    const float distance = std::sqrt(px * px + py * py);
    const float noise = WarpedNoise(x, y + rise, time * 1.7f, settings, seed);
    const float shape = 1.0f - distance + (noise - 0.5f) * 0.72f;
    out.a = SmoothStep(0.0f, 0.28f, shape) * (1.0f - time * 0.38f);
    // Smokeは通常Alpha Blendへ割り当てるためRGBを事前乗算しない。
    //       アルファを二重に掛けると薄い縁が不自然に消える。
    const float shade = 0.62f + noise * 0.38f;
    out.r = shade;
    out.g = shade;
    out.b = shade;
}

/// 下部が太く上部が揺らぐ加算向け炎の1画素を生成する。
void GenerateFirePixel(float x, float y, float time, const ProceduralFlipbookSettings& settings,
                       std::uint32_t seed, PixelColor& out)
{
    const float vertical = math::Clamp01((1.0f - y) * 0.5f);
    const float width = 0.08f + (1.0f - vertical) * 0.48f;
    const float noise = WarpedNoise(x, y, time * 2.6f, settings, seed);
    const float sway = (Fbm(time * 2.0f, vertical * 3.0f, seed + 109u, 3) - 0.5f) * 0.28f * vertical;
    const float side = std::abs(x - sway) / width;
    const float top = vertical + (noise - 0.5f) * 0.35f;
    const float shape = (1.02f - side) * SmoothStep(0.03f, 0.22f, top)
        * SmoothStep(1.08f, 0.72f, top);
    out.a = SmoothStep(0.0f, 0.32f, shape + (noise - 0.5f) * 0.42f);
    const float core = math::Clamp01((1.0f - side) * (1.2f - vertical) * 1.7f) * out.a;
    out.r = out.a;
    out.g = out.a * (0.18f + core * 0.72f);
    out.b = core * 0.08f;
}

/// 発光コアから煙へ遷移する事前乗算Alpha爆発の1画素を生成する。
void GenerateExplosionPixel(float x, float y, float time,
                            const ProceduralFlipbookSettings& settings, std::uint32_t seed,
                            PixelColor& out)
{
    const float radius = 0.08f + (1.0f - std::pow(1.0f - time, 2.2f)) * 0.78f;
    const float distance = std::sqrt(x * x + y * y);
    const float noise = WarpedNoise(x, y, time * 1.4f, settings, seed);
    const float irregularDistance = distance + (noise - 0.5f) * 0.30f * radius;
    const float body = SmoothStep(radius + 0.10f, radius - 0.18f, irregularDistance);
    const float fade = 1.0f - SmoothStep(0.72f, 1.0f, time);
    out.a = body * (0.72f + noise * 0.28f) * fade;
    const float hot = math::Clamp01((1.0f - time * 1.45f) * 2.0f)
        * SmoothStep(radius, radius * 0.18f, irregularDistance);
    const float smoke = out.a * (1.0f - hot * 0.55f);
    // Premultiplied Alphaで発光する芯と遮蔽する煙を同居させる。
    out.r = smoke * 0.18f + hot * 1.0f;
    out.g = smoke * 0.16f + hot * 0.34f;
    out.b = smoke * 0.14f + hot * 0.035f;
}

/// Curl状のRG変位と円形Alphaマスクを持つ歪みの1画素を生成する。
void GenerateDistortionPixel(float x, float y, float time,
                             const ProceduralFlipbookSettings& settings, std::uint32_t seed,
                             PixelColor& out)
{
    const float phase = time * PI * 2.0f;
    const float sampleX = x + std::cos(phase) * 0.23f;
    const float sampleY = y + std::sin(phase) * 0.23f;
    constexpr float epsilon = 0.012f;
    const float nx0 = WarpedNoise(sampleX - epsilon, sampleY, 0.0f, settings, seed);
    const float nx1 = WarpedNoise(sampleX + epsilon, sampleY, 0.0f, settings, seed);
    const float ny0 = WarpedNoise(sampleX, sampleY - epsilon, 0.0f, settings, seed);
    const float ny1 = WarpedNoise(sampleX, sampleY + epsilon, 0.0f, settings, seed);
    Float2 flow{ (ny1 - ny0) / (epsilon * 2.0f), -(nx1 - nx0) / (epsilon * 2.0f) };
    const float length = std::sqrt(flow.x * flow.x + flow.y * flow.y);
    if (length > 0.001f) {
        flow.x /= length;
        flow.y /= length;
    }
    const float radialDistance = std::sqrt(x * x + y * y);
    const float mask = SmoothStep(1.0f, 0.62f, radialDistance);
    const float strength = mask * 0.42f;
    out.r = 0.5f + flow.x * strength;
    out.g = 0.5f + flow.y * strength;
    out.b = 0.5f;
    out.a = mask;
}

/// プリセットに応じた画素生成関数へ振り分ける。Distortion だけループ時間、他は一発もの時間を使う。
PixelColor GeneratePixel(const ProceduralFlipbookSettings& settings, float x, float y,
                         float oneShotTime, float loopTime, std::uint32_t rowSeed)
{
    PixelColor pixel;
    switch (settings.preset) {
    case ProceduralFlipbookPreset::Smoke:
        GenerateSmokePixel(x, y, oneShotTime, settings, rowSeed, pixel);
        break;
    case ProceduralFlipbookPreset::Fire:
        GenerateFirePixel(x, y, oneShotTime, settings, rowSeed, pixel);
        break;
    case ProceduralFlipbookPreset::Explosion:
        GenerateExplosionPixel(x, y, oneShotTime, settings, rowSeed, pixel);
        break;
    case ProceduralFlipbookPreset::Distortion:
        GenerateDistortionPixel(x, y, loopTime, settings, rowSeed, pixel);
        break;
    }
    return pixel;
}

/// 行・コマ・画素の順に全画素を生成して atlas 画像へ書き込む。
void RenderFlipbookAtlas(const ProceduralFlipbookSettings& settings, RgbaImage& image)
{
    for (int row = 0; row < settings.rows; ++row) {
        const std::uint32_t rowSeed = settings.seed + static_cast<std::uint32_t>(row) * 7919u;
        for (int frame = 0; frame < settings.columns; ++frame) {
            const float oneShotTime = settings.columns > 1
                ? static_cast<float>(frame) / static_cast<float>(settings.columns - 1) : 0.0f;
            const float loopTime = static_cast<float>(frame) / static_cast<float>(settings.columns);
            for (int pixelY = 0; pixelY < settings.frameSize; ++pixelY) {
                for (int pixelX = 0; pixelX < settings.frameSize; ++pixelX) {
                    const float x = (static_cast<float>(pixelX) + 0.5f)
                        / static_cast<float>(settings.frameSize) * 2.0f - 1.0f;
                    const float y = (static_cast<float>(pixelY) + 0.5f)
                        / static_cast<float>(settings.frameSize) * 2.0f - 1.0f;
                    const PixelColor pixel = GeneratePixel(settings, x, y, oneShotTime, loopTime, rowSeed);
                    image.Set(frame * settings.frameSize + pixelX,
                              row * settings.frameSize + pixelY, pixel.r, pixel.g, pixel.b, pixel.a);
                }
            }
        }
    }
}

/// プリセットに合うテクスチャのメタ情報を保存する。
bool SaveFlipbookMeta(ProceduralFlipbookPreset preset, const std::filesystem::path& destination,
                      std::string& outError)
{
    if (preset == ProceduralFlipbookPreset::Distortion) {
        // RG変位とAlphaマスクを全て保持するためBC7。BC5ではAlphaが失われる。
        return SaveTextureMeta(destination, TextureType::Data, TextureCompression::BC7,
                               AlphaMode::Straight, false, outError);
    }
    const AlphaMode alphaMode = preset == ProceduralFlipbookPreset::Explosion
        ? AlphaMode::Premultiplied : AlphaMode::Straight;
    return SaveTextureMeta(destination, TextureType::Color, TextureCompression::Auto,
                           alphaMode, false, outError);
}

/// 回復可能エラーをUIへ返す共通失敗結果を作る。
ProceduralVFXTextureResult Fail(std::string message)
{
    ProceduralVFXTextureResult result;
    result.message = std::move(message);
    return result;
}

} // namespace

/// UIとファイル名で共有する安定したプリセット表示名を返す。
const char* ProceduralFlipbookPresetName(ProceduralFlipbookPreset preset)
{
    switch (preset) {
    case ProceduralFlipbookPreset::Smoke:
        return "Smoke";
    case ProceduralFlipbookPreset::Fire:
        return "Fire";
    case ProceduralFlipbookPreset::Explosion:
        return "Explosion";
    case ProceduralFlipbookPreset::Distortion:
        return "Distortion";
    }
    return "VFX";
}

/// 指定プリセットを行別バリエーション付きRGBAアトラスとして生成する。
ProceduralVFXTextureResult GenerateProceduralFlipbook(
    const std::string& outputDirectory, const ProceduralFlipbookSettings& inputSettings)
{
    ProceduralFlipbookSettings settings = inputSettings;
    settings.frameSize = std::clamp(settings.frameSize, 32, 512);
    settings.columns = std::clamp(settings.columns, 2, 32);
    settings.rows = std::clamp(settings.rows, 1, 16);
    settings.noiseScale = std::clamp(settings.noiseScale, 0.25f, 32.0f);
    settings.warpStrength = std::clamp(settings.warpStrength, 0.0f, 3.0f);

    const std::size_t atlasWidth = static_cast<std::size_t>(settings.frameSize) * settings.columns;
    const std::size_t atlasHeight = static_cast<std::size_t>(settings.frameSize) * settings.rows;
    constexpr std::size_t MAX_ATLAS_PIXELS = 16u * 1024u * 1024u;
    if (atlasWidth > 16384u || atlasHeight > 16384u
        || atlasWidth * atlasHeight > MAX_ATLAS_PIXELS) {
        return Fail("The atlas is too large (max 16384 px per side and 16M pixels in total).");
    }

    std::filesystem::path directory(outputDirectory);
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) {
        return Fail("Cannot create the output directory: " + directory.string());
    }

    const std::string baseName = std::string("Procedural")
        + ProceduralFlipbookPresetName(settings.preset) + "_" + std::to_string(settings.seed);
    const std::filesystem::path base = FindAvailableBase(directory, baseName, { ".png" });
    if (base.empty()) {
        return Fail("Cannot find a free output file name.");
    }
    const std::filesystem::path destination = base.string() + ".png";

    RgbaImage image;
    image.width = static_cast<int>(atlasWidth);
    image.height = static_cast<int>(atlasHeight);
    image.pixels.resize(static_cast<std::size_t>(image.width) * image.height * 4);
    RenderFlipbookAtlas(settings, image);

    std::string saveError;
    if (!SavePng(image, destination, saveError)) {
        return Fail(std::move(saveError));
    }
    if (!SaveFlipbookMeta(settings.preset, destination, saveError)) {
        return Fail(std::move(saveError));
    }

    ProceduralVFXTextureResult result;
    result.success = true;
    result.albedoPath = destination.string();
    result.message = std::string(ProceduralFlipbookPresetName(settings.preset)) + " Flipbook generated: "
        + std::to_string(settings.columns) + " frames x " + std::to_string(settings.rows) + " variants";
    return result;
}

} // namespace fbzz::asset
