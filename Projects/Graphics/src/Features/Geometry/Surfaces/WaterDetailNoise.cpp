/// @file    WaterDetailNoise.cpp
/// @brief   全水面が共有するさざ波タイルのテクスチャ (WaterDetailNoise) の持ち主と取得関数。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Surfaces/WaterDetailNoise.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "WaterNoiseBake.hpp"
#include <cstdint>
#include <vector>
namespace fbzz::renderer {
namespace {
/// @brief さざ波タイルのテクスチャを ResourceManager ごとに 1 つ持つ持ち主。
/// @note 作成 (焼き込み) は CreateResources だけで行う。Reset のたびに 1 回だけ焼き直すので、
/// @note 失敗しても毎フレーム焼き続けない。
struct WaterDetailNoiseOwner final : IGpuResourceOwner {
    WaterDetailNoise noise;  ///< 所有するノイズテクスチャ。

    void CreateResources(ResourceManager& resources) override;

    void ReleaseResources(ResourceManager& resources) override
    {
        resources.Release(noise.texture);
        noise = {};
    }
};

void WaterDetailNoiseOwner::CreateResources(ResourceManager& resources)
{
    // さざ波のタイル (繰り返し貼れる小さな画像) をプログラムで焼き (計算して作り)、ミップマップ付きのテクスチャとして GPU へ送る。
    // ミップマップは、解像度を半分ずつにした縮小画像の列。遠くの水面で、ちらつかずに滑らかに見えるようにする。
    const waternoise::Tile tile = waternoise::BakeDetailTile();
    std::vector<renderer::TextureMipData> mips;
    mips.reserve(tile.mips.size());
    for (size_t level = 0; level < tile.mips.size(); ++level) {
        mips.push_back({ tile.mips[level].data(), tile.sizes[level], tile.sizes[level] });
    }

    // 作ったテクスチャと、シェーダーが法線を求めるときに使う倍率 (derivativeScale)、タイルの大きさの逆数を記録する。
    noise.texture = resources.Textures().CreateWithMips(mips.data(), static_cast<uint32_t>(mips.size()));
    noise.derivativeScale = tile.derivativeScale;
    noise.invTileCells = 1.0f / static_cast<float>(waternoise::kTileCells);
}
} // namespace

const WaterDetailNoise& GetWaterDetailNoise(renderer::ResourceManager& resources)
{
    // さざ波のテクスチャを返す。持ち主が無ければ、ここで作られる。
    return resources.Lifetime().AcquireOwnedSystem<WaterDetailNoiseOwner>().noise;
}
}
