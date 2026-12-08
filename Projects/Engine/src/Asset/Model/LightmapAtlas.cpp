/// @file    LightmapAtlas.cpp
/// @brief   ベイク照度を余白に合わせたミップ連鎖付きの DDS へ記録する。
/// @author  Hasegawa Jin
/// @date    2026-12-02
#include <Engine/Asset/Model/LightmapBaker.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <DirectXTex.h>
#include <algorithm>
#include <bit>
#include <filesystem>
#include <span>

namespace fbzz::asset {
namespace {

constexpr uint32_t MAX_ATLAS_EXTENT = 16384;
constexpr float MAX_HALF_VALUE = 65504.0f;
constexpr uint32_t BYTES_PER_HALF_PIXEL = 8;

/// @note 縮小範囲はライトのタイルの内側に限定する。島間はベイクで生成した余白を使う。
math::Vector4 AverageTexels(std::span<const math::Vector4> layer, uint32_t resolution,
    uint32_t startX, uint32_t startY, uint32_t blockSize)
{
    math::Vector4 total{};
    for (uint32_t y = startY; y < startY + blockSize; ++y) {
        for (uint32_t x = startX; x < startX + blockSize; ++x) {
            total = total + layer[y * resolution + x];
        }
    }
    const auto average = total * (1.0f / static_cast<float>(blockSize * blockSize));
    return {
        std::clamp(average.x, 0.0f, MAX_HALF_VALUE),
        std::clamp(average.y, 0.0f, MAX_HALF_VALUE),
        std::clamp(average.z, 0.0f, MAX_HALF_VALUE),
        std::clamp(average.w, 0.0f, 1.0f)};
}

} // namespace

bool SaveLightmapAtlas(const LightmapBakeInput& input, const LightmapBakeResult& bake,
    const std::string& outputPath, LightmapAtlasLayout& layout)
{
    const uint32_t resolution = input.resolution;
    if (bake.status != LightmapBakeStatus::COMPLETE || bake.layers.empty() || bake.layers.size() != input.lights.size()
        || !std::has_single_bit(resolution) || resolution > MAX_ATLAS_EXTENT || input.padding >= resolution) {
        return false;
    }
    const size_t texelCount = static_cast<size_t>(resolution) * resolution;
    if (!std::all_of(bake.layers.begin(), bake.layers.end(), [texelCount](const auto& layer) {
            return layer.size() == texelCount;
        })) {
        return false;
    }

    // ライト順に左から右、上から下へ配置し、テクスチャがほぼ正方形になるよう列数を決める。
    LightmapAtlasLayout proposed;
    proposed.resolution = resolution;
    proposed.columns = 1;
    while (static_cast<size_t>(proposed.columns) * proposed.columns < bake.layers.size()) {
        proposed.columns *= 2;
    }
    proposed.rows = static_cast<uint32_t>((bake.layers.size() + proposed.columns - 1u) / proposed.columns);
    if (proposed.columns > MAX_ATLAS_EXTENT / resolution || proposed.rows > MAX_ATLAS_EXTENT / resolution) {
        return false;
    }
    // 4 テクセルなら 0、1、2 段目を格納する。より深いミップでは島の余白を越える。
    proposed.mipCount = (std::max)(1u, static_cast<uint32_t>(std::bit_width(input.padding)));
    DirectX::ScratchImage source;
    if (FAILED(source.Initialize2D(DXGI_FORMAT_R32G32B32A32_FLOAT, resolution * proposed.columns,
            resolution * proposed.rows, 1, proposed.mipCount))) {
        return false;
    }
    for (uint32_t mip = 0; mip < proposed.mipCount; ++mip) {
        const auto* image = source.GetImage(mip, 0, 0);
        if (!image) {
            return false;
        }
        std::fill_n(image->pixels, image->slicePitch, uint8_t{0});
        const uint32_t step = 1u << mip;
        const uint32_t tileSize = resolution / step;
        proposed.gpuBytes += image->width * image->height * BYTES_PER_HALF_PIXEL;
        for (uint32_t layerIndex = 0; layerIndex < bake.layers.size(); ++layerIndex) {
            const uint32_t tileX = (layerIndex % proposed.columns) * tileSize;
            const uint32_t tileY = (layerIndex / proposed.columns) * tileSize;
            for (uint32_t y = 0; y < tileSize; ++y) {
                auto* row = image->pixels + static_cast<size_t>(tileY + y) * image->rowPitch;
                for (uint32_t x = 0; x < tileSize; ++x) {
                    const auto value = AverageTexels(bake.layers[layerIndex], resolution, x * step, y * step, step);
                    const auto bytes = std::as_bytes(std::span{&value, 1});
                    std::copy(bytes.begin(), bytes.end(), std::as_writable_bytes(
                        std::span{row + static_cast<size_t>(tileX + x) * sizeof(value), sizeof(value)}).begin());
                }
            }
        }
    }

    // DDS への変換を完了してから公開できるパスへ移す。
    DirectX::ScratchImage half;
    if (FAILED(DirectX::Convert(source.GetImages(), source.GetImageCount(), source.GetMetadata(),
            DXGI_FORMAT_R16G16B16A16_FLOAT, DirectX::TEX_FILTER_DEFAULT, DirectX::TEX_THRESHOLD_DEFAULT, half))) {
        return false;
    }
    DirectX::Blob dds;
    if (FAILED(DirectX::SaveToDDSMemory(half.GetImages(), half.GetImageCount(), half.GetMetadata(),
            DirectX::DDS_FLAGS_FORCE_DX10_EXT, dds))) {
        return false;
    }
    if (!util::file_io::WriteBinaryAtomic(util::path_util::FromUtf8(outputPath),
            dds.GetBufferPointer(), dds.GetBufferSize())) {
        return false;
    }
    layout = proposed;
    return true;
}

} // namespace fbzz::asset
