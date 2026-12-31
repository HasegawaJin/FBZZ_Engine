/// @file    RayEnvironment.cpp
/// @brief   Raw HDR DDS の読み取りと cube texel の importance PDF。
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include <Graphics/Features/RayTracing/Scene/RayEnvironment.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/View/Lighting/RenderEnvironment.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/AssetPathService.hpp>
#define WIN32_LEAN_AND_MEAN
#include <DirectXTex.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace fbzz::renderer {
namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kMaxFaceSize = 128;
double SolidAnglePrimitive(double x, double y)
{
    return std::atan2(x * y, std::sqrt(x * x + y * y + 1));
}
/// ラジアンスの texel が有限で非負かを返す。
bool IsValidRadiance(const std::array<float, 4>& value)
{
    for (size_t component = 0; component < 3; ++component) {
        if (!std::isfinite(value[component]) || value[component] < 0) {
            return false;
        }
    }
    return true;
}

/// DDS のキューブマップを読み込み、HDR の線形キューブ (6 面・正方形) かを確かめる。
bool LoadHdrCube(const std::string& source, DirectX::TexMetadata& metadata, DirectX::ScratchImage& image)
{
    const std::wstring path = util::StringUtils::ToWide(source);
    if (FAILED(DirectX::LoadFromDDSFile(path.c_str(), DirectX::DDS_FLAGS_NONE, &metadata, image))
        || !metadata.IsCubemap() || metadata.arraySize != 6 || metadata.width != metadata.height
        || metadata.width == 0 || DirectX::IsSRGB(metadata.format)) {
        return false;
    }
    const bool hdr = metadata.format == DXGI_FORMAT_R16G16B16A16_FLOAT
        || metadata.format == DXGI_FORMAT_R32G32B32A32_FLOAT
        || metadata.format == DXGI_FORMAT_R11G11B10_FLOAT
        || metadata.format == DXGI_FORMAT_BC6H_UF16 || metadata.format == DXGI_FORMAT_BC6H_SF16;
    return hdr;
}

/// 面の画像を RGBA32F へ展開・変換する。すでに RGBA32F なら元の画像を返す。
/// @param[in] pixels 元の画像。
/// @param[out] converted 変換結果の保持先。返した画像は converted が生きている間だけ有効。
/// @return 変換後の画像。失敗したら nullptr。
const DirectX::Image* ConvertFaceToFloat(const DirectX::Image* pixels, DirectX::ScratchImage& converted)
{
    if (DirectX::IsCompressed(pixels->format)) {
        if (FAILED(DirectX::Decompress(*pixels, DXGI_FORMAT_R32G32B32A32_FLOAT, converted))) {
            return nullptr;
        }
        return converted.GetImage(0, 0, 0);
    }
    if (pixels->format != DXGI_FORMAT_R32G32B32A32_FLOAT) {
        if (FAILED(DirectX::Convert(*pixels, DXGI_FORMAT_R32G32B32A32_FLOAT,
            DirectX::TEX_FILTER_DEFAULT, 0, converted))) {
            return nullptr;
        }
        return converted.GetImage(0, 0, 0);
    }
    return pixels;
}

/// 画像の全 texel が有限で非負かを返す。
bool AreAllTexelsValid(const DirectX::Image& pixels)
{
    // GPU は原 mip0 を読むため、縮小で負値や非有限値が相殺される前に全 texel を検証する。
    for (size_t y = 0; y < pixels.height; ++y) {
        for (size_t x = 0; x < pixels.width; ++x) {
            std::array<float, 4> value{};
            std::memcpy(value.data(), pixels.pixels + y * pixels.rowPitch + x * sizeof(value), sizeof(value));
            if (!IsValidRadiance(value)) {
                return false;
            }
        }
    }
    return true;
}

/// 面 1 枚を RGBA32F へ変換して検証し、縮小して decoded の該当面へ書く。
/// @param[in] image 読み込み済みのキューブ。
/// @param[in] face 面の添字。
/// @param[in,out] decoded 書き込み先。faceSize と radiance は確保済みであること。
/// @return 成功したら true。
bool DecodeCubeFace(const DirectX::ScratchImage& image, size_t face, RayEnvironmentPixels& decoded)
{
    const DirectX::Image* pixels = image.GetImage(0, face, 0);
    if (!pixels) {
        return false;
    }
    DirectX::ScratchImage converted;
    pixels = ConvertFaceToFloat(pixels, converted);
    if (!pixels || !AreAllTexelsValid(*pixels)) {
        return false;
    }
    DirectX::ScratchImage reduced;
    if (pixels->width != decoded.faceSize) {
        if (FAILED(DirectX::Resize(*pixels, decoded.faceSize, decoded.faceSize,
            DirectX::TEX_FILTER_BOX, reduced))) {
            return false;
        }
        pixels = reduced.GetImage(0, 0, 0);
    }
    for (uint32_t y = 0; y < decoded.faceSize; ++y) {
        for (uint32_t x = 0; x < decoded.faceSize; ++x) {
            std::array<float, 4> value{};
            std::memcpy(value.data(), pixels->pixels + y * pixels->rowPitch + x * sizeof(value), sizeof(value));
            if (!IsValidRadiance(value)) {
                return false;
            }
            decoded.radiance[(face * decoded.faceSize + y) * decoded.faceSize + x]
                = {value[0], value[1], value[2]};
        }
    }
    return true;
}

bool DecodeRawCube(const std::string& source, RayEnvironmentPixels& output)
{
    DirectX::TexMetadata metadata;
    DirectX::ScratchImage image;
    if (!LoadHdrCube(source, metadata, image)) {
        return false;
    }
    RayEnvironmentPixels decoded;
    decoded.faceSize = static_cast<uint32_t>(std::min<size_t>(metadata.width, kMaxFaceSize));
    decoded.radiance.resize(static_cast<size_t>(decoded.faceSize) * decoded.faceSize * 6);
    for (size_t face = 0; face < 6; ++face) {
        if (!DecodeCubeFace(image, face, decoded)) {
            return false;
        }
    }
    output = std::move(decoded);
    return true;
}
} // namespace

bool ResolveRayConstantEnvironment(const RenderEnvironmentInput& environment,
    const Camera& camera, math::Vector3& out)
{
    if (RayEnvironmentOf(environment).requested || environment.cloudEnabled) {
        return false;
    }
    const bool blackSky = environment.sky && environment.sky->skyScatterIntensity == 0.0f;
    if (environment.sky && !blackSky) {
        return false;
    }
    if (environment.sunMoon
        && ((environment.sunMoon->sunEnabled && environment.sunMoon->sunDiskIntensity != 0.0f)
            || (environment.sunMoon->moonEnabled && environment.sunMoon->moonBrightness != 0.0f)
            || environment.sunMoon->starBrightness > 0.0f)) {
        return false;
    }
    if (!blackSky && camera.m_clearMode != CameraClearMode::SolidColor) {
        return false;
    }
    const auto& background = camera.m_backgroundColor;
    if (!std::isfinite(background.x) || !std::isfinite(background.y) || !std::isfinite(background.z)
        || background.x < 0 || background.y < 0 || background.z < 0) {
        return false;
    }
    out = blackSky ? math::Vector3::ZERO : math::Vector3{background.x, background.y, background.z};
    return true;
}

double RayCubeTexelSolidAngle(uint32_t x, uint32_t y, uint32_t faceSize)
{
    if (!faceSize || x >= faceSize || y >= faceSize) {
        return 0;
    }
    const double x0 = 2.0 * x / faceSize - 1, x1 = 2.0 * (x + 1) / faceSize - 1;
    const double y0 = 2.0 * y / faceSize - 1, y1 = 2.0 * (y + 1) / faceSize - 1;
    // cube projection の Jacobian (1+u^2+v^2)^(-3/2) をセル境界で積分する。
    /// @see https://www.pbr-book.org/4ed/Light_Sources/Infinite_Area_Lights Directional PDF and solid angle measure.
    return SolidAnglePrimitive(x1, y1) - SolidAnglePrimitive(x0, y1)
        - SolidAnglePrimitive(x1, y0) + SolidAnglePrimitive(x0, y0);
}
bool BuildRayEnvironmentDistribution(const RayEnvironmentInput& input, RayEnvironmentDistribution& out)
{
    if (!input.requested || !input.ready || !input.pixels || !std::isfinite(input.intensity)
        || input.intensity < 0 || !std::isfinite(input.rotationRadians)) {
        return false;
    }
    const auto& pixels = *input.pixels;
    const size_t count = static_cast<size_t>(pixels.faceSize) * pixels.faceSize * 6;
    if (!pixels.contentVersion || !pixels.faceSize || pixels.faceSize > kMaxFaceSize || pixels.radiance.size() != count) {
        return false;
    }
    std::vector<double> weights(count), solidAngles(count);
    double total = 0;
    for (size_t index = 0; index < count; ++index) {
        const auto& value = pixels.radiance[index];
        for (float component : value) {
            if (!std::isfinite(component) || component < 0) {
                return false;
            }
        }
        const uint32_t x = static_cast<uint32_t>(index % pixels.faceSize);
        const uint32_t y = static_cast<uint32_t>(index / pixels.faceSize % pixels.faceSize);
        const double angle = RayCubeTexelSolidAngle(x, y, pixels.faceSize);
        solidAngles[index] = angle;
        weights[index] = (0.2126 * value[0] + 0.7152 * value[1] + 0.0722 * value[2]) * angle;
        total += weights[index];
    }
    if (!std::isfinite(total)) {
        return false;
    }
    RayEnvironmentDistribution result;
    result.faceSize = pixels.faceSize;
    result.contentVersion = pixels.contentVersion;
    result.records.resize(count);
    double accumulated = 0;
    float previous = 0;
    for (size_t index = 0; index < count; ++index) {
        const double uniform = solidAngles[index] / (4 * kPi);
        const double probability = total > 0 ? 0.95 * weights[index] / total + 0.05 * uniform : uniform;
        accumulated += probability;
        const float cdf = index + 1 == count ? 1.0f : static_cast<float>(accumulated);
        if (!std::isfinite(cdf) || cdf <= previous || cdf > 1) {
            return false;
        }
        result.records[index] = {cdf, cdf - previous, static_cast<float>(solidAngles[index]), 0};
        previous = cdf;
    }
    out = std::move(result);
    return true;
}
std::shared_ptr<const RayEnvironmentPixels> RayEnvironmentCache::Load(const std::string& sourcePath,
    ResourceHandle<TextureTag> texture, uint64_t publishedRevision, ResourceManager& resources)
{
    if (m_owner != &resources || !m_epoch.IsCurrent(resources)) {
        Reset();
        m_owner = &resources;
        m_epoch = resources.Lifetime().CurrentEpoch();
    }
    const auto* gpu = resources.Get(texture);
    if (!publishedRevision || !gpu || !gpu->IsRayEnvironmentTexture()) {
        return {};
    }
    const auto textureVersion = gpu->GetContentVersion();
    std::string source;
    if (!ResolveTextureSource(sourcePath, source)) {
        source = sourcePath;
    }
    source = ResolveAssetPath(source);
    for (const auto& entry : m_entries) {
        if (entry.path == source && entry.texture == texture && entry.publishedRevision == publishedRevision
            && entry.textureContentVersion == textureVersion) {
            return entry.pixels;
        }
    }
    RayEnvironmentPixels decoded;
    std::shared_ptr<const RayEnvironmentPixels> snapshot;
    if (DecodeRawCube(source, decoded)) {
        decoded.contentVersion = ++m_revision;
        snapshot = std::make_shared<const RayEnvironmentPixels>(std::move(decoded));
    }
    std::erase_if(m_entries, [&](const auto& entry) { return entry.path == source; });
    if (m_entries.size() >= 8) {
        m_entries.erase(m_entries.begin());
    }
    m_entries.push_back({source, texture, publishedRevision, textureVersion, snapshot});
    return snapshot;
}
void RayEnvironmentCache::Reset()
{
    // revision は保持し、同じ cache の再使用で履歴版 ABA を作らない。
    m_entries.clear();
}
} // namespace fbzz::renderer
