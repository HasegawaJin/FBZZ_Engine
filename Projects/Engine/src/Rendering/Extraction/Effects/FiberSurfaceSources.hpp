/// @file    FiberSurfaceSources.hpp
/// @brief   地形パッチと繊維接触履歴のレンダースレッド用キャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#pragma once
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <array>
#include <bit>
#include <limits>
#include <map>
#include <vector>

namespace fbzz::scene {
namespace fiber_extraction_detail {
struct FiberTerrainPatch {
    renderer::Mesh m_mesh;
    math::Vector3 m_center{};
    uint64_t m_signature = 0, m_seen = 0;
    uint64_t m_surfaceRevision = UINT64_MAX, m_vegetationRevision = UINT64_MAX;
    uint64_t m_metadataRevision = UINT64_MAX, m_checkedFrame = UINT64_MAX;
    bool m_valid = false, m_generated = false;
};
struct FiberRetiredTerrainPatch {
    renderer::Mesh m_mesh;
    uint64_t m_frame = 0;
};
struct FiberTerrainCache {
    uint64_t m_seen = 0, m_metadataRevision = 0;
    std::array<uint32_t, 7> m_metadata{};
    std::map<std::pair<int, int>, FiberTerrainPatch> m_patches;
    std::vector<FiberRetiredTerrainPatch> m_retired;
    std::vector<renderer::Mesh*> m_visible;
};

inline bool FiberTerrainExpired(uint64_t frame, uint64_t seen)
{
    return frame > seen && frame - seen > 2;
}

/// @note 先に抽出した別ビューと GPU の前フレーム参照を保つため、置換・範囲外の面は 2 フレーム保持する。
template<class ReleaseMesh>
void SweepFiberTerrain(FiberTerrainCache& cache, uint64_t frame, ReleaseMesh&& releaseMesh)
{
    cache.m_visible.clear();
    for (auto it = cache.m_patches.begin(); it != cache.m_patches.end();) {
        if (FiberTerrainExpired(frame, it->second.m_seen)) {
            releaseMesh(it->second.m_mesh);
            it = cache.m_patches.erase(it);
        } else {
            ++it;
        }
    }
    std::erase_if(cache.m_retired, [&](auto& retired) {
        if (!FiberTerrainExpired(frame, retired.m_frame)) {
            return false;
        }
        releaseMesh(retired.m_mesh);
        return true;
    });
}

inline bool FiberTerrainEditMissesPatch(const TerrainHeightRegion& edit, int x, int z, int nx, int nz, int halo)
{
    return !edit.Empty() && (edit.maxX < x - halo || edit.minX > x + nx + halo
        || edit.maxZ < z - halo || edit.minZ > z + nz + halo);
}

/// @note world 球を逆 TRS で local 楕円体へ移す。各軸の投影半径は radius / abs(scale) で回転に依存しない。
/// @see Docs/design/fiber-rendering.md 地形の近傍常駐。
inline bool FiberTerrainWindow(const TerrainComponent& terrain, const Transform& transform,
    const math::Vector3& camera, float farDistance, int patch, std::array<int, 4>& window)
{
    const auto scale = transform.worldScale;
    const float rotationLength = transform.worldRotation.Length();
    if (!math::IsFinite(camera) || !math::IsFinite(transform.worldPosition)) {
        return false;
    }
    const bool invertibleScale = math::IsFinite(scale) && scale.x != 0 && scale.y != 0 && scale.z != 0;
    if (!invertibleScale || !std::isfinite(rotationLength) || std::abs(rotationLength - 1.0f) > 0.001f) {
        return false;
    }
    if (!std::isfinite(farDistance) || farDistance <= 0) {
        return false;
    }

    // カメラを地形のローカル空間に移し、距離の範囲が重なるパッチだけを求める。
    const auto rotated = transform.worldRotation.Inverse() * (camera - transform.worldPosition);
    const double localX = static_cast<double>(rotated.x) / scale.x;
    const double localZ = static_cast<double>(rotated.z) / scale.z;
    if (!std::isfinite(localX) || !std::isfinite(localZ)) {
        return false;
    }
    const auto axis = [&](double center, float worldScale, int cells, int& first, int& last) {
        const double radius = static_cast<double>(farDistance) / std::abs(static_cast<double>(worldScale));
        const double extent = static_cast<double>(cells) * terrain.cellSize;
        if (center + radius < 0 || center - radius > extent) {
            return false;
        }
        const double step = static_cast<double>(patch) * terrain.cellSize;
        const double maximum = static_cast<double>((cells - 1) / patch);
        first = static_cast<int>(std::clamp(std::floor((center - radius) / step), 0.0, maximum));
        last = static_cast<int>(std::clamp(std::floor((center + radius) / step), 0.0, maximum));
        return true;
    };
    return axis(localX, scale.x, terrain.columns - 1, window[0], window[1])
        && axis(localZ, scale.z, terrain.rows - 1, window[2], window[3]);
}

/// @brief 地形のパッチが覆う格子の範囲 (x, z は先頭の頂点、nx, nz はセル数)。
struct FiberTerrainPatchRect {
    int x = 0;  ///< 先頭の列
    int z = 0;  ///< 先頭の行
    int nx = 0; ///< 列方向のセル数
    int nz = 0; ///< 行方向のセル数
};

/// @brief 地形パッチの読み取り結果。
struct FiberTerrainPatchRead {
    uint64_t signature = 0;    ///< 高さ・穴・植生の重みから作る署名
    math::Vector3 center{};    ///< パッチの中心 (ローカル座標)
};

/// @note 法線は隣接高さを読むため、署名だけ 1 頂点広く採る。植生は指定層に寄与する重みだけ比較する。
inline bool ReadFiberTerrainPatch(const TerrainComponent& terrain, const FiberTerrainPatchRect& rect,
    int layer, const std::array<uint32_t, 7>& metadata, FiberTerrainPatchRead& output)
{
    const int x = rect.x, z = rect.z, nx = rect.nx, nz = rect.nz;
    uint64_t& signature = output.signature;
    signature = ::fbzz::util::FBZZ_STABLE_HASH_BASIS;
    const auto add = [&](uint64_t value) { signature = (std::rotl(signature, 29) ^ value) * ::fbzz::util::FNV1A_64_PRIME; };
    for (const auto value : metadata) {
        add(value);
    }
    add(static_cast<uint32_t>(x));
    add(static_cast<uint32_t>(z));
    float minHeight = std::numeric_limits<float>::max(), maxHeight = -std::numeric_limits<float>::max();
    for (int gz = std::max(0, z - 1); gz <= std::min(terrain.rows - 1, z + nz + 1); ++gz) {
        for (int gx = std::max(0, x - 1); gx <= std::min(terrain.columns - 1, x + nx + 1); ++gx) {
            const float height = terrain.heightData[static_cast<size_t>(gz) * terrain.columns + gx] * terrain.maxHeight;
            if (!std::isfinite(height)) {
                return false;
            }
            add(std::bit_cast<uint32_t>(height));
            if (gx >= x && gx <= x + nx && gz >= z && gz <= z + nz) {
                minHeight = std::min(minHeight, height);
                maxHeight = std::max(maxHeight, height);
                if (layer >= 0) {
                    add(std::bit_cast<uint32_t>(terrain.GetLayerWeightAtGrid(gx, gz, layer)));
                }
            }
        }
    }
    const bool holes = terrain.holeData.size() == terrain.CellCount();
    for (int gz = z; gz < z + nz; ++gz) for (int gx = x; gx < x + nx; ++gx)
        add(holes && terrain.IsHoleCell(gx, gz) ? 1 : 0);
    output.center = {(static_cast<float>(x) * terrain.cellSize + static_cast<float>(x + nx) * terrain.cellSize) * 0.5f,
        (minHeight + maxHeight) * 0.5f,
        (static_cast<float>(z) * terrain.cellSize + static_cast<float>(z + nz) * terrain.cellSize) * 0.5f};
    return math::IsFinite(output.center);
}

inline void GenerateFiberTerrainPatch(renderer::Mesh& mesh, const TerrainComponent& terrain,
    const FiberTerrainPatchRect& rect, int layer, float threshold, renderer::ResourceManager& resources)
{
    const int x = rect.x, z = rect.z, nx = rect.nx, nz = rect.nz;
    const bool holes = terrain.holeData.size() == terrain.CellCount();
    const auto weightAt = [&](int gx, int gz) { return layer < 0 ? 1.0f : terrain.GetLayerWeightAtGrid(gx, gz, layer); };
    std::vector<uint32_t> indices;
    for (int iz = 0; iz < nz; ++iz) for (int ix = 0; ix < nx; ++ix) {
        const int cx = x + ix, cz = z + iz;
        if (holes && terrain.IsHoleCell(cx, cz)) {
            continue;
        }
        if (layer >= 0 && std::max({weightAt(cx, cz), weightAt(cx + 1, cz), weightAt(cx, cz + 1), weightAt(cx + 1, cz + 1)}) < threshold) {
            continue;
        }
        const uint32_t a = static_cast<uint32_t>(iz * (nx + 1) + ix), b = a + static_cast<uint32_t>(nx + 1);
        indices.insert(indices.end(), {a, b, a + 1, a + 1, b, b + 1});
    }
    if (indices.empty()) {
        return;
    }
    std::vector<renderer::Vertex> vertices;
    vertices.reserve(static_cast<size_t>(nx + 1) * (nz + 1));
    for (int iz = 0; iz <= nz; ++iz) for (int ix = 0; ix <= nx; ++ix) {
        renderer::Vertex vertex;
        vertex.position = {static_cast<float>(x + ix) * terrain.cellSize,
            terrain.heightData[static_cast<size_t>(z + iz) * terrain.columns + x + ix] * terrain.maxHeight,
            static_cast<float>(z + iz) * terrain.cellSize};
        vertex.normal = terrain.ComputeNormal(x + ix, z + iz);
        vertex.tangent = {1, 0, 0};
        vertex.uv = {vertex.position.x, vertex.position.z};
        vertex.color.w = weightAt(x + ix, z + iz);
        if (!math::IsFinite(vertex.position) || !math::IsFinite(vertex.normal)) {
            mesh = {};
            return;
        }
        vertices.push_back(vertex);
    }
    mesh.cpuVertices = std::move(vertices);
    mesh.cpuIndices = std::move(indices);
    mesh.ComputeBounds();
    mesh.vertexCount = static_cast<uint32_t>(mesh.cpuVertices.size());
    mesh.indexCount = static_cast<uint32_t>(mesh.cpuIndices.size());
    mesh.vertexBuffer = resources.Buffers().CreateVertex(mesh.cpuVertices.data(), mesh.cpuVertices.size() * sizeof(renderer::Vertex), sizeof(renderer::Vertex));
    mesh.indexBuffer = resources.Buffers().CreateIndex(mesh.cpuIndices.data(), mesh.indexCount);
}

/// @brief UpdateFiberTerrain に渡す、草の地形設定と距離 LOD の設定。
struct FiberTerrainSettings {
    int patchCells = 0;           ///< パッチ 1 辺のセル数 (1〜32 に丸める)
    int terrainLayer = -1;        ///< 草を生やす地形レイヤー (負なら全面)
    float layerThreshold = 0.0f;  ///< レイヤーの重みがこの値未満のセルには生やさない
    bool distanceLod = false;     ///< 距離 LOD で近傍のパッチだけに絞るか
    float nearDistance = 0.0f;    ///< 距離 LOD の近距離 [m]
    float farDistance = 0.0f;     ///< 距離 LOD の遠距離 [m]
};

/// @brief 正規化した設定と、パッチの対象範囲。
struct FiberTerrainPlan {
    int patch = 1;                           ///< パッチ 1 辺のセル数
    int layer = -1;                          ///< 対象の地形レイヤー (負なら全面)
    float threshold = 0.0f;                  ///< レイヤーの重みのしきい値
    std::array<uint32_t, 7> metadata{};      ///< 設定の変化を検出するためのメタデータ
    std::array<int, 4> window{};             ///< 対象のパッチ範囲 (x の最小・最大、z の最小・最大)
    bool distanceLod = false;                ///< 距離 LOD が有効か
    float farDistance = 0.0f;                ///< 距離 LOD の遠距離 (近距離より 0.1 以上遠くに補正済み) [m]
};

/// @brief 入力の検証: 地形の格子の大きさ・高さデータ・セル幅が妥当か。
inline bool IsValidFiberTerrain(const TerrainComponent& terrain)
{
    const bool validGridSize = terrain.columns >= 2 && terrain.rows >= 2
        && terrain.columns <= 4097 && terrain.rows <= 4097;
    if (!validGridSize || terrain.heightData.size() != static_cast<size_t>(terrain.columns) * terrain.rows) {
        return false;
    }
    return std::isfinite(terrain.cellSize) && terrain.cellSize > 0 && std::isfinite(terrain.maxHeight);
}

/// @brief 設定の正規化とメタデータ: パッチの大きさ・対象レイヤー・しきい値を丸め、全域の対象範囲を初期値にする。
inline FiberTerrainPlan MakeFiberTerrainPlan(const TerrainComponent& terrain, const FiberTerrainSettings& settings)
{
    FiberTerrainPlan plan;
    plan.patch = std::clamp(settings.patchCells, 1, 32);
    plan.layer = settings.terrainLayer < 0 ? -1 : settings.terrainLayer;
    plan.threshold = std::isfinite(settings.layerThreshold) ? std::clamp(settings.layerThreshold, 0.0f, 1.0f) : 0.0f;
    plan.metadata = {static_cast<uint32_t>(terrain.columns), static_cast<uint32_t>(terrain.rows),
        static_cast<uint32_t>(plan.patch), static_cast<uint32_t>(plan.layer), std::bit_cast<uint32_t>(terrain.cellSize),
        std::bit_cast<uint32_t>(terrain.maxHeight), std::bit_cast<uint32_t>(plan.threshold)};
    plan.window = {0, (terrain.columns - 2) / plan.patch, 0, (terrain.rows - 2) / plan.patch};
    plan.distanceLod = settings.distanceLod;
    plan.farDistance = settings.farDistance;
    return plan;
}

/// @brief 対象範囲: 距離 LOD が有効なら、カメラから遠距離までに入るパッチだけに絞る。
/// @return 距離やトランスフォームが不正で範囲を決められなければ false。
inline bool ResolveFiberTerrainWindow(const TerrainComponent& terrain, const Transform& transform,
    const math::Vector3& camera, const FiberTerrainSettings& settings, FiberTerrainPlan& plan)
{
    if (!settings.distanceLod) {
        return true;
    }
    if (!std::isfinite(settings.nearDistance) || !std::isfinite(settings.farDistance)) {
        return false;
    }
    plan.farDistance = std::max(settings.farDistance, std::max(settings.nearDistance, 0.0f) + 0.1f);
    return FiberTerrainWindow(terrain, transform, camera, plan.farDistance, plan.patch, plan.window);
}

/// @brief 1 つのパッチの編集状況。
struct FiberTerrainPatchEdit {
    bool heightOutside = false; ///< 高さの部分編集が、このパッチに影響しない
    bool splatOutside = false;  ///< スプラットの部分編集が、このパッチに影響しない
    bool reload = false;        ///< 生成元を読み直す必要がある
};

/// @brief 地形の近傍パッチを更新して、可視リストを作る作業 1 回分。
class FiberTerrainUpdater {
public:
    FiberTerrainUpdater(FiberTerrainCache& cache, const TerrainComponent& terrain, const FiberTerrainPlan& plan,
        const Transform& transform, const math::Vector3& camera, renderer::ResourceManager& resources)
        : m_cache(cache), m_terrain(terrain), m_plan(plan), m_camera(camera), m_resources(resources)
        , m_world(transform.GetWorldMatrix()), m_frame(resources.Lifetime().FrameStamp())
    {
    }

    /// @brief 対象範囲の全パッチを更新する。
    void UpdatePatches()
    {
        const auto& window = m_plan.window;
        for (int pz = window[2]; pz <= window[3]; ++pz) for (int px = window[0]; px <= window[1]; ++px) {
            UpdatePatch(px * m_plan.patch, pz * m_plan.patch);
        }
    }

private:
    /// @brief 高さ・スプラットの版を比べ、部分編集が当該パッチに影響しないときは再読込を省くと判定する。
    FiberTerrainPatchEdit ClassifyEdit(const FiberTerrainPatch& entry, const FiberTerrainPatchRect& rect) const
    {
        const auto& terrain = m_terrain;
        const int layer = m_plan.layer;
        FiberTerrainPatchEdit edit;
        const bool heightChanged = entry.m_surfaceRevision != terrain.surfaceRevision;
        const bool splatChanged = layer >= 0 && entry.m_vegetationRevision != terrain.vegetationRevision;
        const bool newFrame = entry.m_checkedFrame != m_frame;
        const auto& heightEdit = terrain.heightPreview;
        const auto& splatEdit = terrain.splatPreview;
        // 版を飛ばすと過去の変更を見落とすため、基準版が一致する場合だけ矩形差分を適用する。
        edit.heightOutside = heightChanged && !terrain.heightDirty && heightEdit.revision == terrain.surfaceRevision
            && heightEdit.baseRevision == entry.m_surfaceRevision
            && FiberTerrainEditMissesPatch(heightEdit.region, rect.x, rect.z, rect.nx, rect.nz, heightEdit.heightChanged ? 1 : 0);
        const bool pendingSplat = layer >= 0 && splatEdit.pending && newFrame;
        edit.splatOutside = !terrain.splatDirty && (splatChanged || pendingSplat)
            && splatEdit.baseRevision == entry.m_vegetationRevision
            && (splatEdit.pending ? splatEdit.baseRevision == terrain.vegetationRevision : splatEdit.revision == terrain.vegetationRevision)
            && FiberTerrainEditMissesPatch(splatEdit.region, rect.x, rect.z, rect.nx, rect.nz, 0);
        const bool fullDirty = newFrame && (terrain.heightDirty || (layer >= 0 && terrain.splatDirty));
        // 描画設定の差、全域編集、またはこのパッチに影響する部分編集で生成元を読み直す。
        const bool patchHeightChanged = heightChanged && !edit.heightOutside;
        const bool patchSplatChanged = (splatChanged || pendingSplat) && !edit.splatOutside;
        edit.reload = entry.m_metadataRevision != m_cache.m_metadataRevision || fullDirty || patchHeightChanged || patchSplatChanged;
        return edit;
    }

    /// @brief 生成元を読み直して署名が変わったら、古いメッシュを破棄待ちへ回して作り直しを要求する。
    void Reload(FiberTerrainPatch& entry, const FiberTerrainPatchRect& rect)
    {
        FiberTerrainPatchRead read;
        const bool valid = ReadFiberTerrainPatch(m_terrain, rect, m_plan.layer, m_plan.metadata, read);
        if (read.signature != entry.m_signature || valid != entry.m_valid) {
            if (entry.m_mesh.vertexBuffer.IsValid() || entry.m_mesh.indexBuffer.IsValid()) {
                m_cache.m_retired.push_back({std::move(entry.m_mesh), m_frame});
            }
            entry.m_mesh = {};
            entry.m_generated = false;
        }
        entry.m_signature = read.signature;
        entry.m_center = read.center;
        entry.m_valid = valid;
        entry.m_checkedFrame = m_frame;
        entry.m_metadataRevision = m_cache.m_metadataRevision;
        entry.m_surfaceRevision = m_terrain.surfaceRevision;
        entry.m_vegetationRevision = m_terrain.vegetationRevision;
    }

    /// @brief 距離 LOD の範囲内か (範囲外のパッチは生成も可視化もしない)。
    bool IsWithinDistance(const FiberTerrainPatch& entry) const
    {
        if (!m_plan.distanceLod) {
            return true;
        }
        const auto center = m_world * math::Vector4{entry.m_center.x, entry.m_center.y, entry.m_center.z, 1};
        const math::Vector3 worldCenter{center.x, center.y, center.z};
        return math::IsFinite(worldCenter) && (worldCenter - m_camera).Length() < m_plan.farDistance;
    }

    /// @brief パッチ 1 つの処理: 再読込の要否を判定して反映し、範囲内なら未生成のメッシュを作って可視リストへ加える。
    void UpdatePatch(int x, int z)
    {
        const int patch = m_plan.patch;
        const FiberTerrainPatchRect rect{x, z, std::min(patch, m_terrain.columns - 1 - x), std::min(patch, m_terrain.rows - 1 - z)};
        auto& entry = m_cache.m_patches[{x, z}];
        entry.m_seen = m_frame;
        const FiberTerrainPatchEdit edit = ClassifyEdit(entry, rect);
        // 再読込: 生成元を読み直して署名が変わったら、古いメッシュを破棄待ちへ回して作り直しを要求する。
        if (edit.reload) {
            Reload(entry, rect);
        } else {
            if (edit.heightOutside) {
                entry.m_surfaceRevision = m_terrain.surfaceRevision;
            }
            if (edit.splatOutside) {
                entry.m_vegetationRevision = m_terrain.vegetationRevision;
            }
        }
        if (!entry.m_valid) {
            return;
        }
        // 可視化: 距離 LOD の範囲外を除き、未生成のパッチのメッシュを作って可視リストへ加える。
        if (!IsWithinDistance(entry)) {
            return;
        }
        if (!entry.m_generated) {
            GenerateFiberTerrainPatch(entry.m_mesh, m_terrain, rect, m_plan.layer, m_plan.threshold, m_resources);
            entry.m_generated = true;
        }
        if (entry.m_mesh.vertexBuffer.IsValid() && entry.m_mesh.indexBuffer.IsValid()) {
            m_cache.m_visible.push_back(&entry.m_mesh);
        }
    }

    FiberTerrainCache& m_cache;           ///< 更新対象の常駐キャッシュ
    const TerrainComponent& m_terrain;    ///< 地形
    FiberTerrainPlan m_plan;              ///< 正規化した設定と対象範囲
    const math::Vector3& m_camera;        ///< 閲覧カメラの位置
    renderer::ResourceManager& m_resources; ///< メッシュのバッファを作る資源管理者
    math::Matrix4 m_world;                ///< 地形のワールド行列
    uint64_t m_frame = 0;                 ///< 現在のフレーム番号
};

/// @brief 閲覧カメラの距離 LOD に入る地形パッチだけを生成し、別ビューの要求を同じ常駐キャッシュへ追加する。
/// @note 穴・保存層の判定と頂点順序・seed は全域生成時と同じ。錐台で省かず、画面外の投影影も保つ。
/// @see Docs/design/fiber-rendering.md 地形の近傍常駐。
inline void UpdateFiberTerrain(FiberTerrainCache& cache, const TerrainComponent& terrain, const FiberTerrainSettings& settings,
    const Transform& transform, const math::Vector3& camera, renderer::ResourceManager& resources)
{
    const uint64_t frame = resources.Lifetime().FrameStamp();
    cache.m_seen = frame;
    cache.m_visible.clear();
    if (!IsValidFiberTerrain(terrain)) {
        return;
    }
    // 設定の正規化とメタデータ: 変化があれば版を進めて全パッチの再検証を促す。
    FiberTerrainPlan plan = MakeFiberTerrainPlan(terrain, settings);
    if (plan.metadata != cache.m_metadata) {
        cache.m_metadata = plan.metadata;
        ++cache.m_metadataRevision;
    }
    if (!ResolveFiberTerrainWindow(terrain, transform, camera, settings, plan)) {
        return;
    }
    // パッチごとの処理: 高さ・スプラットの版を比べ、部分編集が当該パッチに影響しないときは再読込を省く。
    FiberTerrainUpdater(cache, terrain, plan, transform, camera, resources).UpdatePatches();
}
} // namespace fiber_extraction_detail
} // namespace fbzz::scene
