/// @file    FzTerrainSerializer.cpp
/// @brief   .terrain バイナリ (FZTN) の読み書き。
/// @author  Hasegawa Jin
/// @date    2026-06-18
/// @see Docs/design/terrain-layers.md (§7 保存形式)
#include <Engine/Asset/Terrain/FzTerrainSerializer.hpp>
#include <Engine/Asset/Terrain/FzTerrainFormat.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Asset/Terrain/TerrainSplat.hpp>
#include <Engine/Asset/Terrain/TerrainSurfaceGeometry.hpp>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

namespace fbzz::asset {
namespace {

constexpr size_t SLOTS = static_cast<size_t>(scene::TERRAIN_SPLAT_SLOTS);

/// @brief POD 配列をそのままバイト列で書く。
template <class T>
void WriteArray(std::ostream& f, const T* values, size_t count)
{
    if (count == 0) {
        return;
    }
    f.write(static_cast<const char*>(static_cast<const void*>(values)), static_cast<std::streamsize>(count * sizeof(T)));
}

size_t CellCountOf(uint32_t columns, uint32_t rows)
{
    return columns > 1 && rows > 1 ? static_cast<size_t>(columns - 1) * static_cast<size_t>(rows - 1) : 0u;
}

/// @brief 範囲外を捨て、昇順・重複なしに揃えた穴セル列を返す。
std::vector<uint32_t> SanitizeHoles(const std::vector<uint32_t>& holes, size_t cellCount)
{
    std::vector<uint32_t> result;
    result.reserve(holes.size());
    for (uint32_t cell : holes)
        if (cell < cellCount) {
            result.push_back(cell);
        }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

/// @brief 読み込んだバイト列を、位置を進めながら読み出す。
class ByteReader {
public:
    explicit ByteReader(const std::vector<uint8_t>& data) : m_data(data) {}

    /// @brief 壊れたヘッダーの巨大な寸法で確保しないよう、確保の前に残りバイト数で弾く。
    /// @return 残りに count 個の要素が収まるなら true。
    bool Fits(size_t count, size_t elementSize) const
    {
        return elementSize == 0 || count <= (m_data.size() - m_pos) / elementSize;
    }

    /// @brief 現在の位置から bytes バイトを dst へ写して位置を進める。
    /// @return 残りが足りなければ false。
    bool Read(void* dst, size_t bytes)
    {
        if (bytes > m_data.size() - m_pos) {
            return false;
        }
        if (bytes != 0) {
            std::memcpy(dst, m_data.data() + m_pos, bytes);
        }
        m_pos += bytes;
        return true;
    }

private:
    const std::vector<uint8_t>& m_data; ///< 読み出し元のバイト列。
    size_t m_pos = 0;                   ///< 次に読むバイトの位置。
};

/// @brief ファイルを丸ごと読む。開けない・読めない場合はログを出して false を返す。
bool ReadFileBytes(const std::string& absPath, std::vector<uint8_t>& data)
{
    std::ifstream f(util::path_util::FromUtf8(absPath), std::ios::binary | std::ios::ate);
    if (!f) {
        FBZZ_LOG_ERROR("FzTerrainSerializer: cannot open [%s]", absPath.c_str());
        return false;
    }

    const auto fileSize = static_cast<size_t>(f.tellg());
    data.resize(fileSize);
    f.seekg(0);
    f.read(static_cast<char*>(static_cast<void*>(data.data())), static_cast<std::streamsize>(fileSize));
    if (!f.good() && !f.eof()) {
        FBZZ_LOG_ERROR("FzTerrainSerializer: read failed [%s]", absPath.c_str());
        return false;
    }
    return true;
}

/// @brief ヘッダーを読み、マジックと版を確かめる。v1 (旧形式) と未対応の版は拒否する。
bool ReadHeader(ByteReader& reader, FzTerrainHeader& hdr, const std::string& absPath)
{
    if (!reader.Read(&hdr, sizeof(hdr)) ||
        hdr.magic[0] != 'F' || hdr.magic[1] != 'Z' ||
        hdr.magic[2] != 'T' || hdr.magic[3] != 'N') {
        FBZZ_LOG_ERROR("FzTerrainSerializer: bad magic [%s]", absPath.c_str());
        return false;
    }
    if (hdr.version == 1) {
        FBZZ_LOG_ERROR("FzTerrainSerializer: legacy (v1) terrain. Migrate the project with asset.migrate.apply in the Editor [%s]",
                       absPath.c_str());
        return false;
    }
    if (hdr.version < 2 || hdr.version > FZTERRAIN_VERSION) {
        FBZZ_LOG_ERROR("FzTerrainSerializer: unsupported version %u [%s]", hdr.version, absPath.c_str());
        return false;
    }
    return true;
}

/// @brief 層の材質パスを読む。上限を超える層は読み捨てる。
bool ReadLayerPaths(ByteReader& reader, const FzTerrainHeader& hdr, TerrainAsset& candidate, const std::string& absPath)
{
    if (!reader.Fits(hdr.layerCount, FZTERRAIN_PATH_LEN)) {
        FBZZ_LOG_ERROR("FzTerrainSerializer: truncated layer paths [%s]", absPath.c_str());
        return false;
    }
    const uint32_t keptLayers = (std::min)(hdr.layerCount, static_cast<uint32_t>(scene::TERRAIN_MAX_LAYERS));
    candidate.layerMaterialPaths.assign(keptLayers, std::string{});
    for (uint32_t li = 0; li < hdr.layerCount; ++li) {
        char pathBuf[FZTERRAIN_PATH_LEN + 1]{};
        if (!reader.Read(pathBuf, FZTERRAIN_PATH_LEN)) {
            return false;
        }
        if (li < keptLayers) {
            candidate.layerMaterialPaths[li] = pathBuf;
        }
    }
    return true;
}

/// @brief 高さデータを読む。
bool ReadHeights(ByteReader& reader, const FzTerrainHeader& hdr, TerrainAsset& candidate, const std::string& absPath)
{
    const size_t heightCount = static_cast<size_t>(hdr.columns) * hdr.rows;
    if (!reader.Fits(heightCount, sizeof(float))) {
        FBZZ_LOG_ERROR("FzTerrainSerializer: truncated height data [%s]", absPath.c_str());
        return false;
    }
    candidate.heightData.resize(heightCount);
    return reader.Read(candidate.heightData.data(), heightCount * sizeof(float));
}

/// @brief スプラット (層の番号と重み) を読み、全頂点を正準形へ直す。
bool ReadSplat(ByteReader& reader, const FzTerrainHeader& hdr, TerrainAsset& candidate, const std::string& absPath)
{
    const size_t slotCount = static_cast<size_t>(hdr.columns) * hdr.rows * SLOTS;
    if (!reader.Fits(slotCount, 2u)) {
        FBZZ_LOG_ERROR("FzTerrainSerializer: truncated splat data [%s]", absPath.c_str());
        return false;
    }
    candidate.splatIndices.resize(slotCount);
    candidate.splatWeights.resize(slotCount);
    if (!reader.Read(candidate.splatIndices.data(), slotCount) ||
        !reader.Read(candidate.splatWeights.data(), slotCount)) {
        return false;
    }
    // 読んだ値を信用せず正準形へ直す。番号が層数以上でも残す (描画が既定層で補う)。
    for (size_t base = 0; base < slotCount; base += SLOTS) {
        scene::terrain_splat::Canonicalize(&candidate.splatIndices[base], &candidate.splatWeights[base]);
    }
    return true;
}

/// @brief 穴のセル列を読み、範囲外と重複を除いて昇順に揃える。
bool ReadHoles(ByteReader& reader, const FzTerrainHeader& hdr, TerrainAsset& candidate, const std::string& absPath)
{
    if (!reader.Fits(hdr.holeCount, sizeof(uint32_t))) {
        FBZZ_LOG_ERROR("FzTerrainSerializer: truncated hole data [%s]", absPath.c_str());
        return false;
    }
    std::vector<uint32_t> holes(hdr.holeCount);
    if (!holes.empty() && !reader.Read(holes.data(), holes.size() * sizeof(uint32_t))) {
        return false;
    }
    candidate.holeCells = SanitizeHoles(holes, CellCountOf(hdr.columns, hdr.rows));
    return true;
}

/// @brief 地表メッシュ (材質・位置・添字、v3 以降) を読み、形状として有効かを確かめる。
bool ReadSurface(ByteReader& reader, const FzTerrainHeader& hdr, TerrainAsset& candidate)
{
    char surfacePath[FZTERRAIN_PATH_LEN + 1]{};
    if (!reader.Read(surfacePath, FZTERRAIN_PATH_LEN) || !reader.Fits(hdr.surfaceVertexCount, sizeof(math::Vector3))) {
        return false;
    }
    candidate.surfaceMaterial = surfacePath;
    candidate.surfacePositions.resize(hdr.surfaceVertexCount);
    if (!reader.Read(candidate.surfacePositions.data(), candidate.surfacePositions.size() * sizeof(math::Vector3))
        || !reader.Fits(hdr.surfaceIndexCount, sizeof(uint32_t))) {
        return false;
    }
    candidate.surfaceIndices.resize(hdr.surfaceIndexCount);
    return reader.Read(candidate.surfaceIndices.data(), candidate.surfaceIndices.size() * sizeof(uint32_t))
        && scene::IsValidTerrainSurfaceGeometry(candidate.surfacePositions, candidate.surfaceIndices);
}

} // namespace

bool FzTerrainSerializer::Save(const TerrainAsset& asset, const std::string& absPath) const
{
    if (!scene::IsValidTerrainSurfaceGeometry(asset.surfacePositions, asset.surfaceIndices)) {
        return false;
    }
    // 原本の切詰めを避け、完成した FZTN だけを Core の原子的置換へ渡す。
    std::ostringstream f(std::ios::binary | std::ios::out);

    const uint32_t layerCount = static_cast<uint32_t>(
        (std::min)(asset.layerMaterialPaths.size(), static_cast<size_t>(scene::TERRAIN_MAX_LAYERS)));
    const size_t heightCount = static_cast<size_t>(asset.columns) * asset.rows;
    const std::vector<uint32_t> holes = SanitizeHoles(asset.holeCells, CellCountOf(asset.columns, asset.rows));

    FzTerrainHeader hdr{};
    hdr.magic[0] = 'F';
    hdr.magic[1] = 'Z';
    hdr.magic[2] = 'T';
    hdr.magic[3] = 'N';
    hdr.version          = FZTERRAIN_VERSION;
    hdr.columns          = asset.columns;
    hdr.rows             = asset.rows;
    hdr.cellSize         = asset.cellSize;
    hdr.maxHeight        = asset.maxHeight;
    hdr.chunkSize        = asset.chunkSize;
    hdr.layerCount       = layerCount;
    hdr.holeCount        = static_cast<uint32_t>(holes.size());
    hdr.heightBlendDepth = asset.heightBlendDepth;
    hdr.surfaceVertexCount = static_cast<uint32_t>(asset.surfacePositions.size());
    hdr.surfaceIndexCount = static_cast<uint32_t>(asset.surfaceIndices.size());
    WriteArray(f, &hdr, 1);

    for (uint32_t li = 0; li < layerCount; ++li) {
        char pathBuf[FZTERRAIN_PATH_LEN]{};
        const auto& p = asset.layerMaterialPaths[li];
        const size_t len = (std::min)(p.size(), static_cast<size_t>(FZTERRAIN_PATH_LEN - 1));
        std::memcpy(pathBuf, p.data(), len);
        f.write(pathBuf, FZTERRAIN_PATH_LEN);
    }

    if (asset.heightData.size() >= heightCount) {
        WriteArray(f, asset.heightData.data(), heightCount);
    } else {
        // 不完全な TerrainAsset でもロードできるよう、欠けた高さはフラット地形として 0 で埋める。
        const std::vector<float> defaultHeights(heightCount, 0.0f);
        WriteArray(f, defaultHeights.data(), heightCount);
    }

    const size_t slotCount = heightCount * SLOTS;
    if (asset.splatIndices.size() == slotCount && asset.splatWeights.size() == slotCount) {
        WriteArray(f, asset.splatIndices.data(), slotCount);
        WriteArray(f, asset.splatWeights.data(), slotCount);
    } else {
        // 塗りは全頂点に正準形のスプラットがある前提なので、欠けていれば «層 0 = 100%» で書く。
        const std::vector<uint8_t> defaultIndices(slotCount, 0u);
        std::vector<uint8_t> defaultWeights(slotCount, 0u);
        for (size_t i = 0; i < slotCount; i += SLOTS) {
            defaultWeights[i] = 255u;
        }
        WriteArray(f, defaultIndices.data(), slotCount);
        WriteArray(f, defaultWeights.data(), slotCount);
    }

    WriteArray(f, holes.data(), holes.size());
    char surfacePath[FZTERRAIN_PATH_LEN]{};
    std::memcpy(surfacePath, asset.surfaceMaterial.data(),
        (std::min)(asset.surfaceMaterial.size(), static_cast<size_t>(FZTERRAIN_PATH_LEN - 1)));
    WriteArray(f, surfacePath, FZTERRAIN_PATH_LEN);
    static_assert(sizeof(math::Vector3) == 3 * sizeof(float));
    WriteArray(f, asset.surfacePositions.data(), asset.surfacePositions.size());
    WriteArray(f, asset.surfaceIndices.data(), asset.surfaceIndices.size());

    if (!f.good()) {
        return false;
    }
    const std::string bytes = std::move(f).str();
    if (util::file_io::WriteBinaryAtomic(util::path_util::FromUtf8(absPath), bytes.data(), bytes.size())) {
        return true;
    }
    FBZZ_LOG_ERROR("FzTerrainSerializer: cannot publish [%s]", absPath.c_str());
    return false;
}

bool FzTerrainSerializer::Load(const std::string& absPath, TerrainAsset& outAsset) const
{
    std::vector<uint8_t> data;
    if (!ReadFileBytes(absPath, data)) {
        return false;
    }
    ByteReader reader(data);
    FzTerrainHeader hdr{};
    if (!ReadHeader(reader, hdr, absPath)) {
        return false;
    }

    TerrainAsset candidate;
    candidate.columns          = hdr.columns;
    candidate.rows             = hdr.rows;
    candidate.cellSize         = hdr.cellSize;
    candidate.maxHeight        = hdr.maxHeight;
    candidate.chunkSize        = hdr.chunkSize;
    candidate.heightBlendDepth = hdr.heightBlendDepth;

    // 層・高さ・スプラット・穴・地表メッシュ (v3 以降) を順に読む。
    if (!ReadLayerPaths(reader, hdr, candidate, absPath) || !ReadHeights(reader, hdr, candidate, absPath)) {
        return false;
    }
    candidate.holeCells.clear();
    candidate.surfacePositions.clear();
    candidate.surfaceIndices.clear();
    candidate.surfaceMaterial.clear();
    if (!ReadSplat(reader, hdr, candidate, absPath) || !ReadHoles(reader, hdr, candidate, absPath)) {
        return false;
    }
    if (hdr.version >= 3 && !ReadSurface(reader, hdr, candidate)) {
        return false;
    }
    outAsset = std::move(candidate);
    return true;
}

} // namespace fbzz::asset
