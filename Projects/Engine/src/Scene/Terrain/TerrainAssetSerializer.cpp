/// @file    TerrainAssetSerializer.cpp
/// @brief   TerrainComponent の外部アセット保存・復元。
/// @author  Hasegawa Jin
/// @date    2026-06-01
/// @see Docs/design/terrain-layers.md (§7 保存形式)
#include <Engine/Scene/Terrain/TerrainAssetSerializer.hpp>
#include "../Serialization/SceneLoadWork.hpp"
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Terrain/TerrainDocumentMigration.hpp>
#include <Engine/Asset/Terrain/TerrainSplat.hpp>
#include <Engine/Asset/Terrain/TerrainSurfaceGeometry.hpp>
#include <cmath>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include "../../Util/Files/TomlFloatNormalization.hpp"
#include <toml++/toml.hpp>
#include <algorithm>
#include <limits>
#include <optional>
#include <sstream>

namespace fbzz::scene {
namespace {

std::uint8_t ReadByte(const toml::node& node)
{
    return static_cast<std::uint8_t>(std::clamp<int64_t>(node.value_or(int64_t{0}), 0, 255));
}

/// @brief TOML の整数配列を uint8 列として読む。
/// @return 配列が無い、または長さが expected と違えば false。out は未定義。
bool ReadByteArray(const toml::table& tbl, const char* key, size_t expected, std::vector<std::uint8_t>& out)
{
    const auto* arr = tbl[key].as_array();
    if (!arr || arr->size() != expected) {
        return false;
    }
    out.resize(expected);
    for (size_t i = 0; i < expected; ++i) {
        out[i] = ReadByte((*arr)[i]);
    }
    return true;
}

toml::table WriteTerrainData(const TerrainComponent& tc)
{
    toml::table terrainTbl;
    terrainTbl.insert("columns",          static_cast<int64_t>(tc.columns));
    terrainTbl.insert("rows",             static_cast<int64_t>(tc.rows));
    terrainTbl.insert("cellSize",         static_cast<double>(tc.cellSize));
    terrainTbl.insert("maxHeight",        static_cast<double>(tc.maxHeight));
    terrainTbl.insert("chunkSize",        static_cast<int64_t>(tc.chunkSize));
    terrainTbl.insert("heightBlendDepth", static_cast<double>(tc.heightBlendDepth));
    toml::array layerMatArr;
    for (const auto& p : tc.layerMaterials) {
        layerMatArr.push_back(p);
    }
    terrainTbl.insert("layerMaterials", std::move(layerMatArr));

    // heightData は正負の正規化高さ [-1, 1] をそのまま保存する。maxHeight を変更しても
    // 元データの相対形状を保てるため、編集途中の Terrain を再利用しやすい。
    toml::array heightArr;
    for (float h : tc.heightData) {
        heightArr.push_back(static_cast<double>(h));
    }
    terrainTbl.insert("heightData", std::move(heightArr));

    // スプラットが頂点数と合わない Terrain は «全頂点が層 0 = 100%» として書く。
    // 読み手が毎回同じ既定値を作り直すより、保存データ上も正準形にしておく。
    const size_t slotCount = tc.VertexCount() * static_cast<size_t>(TERRAIN_SPLAT_SLOTS);
    const bool validSplat = tc.HasValidSplat();
    toml::array indexArr;
    toml::array weightArr;
    indexArr.reserve(slotCount);
    weightArr.reserve(slotCount);
    for (size_t i = 0; i < slotCount; ++i) {
        const bool firstSlot = (i % static_cast<size_t>(TERRAIN_SPLAT_SLOTS)) == 0;
        indexArr.push_back(static_cast<int64_t>(validSplat ? tc.splatIndices[i] : 0u));
        weightArr.push_back(static_cast<int64_t>(validSplat ? tc.splatWeights[i] : (firstSlot ? 255u : 0u)));
    }
    terrainTbl.insert("splatIndices", std::move(indexArr));
    terrainTbl.insert("splatWeights", std::move(weightArr));

    // 穴は昇順の疎な添字列。大半の地形は穴を持たないので、セル数ぶんの 0 を書かない。
    toml::array holeArr;
    if (tc.holeData.size() == tc.CellCount()) {
        for (size_t i = 0; i < tc.holeData.size(); ++i)
            if (tc.holeData[i] != 0) {
                holeArr.push_back(static_cast<int64_t>(i));
            }
    }
    terrainTbl.insert("holes", std::move(holeArr));
    toml::array positions, indices;
    for (const auto& v : tc.surfacePositions) {
        positions.push_back(static_cast<double>(v.x));
        positions.push_back(static_cast<double>(v.y));
        positions.push_back(static_cast<double>(v.z));
    }
    for (uint32_t index : tc.surfaceIndices) {
        indices.push_back(static_cast<int64_t>(index));
    }
    terrainTbl.insert("surfacePositions", std::move(positions));
    terrainTbl.insert("surfaceIndices", std::move(indices));
    terrainTbl.insert("surfaceMaterial", tc.surfaceMaterial);

    return terrainTbl;
}

/// @brief splatIndices / splatWeights を読み、全頂点を正準形へ直す。
/// @note 手編集や旧ツールの出力でも不変条件を崩さないため、読んだ値を信用せず畳み直す。
/// @note 層数以上の番号は残す (描画が既定層で補う)。
bool ReadSplat(const toml::table& terrainTbl, TerrainComponent& tc)
{
    const size_t slotCount = tc.VertexCount() * static_cast<size_t>(TERRAIN_SPLAT_SLOTS);
    if (slotCount == 0) {
        return false;
    }
    if (!ReadByteArray(terrainTbl, "splatIndices", slotCount, tc.splatIndices) ||
        !ReadByteArray(terrainTbl, "splatWeights", slotCount, tc.splatWeights)) {
        return false;
    }
    for (size_t base = 0; base < slotCount; base += TERRAIN_SPLAT_SLOTS) {
        terrain_splat::Canonicalize(&tc.splatIndices[base], &tc.splatWeights[base]);
    }
    return true;
}

void ReadHoles(const toml::table& terrainTbl, TerrainComponent& tc)
{
    tc.holeData.clear();
    const auto* holeArr = terrainTbl["holes"].as_array();
    const size_t cellCount = tc.CellCount();
    if (!holeArr || holeArr->empty() || cellCount == 0) {
        return;
    }

    tc.holeData.assign(cellCount, 0u);
    size_t set = 0;
    for (const auto& node : *holeArr) {
        const int64_t cell = node.value_or(int64_t{-1});
        if (cell < 0 || static_cast<uint64_t>(cell) >= cellCount) {
            continue;
        }
        tc.holeData[static_cast<size_t>(cell)] = 1u;
        ++set;
    }
    if (set == 0) {
        tc.holeData.clear();
    }
}

/// 地形文書の格子の大きさ (columns / rows) の指定。省略時は 129 を使う。
struct GridDimensions {
    std::optional<int64_t> columns; ///< 文書の columns。無い、または整数でなければ空。
    std::optional<int64_t> rows; ///< 文書の rows。無い、または整数でなければ空。
    int64_t columnCount = 129; ///< 採用する columns。
    int64_t rowCount = 129; ///< 採用する rows。
};

GridDimensions ReadGridDimensions(const toml::table& terrainTbl)
{
    GridDimensions dims;
    dims.columns = terrainTbl["columns"].value<int64_t>();
    dims.rows = terrainTbl["rows"].value<int64_t>();
    dims.columnCount = dims.columns.value_or(int64_t{129});
    dims.rowCount = dims.rows.value_or(int64_t{129});
    return dims;
}

/// 格子の大きさと高さデータの数が一致し、頂点数がスプラットの確保に収まることを検証する。
bool ValidateStrictGrid(const toml::table& terrainTbl, const GridDimensions& dims, const toml::array* heightArr)
{
    constexpr auto maxDimension = (std::numeric_limits<int>::max)();
    if ((terrainTbl.contains("columns") && !dims.columns) || (terrainTbl.contains("rows") && !dims.rows)
        || dims.columnCount <= 0 || dims.rowCount <= 0 || dims.columnCount > maxDimension || dims.rowCount > maxDimension) {
        return false;
    }
    const auto vertices = static_cast<uint64_t>(dims.columnCount) * static_cast<uint64_t>(dims.rowCount);
    return heightArr && heightArr->size() == vertices
        && vertices <= (std::numeric_limits<size_t>::max)() / TERRAIN_SPLAT_SLOTS;
}

/// 格子の大きさ・セル幅・最大高さなどの基本設定を読む。strictGeometry のときは値が有限かも確かめる。
bool ReadBasicSettings(const toml::table& terrainTbl, TerrainComponent& tc, const GridDimensions& dims, bool strictGeometry)
{
    tc.columns          = static_cast<int>(dims.columnCount);
    tc.rows             = static_cast<int>(dims.rowCount);
    tc.cellSize         = static_cast<float>(terrainTbl["cellSize"].value_or(1.0));
    tc.maxHeight        = static_cast<float>(terrainTbl["maxHeight"].value_or(30.0));
    tc.chunkSize        = static_cast<int>(terrainTbl["chunkSize"].value_or(int64_t{32}));
    tc.heightBlendDepth = static_cast<float>(terrainTbl["heightBlendDepth"].value_or(0.2));
    return !(strictGeometry && (!std::isfinite(tc.cellSize) || tc.cellSize <= 0.0f
        || !std::isfinite(tc.maxHeight) || !std::isfinite(tc.heightBlendDepth)));
}

/// 地形レイヤーの材質のパスを、上限までの数だけ読む。
void ReadLayerMaterials(const toml::table& terrainTbl, TerrainComponent& tc)
{
    const auto* layerArr = terrainTbl["layerMaterials"].as_array();
    if (!layerArr) {
        return;
    }
    const size_t layerCount = (std::min)(layerArr->size(), static_cast<size_t>(TERRAIN_MAX_LAYERS));
    tc.layerMaterials.resize(layerCount);
    for (size_t li = 0; li < layerCount; ++li) {
        tc.layerMaterials[li] = (*layerArr)[li].value_or(std::string{});
    }
}

/// 高さデータを読む。頂点数と合わなければ警告して平らに戻す。strictGeometry のときは不正な値で false を返す。
bool ReadHeightData(const toml::array* heightArr, TerrainComponent& tc, bool strictGeometry)
{
    tc.heightData.clear();
    if (heightArr) {
        tc.heightData.reserve(heightArr->size());
        for (const auto& v : *heightArr) {
            const auto height = v.value<double>();
            if (strictGeometry && (!height || !std::isfinite(*height)
                || std::abs(*height) > (std::numeric_limits<float>::max)())) {
                return false;
            }
            tc.heightData.push_back(static_cast<float>(height.value_or(0.0)));
        }
    }
    if (tc.heightData.size() != tc.VertexCount()) {
        if (!tc.heightData.empty()) {
            FBZZ_LOG_WARN("TerrainAssetSerializer: heightData size %zu != %zu, reset to flat",
                          tc.heightData.size(), tc.VertexCount());
        }
        tc.heightData.assign(tc.VertexCount(), 0.0f);
    }
    return true;
}

/// 地表メッシュの位置 (x, y, z の並び) を読む。
bool ReadSurfacePositions(const toml::array& positions, TerrainComponent& tc)
{
    for (size_t i = 0; i < positions.size(); i += 3) {
        const auto x = positions[i].value<double>(), y = positions[i + 1].value<double>();
        const auto z = positions[i + 2].value<double>();
        if (!x || !y || !z) {
            return false;
        }
        tc.surfacePositions.push_back({static_cast<float>(*x), static_cast<float>(*y), static_cast<float>(*z)});
    }
    return true;
}

/// 地表メッシュの添字を読む。値は 0 以上 UINT32_MAX 以下の整数でなければならない。
bool ReadSurfaceIndices(const toml::array& indices, TerrainComponent& tc)
{
    for (const auto& node : indices) {
        const auto index = node.value<int64_t>();
        if (!index || *index < 0 || static_cast<uint64_t>(*index) > UINT32_MAX) {
            return false;
        }
        tc.surfaceIndices.push_back(static_cast<uint32_t>(*index));
    }
    return true;
}

/// 任意の地表メッシュ (位置と添字) を読む。位置と添字が揃っていて、形状として有効なときだけ受け付ける。
bool ReadSurfaceMesh(const toml::table& terrainTbl, TerrainComponent& tc)
{
    tc.surfacePositions.clear();
    tc.surfaceIndices.clear();
    tc.surfaceMaterial = terrainTbl["surfaceMaterial"].value_or(std::string{});
    const auto* positions = terrainTbl["surfacePositions"].as_array();
    const auto* indices = terrainTbl["surfaceIndices"].as_array();
    if (!positions && !indices) {
        return true;
    }
    if (!positions || !indices || positions->size() % 3 != 0) {
        return false;
    }
    return ReadSurfacePositions(*positions, tc) && ReadSurfaceIndices(*indices, tc)
        && IsValidTerrainSurfaceGeometry(tc.surfacePositions, tc.surfaceIndices);
}

bool ReadTerrainData(const toml::table& terrainTbl, TerrainComponent& tc, bool strictGeometry)
{
    // strictGeometry のときは、格子の大きさと高さデータの数が一致し、値がすべて有限であることを検証して、不正なら false で終える。
    const auto dims = ReadGridDimensions(terrainTbl);
    const auto* heightArr = terrainTbl["heightData"].as_array();
    if (strictGeometry && !ValidateStrictGrid(terrainTbl, dims, heightArr)) {
        return false;
    }
    if (!ReadBasicSettings(terrainTbl, tc, dims, strictGeometry)) {
        return false;
    }
    ReadLayerMaterials(terrainTbl, tc);
    if (!ReadHeightData(heightArr, tc, strictGeometry)) {
        return false;
    }
    // 材質のブレンド (splat) と穴を読む。旧形式 (RGBA 4 層) の splatData は読まず、読めなければ既定値にする。
    // 旧形式は MigrateTerrainDocument が splatIndices / splatWeights へ直す。
    if (!ReadSplat(terrainTbl, tc)) {
        tc.InitDefaultSplat();
    }
    ReadHoles(terrainTbl, tc);
    if (!ReadSurfaceMesh(terrainTbl, tc)) {
        return false;
    }
    // 読み込んだ内容を描画・衝突へ反映させるため、各更新フラグを立てる。
    tc.heightDirty = true;
    tc.splatDirty = true;
    tc.materialParamDirty = true;
    tc.colliderDirty = true;
    return true;
}

bool DecodeTerrainDocument(std::string_view text, TerrainComponent& next, bool strictGeometry, bool& hasLayers)
{
    auto result = toml::parse(text);
    if (!result) {
        FBZZ_LOG_ERROR("TerrainAssetSerializer: parse failed");
        return false;
    }

    const auto& doc = result.table();
    // 旧形式は読まない。未移行の文書は旧キーが無視されて地形のペイントが失われるので、気づけるよう知らせる。
    if (TerrainDocumentNeedsMigration(doc)) {
        FBZZ_LOG_ERROR("TerrainAssetSerializer: legacy-format .terrain. The legacy key (splatData) is not read. "
                       "Migrate the project with asset.migrate.apply in the Editor.");
    }
    const toml::table* terrain = doc["terrain"].as_table();
    if (!terrain) {
        terrain = &doc;
    }
    hasLayers = (*terrain)["layerMaterials"].is_array();
    return ReadTerrainData(*terrain, next, strictGeometry);
}

void ApplyDecodedTerrain(TerrainComponent& component, TerrainComponent&& next, bool hasLayers)
{
    if (hasLayers) {
        for (auto& material : next.layerMaterials) {
            material = asset::DecodeGuidRef(material);
        }
    }
    next.surfaceMaterial = asset::DecodeGuidRef(next.surfaceMaterial);
    next.RequestSurfaceRebuild();
    component = std::move(next);
}

} // namespace

bool TerrainAssetSerializer::Serialize(const TerrainComponent& component, std::string& out)
{
    if (!IsValidTerrainSurfaceGeometry(component.surfacePositions, component.surfaceIndices)) {
        return false;
    }

    toml::table doc;
    toml::table metaTbl;
    metaTbl.insert("format_version", kTerrainDocumentVersion);
    doc.insert("terrain_asset", std::move(metaTbl));
    doc.insert("terrain", WriteTerrainData(component));

    util::NormalizeTomlFloats(doc);

    // レイヤー .mat / ハイトマップ等の参照を guid: 形式で保存する (リネーム・移動耐性)。
    asset::EncodeGuidRefs(doc);

    std::ostringstream ss;
    ss << doc;

    out = ss.str();
    return true;
}

bool TerrainAssetSerializer::Save(const TerrainComponent& component, const std::string& path)
{
    std::string text;
    if (path.empty() || !Serialize(component, text)) {
        return false;
    }
    const std::string dir = util::path_util::GetDirectory(path);
    if (!dir.empty()) {
        util::dir_util::EnsureDirectory(dir);
    }

    if (!util::file_io::WriteTextAtomic(path, text)) {
        FBZZ_LOG_ERROR("TerrainAssetSerializer: save failed: %s", path.c_str());
        return false;
    }

    return true;
}

bool TerrainAssetSerializer::Load(const std::string& path, TerrainComponent& component)
{
    return LoadCore(path, component, false, nullptr);
}

bool TerrainAssetSerializer::LoadWithProgress(const std::string& path, TerrainComponent& component, void (*pump)())
{
    return LoadCore(path, component, false, pump);
}

bool TerrainAssetSerializer::LoadStrict(const std::string& path, TerrainComponent& component)
{
    return LoadCore(path, component, true, nullptr);
}

bool TerrainAssetSerializer::LoadCore(const std::string& path, TerrainComponent& component,
    bool strictGeometry, void (*pump)())
{
    if (path.empty()) {
        return false;
    }

    TerrainComponent next = component;
    bool hasLayers = false;
    const bool decoded = detail::RunSceneLoadWork([&] {
        std::string text;
        if (!util::file_io::ReadText(path, text)) {
            FBZZ_LOG_ERROR("TerrainAssetSerializer: read failed: %s", path.c_str());
            return false;
        }
        return DecodeTerrainDocument(text, next, strictGeometry, hasLayers);
    }, pump);
    if (!decoded) {
        return false;
    }

    ApplyDecodedTerrain(component, std::move(next), hasLayers);
    return true;
}

bool TerrainAssetSerializer::Deserialize(std::string_view text, TerrainComponent& component)
{
    return DeserializeCore(text, component, false);
}

bool TerrainAssetSerializer::DeserializeStrict(std::string_view text, TerrainComponent& component)
{
    return DeserializeCore(text, component, true);
}

bool TerrainAssetSerializer::DeserializeCore(std::string_view text, TerrainComponent& component, bool strictGeometry)
{
    TerrainComponent next = component;
    bool hasLayers = false;
    if (!DecodeTerrainDocument(text, next, strictGeometry, hasLayers)) {
        return false;
    }
    ApplyDecodedTerrain(component, std::move(next), hasLayers);
    return true;
}

} // namespace fbzz::scene
