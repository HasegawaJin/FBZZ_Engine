/// @file    FluidBaker.cpp
/// @brief   流体レシピ → フリップブック / Motion Vector / 速度場 PNG
/// @author  Hasegawa Jin
/// @date    2026-09-11
/// @note DirectXTex の WIC PNG エンコーダーに必要。
#pragma comment(lib, "ole32.lib")

#include <Engine/Fluid/Baking/FluidBaker.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>

#include "../../Asset/Flipbook/Atlas/FlipbookImageIO.hpp"

#include <Engine/Asset/Flipbook/BakeFingerprint.hpp>
#include <Engine/Fluid/Baking/FluidBakeBudget.hpp>
#include <Engine/Fluid/Rendering/FluidFireRendering.hpp>
#include <Engine/Fluid/Rendering/FluidRenderMath.hpp>
#include <Engine/Asset/Flipbook/Atlas/FlipbookMotionVectorEncoding.hpp>
#include <Fluid/Solver/FluidSolver.hpp>
#include <Fluid/Stepping/FluidStepping.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/Fluid/Import/VectorFieldFile.hpp>
#include <Engine/Asset/VFX/Particles/ParticleColorSpace.hpp>
#include <Core/Util/PathUtil.hpp>

#include <DirectXTex.h>
#include <Windows.h>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <numeric>
#include <system_error>
#include <utility>

namespace fbzz::asset {
namespace {

constexpr int kMaxAtlasDimension = 16384;
/// @brief 超解像で内部に描く 1 コマの上限 [px]。これを超えると 1 コマで数百 MB になる。
constexpr int kMaxInternalFrameSize = 1024;

[[nodiscard]] float SmoothStep(float edge0, float edge1, float value)
{
    const float t = math::Clamp01((value - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] float ToLinear(float srgb)
{
    return scene::ParticleSrgbToLinear(math::Clamp01(srgb));
}
[[nodiscard]] float ToSrgb(float linear)
{
    return scene::ParticleLinearToSrgb(math::Clamp01(linear));
}

struct Rgb {
    float r = 0.0f; ///< 赤 (0..1)。
    float g = 0.0f; ///< 緑 (0..1)。
    float b = 0.0f; ///< 青 (0..1)。
};

[[nodiscard]] Rgb LinearColor(const math::Vector4& srgb)
{
    return { ToLinear(srgb.x), ToLinear(srgb.y), ToLinear(srgb.z) };
}

/// @brief 気体の格子は «最長軸 = [-1,1]» で、コマの正方形がちょうどそれに重なる。
[[nodiscard]] float ToGridCoordinate(float position, int count, float cellSize)
{
    return position / cellSize + static_cast<float>(count) * 0.5f - 0.5f;
}

[[nodiscard]] float SampleCells(const std::vector<float>& cells, int nx, int ny, float gx, float gy)
{
    gx = std::clamp(gx, 0.0f, static_cast<float>(nx - 1));
    gy = std::clamp(gy, 0.0f, static_cast<float>(ny - 1));
    const int x0 = static_cast<int>(gx);
    const int y0 = static_cast<int>(gy);
    const int x1 = (std::min)(x0 + 1, nx - 1);
    const int y1 = (std::min)(y0 + 1, ny - 1);
    const float tx = gx - static_cast<float>(x0);
    const float ty = gy - static_cast<float>(y0);
    const auto at = [&](int x, int y) { return cells[static_cast<std::size_t>(y) * nx + x]; };
    const float top    = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * tx;
    const float bottom = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * tx;
    return top + (bottom - top) * ty;
}

[[nodiscard]] float CatmullRom(float p0, float p1, float p2, float p3, float t)
{
    return 0.5f * (2.0f * p1 + (p2 - p0) * t
                   + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t * t
                   + (3.0f * p1 - p0 - 3.0f * p2 + p3) * t * t * t);
}

/// @brief 双三次 (Catmull-Rom)。格子より大きく描くと、バイリニアでは格子の菱形が輪郭に残る。
[[nodiscard]] float SampleCubicCells(const std::vector<float>& cells, int nx, int ny, float gx, float gy)
{
    gx = std::clamp(gx, 0.0f, static_cast<float>(nx - 1));
    gy = std::clamp(gy, 0.0f, static_cast<float>(ny - 1));
    const int ix = static_cast<int>(gx);
    const int iy = static_cast<int>(gy);
    const float tx = gx - static_cast<float>(ix);
    const float ty = gy - static_cast<float>(iy);
    const auto at = [&](int x, int y) {
        x = std::clamp(x, 0, nx - 1);
        y = std::clamp(y, 0, ny - 1);
        return cells[static_cast<std::size_t>(y) * nx + x];
    };
    float column[4];
    for (int j = 0; j < 4; ++j) {
        const int y = iy + j - 1;
        column[j] = CatmullRom(at(ix - 1, y), at(ix, y), at(ix + 1, y), at(ix + 2, y), tx);
    }
    return CatmullRom(column[0], column[1], column[2], column[3], ty);
}

/// @brief 各セルへ届く光の透過率。光源に近い順に処理し、1.5 セル上流の «もう計算した» 値へ
/// @note 途中の吸収を掛けて伝える。
/// @note 1 セルずつ光源まで辿ると格子 N で N^3 になり (256 格子で 1 コマ数秒)、最近傍だと影が
/// @note 階段状になる。上流を双線形で引けば O(N^2) で影も滑らかになる。1.5 セルは上流点の
/// @note 双線形 4 タップが全て自分より光源側 (射影が大きい) になる最小距離。
std::vector<float> ComputeLightTransmittance(const fluid::FluidGasSolver& solver, const fluid::FluidRenderSettings& look)
{
    const int nx = solver.SizeX();
    const int ny = solver.SizeY();
    const std::size_t count = static_cast<std::size_t>(nx) * ny;
    std::vector<float> transmittance(count, 1.0f);
    if (look.selfShadow <= 0.0f) {
        return transmittance;
    }

    float lx = look.lightDirection.x;
    float ly = look.lightDirection.y;
    const float length = std::sqrt(lx * lx + ly * ly);
    if (length < 1.0e-5f) {
        lx = 0.0f;
        ly = 1.0f;
    } else {
        lx /= length;
        ly /= length;
    }

    std::vector<float> projection(count);
    std::vector<int> order(count);
    std::iota(order.begin(), order.end(), 0);
    for (std::size_t i = 0; i < count; ++i) {
        projection[i] = static_cast<float>(i % static_cast<std::size_t>(nx)) * lx
                      + static_cast<float>(i / static_cast<std::size_t>(nx)) * ly;
    }
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return projection[static_cast<std::size_t>(a)] > projection[static_cast<std::size_t>(b)];
    });

    constexpr float kStep = 1.5f;
    const std::vector<float>& density = solver.Density();
    const float absorption = look.selfShadow * solver.CellSize() * kStep;
    const float maxX = static_cast<float>(nx - 1);
    const float maxY = static_cast<float>(ny - 1);
    for (const int index : order) {
        const float x = static_cast<float>(index % nx);
        const float y = static_cast<float>(index / nx);
        const float upstreamX = x + lx * kStep;
        const float upstreamY = y + ly * kStep;
        // 格子の外から来る光は減衰していない。
        const bool inside = upstreamX >= 0.0f && upstreamX <= maxX && upstreamY >= 0.0f && upstreamY <= maxY;
        const float upstream = inside ? SampleCells(transmittance, nx, ny, upstreamX, upstreamY) : 1.0f;
        const float midDensity = SampleCells(density, nx, ny, x + lx * kStep * 0.5f, y + ly * kStep * 0.5f);
        transmittance[static_cast<std::size_t>(index)] = upstream * std::exp(-absorption * midDensity);
    }
    return transmittance;
}

/// @brief .fluid の emission_ramp / albedo_ramp (リニア HDR)。規則は EvaluateVolumeRamp と同じ: 端の外は端の色、
/// @brief 前の点より手前にある点は前の点の位置に寄せる (焼き分けで 2D と 3D の色がずれないように)。
[[nodiscard]] math::Vector3 EvaluateFluidRamp(const fluid::FluidColorRamp& ramp, float t)
{
    t = math::Clamp01(t);
    const auto& stops = ramp.stops;
    float previous = stops[0].position;
    if (t <= previous) {
        return stops[0].color;
    }
    for (std::size_t i = 1; i < stops.size(); ++i) {
        const float position = (std::max)(stops[i].position, previous);
        if (t <= position) {
            const float f = math::Clamp01((t - previous) / (std::max)(position - previous, 1.0e-5f));
            const math::Vector3& a = stops[i - 1].color;
            const math::Vector3& b = stops[i].color;
            return { a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f, a.z + (b.z - a.z) * f };
        }
        previous = position;
    }
    return stops[stops.size() - 1].color;
}

/// @brief リニアの色の明るさ (Rec.709)。
[[nodiscard]] float Luminance(const Rgb& color)
{
    return 0.2126f * color.r + 0.7152f * color.g + 0.0722f * color.b;
}

[[nodiscard]] fluid::FluidShading EffectiveGasShading(fluid::FluidShading shading)
{
    return shading == fluid::FluidShading::Liquid ? fluid::FluidShading::Smoke : shading;
}

/// @brief [1 2 1] の分離可能なぼかし。メタボールの場を微分する前に 1 回掛けると、粒子の継ぎ目で法線が暴れない。
void BlurField(std::vector<float>& field, int size)
{
    std::vector<float> temp(field.size());
    const auto at = [size](const std::vector<float>& f, int x, int y) {
        x = std::clamp(x, 0, size - 1);
        y = std::clamp(y, 0, size - 1);
        return f[static_cast<std::size_t>(y) * size + x];
    };
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            temp[static_cast<std::size_t>(y) * size + x] =
                (at(field, x - 1, y) + 2.0f * at(field, x, y) + at(field, x + 1, y)) * 0.25f;
        }
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            field[static_cast<std::size_t>(y) * size + x] =
                (at(temp, x, y - 1) + 2.0f * at(temp, x, y) + at(temp, x, y + 1)) * 0.25f;
        }
}

/// @brief factor 倍で描いたコマを縮める。
/// @note ストレートの色は α で重み付けする。透明画素の色 (液体では 0) を素直に平均すると
/// @note 縁が黒く縁取られるため。事前乗算はそのまま平均してよい。
void Downsample(const FluidFrameImage& source, int factor, bool premultiplied, FluidFrameImage& out)
{
    const int size = source.size / factor;
    out.size = size;
    out.rgba.assign(static_cast<std::size_t>(size) * size * 4, 0.0f);
    out.motion.assign(static_cast<std::size_t>(size) * size * 2, 0.0f);
    const float inverse = 1.0f / static_cast<float>(factor * factor);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            float weighted[3] = { 0.0f, 0.0f, 0.0f };
            float plain[3] = { 0.0f, 0.0f, 0.0f };
            float alpha = 0.0f;
            float motionX = 0.0f;
            float motionY = 0.0f;
            for (int sy = 0; sy < factor; ++sy) {
                for (int sx = 0; sx < factor; ++sx) {
                    const std::size_t s = static_cast<std::size_t>(y * factor + sy) * source.size
                                        + static_cast<std::size_t>(x * factor + sx);
                    const float* p = &source.rgba[s * 4];
                    for (int c = 0; c < 3; ++c) {
                        weighted[c] += p[c] * p[3];
                        plain[c] += p[c];
                    }
                    alpha += p[3];
                    motionX += source.motion[s * 2 + 0];
                    motionY += source.motion[s * 2 + 1];
                }
            }
            const std::size_t d = static_cast<std::size_t>(y) * size + x;
            for (int c = 0; c < 3; ++c) {
                out.rgba[d * 4 + c] = premultiplied || alpha <= 1.0e-6f
                    ? plain[c] * inverse : weighted[c] / alpha;
            }
            out.rgba[d * 4 + 3] = alpha * inverse;
            out.motion[d * 2 + 0] = motionX * inverse;
            out.motion[d * 2 + 1] = motionY * inverse;
        }
    }
}

/// @brief WIC は呼び出しスレッドで COM が初期化されている必要がある。エディターは焼きを別スレッドで回すので
/// @brief ここで初期化し、自分が初期化した分だけ戻す (メインスレッドの STA では RPC_E_CHANGED_MODE で素通り)。
/// 用語: COM は WIC (画像の読み書き) が使う Windows の部品の仕組みで、これを使うスレッドごとに初期化が要る。初期化の状態はスレッド単位なので、ベイク用の別スレッドで画像を書く前に、そのスレッド自身が初期化しなければならない。
class ComScope {
public:
    ComScope() : m_result(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComScope()
    {
        if (SUCCEEDED(m_result)) {
            CoUninitialize();
        }
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

private:
    HRESULT m_result; ///< CoInitializeEx の結果。成功したときだけ CoUninitialize を対にする。
};

FluidBakeResult Fail(std::string message)
{
    FluidBakeResult result;
    result.message = std::move(message);
    return result;
}

bool SaveRgbaPng(const std::vector<std::uint8_t>& pixels, int width, int height,
                 const std::filesystem::path& path, std::string& outError)
{
    DirectX::ScratchImage image;
    HRESULT hr = image.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, static_cast<std::size_t>(width),
                                    static_cast<std::size_t>(height), 1, 1);
    if (FAILED(hr)) {
        outError = "Cannot allocate the PNG output buffer.";
        return false;
    }
    const DirectX::Image* destination = image.GetImage(0, 0, 0);
    const std::size_t sourcePitch = static_cast<std::size_t>(width) * 4;
    for (int y = 0; y < height; ++y) {
        std::memcpy(destination->pixels + static_cast<std::size_t>(y) * destination->rowPitch,
                    pixels.data() + static_cast<std::size_t>(y) * sourcePitch, sourcePitch);
    }
    hr = DirectX::SaveToWICFile(*destination, DirectX::WIC_FLAGS_NONE,
                                DirectX::GetWICCodec(DirectX::WIC_CODEC_PNG), path.wstring().c_str());
    if (FAILED(hr)) {
        outError = "Cannot write the PNG: " + util::path_util::ToUtf8(path);
        return false;
    }
    return true;
}

/// @brief アトラスの .meta。Mip はコマの境界を混ぜて縁を汚すので切り、ラップも Clamp にする。
bool SaveAtlasMeta(const std::filesystem::path& path, TextureType type, TextureCompression compression,
                   AlphaMode alphaMode, std::string& outError)
{
    TextureAsset texture;
    texture.sourcePath = util::path_util::ToUtf8(path);
    texture.settings = DefaultSettingsForType(type);
    texture.settings.compression = compression;
    texture.settings.alphaMode = alphaMode;
    texture.settings.mipmaps = false;
    texture.settings.maxSize = kMaxAtlasDimension;
    texture.settings.wrapU = TextureWrap::Clamp;
    texture.settings.wrapV = TextureWrap::Clamp;
    texture.settings.filter = TextureFilter::Bilinear;
    // 速度・変位は色ではない。sRGB として読むと 0.5 (= 動かない) がずれる。
    if (GetTextureTypeTraits(type).ldrLinearData) {
        texture.settings.srgb = false;
    }
    TexDescSerializer serializer;
    const std::string metaPath = MetaSidecarPath(texture.sourcePath);
    if (!serializer.Save(texture, metaPath)) {
        outError = "Cannot write the .meta: " + metaPath;
        return false;
    }
    return true;
}

/// @brief 実際に使う超解像の倍率 (内部で描く 1 コマの上限で頭打ち)。焼きとプレビューが同じ値を使う。
int ResolveSupersampling(const fluid::FluidOutputSettings& output, int frameSize)
{
    return std::clamp((std::min)(output.supersampling, kMaxInternalFrameSize / (std::max)(frameSize, 1)), 1, 4);
}

/// @brief 1 コマを «出力の大きさ» で描く。超解像は内部で大きく描いてから縮める。
/// @note プレビューと共有する。焼きだけ超解像を掛けていた頃は、AI が見た絵より焼いた絵の方が
/// @note 滑らかで細部ノイズの効き具合を見誤っていた。
template <class Render>
void CaptureFrame(Render&& render, int size, int supersampling, bool premultiplied,
                  FluidFrameImage& scratch, FluidFrameImage& out)
{
    if (supersampling == 1) {
        render(out, size);
        return;
    }
    render(scratch, size * supersampling);
    Downsample(scratch, supersampling, premultiplied, out);
}

} // namespace

bool FluidShadingIsPremultiplied(fluid::FluidShading shading)
{
    return shading == fluid::FluidShading::Fire;
}

namespace {

/// @brief 1 画素ぶんの色と不透明度 (PNG へそのまま書く値)。
struct Rgba {
    float r = 0.0f; ///< 赤。
    float g = 0.0f; ///< 緑。
    float b = 0.0f; ///< 青。
    float a = 0.0f; ///< 不透明度。
};

/// @brief 気体 1 コマを描くために、画素ごとに変わらない値を先に求めたもの。
struct GasRenderContext {
    const fluid::FluidGasSolver& solver; ///< 描く気体ソルバー。
    const fluid::FluidRenderSettings& look; ///< レシピの描画設定。
    fluid::FluidShading shading; ///< 実際に使うシェーディング (Liquid は Smoke 扱い)。
    std::vector<float> transmittance; ///< 各セルへ届く光の透過率。影を付けないシェーディングでは空。
    Rgb litColor; ///< 煙の地の色 (リニア)。
    Rgb shadowColor; ///< 影の色 (リニア)。
    float opacity; ///< 密度から不透明度を作る倍率。
    float reference; ///< Fire の基準温度 [K]。
    float intensity; ///< Fire の強さ。
    FluidFireColorLut blackbody; ///< 黒体の色度表。Fire 以外では温度 1 K の表にして使わない。
    bool emissionRamp; ///< Emission Ramp で色を決めるか。
    bool albedoRamp; ///< 煙の色の鍵を Albedo Ramp で引くか。
    /// @note albedo_ramp の色で影を描くときは、smoke_color に対する shadow_color の明るさの比だけを掛ける。
    /// @note 成分ごとの比にすると smoke_color 用の色味が Ramp のどの色にも乗ってしまう
    /// @note (灰色の煙用の青い影が赤い煙にも乗る)。明るさの比なら Ramp の色味のまま «光と影の差» だけを引き継げる。
    float shadowRatio; ///< smoke_color に対する shadow_color の明るさの比。Albedo Ramp の影に掛ける。
    /// @note 温度が生まれるレシピ (温度か燃料を注ぐ) では温度で引き、冷めながら色が移るようにする。
    /// @note 温度が生まれないレシピで温度を引くと、常に左端の 1 色になって Ramp が効かない。
    /// @note そのときは濃さ (1 − e^−密度×opacity、[0,1] に収まる) で引く。
    bool glowByTemperature; ///< Glow の Ramp を温度で引くか (false なら濃さで引く)。
    int nx; ///< 格子の x 方向のセル数。
    int ny; ///< 格子の y 方向のセル数。
    float h; ///< セルの一辺 (最長軸 = [-1,1] の長さ)。
    const std::vector<float>& densityField; ///< 密度の格子。
    const std::vector<float>& temperatureField; ///< 温度の格子。
    bool detail; ///< 流れに乗せた細部ノイズを重ねるか。
    float weight0; ///< 細部ノイズの 1 層目の重み。
    float weight1; ///< 細部ノイズの 2 層目の重み。
    float detailScale; ///< 細部ノイズの座標倍率。

    GasRenderContext(const fluid::FluidGasSolver& gasSolver, const fluid::FluidRecipe& recipe);
};

GasRenderContext::GasRenderContext(const fluid::FluidGasSolver& gasSolver, const fluid::FluidRecipe& recipe)
    : solver(gasSolver)
    , look(recipe.render)
    , shading(EffectiveGasShading(recipe.render.shading))
    , transmittance((shading == fluid::FluidShading::Smoke || shading == fluid::FluidShading::Fire)
                        ? ComputeLightTransmittance(gasSolver, recipe.render) : std::vector<float>{})
    , litColor(LinearColor(look.smokeColor))
    , shadowColor(LinearColor(look.shadowColor))
    , opacity((std::max)(look.opacity, 0.0f))
    , reference((std::max)(look.fireKelvin, 1.0f))
    , intensity((std::max)(look.fireIntensity, 0.0f))
    , blackbody((shading == fluid::FluidShading::Fire ? reference : 1.0f) * 4.0f)
    , emissionRamp(look.useEmissionRamp)
    , albedoRamp(look.useAlbedoRamp && shading != fluid::FluidShading::Distortion)
    , shadowRatio(math::Clamp01(Luminance(shadowColor) / (std::max)(Luminance(litColor), 1.0e-4f)))
    , glowByTemperature(std::any_of(recipe.sources.begin(), recipe.sources.end(), [](const fluid::FluidSource& source) {
        return source.enabled && (source.temperature > 0.0f || source.fuel > 0.0f);
    }))
    , nx(gasSolver.SizeX())
    , ny(gasSolver.SizeY())
    , h(gasSolver.CellSize())
    , densityField(gasSolver.Density())
    , temperatureField(gasSolver.Temperature())
    , detail(look.detailStrength > 0.0f && gasSolver.HasDetail() && shading != fluid::FluidShading::Distortion)
    , weight0(1.0f)
    , weight1(0.0f)
    , detailScale((std::max)(look.detailScale, 0.1f))
{
    if (detail) {
        gasSolver.DetailWeights(weight0, weight1);
    }
}

/// @brief 画素 1 個の位置での密度・温度・速度・地の色を求めたもの。
struct GasPixel {
    float x = 0.0f; ///< 領域座標の x ([-1,1])。
    float y = 0.0f; ///< 領域座標の y ([-1,1]、上向き)。
    float gx = 0.0f; ///< 格子座標の x。
    float gy = 0.0f; ///< 格子座標の y。
    float density = 0.0f; ///< 密度 (細部ノイズ込み)。
    float temperature = 0.0f; ///< 温度 (細部ノイズ込み)。
    float alpha = 0.0f; ///< 密度から求めた不透明度。
    float vx = 0.0f; ///< 速度の x 成分。
    float vy = 0.0f; ///< 速度の y 成分。
    Rgb lit; ///< 地の色 (Glow では発光色)。
    Rgb shade; ///< 影の色。
};

/// @brief 画素 (px, py) の位置で場を標本化し、細部ノイズ・不透明度・速度・色の鍵から引く地の色を求める。
GasPixel SampleGasPixel(const GasRenderContext& ctx, int px, int py, int size)
{
    const fluid::FluidGasSolver& solver = ctx.solver;
    GasPixel p;
    // 画像の行は下向き、領域の y は上向き。
    p.x = (static_cast<float>(px) + 0.5f) / static_cast<float>(size) * 2.0f - 1.0f;
    p.y = 1.0f - (static_cast<float>(py) + 0.5f) / static_cast<float>(size) * 2.0f;
    p.gx = ToGridCoordinate(p.x, ctx.nx, ctx.h);
    p.gy = ToGridCoordinate(p.y, ctx.ny, ctx.h);
    p.density = (std::max)(SampleCubicCells(ctx.densityField, ctx.nx, ctx.ny, p.gx, p.gy), 0.0f);
    p.temperature = (std::max)(SampleCubicCells(ctx.temperatureField, ctx.nx, ctx.ny, p.gx, p.gy), 0.0f);
    if (ctx.detail && p.density + p.temperature > 1.0e-4f) {
        float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
        solver.SampleDetailCoordinate(0, p.x, p.y, u0, v0);
        solver.SampleDetailCoordinate(1, p.x, p.y, u1, v1);
        const float noise0 = FluidDetailNoise({ u0 * ctx.detailScale, v0 * ctx.detailScale, 0.0f });
        const float noise1 = FluidDetailNoise({ u1 * ctx.detailScale + kFluidDetailLayerOffset,
                                                v1 * ctx.detailScale + kFluidDetailLayerOffset,
                                                kFluidDetailLayerOffset });
        const float factor = FluidDetailFactor(ctx.look.detailStrength, ctx.weight0, ctx.weight1, noise0, noise1);
        p.density *= factor;
        p.temperature *= factor;
    }
    p.alpha = 1.0f - std::exp(-p.density * ctx.opacity);
    float vz = 0.0f;
    solver.SampleVelocity(p.x, p.y, 0.0f, p.vx, p.vy, vz);

    // 地の色 (Glow では発光色) と影の色。albedo_ramp なら、ここに流れてきた煙の色の鍵で引く。
    p.lit = ctx.litColor;
    p.shade = ctx.shadowColor;
    if (ctx.albedoRamp && p.density > 0.0f) {
        const math::Vector3 keyed = EvaluateFluidRamp(ctx.look.albedoRamp, solver.SampleColorKey(p.x, p.y, 0.0f));
        p.lit = { keyed.x, keyed.y, keyed.z };
        p.shade = { keyed.x * ctx.shadowRatio, keyed.y * ctx.shadowRatio, keyed.z * ctx.shadowRatio };
    }
    return p;
}

/// @brief Glow: 色は一定にして、明るさを α で運ぶ (加算は rgb × a で足される)。
Rgba ShadeGlowPixel(const GasRenderContext& ctx, const GasPixel& p)
{
    Rgba c;
    if (ctx.emissionRamp) {
        // Ramp は HDR。1 で切ると芯の色が白へ潰れるので、最大の成分で割って色味だけを残す
        // (明るさは a と .mat の emissiveScale が運ぶ)。
        const math::Vector3 emission =
            EvaluateFluidRamp(ctx.look.emissionRamp, ctx.glowByTemperature ? p.temperature : p.alpha);
        const float peak = (std::max)({ emission.x, emission.y, emission.z, 1.0f });
        c.r = ToSrgb(emission.x / peak);
        c.g = ToSrgb(emission.y / peak);
        c.b = ToSrgb(emission.z / peak);
    } else {
        c.r = ToSrgb(p.lit.r);
        c.g = ToSrgb(p.lit.g);
        c.b = ToSrgb(p.lit.b);
    }
    c.a = math::Clamp01(p.alpha * (0.6f + 0.4f * math::Clamp01(p.temperature)));
    return c;
}

/// @brief Distortion: 既存の歪み素材 (ProceduralVFXTextures) と同じ符号化 (RG = 0.5 ± 変位、A = 効く範囲)。
Rgba ShadeDistortionPixel(const GasPixel& p)
{
    const math::Vector4 encoded = EncodeFluidDistortion({ p.vx, p.vy }, p.alpha, kFluidDistortionScale);
    Rgba c;
    c.r = encoded.x;
    c.g = encoded.y;
    c.b = encoded.z;
    c.a = encoded.w;
    return c;
}

/// @brief 炎の発光 (リニア HDR)。Ramp があれば Ramp が色と明るさを決め、無ければ黒体放射を使う。
math::Vector3 FireEmission(const GasRenderContext& ctx, float temperature)
{
    if (ctx.emissionRamp) {
        // Ramp が温度 → 色と明るさの両方を決める。T^4 は掛けない (明るさの伸びも Ramp の点で描く)。
        const math::Vector3 color = EvaluateFluidRamp(ctx.look.emissionRamp, temperature);
        return FluidFireRampRadiance(color, ctx.intensity);
    }
    const math::Vector3 chroma = ctx.blackbody.Chroma(temperature * ctx.reference);
    return FluidFireBlackbodyRadiance(temperature, ctx.intensity, chroma);
}

/// @brief Smoke / Fire: 光と影の色を透過率で混ぜた煙の色。Fire はそこへ事前乗算の発光を足す。
Rgba ShadeSmokeOrFirePixel(const GasRenderContext& ctx, const GasPixel& p)
{
    const float light = ctx.transmittance.empty() ? 1.0f : SampleCells(ctx.transmittance, ctx.nx, ctx.ny, p.gx, p.gy);
    const Rgb smoke = { p.shade.r + (p.lit.r - p.shade.r) * light,
                        p.shade.g + (p.lit.g - p.shade.g) * light,
                        p.shade.b + (p.lit.b - p.shade.b) * light };
    Rgba c;
    c.a = p.alpha;
    if (ctx.shading == fluid::FluidShading::Smoke) {
        c.r = ToSrgb(smoke.r);
        c.g = ToSrgb(smoke.g);
        c.b = ToSrgb(smoke.b);
        return c;
    }
    // 炎: 煤は背景を隠し、光は足すだけ (事前乗算)。8bit へ収めるため発光は 1 − e^−x で丸め、
    // 明るさは .mat の emissiveScale で戻す。輝度は T^4 (Stefan-Boltzmann)。
    const math::Vector3 fireColor = FluidFireSoftKnee(FireEmission(ctx, p.temperature));
    c.r = ToSrgb(smoke.r * p.alpha + fireColor.x);
    c.g = ToSrgb(smoke.g * p.alpha + fireColor.y);
    c.b = ToSrgb(smoke.b * p.alpha + fireColor.z);
    return c;
}

/// @brief シェーディングに応じて画素の色を決める。
Rgba ShadeGasPixel(const GasRenderContext& ctx, const GasPixel& p)
{
    switch (ctx.shading) {
    case fluid::FluidShading::Glow:
        return ShadeGlowPixel(ctx, p);
    case fluid::FluidShading::Distortion:
        return ShadeDistortionPixel(p);
    case fluid::FluidShading::Smoke:
    case fluid::FluidShading::Fire:
    default:
        return ShadeSmokeOrFirePixel(ctx, p);
    }
}

}

void RenderFluidGasFrame(const fluid::FluidGasSolver& solver, const fluid::FluidRecipe& recipe,
                         int size, float frameDt, FluidFrameImage& out)
{
    size = (std::max)(size, 1);
    out.size = size;
    out.rgba.assign(static_cast<std::size_t>(size) * size * 4, 0.0f);
    out.motion.assign(static_cast<std::size_t>(size) * size * 2, 0.0f);

    const GasRenderContext ctx(solver, recipe);
    for (int py = 0; py < size; ++py) {
        for (int px = 0; px < size; ++px) {
            const GasPixel p = SampleGasPixel(ctx, px, py, size);
            const Rgba color = ShadeGasPixel(ctx, p);
            const std::size_t pixel = static_cast<std::size_t>(py) * size + px;
            out.rgba[pixel * 4 + 0] = color.r;
            out.rgba[pixel * 4 + 1] = color.g;
            out.rgba[pixel * 4 + 2] = color.b;
            out.rgba[pixel * 4 + 3] = color.a;
            // 領域は幅 2、コマは幅 1。y は画像の下向きへ反転する。
            out.motion[pixel * 2 + 0] =  p.vx * frameDt * 0.5f;
            out.motion[pixel * 2 + 1] = -p.vy * frameDt * 0.5f;
        }
    }
}

namespace {

/// @brief メタボールの場と、場に重みを付けて足した速度・色の鍵 (画素ごと)。
struct LiquidFields {
    int size; ///< 画像の一辺 [px]。
    bool albedoRamp; ///< 色の鍵の場を持つか。
    std::vector<float> field; ///< 山の重みの合計 (メタボールの場)。
    std::vector<float> velocityX; ///< 山の重み × 粒子の x 速度の合計。
    std::vector<float> velocityY; ///< 山の重み × 粒子の y 速度の合計。
    /// @note 色の鍵 × 山の重み。場と同じぼかしを掛けてから場で割ると、液面のどの画素でも近くの粒子の鍵の重み付き平均になる。
    std::vector<float> keyField; ///< 色の鍵の場。albedoRamp のときだけ確保する。
    std::vector<float> smoothField; ///< field をぼかした場。法線と等値線に使う。

    LiquidFields(int imageSize, bool useAlbedoRamp)
        : size(imageSize)
        , albedoRamp(useAlbedoRamp)
        , field(static_cast<std::size_t>(imageSize) * imageSize, 0.0f)
        , velocityX(field.size(), 0.0f)
        , velocityY(field.size(), 0.0f)
        , keyField(useAlbedoRamp ? field.size() : 0, 0.0f)
    {
    }

    /// @brief ぼかした場を (x, y) で引く。範囲外は端の値。
    [[nodiscard]] float SmoothAt(int x, int y) const
    {
        x = std::clamp(x, 0, size - 1);
        y = std::clamp(y, 0, size - 1);
        return smoothField[static_cast<std::size_t>(y) * size + x];
    }
};

/// @brief 粒子 1 個の山 (中心 (cx, cy)・半径 radius の画素) を各場へ足す。
void SplatLiquidParticle(LiquidFields& fields, const fluid::FluidLiquidSolver::Particle& particle,
                         float cx, float cy, float radius)
{
    const int size = fields.size;
    const int x0 = (std::max)(0, static_cast<int>(std::floor(cx - radius)));
    const int x1 = (std::min)(size - 1, static_cast<int>(std::ceil(cx + radius)));
    const int y0 = (std::max)(0, static_cast<int>(std::floor(cy - radius)));
    const int y1 = (std::min)(size - 1, static_cast<int>(std::ceil(cy + radius)));
    const float inverseRadius = 1.0f / radius;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const float dx = (static_cast<float>(x) - cx) * inverseRadius;
            const float dy = (static_cast<float>(y) - cy) * inverseRadius;
            const float q2 = dx * dx + dy * dy;
            if (q2 >= 1.0f) {
                continue;
            }
            const float falloff = (1.0f - q2) * (1.0f - q2) * (1.0f - q2);
            const std::size_t pixel = static_cast<std::size_t>(y) * size + x;
            fields.field[pixel]     += falloff;
            fields.velocityX[pixel] += falloff * particle.vx;
            fields.velocityY[pixel] += falloff * particle.vy;
            if (fields.albedoRamp) {
                fields.keyField[pixel] += falloff * particle.colorKey;
            }
        }
    }
}

/// @brief メタボール: 粒子ごとに滑らかな山を足し、その等値線を液面とみなす。
void SplatLiquidParticles(const fluid::FluidLiquidSolver& solver, float lifetime, float radiusPixels,
                          float pixelsPerUnit, LiquidFields& fields)
{
    for (const fluid::FluidLiquidSolver::Particle& particle : solver.Particles()) {
        // 寿命がある飛沫は細りながら消える。いきなり消すとコマ間でポツポツ抜けて見える。
        const float life = lifetime > 0.0f ? math::Clamp01(1.0f - particle.age / lifetime) : 1.0f;
        const float radius = radiusPixels * std::sqrt(life);
        if (radius < 0.35f) {
            continue;
        }
        const float cx = (particle.x + 1.0f) * pixelsPerUnit - 0.5f;
        const float cy = (1.0f - particle.y) * pixelsPerUnit - 0.5f;
        SplatLiquidParticle(fields, particle, cx, cy, radius);
    }
}

/// @brief 山の場をぼかして smoothField を作る (色の鍵の場にも同じぼかしを掛ける)。
void BuildSmoothFields(LiquidFields& fields)
{
    fields.smoothField = fields.field;
    BlurField(fields.smoothField, fields.size);
    if (fields.albedoRamp) {
        BlurField(fields.keyField, fields.size);
    }
}

/// @brief 液面の陰影に使うライトの向きとハーフベクトル (どちらも正規化済み)。
struct LiquidLight {
    float lx; ///< ライト方向の x。
    float ly; ///< ライト方向の y。
    float lz; ///< ライト方向の z。
    float hx; ///< ハーフベクトルの x。
    float hy; ///< ハーフベクトルの y。
    float hz; ///< ハーフベクトルの z。
};

/// @brief 描画設定のライト方向 (z は 0.7 固定) を正規化し、視線 (0,0,1) とのハーフベクトルを求める。
LiquidLight MakeLiquidLight(const fluid::FluidRenderSettings& look)
{
    float lx = look.lightDirection.x;
    float ly = look.lightDirection.y;
    float lz = 0.7f;
    const float lightLength = std::sqrt(lx * lx + ly * ly + lz * lz);
    lx /= lightLength;
    ly /= lightLength;
    lz /= lightLength;
    // ハーフベクトル (視線は画面の手前 (0,0,1))。
    float hx = lx, hy = ly, hz = lz + 1.0f;
    const float halfLength = std::sqrt(hx * hx + hy * hy + hz * hz);
    hx /= halfLength;
    hy /= halfLength;
    hz /= halfLength;
    return { lx, ly, lz, hx, hy, hz };
}

/// @brief 液体 1 コマの画素ごとの陰影付けに使う、画素によらない値。
struct LiquidShadeContext {
    const fluid::FluidRenderSettings& look; ///< レシピの描画設定。
    const LiquidFields& fields; ///< 粒子から作った場。
    LiquidLight light; ///< ライトの向きとハーフベクトル。
    Rgb baseColor; ///< 液体の地の色 (リニア)。
    float threshold; ///< 液面とみなす場の値。
    float radiusPixels; ///< 粒子の半径 [px] (法線の傾きの強さに使う)。
    float frameDt; ///< コマ間隔 [s] (動きベクトルの大きさに使う)。
};

/// @brief 画素 (x, y) に液面の色と動きベクトルを書く。液面の外なら何も書かない。
void ShadeLiquidPixel(const LiquidShadeContext& ctx, int x, int y, FluidFrameImage& out)
{
    const LiquidFields& fields = ctx.fields;
    const fluid::FluidRenderSettings& look = ctx.look;
    const LiquidLight& light = ctx.light;
    const std::size_t pixel = static_cast<std::size_t>(y) * fields.size + x;
    const float value = fields.smoothField[pixel];
    if (value < 1.0e-4f) {
        return;
    }
    const float coverage = SmoothStep(ctx.threshold * 0.75f, ctx.threshold * 1.25f, value);
    if (coverage <= 0.0f) {
        return;
    }
    // 場の勾配から疑似法線を作る (y は領域の上向きへ直す)。縁ほど外へ傾いて丸く見える。
    const float gradientX = (fields.SmoothAt(x + 1, y) - fields.SmoothAt(x - 1, y)) * 0.5f;
    const float gradientY = (fields.SmoothAt(x, y - 1) - fields.SmoothAt(x, y + 1)) * 0.5f;
    float nx = -gradientX * ctx.radiusPixels;
    float ny = -gradientY * ctx.radiusPixels;
    float nz = 1.0f;
    const float normalLength = std::sqrt(nx * nx + ny * ny + nz * nz);
    nx /= normalLength;
    ny /= normalLength;
    nz /= normalLength;

    const float diffuse  = (std::max)(nx * light.lx + ny * light.ly + nz * light.lz, 0.0f);
    const float specular = std::pow((std::max)(nx * light.hx + ny * light.hy + nz * light.hz, 0.0f), 48.0f)
        * (std::max)(look.specular, 0.0f);
    const float rim = (1.0f - nz) * (1.0f - nz);
    const float lighting = 0.35f + 0.65f * diffuse;
    Rgb base = ctx.baseColor;
    if (fields.albedoRamp) {
        const math::Vector3 keyed = EvaluateFluidRamp(look.albedoRamp, fields.keyField[pixel] / value);
        base = { keyed.x, keyed.y, keyed.z };
    }
    out.rgba[pixel * 4 + 0] = ToSrgb(base.r * lighting + specular + rim * 0.25f * base.r);
    out.rgba[pixel * 4 + 1] = ToSrgb(base.g * lighting + specular + rim * 0.25f * base.g);
    out.rgba[pixel * 4 + 2] = ToSrgb(base.b * lighting + specular + rim * 0.25f * base.b);
    // ハイライトは液の色の透け具合に関係なく見える。
    out.rgba[pixel * 4 + 3] = (std::max)(coverage * math::Clamp01(look.liquidColor.w),
                                         math::Clamp01(specular) * coverage);

    if (fields.field[pixel] > 1.0e-4f) {
        const float vx = fields.velocityX[pixel] / fields.field[pixel];
        const float vy = fields.velocityY[pixel] / fields.field[pixel];
        out.motion[pixel * 2 + 0] =  vx * ctx.frameDt * 0.5f;
        out.motion[pixel * 2 + 1] = -vy * ctx.frameDt * 0.5f;
    }
}

}

void RenderFluidLiquidFrame(const fluid::FluidLiquidSolver& solver, const fluid::FluidRecipe& recipe,
                            int size, float frameDt, FluidFrameImage& out)
{
    size = (std::max)(size, 1);
    out.size = size;
    const std::size_t pixelCount = static_cast<std::size_t>(size) * size;
    out.rgba.assign(pixelCount * 4, 0.0f);
    out.motion.assign(pixelCount * 2, 0.0f);

    const fluid::FluidRenderSettings& look = recipe.render;
    const float pixelsPerUnit = static_cast<float>(size) * 0.5f;
    const float radiusPixels = (std::max)(solver.ParticleRadius() * (std::max)(look.liquidRadiusScale, 0.5f)
                                          * pixelsPerUnit, 1.0f);

    LiquidFields fields(size, look.useAlbedoRamp);
    SplatLiquidParticles(solver, recipe.liquid.particleLifetime, radiusPixels, pixelsPerUnit, fields);
    BuildSmoothFields(fields);

    const LiquidShadeContext ctx{ look, fields, MakeLiquidLight(look), LinearColor(look.liquidColor),
                                  (std::max)(look.liquidThreshold, 0.01f), radiusPixels, frameDt };
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            ShadeLiquidPixel(ctx, x, y, out);
        }
    }
}

namespace {

/// @brief 中止が要求されているか。control.cancel が null なら false。
bool IsCancelled(const std::atomic<bool>* cancel)
{
    // 中止が要求されたかを読む。呼ばれるスレッド: ベイクを実行しているスレッド (Editor の FluidBakeService が std::async で起動した別スレッド)。
    // フラグを立てるのは別スレッド (UI を持つメインスレッド)。このフラグは「やめて」という合図だけを運び、フラグの前後で他のデータを受け渡さないので、memory_order_relaxed (原子性だけ必要) で足りる。
    // 立ったのがすぐ見えなくても、次のコマの確認で止まるだけで害は無い。
    // 用語: メモリオーダーとは、atomic 操作の前後にある他のメモリ書き込みを、他のスレッドへどの順で見せるかの指定。
    // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

/// @brief 進み具合 [0,1] を書く。control.progress が null なら何もしない。
void ReportProgress(const FluidBakeControl& control, float value)
{
    // 進み具合 [0,1] を書く。呼ばれるスレッド: ベイクを実行しているスレッド。読むのは UI のメインスレッド (進捗バーの表示)。
    // 進捗は表示用の値で、他のデータの可視性を担わない。古い値が少し見えても表示が遅れるだけなので relaxed で足りる。
    // 書き手はこのスレッド 1 本だけなので、値が飛び交って壊れることは無い。
    if (control.progress != nullptr) {
        control.progress->store(value, std::memory_order_relaxed);
    }
}

/// @brief 1 コマぶんの所要時間を合計へ足し、これまでで最長なら秒数とコマ番号を記録する。
void RecordStageTime(std::atomic<float>& total, std::atomic<float>& slowestSeconds, std::atomic<int>& slowestFrame,
                     float seconds, int frame)
{
    // 工程の所要時間を実測値 (FluidBakeTiming) へ足す。呼ばれるスレッド: ベイクを実行しているスレッド。読むのは UI のメインスレッド (表示)。
    // 合計は fetch_add (読んで足して書く 1 回の分割できない操作) にしてある。表示用なので順序の保証は要らず relaxed。
    // 最長の更新 (load → 比較 → store の 3 手) は分割できない 1 操作ではない。書き手がこのスレッド 1 本だけという前提で成り立つ。複数のスレッドが同じ timing に書くと、最長の秒数とコマ番号が食い違う恐れがある。
    // 表示用の値 (秒数とコマ番号) は別々の atomic なので、読み手が一瞬だけ「新しい秒数と古いコマ番号」を見ることはある。表示用なので許容している。
    // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
    total.fetch_add(seconds, std::memory_order_relaxed);
    if (seconds > slowestSeconds.load(std::memory_order_relaxed)) {
        slowestSeconds.store(seconds, std::memory_order_relaxed);
        slowestFrame.store(frame, std::memory_order_relaxed);
    }
}

/// @brief 要求されたコマの番号 (requested) と、実際に撮るコマの番号 (wanted、昇順・重複なし)。
struct CaptureSchedule {
    std::vector<int> requested; ///< 丸めた後の要求コマ番号 (要求と同じ並び)。
    std::vector<int> wanted; ///< 撮るコマ番号。ループの «先頭へ混ぜる末尾の続き» を含む。
};

/// @brief 要求されたコマと、ループの «先頭へ混ぜる末尾の続き» を撮る番号として集める。
CaptureSchedule MakeCaptureSchedule(std::span<const int> frames, const fluid::FluidStepPlan& plan)
{
    const int total = plan.frameCount + plan.loopOverlap;
    CaptureSchedule schedule;
    schedule.wanted.reserve(frames.size() * 2);
    schedule.requested.reserve(frames.size());
    for (const int frame : frames) {
        const int clamped = std::clamp(frame, 0, total - 1);
        schedule.requested.push_back(clamped);
        schedule.wanted.push_back(clamped);
        if (plan.loopOverlap > 0 && clamped < plan.loopOverlap) {
            schedule.wanted.push_back(plan.frameCount + clamped);
        }
    }
    std::sort(schedule.wanted.begin(), schedule.wanted.end());
    schedule.wanted.erase(std::unique(schedule.wanted.begin(), schedule.wanted.end()), schedule.wanted.end());
    return schedule;
}

/// @brief 気体または液体のソルバーを持ち、コマを進める・今のコマを描くを工程別の実測値つきで行う。
class BakeFrameSolver {
public:
    /// @note recipe は正規化済みで render.shading が実際に使う値になっているもの。recipe と plan は呼び出し側が生存させる。
    BakeFrameSolver(const fluid::FluidRecipe& recipe, const fluid::FluidStepPlan& plan, int frameSize,
                    FluidBakeTiming* timing)
        : m_recipe(recipe)
        , m_plan(plan)
        , m_timing(timing)
        , m_gas(IsGasKind(recipe.kind))
        , m_frameSize(frameSize)
        , m_premultiplied(FluidShadingIsPremultiplied(recipe.render.shading))
        , m_supersampling(ResolveSupersampling(recipe.output, frameSize))
    {
        if (m_gas) {
            const int resolution = fluid::ResolveGasResolution(recipe);
            m_gasSolver.Reset(recipe, resolution, resolution, 1);
        } else {
            m_liquidSolver.Reset(recipe);
        }
    }

    /// @brief 1 コマぶんソルバーを進める。frame は実測値の記録に使う番号。
    void Advance(int frame)
    {
        // 1 コマぶんソルバーを進める。呼ばれるスレッド: ベイクを実行しているスレッド。ソルバー (m_gasSolver / m_liquidSolver) はこのスレッドだけが持ち、他のスレッドと共有しない。
        // 共有するのは m_timing の atomic だけ (UI が読む)。
        if (m_timing != nullptr) {
            // 現在の工程番号 (0 = シミュレーション) を公開する。UI が「いまどの工程か」を表示するために読む。表示用で他のデータの可視性を担わないので relaxed。
            m_timing->stage.store(0, std::memory_order_relaxed);
        }
        const auto started = std::chrono::steady_clock::now();
        if (m_gas) {
            fluid::AdvanceFluidFrame(m_gasSolver, m_plan);
        }
        else {
            fluid::AdvanceFluidFrame(m_liquidSolver, m_plan);
        }
        if (m_timing != nullptr) {
            const float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - started).count();
            RecordStageTime(m_timing->simulationSeconds, m_timing->slowestSimulationFrameSeconds,
                            m_timing->slowestSimulationFrame, seconds, frame);
        }
    }

    /// @brief 今のコマを image へ描く (超解像は内部で大きく描いてから縮める)。
    void Capture(FluidFrameImage& image, int frame)
    {
        // 今のコマを画像へ描く。呼ばれるスレッド: ベイクを実行しているスレッド。描く処理も同じスレッドで順に行い、並列化はしていない。
        if (m_timing != nullptr) {
            // 工程番号 1 = 描画。
            m_timing->stage.store(1, std::memory_order_relaxed);
        }
        const auto started = std::chrono::steady_clock::now();
        CaptureFrame([&](FluidFrameImage& destination, int renderPixels) {
            if (m_gas) {
                RenderFluidGasFrame(m_gasSolver, m_recipe, renderPixels, m_plan.frameDt, destination);
            }
            else {
                RenderFluidLiquidFrame(m_liquidSolver, m_recipe, renderPixels, m_plan.frameDt, destination);
            }
        }, m_frameSize, m_supersampling, m_premultiplied, m_scratch, image);
        if (m_timing != nullptr) {
            const float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - started).count();
            RecordStageTime(m_timing->renderSeconds, m_timing->slowestRenderFrameSeconds,
                            m_timing->slowestRenderFrame, seconds, frame);
        }
    }

private:
    const fluid::FluidRecipe& m_recipe; ///< 正規化済みのレシピ。
    const fluid::FluidStepPlan& m_plan; ///< コマ間隔・刻み数・ウォームアップの計画。
    FluidBakeTiming* m_timing; ///< 工程別の実測値の書き込み先。null なら計らない。
    bool m_gas; ///< 気体レシピか (false なら液体)。
    int m_frameSize; ///< 出力 1 コマの一辺 [px]。
    bool m_premultiplied; ///< rgba が事前乗算か。
    int m_supersampling; ///< 超解像の倍率。
    fluid::FluidGasSolver m_gasSolver; ///< 気体のソルバー (気体レシピのときだけ使う)。
    fluid::FluidLiquidSolver m_liquidSolver; ///< 液体のソルバー (液体レシピのときだけ使う)。
    FluidFrameImage m_scratch; ///< 超解像で大きく描くための作業画像。
};

/// @brief ウォームアップを進め、撮るコマを昇順に captured へ描く。中止されたら false。
/// @note 進み具合は全工程の 95% まで報告する。
bool RunCaptureLoop(BakeFrameSolver& solver, const CaptureSchedule& schedule, const fluid::FluidStepPlan& plan,
                    const FluidBakeControl& control, std::vector<FluidFrameImage>& captured)
{
    // ウォームアップから最後のコマまでを順に進め、必要なコマを描く。呼ばれるスレッド: ベイクを実行しているスレッド。
    // コマの進行は前のコマの結果に依存するので、並列にはできず、1 本のスレッドで順に回す。
    // コマごとに中止の旗を確認し、進捗を書く (どちらも別スレッドの UI と atomic 経由でやり取りする)。中止されたら false を返し、途中の captured は呼び出し側が捨てる。
    const std::vector<int>& wanted = schedule.wanted;
    const int lastFrame = wanted.back();
    const int totalSteps = (std::max)(plan.warmupFrames + lastFrame + 1, 1);
    const auto step = [&](int index) {
        ReportProgress(control, 0.95f * static_cast<float>(index + 1) / static_cast<float>(totalSteps));
    };

    for (int i = 0; i < plan.warmupFrames; ++i) {
        if (IsCancelled(control.cancel)) {
            return false;
        }
        solver.Advance(i - plan.warmupFrames);
        step(i);
    }
    std::size_t next = 0;
    for (int i = 0; i <= lastFrame; ++i) {
        if (IsCancelled(control.cancel)) {
            return false;
        }
        if (next < wanted.size() && wanted[next] == i) {
            solver.Capture(captured[next++], i);
        }
        if (i < lastFrame) {
            solver.Advance(i);
        }
        step(plan.warmupFrames + i);
    }
    return true;
}

/// @brief wanted の中での frame の位置。
std::size_t IndexOfWanted(const std::vector<int>& wanted, int frame)
{
    return static_cast<std::size_t>(std::lower_bound(wanted.begin(), wanted.end(), frame) - wanted.begin());
}

/// @brief 先頭 overlap コマは «最終コマの続き» から元のコマへ滑らかに移す (焼きと同じ規則)。
void BlendLoopOverlap(const CaptureSchedule& schedule, const fluid::FluidStepPlan& plan,
                      std::vector<FluidFrameImage>& captured)
{
    for (const int frame : schedule.requested) {
        if (plan.loopOverlap <= 0 || frame >= plan.loopOverlap) {
            continue;
        }
        FluidFrameImage& head = captured[IndexOfWanted(schedule.wanted, frame)];
        const FluidFrameImage& tail = captured[IndexOfWanted(schedule.wanted, plan.frameCount + frame)];
        if (head.size != tail.size) {
            continue;
        }
        const float keep = fluid::FluidLoopKeepWeight(frame, plan.loopOverlap);
        for (std::size_t k = 0; k < head.rgba.size() && k < tail.rgba.size(); ++k) {
            head.rgba[k] = tail.rgba[k] + (head.rgba[k] - tail.rgba[k]) * keep;
        }
        for (std::size_t k = 0; k < head.motion.size() && k < tail.motion.size(); ++k) {
            head.motion[k] = tail.motion[k] + (head.motion[k] - tail.motion[k]) * keep;
        }
    }
}

}

bool RenderFluidBakeFrames(const fluid::FluidRecipe& source, std::span<const int> frames, int size,
                           std::vector<FluidFrameImage>& out, const FluidBakeControl& control)
{
    // 指定したコマを解いて画像にする。ベイクの本体であり、プレビューも使う。
    // 呼ばれるスレッド: Editor の FluidBakeService が起動したワーカー (std::async のスレッド)。メインスレッドで呼ぶと、解き終わるまで UI が止まる。
    // recipe はコピー (source を直接触らない) し、ソルバーも画像もこの関数のローカル。他のスレッドと共有するのは control の 3 つ (progress・cancel・timing) だけ。
    out.clear();
    if (frames.empty()) {
        return false;
    }
    fluid::FluidRecipe recipe = source;
    fluid::FluidOutputSettings& output = recipe.output;
    fluid::NormalizeFluidOutput(output);
    const fluid::FluidStepPlan plan = fluid::MakeFluidStepPlan(recipe);
    const int frameSize = size > 0 ? std::clamp(size, 16, kMaxInternalFrameSize) : output.frameSize;
    if (IsGasKind(recipe.kind)) {
        recipe.render.shading = EffectiveGasShading(recipe.render.shading);
    } else {
        recipe.render.shading = fluid::FluidShading::Liquid;
    }

    const CaptureSchedule schedule = MakeCaptureSchedule(frames, plan);
    BakeFrameSolver solver(recipe, plan, frameSize, control.timing);
    std::vector<FluidFrameImage> captured(schedule.wanted.size());
    if (!RunCaptureLoop(solver, schedule, plan, control, captured)) {
        return false;
    }
    BlendLoopOverlap(schedule, plan, captured);
    out.reserve(schedule.requested.size());
    for (const int frame : schedule.requested) {
        out.push_back(std::move(captured[IndexOfWanted(schedule.wanted, frame)]));
    }
    ReportProgress(control, control.timing != nullptr ? 0.95f : 1.0f);
    return !out.empty() && out.front().size > 0;
}

bool RenderFluidBakeFrame(const fluid::FluidRecipe& recipe, int frame, int size, FluidFrameImage& out,
                          std::atomic<float>* progress, const std::atomic<bool>* cancel)
{
    // 1 コマだけを解いて画像にする。RenderFluidBakeFrames の薄い入口で、スレッドの扱いは同じ (呼ばれたスレッドで完結し、共有するのは progress と cancel だけ)。
    const int frames[] = { frame };
    std::vector<FluidFrameImage> images;
    if (!RenderFluidBakeFrames(recipe, frames, size, images, { progress, cancel })) {
        return false;
    }
    out = std::move(images.front());
    return true;
}

namespace {

/// @brief アトラスの寸法 (タイルの並びと画素数)。
struct AtlasLayout {
    int tile = 0; ///< 1 コマの一辺 [px]。
    int frames = 0; ///< コマ数。
    int width = 0; ///< アトラスの幅 [px]。
    int height = 0; ///< アトラスの高さ [px]。
    std::size_t pixels = 0; ///< アトラスの画素数。
    FlipbookGrid grid; ///< タイルの並び (列・行・コマ数)。
};

AtlasLayout MakeAtlasLayout(const fluid::FluidOutputSettings& output, int frames)
{
    AtlasLayout layout;
    layout.tile = output.frameSize;
    layout.frames = frames;
    layout.width = layout.tile * output.columns;
    layout.height = layout.tile * output.rows;
    layout.pixels = static_cast<std::size_t>(layout.width) * layout.height;
    layout.grid.columns = output.columns;
    layout.grid.rows = output.rows;
    layout.grid.frameCount = frames;
    return layout;
}

/// @brief アトラス上で、タイル原点 origin から見た (x, y) の画素番号。
std::size_t AtlasPixelIndex(const AtlasLayout& layout, const FlipbookTileOrigin& origin, int x, int y)
{
    return static_cast<std::size_t>(origin.y + static_cast<std::uint32_t>(y)) * layout.width
        + origin.x + static_cast<std::uint32_t>(x);
}

/// @brief 正規化したレシピのコピー。
fluid::FluidRecipe NormalizedRecipe(const fluid::FluidRecipe& source)
{
    fluid::FluidRecipe recipe = source;
    fluid::NormalizeFluidOutput(recipe.output);
    return recipe;
}

/// @brief 焼きの間じゅう変わらない値 (正規化したレシピ・計画・シェーディング・アトラスの寸法)。
struct BakeContext {
    fluid::FluidRecipe recipe; ///< 正規化済みのレシピ。ResolveBakeShading の後は render.shading が実際に使う値になる。
    fluid::FluidStepPlan plan; ///< コマ数・コマ間隔・ウォームアップの計画。
    AtlasLayout layout; ///< アトラスの寸法。
    bool gas = false; ///< 気体レシピか (false なら液体)。
    fluid::FluidShading shading = fluid::FluidShading::Liquid; ///< 実際に使うシェーディング。
    bool premultiplied = false; ///< rgba が事前乗算か。
    int supersampling = 1; ///< 実際に使った超解像の倍率。
    int gridResolution = 0; ///< 気体で解いた格子の一辺 (液体は 0)。

    explicit BakeContext(const fluid::FluidRecipe& source)
        : recipe(NormalizedRecipe(source))
        , plan(fluid::MakeFluidStepPlan(recipe))
        , layout(MakeAtlasLayout(recipe.output, plan.frameCount))
        , gas(IsGasKind(recipe.kind))
    {
    }
};

/// @brief 出力先の寸法・容量・発生源の有無を確かめる。だめなら outError に理由を書いて false。
bool ValidateBakeRequest(const BakeContext& ctx, const std::string& basePath, std::string& outError)
{
    const fluid::FluidOutputSettings& output = ctx.recipe.output;
    if (ctx.layout.tile * output.columns > kMaxAtlasDimension || ctx.layout.tile * output.rows > kMaxAtlasDimension) {
        outError = "The atlas exceeds the maximum size of 16384px (reduce Frame Size x Columns / Rows).";
        return false;
    }
    if (!ValidateFluidBakeBudget(EstimateFluidBakeBudget(ctx.recipe),
                                 util::path_util::FromUtf8(basePath).parent_path(), outError)) {
        return false;
    }
    // 無効な発生源しか無いと、何も湧かないまま空のコマを焼き切ってしまう。
    if (std::none_of(ctx.recipe.sources.begin(), ctx.recipe.sources.end(),
                     [](const fluid::FluidSource& source) { return source.enabled; })) {
        outError = "There is no valid Source.";
        return false;
    }
    return true;
}

/// @brief 実際に使うシェーディングをレシピへ書き戻し、事前乗算・超解像・格子の解像度を決める。
void ResolveBakeShading(BakeContext& ctx)
{
    ctx.shading = ctx.gas ? EffectiveGasShading(ctx.recipe.render.shading) : fluid::FluidShading::Liquid;
    ctx.recipe.render.shading = ctx.shading;
    ctx.premultiplied = FluidShadingIsPremultiplied(ctx.shading);
    ctx.supersampling = ResolveSupersampling(ctx.recipe.output, ctx.layout.tile);
    ctx.gridResolution = ctx.gas ? fluid::ResolveGasResolution(ctx.recipe) : 0;
}

/// @brief 見えている画素の Motion Vector を集める作業領域。
struct MotionAccumulator {
    std::vector<math::Vector2> displacement; ///< アトラス UV の変位。
    std::vector<float> coverage; ///< 見えている度合い (縁の広げ方に使う)。
    std::vector<math::Vector2> visible; ///< 見えている画素の変位 (強さの決定に使う)。
};

/// @brief 1 コマの見えている画素を、アトラス上の位置へ変位と見え方として書き込む。
void AccumulateFrameMotion(const AtlasLayout& layout, fluid::FluidShading shading, const FluidFrameImage& image,
                           int frame, MotionAccumulator& acc)
{
    const int size = layout.tile;
    const auto tileSize = static_cast<std::uint32_t>(size);
    const FlipbookTileOrigin origin = TileOriginPx(frame, layout.grid, tileSize, tileSize);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const std::size_t sourcePixel = static_cast<std::size_t>(y) * size + x;
            const float* rgba = &image.rgba[sourcePixel * 4];
            // 炎の芯は α が 0 でも光って見える (事前乗算の加算成分)。
            const float visibility = shading == fluid::FluidShading::Fire
                ? (std::max)(rgba[3], (std::max)(rgba[0], (std::max)(rgba[1], rgba[2])))
                : rgba[3];
            if (visibility < 0.02f) {
                continue;
            }
            const math::Vector2 displacement = TileUvToAtlasUv(
                { image.motion[sourcePixel * 2 + 0], image.motion[sourcePixel * 2 + 1] }, layout.grid);
            const std::size_t destination = AtlasPixelIndex(layout, origin, x, y);
            acc.displacement[destination] = displacement;
            acc.coverage[destination] = visibility;
            acc.visible.push_back(displacement);
        }
    }
}

/// @brief アトラス全体の Motion Vector (変位と、8bit へ符号化する強さ)。
struct MotionAtlas {
    std::vector<math::Vector2> displacement; ///< アトラス UV の変位 (縁を広げた後)。
    float strength = 0.0f; ///< 符号化の強さ。見える画素が無ければ 0。
};

/// @brief 全コマの見えている画素から Motion Vector のアトラスを作る。
/// @note Motion Vector の保存値は FlipbookMotionVectorEncoding.hpp の規約 (m = −d / S) に従う。
/// @note 規約を自前で持つと生成器ごとに符号や単位がずれても誰も気付けない (実際に一度ずれていた)。
/// @note S は «見えている画素» の最大変位 [アトラス UV]。空っぽの場所の速い流れで上限を決めると、
/// @note 肝心の煙の動きが 8bit の数段にしか割り当たらず warp がガタつくため見えている画素だけで計る。
MotionAtlas BuildMotionAtlas(const AtlasLayout& layout, fluid::FluidShading shading,
                             const std::vector<FluidFrameImage>& images)
{
    MotionAccumulator acc;
    acc.displacement.assign(layout.pixels, math::Vector2::ZERO);
    acc.coverage.assign(layout.pixels, 0.0f);
    for (int frame = 0; frame < layout.frames; ++frame) {
        AccumulateFrameMotion(layout, shading, images[static_cast<std::size_t>(frame)], frame, acc);
    }
    const auto tileSize = static_cast<std::uint32_t>(layout.tile);
    // 縁は Bilinear で «速度 0 の空白» と混ざって動きが鈍る。覆われた近傍の速度を外へ広げる。
    DilateMotion(acc.displacement, acc.coverage, {static_cast<std::uint32_t>(layout.width), static_cast<std::uint32_t>(layout.height), layout.grid, tileSize, tileSize}, /*iterations=*/4);
    MotionAtlas atlas;
    atlas.strength = acc.visible.empty() ? 0.0f : ComputeRecommendedStrength(acc.visible, 0.0f);
    atlas.displacement = std::move(acc.displacement);
    return atlas;
}

/// @brief 焼き上がったアトラス (8bit の色と、あれば Motion Vector)。
struct BakedAtlas {
    AtlasLayout layout; ///< アトラスの寸法。
    std::vector<std::uint8_t> albedo; ///< RGBA8 の色のアトラス。
    std::vector<std::uint8_t> motion; ///< RG に Motion Vector を持つ RGBA8 のアトラス。持たないときは空。
    bool hasMotion = false; ///< Motion Vector を焼いたか。
    float motionStrength = 0.0f; ///< 焼いた Motion Vector の強さ。焼かないときは 0。
};

/// @brief コマの画像を、アトラスの 8bit の色と Motion Vector へ並べて符号化する。
void RasterizeAtlas(const std::vector<FluidFrameImage>& images, const MotionAtlas& motionAtlas, BakedAtlas& atlas)
{
    const AtlasLayout& layout = atlas.layout;
    const int size = layout.tile;
    const auto tileSize = static_cast<std::uint32_t>(size);
    const auto toByte = [](float value) {
        return static_cast<std::uint8_t>(math::Clamp01(value) * 255.0f + 0.5f);
    };
    for (int frame = 0; frame < layout.frames; ++frame) {
        const FluidFrameImage& image = images[static_cast<std::size_t>(frame)];
        const FlipbookTileOrigin origin = TileOriginPx(frame, layout.grid, tileSize, tileSize);
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const std::size_t sourcePixel = static_cast<std::size_t>(y) * size + x;
                const std::size_t pixel = AtlasPixelIndex(layout, origin, x, y);
                for (int channel = 0; channel < 4; ++channel) {
                    atlas.albedo[pixel * 4 + channel] = toByte(image.rgba[sourcePixel * 4 + channel]);
                }
                if (atlas.hasMotion) {
                    const EncodedMotionVector encoded =
                        EncodeMotionVector(motionAtlas.displacement[pixel], motionAtlas.strength);
                    atlas.motion[pixel * 4 + 0] = encoded.r;
                    atlas.motion[pixel * 4 + 1] = encoded.g;
                    atlas.motion[pixel * 4 + 2] = 0;
                    atlas.motion[pixel * 4 + 3] = 255;
                }
            }
        }
    }
}

/// @brief コマの画像からアトラスを組み立てる。Motion Vector は見える画素が無ければ焼かない。
BakedAtlas BuildBakedAtlas(const BakeContext& ctx, const std::vector<FluidFrameImage>& images)
{
    BakedAtlas atlas;
    atlas.layout = ctx.layout;
    MotionAtlas motionAtlas;
    atlas.hasMotion = ctx.recipe.output.motionVectors && ctx.shading != fluid::FluidShading::Distortion;
    if (atlas.hasMotion) {
        motionAtlas = BuildMotionAtlas(ctx.layout, ctx.shading, images);
        if (motionAtlas.strength < 1.0e-5f) {
            atlas.hasMotion = false;
        }
    }
    atlas.motionStrength = atlas.hasMotion ? motionAtlas.strength : 0.0f;
    atlas.albedo.assign(ctx.layout.pixels * 4, 0);
    atlas.motion.assign(atlas.hasMotion ? ctx.layout.pixels * 4 : 0, 0);
    RasterizeAtlas(images, motionAtlas, atlas);
    return atlas;
}

/// @brief 出力するファイルのパス。
struct AtlasPaths {
    std::filesystem::path albedoPng; ///< 色のアトラスの PNG。
    std::filesystem::path motionPng; ///< Motion Vector の PNG。
    std::filesystem::path albedoDds; ///< 実行時に読むミップ付きの色の DDS。
    std::filesystem::path motionDds; ///< 実行時に読むミップ付きの Motion Vector の DDS。
};

AtlasPaths MakeAtlasPaths(const std::string& basePath)
{
    AtlasPaths paths;
    paths.albedoPng = util::path_util::FromUtf8(basePath + "_Flipbook.png");
    paths.motionPng = util::path_util::FromUtf8(basePath + "_MV.png");
    paths.albedoDds = util::path_util::FromUtf8(basePath + "_Flipbook.dds");
    paths.motionDds = util::path_util::FromUtf8(basePath + "_MV.dds");
    return paths;
}

/// @brief 色のアトラスのテクスチャ種別。歪みは色ではないので Data にする。
TextureType AlbedoTextureType(fluid::FluidShading shading)
{
    return shading == fluid::FluidShading::Distortion ? TextureType::Data : TextureType::Color;
}

/// @brief 出力フォルダーを作り、色と Motion Vector の PNG と .meta を書く。失敗・中止なら outError に理由を書いて false。
bool WriteAtlasPngs(const BakeContext& ctx, const BakedAtlas& atlas, const AtlasPaths& paths,
                    const std::atomic<bool>* cancel, std::string& outError)
{
    std::error_code directoryError;
    if (const std::filesystem::path parent = paths.albedoPng.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, directoryError);
    }
    if (directoryError) {
        outError = "Cannot create the output folder: " + directoryError.message();
        return false;
    }

    if (IsCancelled(cancel)) {
        outError = "Canceled.";
        return false;
    }
    const AtlasLayout& layout = atlas.layout;
    if (!SaveRgbaPng(atlas.albedo, layout.width, layout.height, paths.albedoPng, outError)) {
        return false;
    }
    const AlphaMode alphaMode = ctx.premultiplied ? AlphaMode::Premultiplied : AlphaMode::Straight;
    if (!SaveAtlasMeta(paths.albedoPng, AlbedoTextureType(ctx.shading), TextureCompression::Auto, alphaMode, outError)) {
        return false;
    }
    if (atlas.hasMotion) {
        if (IsCancelled(cancel)) {
            outError = "Canceled.";
            return false;
        }
        if (!SaveRgbaPng(atlas.motion, layout.width, layout.height, paths.motionPng, outError)) {
            return false;
        }
        // RG の 2 チャンネルを保てる BC5 で扱う (MV 生成ツールと同じ扱い)。
        if (!SaveAtlasMeta(paths.motionPng, TextureType::Data, TextureCompression::BC5, AlphaMode::None, outError)) {
            return false;
        }
    }
    return true;
}

/// @brief 実行時に使うミップ付きの DDS (色は BC7、Motion Vector は BC5) と .meta を書く。失敗・中止なら outError に理由を書いて false。
/// @note PNG は 1 段しか読まれず遠くの粒子がちらつくので、実行時はコマを跨がないミップ付きの DDS を使う。
bool WriteAtlasDds(const BakeContext& ctx, const BakedAtlas& atlas, const AtlasPaths& paths,
                   const std::atomic<bool>* cancel, std::string& outError)
{
    const TextureType albedoType = AlbedoTextureType(ctx.shading);
    const AlphaMode alphaMode = ctx.premultiplied ? AlphaMode::Premultiplied : AlphaMode::Straight;
    const FlipbookMipContent albedoContent = GetTextureTypeTraits(albedoType).ldrLinearData ? FlipbookMipContent::Plain
        : ctx.premultiplied                                                ? FlipbookMipContent::PremultipliedSrgb
                                                                           : FlipbookMipContent::StraightSrgb;
    const AtlasLayout& layout = atlas.layout;
    const auto tile = static_cast<std::uint32_t>(layout.tile);
    const detail::FlipbookAtlasSize atlasSize{ static_cast<std::uint32_t>(layout.width),
                                               static_cast<std::uint32_t>(layout.height), tile, tile };
    if (IsCancelled(cancel)) {
        outError = "Canceled.";
        return false;
    }
    if (!detail::SaveFlipbookDds(paths.albedoDds, atlasSize, atlas.albedo,
                                 { albedoContent, detail::FlipbookDdsCompression::BC7, cancel }, outError)
        || !detail::SaveFlipbookMeta(paths.albedoDds, albedoType, TextureCompression::BC7, alphaMode, outError)) {
        return false;
    }
    if (IsCancelled(cancel)) {
        outError = "Canceled.";
        return false;
    }
    if (atlas.hasMotion
        && (!detail::SaveFlipbookDds(paths.motionDds, atlasSize, atlas.motion,
                                     { FlipbookMipContent::Plain, detail::FlipbookDdsCompression::BC5, cancel }, outError)
            || !detail::SaveFlipbookMeta(paths.motionDds, TextureType::Data, TextureCompression::BC5, AlphaMode::None,
                                         outError))) {
        return false;
    }
    return true;
}

/// @brief ボリュームの各セルの速度を、焼くコマ数ぶん足し合わせたもの。
struct VelocitySums {
    std::vector<float> x; ///< x 成分の合計。
    std::vector<float> y; ///< y 成分の合計。
    std::vector<float> z; ///< z 成分の合計。
};

/// @brief 3D の気体をウォームアップしてから全コマ進め、各セルの速度を足し合わせる。中止されたら false。
bool AccumulateVolumeVelocity(const BakeContext& ctx, int resolution, const FluidBakeControl& control,
                              VelocitySums& sums)
{
    fluid::FluidGasSolver volume;
    volume.Reset(ctx.recipe, resolution, resolution, resolution);
    fluid::AdvanceFluidWarmup(volume, ctx.plan);
    const std::size_t cells = static_cast<std::size_t>(resolution) * resolution * resolution;
    sums.x.assign(cells, 0.0f);
    sums.y.assign(cells, 0.0f);
    sums.z.assign(cells, 0.0f);
    const int frames = ctx.layout.frames;
    for (int frame = 0; frame < frames; ++frame) {
        if (IsCancelled(control.cancel)) {
            return false;
        }
        fluid::AdvanceFluidFrame(volume, ctx.plan);
        for (std::size_t i = 0; i < cells; ++i) {
            sums.x[i] += volume.VelocityX()[i];
            sums.y[i] += volume.VelocityY()[i];
            sums.z[i] += volume.VelocityZ()[i];
        }
        ReportProgress(control, 0.95f + 0.04f * static_cast<float>(frame + 1) / static_cast<float>(frames));
    }
    return true;
}

/// @brief 速度の合計をコマ数で割って平均し、extents [m] を掛けた速度場にする。
fluid::VectorFieldAsset BuildAveragedVectorField(const fluid::FluidOutputSettings& output, const VelocitySums& sums,
                                                 int resolution, int frames)
{
    const std::size_t cells = static_cast<std::size_t>(resolution) * resolution * resolution;
    fluid::VectorFieldAsset field;
    field.sizeX = field.sizeY = field.sizeZ = static_cast<uint32_t>(resolution);
    const math::Vector3 extents = { std::fabs(output.vectorFieldExtents.x), std::fabs(output.vectorFieldExtents.y),
                                    std::fabs(output.vectorFieldExtents.z) };
    field.boundsMin = { -extents.x, -extents.y, -extents.z };
    field.boundsMax = extents;
    field.data.resize(cells);
    float maxMagnitude = 0.0f;
    const float inverseFrames = 1.0f / static_cast<float>(frames);
    for (std::size_t i = 0; i < cells; ++i) {
        // 領域の半幅 1 が extents [m] に当たるので、速度も軸ごとに extents 倍して m/s にする。
        const math::Vector3 value = { sums.x[i] * inverseFrames * extents.x,
                                      sums.y[i] * inverseFrames * extents.y,
                                      sums.z[i] * inverseFrames * extents.z };
        field.data[i] = value;
        maxMagnitude = (std::max)(maxMagnitude, value.Length());
    }
    field.maxMagnitude = (std::max)(maxMagnitude, 1.0e-4f);
    return field;
}

/// @brief 粒子を乗せる «時間平均した流れ» の速度場 PNG を焼き、result.vectorFieldPath へ書く。失敗・中止なら outError に理由を書いて false。
/// @note 1 瞬の場を焼くと、その瞬間の渦だけが永久に回り続けるので時間平均にする。
bool BakeVelocityField(const BakeContext& ctx, const std::string& basePath, const FluidBakeControl& control,
                       FluidBakeResult& result, std::string& outError)
{
    const int resolution = std::clamp(ctx.recipe.output.vectorFieldResolution, 8, 64);
    VelocitySums sums;
    if (!AccumulateVolumeVelocity(ctx, resolution, control, sums)) {
        outError = "Canceled.";
        return false;
    }
    const fluid::VectorFieldAsset field =
        BuildAveragedVectorField(ctx.recipe.output, sums, resolution, ctx.layout.frames);
    const std::string fieldPath = basePath + "_Velocity.png";
    if (!SaveVectorField(fieldPath, field)) {
        outError = "Cannot write the velocity field PNG: " + fieldPath;
        return false;
    }
    result.vectorFieldPath = fieldPath;
    return true;
}

/// @brief シェーディングに合う .mat のブレンド方式と発光倍率を result へ書く。
void ApplyShadingMaterialHints(FluidBakeResult& result, fluid::FluidShading shading)
{
    switch (shading) {
    case fluid::FluidShading::Fire:
        result.blendMode = renderer::BlendMode::PREMULTIPLIED;
        result.emissiveScale = 2.5f;
        break;
    case fluid::FluidShading::Glow:
        result.blendMode = renderer::BlendMode::ADDITIVE;
        result.emissiveScale = 1.5f;
        break;
    default:
        result.blendMode = renderer::BlendMode::ALPHA_BLEND;
        result.emissiveScale = 1.0f;
        break;
    }
}

/// @brief 焼いた結果 (パス・寸法・再生設定・.mat の設定) を result へ書く。
void FillBakeResult(FluidBakeResult& result, const BakeContext& ctx, const BakedAtlas& atlas, const AtlasPaths& paths)
{
    const fluid::FluidOutputSettings& output = ctx.recipe.output;
    result.success = true;
    result.albedoPath = util::path_util::ToUtf8(paths.albedoDds);
    if (atlas.hasMotion) {
        result.motionVectorPath = util::path_util::ToUtf8(paths.motionDds);
    }
    result.columns = output.columns;
    result.rows = output.rows;
    result.frameSize = ctx.layout.tile;
    result.gridResolution = ctx.gridResolution;
    result.supersampling = ctx.supersampling;
    result.motionVectorStrength = atlas.hasMotion ? atlas.motionStrength : 0.0f;
    result.flipbookMode = output.loop ? scene::ParticleFlipbookMode::FramesPerSecond
                                      : scene::ParticleFlipbookMode::Lifetime;
    result.framesPerSecond = static_cast<float>(ctx.layout.frames) / output.duration;
    result.distortion = ctx.shading == fluid::FluidShading::Distortion;
    ApplyShadingMaterialHints(result, ctx.shading);
}

/// @brief 焼き上がりを知らせる文 (コマ数・寸法・所要時間、あれば Motion Vector の強さと速度場 PNG)。
std::string BuildBakeMessage(const BakeContext& ctx, const BakedAtlas& atlas, const FluidBakeResult& result, float seconds)
{
    const fluid::FluidOutputSettings& output = ctx.recipe.output;
    const AtlasLayout& layout = atlas.layout;
    char summary[320];
    if (ctx.gas) {
        std::snprintf(summary, sizeof(summary),
                      "Baked: %d frames (%dx%d) / %dx%d px / grid %d / super-resolution x%d / %.2f s of simulation / took %.1f s",
                      layout.frames, output.columns, output.rows, layout.width, layout.height, ctx.gridResolution,
                      ctx.supersampling, output.duration, seconds);
    }
    else {
        std::snprintf(summary, sizeof(summary),
                      "Baked: %d frames (%dx%d) / %dx%d px / super-resolution x%d / %.2f s of simulation / took %.1f s",
                      layout.frames, output.columns, output.rows, layout.width, layout.height, ctx.supersampling,
                      output.duration, seconds);
    }
    std::string message = summary;
    if (atlas.hasMotion) {
        std::snprintf(summary, sizeof(summary), "\nMotion Vector: strength %.4f (use this value for Motion Strength in the .mat)",
                      atlas.motionStrength);
        message += summary;
    }
    if (!result.vectorFieldPath.empty()) {
        message += "\nVelocity PNG: " + result.vectorFieldPath;
    }
    return message;
}

}

FluidBakeResult BakeFluid(const fluid::FluidRecipe& source, const std::string& basePath,
                          std::atomic<float>* progress, FluidBakeTiming* timing,
                          const std::atomic<bool>* cancel)
{
    // 流体を焼いて、アトラス画像 (PNG・DDS) と .meta を書き出す。
    // 呼ばれるスレッド: Editor の FluidBakeService が std::async で起動した別スレッド。メインスレッドを止めないためで、数十秒から数分かかる。
    // 他のスレッドと共有するのは progress (ここが書き、UI が読む)・timing (同じ)・cancel (UI が書き、ここが読む) の 3 つで、いずれも atomic。それ以外の状態 (ctx・images・atlas) はこの関数のローカルで、共有しない。
    // 結果は戻り値の FluidBakeResult として future を通して呼び出し側へ渡る。出力先は呼び出し側が用意した仮フォルダーで、完成後にメインスレッドが公開するまで他のスレッドは触らない。
    const FluidBakeControl control{ progress, cancel, timing };
    ReportProgress(control, 0.0f);
    if (basePath.empty()) {
        return Fail("There is no output destination.");
    }
    BakeContext ctx(source);
    std::string error;
    if (!ValidateBakeRequest(ctx, basePath, error)) {
        return Fail(error);
    }
    ResolveBakeShading(ctx);

    // このスレッドで COM を初期化する (WIC が必要とする)。スコープを抜けると、初期化した分だけ解除する。ベイクは別スレッドで動くため、メインスレッドで初期化済みでも、このスレッドでは未初期化。
    ComScope com;
    const auto started = std::chrono::steady_clock::now();
    // コマを解くのはプレビューと同じ入口 (ループの重ねもここが面倒を見る)。
    std::vector<int> wanted(static_cast<std::size_t>(ctx.layout.frames));
    std::iota(wanted.begin(), wanted.end(), 0);
    std::vector<FluidFrameImage> images;
    if (!RenderFluidBakeFrames(ctx.recipe, wanted, ctx.layout.tile, images, control)
        || images.size() != wanted.size()) {
        return Fail(IsCancelled(cancel) ? "Canceled." : "Failed to solve the frame.");
    }
    if (IsCancelled(cancel)) {
        return Fail("Canceled.");
    }
    // 工程番号 2 = 出力 (アトラスの組み立てとファイル書き込み)。UI の進捗表示が工程名を出すために読む。ここまでが重い解きで、ここからはファイル出力が中心になる。
    if (timing != nullptr) {
        timing->stage.store(2, std::memory_order_relaxed);
    }
    const auto outputStarted = std::chrono::steady_clock::now();

    // ここから先はファイルへの書き込み。書き込みの各段階の前後で IsCancelled を確認し、中止されたら途中で戻る (戻った後の後始末は呼び出し側の仮フォルダーごとの破棄に任せる)。
    const BakedAtlas atlas = BuildBakedAtlas(ctx, images);
    const AtlasPaths paths = MakeAtlasPaths(basePath);
    if (!WriteAtlasPngs(ctx, atlas, paths, cancel, error) || !WriteAtlasDds(ctx, atlas, paths, cancel, error)) {
        return Fail(error);
    }

    FluidBakeResult result;
    if (ctx.gas && ctx.recipe.output.vectorField && !BakeVelocityField(ctx, basePath, control, result, error)) {
        return Fail(error);
    }

    // 指紋は «人が見る絵» から取る (速度場 PNG は絵に出ないので混ぜない)。
    BakeFingerprint fingerprint;
    fingerprint.Add(atlas.albedo);
    if (atlas.hasMotion) {
        fingerprint.Add(atlas.motion);
    }
    result.fingerprint = fingerprint.Finish();
    if (IsCancelled(cancel)) {
        return Fail("Canceled.");
    }
    FillBakeResult(result, ctx, atlas, paths);
    const float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - started).count();
    result.message = BuildBakeMessage(ctx, atlas, result, seconds);
    if (timing != nullptr) timing->outputSeconds.store(
        std::chrono::duration<float>(std::chrono::steady_clock::now() - outputStarted).count(),
        std::memory_order_relaxed);
    ReportProgress(control, 1.0f);
    return result;
}

} // namespace fbzz::asset
