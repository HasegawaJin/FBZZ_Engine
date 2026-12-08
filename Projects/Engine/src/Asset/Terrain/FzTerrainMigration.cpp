/// @file    FzTerrainMigration.cpp
/// @brief   旧版の .terrain バイナリ (FZTN v1) を現行版へ書き換える。旧版のレイアウトを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @see Docs/design/terrain-layers.md (§7 保存形式)
#include <Engine/Asset/Terrain/FzTerrainMigration.hpp>

#include <Engine/Asset/Terrain/FzTerrainFormat.hpp>
#include <Engine/Asset/Terrain/TerrainSplat.hpp>
#include <algorithm>
#include <cstddef>
#include <cstring>

namespace fbzz::asset {
namespace {

constexpr std::size_t SLOTS = static_cast<std::size_t>(scene::TERRAIN_SPLAT_SLOTS);

/// @brief v1 のヘッダーが heightBlendDepth を持たなかったときに、読み込みが使っていた値。
constexpr float kOldHeightBlendDepth = 0.2f;

/// @brief v1 の密な重み (index = 頂点 × layerCount + 層) を上位 4 層の正準形へ畳む。
/// @note Canonicalize と同じ重み降順・同重み番号昇順で先に 4 層を選び、作業枠を超える層数も畳む。
void FoldDenseWeights(const std::uint8_t* dense, std::uint32_t layerCount, std::size_t vertexCount,
                      std::vector<std::uint8_t>& outIndices, std::vector<std::uint8_t>& outWeights)
{
    outIndices.assign(vertexCount * SLOTS, 0u);
    outWeights.assign(vertexCount * SLOTS, 0u);
    struct Candidate {
        int layer; ///< マテリアル層の番号。
        float weight; ///< その層の重み。
    };
    std::vector<Candidate> candidates;
    candidates.reserve(layerCount);
    const auto before = [](const Candidate& a, const Candidate& b) {
        return a.weight != b.weight ? a.weight > b.weight : a.layer < b.layer;
    };

    for (std::size_t v = 0; v < vertexCount; ++v) {
        candidates.clear();
        for (std::uint32_t li = 0; li < layerCount && li < static_cast<std::uint32_t>(scene::TERRAIN_MAX_LAYERS); ++li) {
            const std::uint8_t w = dense[v * layerCount + li];
            if (w > 0) {
                candidates.push_back({ static_cast<int>(li), static_cast<float>(w) });
            }
        }
        const std::size_t kept = (std::min)(candidates.size(), SLOTS);
        std::partial_sort(candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(kept),
                          candidates.end(), before);
        int layers[scene::TERRAIN_SPLAT_SLOTS]{};
        float weights[scene::TERRAIN_SPLAT_SLOTS]{};
        for (std::size_t i = 0; i < kept; ++i) {
            layers[i] = candidates[i].layer;
            weights[i] = candidates[i].weight;
        }
        scene::terrain_splat::Canonicalize(layers, weights, static_cast<int>(kept),
                                           &outIndices[v * SLOTS], &outWeights[v * SLOTS]);
    }
}

bool ReadHeader(std::span<const std::uint8_t> bytes, FzTerrainHeader& outHeader)
{
    if (bytes.size() < sizeof(FzTerrainHeader)) {
        return false;
    }
    std::memcpy(&outHeader, bytes.data(), sizeof(FzTerrainHeader));
    return outHeader.magic[0] == 'F' && outHeader.magic[1] == 'Z'
        && outHeader.magic[2] == 'T' && outHeader.magic[3] == 'N';
}

template <class T>
void Append(std::vector<std::uint8_t>& out, const T* values, std::size_t count)
{
    if (count == 0) {
        return;
    }
    const auto* begin = static_cast<const std::uint8_t*>(static_cast<const void*>(values));
    out.insert(out.end(), begin, begin + count * sizeof(T));
}

} // namespace

bool IsFzTerrainBinary(std::span<const std::uint8_t> bytes)
{
    FzTerrainHeader header{};
    return ReadHeader(bytes, header);
}

bool FzTerrainNeedsMigration(std::span<const std::uint8_t> bytes)
{
    FzTerrainHeader header{};
    return ReadHeader(bytes, header) && header.version == 1;
}

bool MigrateFzTerrain(std::span<const std::uint8_t> bytes, std::vector<std::uint8_t>& outBytes)
{
    outBytes.clear();
    FzTerrainHeader header{};
    if (!ReadHeader(bytes, header) || header.version != 1) {
        return false;
    }

    // 壊れたヘッダーの巨大な寸法で確保しないよう、確保の前に残りバイト数で弾く。
    std::size_t pos = sizeof(FzTerrainHeader);
    const auto fits = [&](std::size_t count, std::size_t elementSize) {
        return elementSize == 0 || count <= (bytes.size() - pos) / elementSize;
    };
    if (!fits(header.layerCount, FZTERRAIN_PATH_LEN)) {
        return false;
    }
    const std::size_t pathsPos = pos;
    pos += static_cast<std::size_t>(header.layerCount) * FZTERRAIN_PATH_LEN;

    const std::size_t heightCount = static_cast<std::size_t>(header.columns) * header.rows;
    if (!fits(heightCount, sizeof(float))) {
        return false;
    }
    const std::size_t heightsPos = pos;
    pos += heightCount * sizeof(float);

    if (header.layerCount != 0 && !fits(heightCount, header.layerCount)) {
        return false;
    }
    const std::size_t densePos = pos;
    const std::size_t denseSize = heightCount * header.layerCount;
    if (!fits(denseSize, 1u)) {
        return false;
    }

    std::vector<std::uint8_t> splatIndices;
    std::vector<std::uint8_t> splatWeights;
    FoldDenseWeights(bytes.data() + densePos, header.layerCount, heightCount, splatIndices, splatWeights);

    // 現行版は層数の上限で切る。旧読み込みも上限を超える層のパスと重みは捨てていた。
    const std::uint32_t keptLayers = (std::min)(header.layerCount, static_cast<std::uint32_t>(scene::TERRAIN_MAX_LAYERS));
    FzTerrainHeader current = header;
    current.version = FZTERRAIN_VERSION;
    current.layerCount = keptLayers;
    current.holeCount = 0;
    current.heightBlendDepth = kOldHeightBlendDepth;
    current.surfaceVertexCount = 0;
    current.surfaceIndexCount = 0;

    outBytes.reserve(sizeof(FzTerrainHeader) + static_cast<std::size_t>(keptLayers) * FZTERRAIN_PATH_LEN
                     + heightCount * sizeof(float) + heightCount * SLOTS * 2 + FZTERRAIN_PATH_LEN);
    Append(outBytes, &current, 1);
    outBytes.insert(outBytes.end(), bytes.begin() + static_cast<std::ptrdiff_t>(pathsPos),
                    bytes.begin() + static_cast<std::ptrdiff_t>(pathsPos + static_cast<std::size_t>(keptLayers) * FZTERRAIN_PATH_LEN));
    outBytes.insert(outBytes.end(), bytes.begin() + static_cast<std::ptrdiff_t>(heightsPos),
                    bytes.begin() + static_cast<std::ptrdiff_t>(heightsPos + heightCount * sizeof(float)));
    Append(outBytes, splatIndices.data(), splatIndices.size());
    Append(outBytes, splatWeights.data(), splatWeights.size());
    // 穴は無し。表面材質のパスは空 (v3 は穴の後ろに FZTERRAIN_PATH_LEN 固定で置く)。表面形状の頂点・添字も無し。
    outBytes.insert(outBytes.end(), FZTERRAIN_PATH_LEN, std::uint8_t{ 0 });
    return true;
}

} // namespace fbzz::asset
