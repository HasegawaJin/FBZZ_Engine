/// @file    MissingLod.cpp
/// @brief   メッシュ本体を展開せずに三角形を数え、置かれている数と掛け合わせる。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "MissingLod.hpp"
#include "AssetUsage.hpp"
#include "AuditInventory.hpp"
#include "ReferenceResolver.hpp"
#include "Asset/References/StoredReferences.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Model/Import/ModelAssetImporter.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Engine/Asset/Storage/BinaryReader.hpp>
#include <Engine/Format/FzAssetFormat.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <string_view>

namespace fbzz::editor::assetaudit {
namespace {

/// @brief モデル全体を描く配置に使う、メッシュ番号の代わりの値。
constexpr int WHOLE_MODEL = -1;
/// @brief 索引 3 つで三角形 1 つになる。
constexpr std::uint32_t INDICES_PER_TRIANGLE = 3;

/// @brief モデル 1 つの三角形数。
struct ModelTriangles {
    std::vector<std::uint64_t> meshes; ///< メッシュごとの三角形数。番号ごとに分けられない形式では、全体の数 1 つだけ。
    bool perMesh = false; ///< meshes の添字が、参照に付くメッシュの番号と対応するなら true。
    bool hasLods = false; ///< モデル自身が 2 段以上の LOD を持つなら true。

    [[nodiscard]] std::uint64_t Total() const { return std::accumulate(meshes.begin(), meshes.end(), std::uint64_t{0}); }
};

/// @brief メッシュの番号ごとの、置かれている数。モデル全体を描く配置は WHOLE_MODEL に入れる。
using MeshCounts = std::map<int, std::uint64_t>;

/// @brief モデル 1 つが置かれている様子。
struct ModelUses {
    MeshCounts placed; ///< シーンと配置データが置いている数。
    MeshCounts inPrefabs; ///< プレハブの中にある数。シーンは置いたプレハブの中身を書き写して持つので、足すと二重に数える。
    std::set<std::size_t> owners; ///< 置いているファイルの添字。

    /// @brief 数える対象。シーンに 1 つも無ければ、スクリプトが生成するプレハブとみなして、その中の数を使う。
    [[nodiscard]] const MeshCounts& Counts() const { return placed.empty() ? inPrefabs : placed; }
};

/// @brief .obj の面を数える。n 角形は n - 2 個の三角形として描かれる。
std::uint64_t CountObjTriangles(std::string_view text)
{
    std::uint64_t triangles = 0;
    for (std::size_t begin = 0; begin < text.size();) {
        const std::size_t end = (std::min)(text.find('\n', begin), text.size());
        const std::string_view line = text.substr(begin, end - begin);
        begin = end + 1;
        if (!line.starts_with("f ") && !line.starts_with("f\t")) {
            continue;
        }
        std::uint64_t corners = 0;
        bool insideCorner = false;
        for (const char c : line.substr(2)) {
            const bool blank = c == ' ' || c == '\t' || c == '\r';
            corners += !blank && !insideCorner ? 1u : 0u;
            insideCorner = !blank;
        }
        triangles += corners > 2 ? corners - 2 : 0;
    }
    return triangles;
}

/// @brief 焼き込み済みメッシュ (.mesh) のヘッダーから三角形数を読む。
std::optional<ModelTriangles> MeasureMeshFile(const std::string& path)
{
    asset::BinaryReader reader;
    asset::FzMeshHeader header{};
    if (!reader.OpenStreaming(path) || !reader.Read(header) || std::memcmp(header.magic, "FZMH", sizeof(header.magic)) != 0) {
        return std::nullopt;
    }
    return ModelTriangles{{header.indexCount / INDICES_PER_TRIANGLE}, true, false};
}

/// @brief 取り込みで作られた統合モデル (.fzasset) の三角形数を読む。
std::optional<ModelTriangles> MeasureBakedModel(const std::string& path)
{
    std::vector<asset::ModelLodTriangles> lods;
    if (!asset::ModelAssetImporter::ReadTriangleCounts(path, lods)) {
        return std::nullopt;
    }
    ModelTriangles result;
    result.perMesh = true;
    result.hasLods = lods.size() >= 2;
    result.meshes.assign(lods.front().submeshes.begin(), lods.front().submeshes.end());
    return result;
}

/// @brief モデルのファイルから三角形数を求める。
/// @return 数えられなければ nullopt。取り込んでいない .fbx や .gltf は、中身を展開しないと数えられない。
std::optional<ModelTriangles> MeasureModel(const AuditInventory& inventory, std::size_t index)
{
    const AuditFile& file = inventory.Files()[index];
    const std::string path = inventory.AbsolutePath(index);
    if (file.kind == asset::AssetKind::Mesh) {
        return MeasureMeshFile(path);
    }
    if (file.kind == asset::AssetKind::BakedModel) {
        return MeasureBakedModel(path);
    }

    // 実行時は、取り込みで作られた `Library/Baked/<GUID>/<モデル名>.fzasset` があればそちらを描く。
    if (const std::string guid = asset::AssetDatabase::TryGetGuidFromPath(path); !guid.empty()) {
        const std::string name = util::path_util::ToUtf8(util::path_util::FromUtf8(path).stem());
        const std::string baked = inventory.AbsolutePath("Library/Baked/" + guid + '/' + name + asset::FZASSET_EXTENSION);
        if (util::file_io::Exists(baked)) {
            return MeasureBakedModel(baked);
        }
    }
    std::string text;
    if (!file.key.ends_with(".obj")
        || assetrefs::ReadStoredText(path, assetrefs::MAX_STORED_FILE_BYTES, text) != assetrefs::StoredReadState::OK) {
        return std::nullopt;
    }
    return ModelTriangles{{CountObjTriangles(text)}, false, false};
}

/// @brief 参照の末尾に付いたメッシュの番号を返す。付いていなければ、描画側と同じく 0 番。
int MeshIndexOf(const std::string& reference)
{
    const auto guid = assetrefs::ParseGuidReference(reference);
    const std::string suffix = guid ? guid->suffix : assetrefs::SplitSubAssetPath(reference).suffix;
    return suffix.starts_with(':') ? std::atoi(suffix.c_str() + 1) : 0;
}

/// @brief 置かれているメッシュ 1 つの三角形数。
/// @param[in] triangles perMesh が true のもの。
/// @param[in] mesh メッシュの番号か WHOLE_MODEL。
std::uint64_t TrianglesOf(const ModelTriangles& triangles, int mesh)
{
    if (mesh == WHOLE_MODEL) {
        return triangles.Total();
    }
    const auto position = static_cast<std::size_t>(mesh);
    return position < triangles.meshes.size() ? triangles.meshes[position] : 0;
}

/// @brief 数えた三角形と置かれている数を掛け合わせ、結果の 1 行を作る。
ModelWithoutLod Summarize(const AuditInventory& inventory, std::size_t index, const ModelUses& uses, const ModelTriangles& triangles)
{
    ModelWithoutLod model;
    model.path = inventory.Files()[index].path;
    for (const std::size_t owner : uses.owners) {
        model.owners.push_back(inventory.Files()[owner].path);
    }
    // 1 体を複数のメッシュに分けて置くモデルでは、一番多く置かれたメッシュの数を体数とみなす。
    const MeshCounts& counts = uses.Counts();
    for (const auto& [mesh, count] : counts) {
        model.placements = (std::max)(model.placements, count);
    }

    if (!triangles.perMesh) {
        // 番号ごとの数が分からない形式では、1 体が全てのメッシュを 1 つずつ使うとみなす。
        model.triangles = triangles.Total();
        model.placedTriangles = model.triangles * model.placements;
        return model;
    }
    for (const auto& [mesh, count] : counts) {
        model.triangles += TrianglesOf(triangles, mesh);
        model.placedTriangles += TrianglesOf(triangles, mesh) * count;
    }
    if (counts.contains(WHOLE_MODEL)) {
        model.triangles = triangles.Total();
    }
    return model;
}

} // namespace

std::vector<ModelWithoutLod> FindModelsWithoutLod(const AuditInventory& inventory, ReferenceResolver& resolver,
    const AssetUsage& usage, AuditProgress& progress, const std::stop_token& stop, AuditCoverage& coverage)
{
    std::map<std::size_t, ModelUses> models;
    for (const MeshPlacement& placement : usage.placements) {
        if (!usage.used[placement.owner]) {
            continue;
        }
        for (const std::size_t target : resolver.Resolve(placement.mesh, ReferenceSource::ASSET)) {
            const asset::AssetKind kind = inventory.Files()[target].kind;
            if (!asset::IsMeshLikeKind(kind) && kind != asset::AssetKind::BakedModel) {
                continue;
            }
            ModelUses& uses = models[target];
            const bool inPrefab = inventory.Files()[placement.owner].kind == asset::AssetKind::Prefab;
            MeshCounts& counts = inPrefab ? uses.inPrefabs : uses.placed;
            counts[placement.wholeModel ? WHOLE_MODEL : MeshIndexOf(placement.mesh)] += placement.count;
            uses.owners.insert(placement.owner);
        }
    }

    std::vector<ModelWithoutLod> result;
    progress.Begin(AuditStage::MODELS, models.size());
    for (const auto& [index, uses] : models) {
        if (stop.stop_requested()) {
            break;
        }
        progress.Step();
        const auto triangles = MeasureModel(inventory, index);
        if (!triangles) {
            coverage.unmeasuredModels.push_back(inventory.Files()[index].path);
            continue;
        }
        if (!triangles->hasLods) {
            result.push_back(Summarize(inventory, index, uses, *triangles));
        }
    }
    std::stable_sort(result.begin(), result.end(),
        [](const ModelWithoutLod& left, const ModelWithoutLod& right) { return left.placedTriangles > right.placedTriangles; });
    return result;
}

} // namespace fbzz::editor::assetaudit
