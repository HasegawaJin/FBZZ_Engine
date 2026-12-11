/// @file    TerrainHeightFieldProof.cpp
/// @brief   地形の高さ場の証明 (パッチの被覆・継ぎ目の高さ一致・遮蔽列の木) の構築。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainHeightFieldProof.hpp"
#include "TerrainDrawBinding.hpp"
#include "TerrainLodSelection.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <unordered_map>

namespace fbzz::renderer {

namespace {
/// @brief パッチ (地形の区画) の境界上の頂点 1 つを指す印。どのパッチの何番目の頂点かを持つ。隣り合うパッチの継ぎ目を調べるのに使う。
struct TerrainSeamVertex {
    size_t patch = 0;  ///< パッチの番号。
    uint32_t vertex = 0;  ///< パッチ内の頂点番号。
};

template<class Visit>
void VisitTerrainPatchBorder(uint32_t columns, uint32_t rows, Visit&& visit)
{
    // パッチの格子の外周 (上辺・左右の辺・下辺) の頂点を、順に visit へ渡す。角の頂点を二重に数えないよう、左右の辺は上下の端を除く。
    for (uint32_t x = 0; x < columns; ++x) {
        visit(x, 0);
    }
    for (uint32_t z = 1; z + 1 < rows; ++z) {
        visit(0, z);
        visit(columns - 1, z);
    }
    for (uint32_t x = 0; x < columns; ++x) {
        visit(x, rows - 1);
    }
}

bool ProveTerrainPatchTopology(const RenderTerrainPatch& patch, size_t lodCount, TerrainPatchTopologyProof& proof)
{
    // パッチの形状が、遮蔽に使える「欠けのない格子」であることを証明する。証明した内容は proof に記録し、同じパッチなら次回は再計算しない。
    // 調べるのは、高さがすべて有限であること、各 LOD のインデックスが欠けのない格子になっていること、LOD0 が決まった並び (1 セルを 2 つの三角形に分ける) であること。外周の最低・最高の高さも記録する。
    const auto& grid = patch.gpuPatch;
    if (proof.owner == patch.occlusion && proof.columns == grid.columns && proof.rows == grid.rows
        && proof.lodCount == lodCount && proof.indexBuffers == patch.indexBufferLOD) {
        return true;
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainPatchTopology");
    proof = {};
    const auto& heights = patch.occlusion->heights;
    for (float height : heights) {
        if (!std::isfinite(height)) {
            return false;
        }
    }
    for (size_t lod = 1; lod < lodCount; ++lod) {
        if (!HasFullTerrainTopology(*patch.occlusion, grid, patch.occlusion->indices[lod])) {
            return false;
        }
    }
    // LOD0 のインデックスが、セルごとに決まった並びで、完全に一致することを確かめる。一致すれば、辺を並べ替えて調べなくても、全面を隙間なく覆っており、つながっていると言える。近クリップ面の判定も、この並びを前提に、セルの位置からインデックスを引く。
    // The near-plane test indexes this order by cell offset.
    const auto& levelZero = patch.occlusion->indices[0];
    for (uint32_t z = 0; z + 1 < grid.rows; ++z) {
        for (uint32_t x = 0; x + 1 < grid.columns; ++x) {
            const uint32_t a = z * grid.columns + x, b = a + grid.columns, c = a + 1, d = b + 1;
            const size_t first = (size_t(z) * (grid.columns - 1) + x) * 6;
            if (levelZero[first] != a || levelZero[first + 1] != b || levelZero[first + 2] != c
                || levelZero[first + 3] != c || levelZero[first + 4] != b || levelZero[first + 5] != d) {
                return false;
            }
        }
    }
    float borderMin = heights.front(), borderMax = borderMin;
    VisitTerrainPatchBorder(grid.columns, grid.rows, [&](uint32_t x, uint32_t z) {
        const float height = heights[z * grid.columns + x];
        borderMin = std::min(borderMin, height);
        borderMax = std::max(borderMax, height);
    });
    proof = {patch.occlusion, patch.indexBufferLOD, grid.columns, grid.rows, lodCount, borderMin, borderMax};
    return true;
}
} // namespace

bool TerrainHeightFieldProof::ValidateSeams()
{
    // 隣り合うパッチの継ぎ目 (境界の頂点) で、ワールド空間での高さが一致していることを確かめる。ずれていると地形に亀裂ができ、そこから見える物を隠し損ねるので、遮蔽に使えない。
    // 前回から変わったパッチだけを調べ、隣との対応表は、レイアウトが変わったときだけ作り直す。
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainSeams");
    if (m_currentLayout != m_seamLayout) {
        FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainSeamLayout");
        m_seamLayout = m_currentLayout;
        m_seamPatches.clear();
        m_seamPatches.resize(m_seamLayout.size());
        // 境界の頂点を、ワールドの格子上の位置 (X と Z を 1 つの整数にまとめた値) で記録する。同じ位置に 2 つ目の頂点が来たら、隣り合う頂点として互いに登録する。
        std::unordered_map<uint64_t, TerrainSeamVertex> border;
        border.reserve(16384);
        for (size_t i = 0; i < m_seamLayout.size(); ++i) {
            const auto& grid = m_seamLayout[i];
            VisitTerrainPatchBorder(grid.columns, grid.rows, [&](uint32_t x, uint32_t z) {
                const auto worldX = static_cast<uint32_t>(int64_t(grid.x) + x);
                const auto worldZ = static_cast<uint32_t>(int64_t(grid.z) + z);
                const uint64_t location = (uint64_t(worldX) << 32) | worldZ;
                const TerrainSeamVertex vertex{i, z * grid.columns + x};
                const auto [first, inserted] = border.emplace(location, vertex);
                if (inserted) {
                    return;
                }
                const auto& adjacent = first->second;
                m_seamPatches[i].neighbors.push_back({adjacent.patch, vertex.vertex, adjacent.vertex});
                m_seamPatches[adjacent.patch].neighbors.push_back({i, adjacent.vertex, vertex.vertex});
            });
        }
    }
    for (size_t i = 0; i < m_seamPatches.size(); ++i) {
        auto& patch = m_seamPatches[i];
        // 前回の検証から、パッチのデータまたは高さのオフセットが変わったかを記録する。
        patch.changed = patch.validatedOwner != m_owners[i]
            || patch.validatedWorldY != std::bit_cast<uint32_t>(m_worldHeights[i]);
    }
    for (size_t i = 0; i < m_seamPatches.size(); ++i) {
        const auto& patch = m_seamPatches[i];
        if (!patch.changed || patch.neighbors.empty()) {
            continue;
        }
        FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainSeamPatch");
        const auto& heights = m_owners[i]->heights;
        const float worldY = m_worldHeights[i];
        for (const auto& adjacent : patch.neighbors) {
            if (adjacent.patch < i && m_seamPatches[adjacent.patch].changed) {
                continue;
            }
            const float height = heights[adjacent.vertex] + worldY;
            const float neighborHeight = m_owners[adjacent.patch]->heights[adjacent.neighborVertex]
                + m_worldHeights[adjacent.patch];
            if (height != neighborHeight) {
                return false;
            }
        }
    }
    // 検証が失敗したときは、前回の検証済みの情報を残す。そうしないと、次の編集で、直っていない亀裂が隠れてしまうため。
    for (size_t i = 0; i < m_seamPatches.size(); ++i) {
        auto& patch = m_seamPatches[i];
        if (!patch.changed) {
            continue;
        }
        patch.validatedOwner = m_owners[i];
        patch.validatedWorldY = std::bit_cast<uint32_t>(m_worldHeights[i]);
    }
    return true;
}

bool TerrainHeightFieldProof::TryRefitVolumeTree()
{
    // 列 (高さの柱) の木構造を、作り直さずに、高さだけ更新して使えるか試す。水平方向の位置が変わっていなければ、木の形はそのままで、箱の高さだけを更新すればよい。更新できたら真を返す。
    if (m_nodes.empty() || m_volumes.size() != m_currentVolumes.size()) {
        return false;
    }
    // 木の分け方は、XZ の位置と元の並び順だけで決まる。そのため、すべての列で XZ が前回と同じ (ビット単位で一致) かを確かめる。
    const auto equalCoordinate = [](float a, float b) {
        return std::isfinite(a) && std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b);
    };
    for (const auto& volume : m_volumes) {
        const auto& a = volume.bounds;
        const auto& b = m_currentVolumes[volume.sourceIndex].bounds;
        if (!equalCoordinate(a.low.x, b.low.x) || !equalCoordinate(a.low.z, b.low.z)
            || !equalCoordinate(a.high.x, b.high.x) || !equalCoordinate(a.high.z, b.high.z)
            || !std::isfinite(b.high.y) || std::bit_cast<uint32_t>(b.high.y) == std::bit_cast<uint32_t>(-0.0f)) {
            return false;
        }
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainVolumeRefit");
    for (auto& volume : m_volumes) {
        volume.bounds.low.y = m_low.y;
        volume.bounds.high.y = m_currentVolumes[volume.sourceIndex].bounds.high.y;
    }
    // 子より親の節が先に並んでいるので、後ろから順に処理すれば、子の高さが先に決まる。高さの最大・最小は、計算の順序によらず同じ値になる。
    for (auto it = m_nodes.rbegin(); it != m_nodes.rend(); ++it) {
        auto& node = *it;
        node.bounds.low.y = m_low.y;
        if (node.count) {
            node.bounds.high.y = m_volumes[node.first].bounds.high.y;
            node.lowestRoof = node.bounds.high.y;
            for (uint32_t i = node.first + 1; i < node.first + node.count; ++i) {
                node.bounds.high.y = std::max(node.bounds.high.y, m_volumes[i].bounds.high.y);
                node.lowestRoof = std::min(node.lowestRoof, m_volumes[i].bounds.high.y);
            }
        } else {
            node.bounds.high.y = std::max(m_nodes[node.left].bounds.high.y, m_nodes[node.right].bounds.high.y);
            node.lowestRoof = std::min(m_nodes[node.left].lowestRoof, m_nodes[node.right].lowestRoof);
        }
    }
    return true;
}

void TerrainHeightFieldProof::RebuildVolumeTree()
{
    // 列の木構造 (BVH: 範囲を二分していく入れ子の箱) を、最初から作り直す。
    // 各節の箱は、配下の列すべてを包む大きさ。列が一定数 (TERRAIN_VOLUME_LEAF_CAPACITY) 以下になるまで、長い方の軸 (X か Z) について、列を個数で半分に分け続ける。
    m_volumes.swap(m_currentVolumes);
    m_nodes.clear();
    for (auto& volume : m_volumes) {
        volume.bounds.low.y = m_low.y;
    }
    // 節の箱は、検査する対象の和集合を包むだけ。形状の証明と同時に作るので、山の裏に隠れた列をまとめて省ける。
    m_nodes.reserve(m_volumes.size() * 2);
    // 節を再帰で作る関数。節ごとに、箱・最も低い上面の高さ (lowestRoof) を求め、列が多ければ二分する。
    const auto build = [&](auto&& self, uint32_t first, uint32_t count) -> uint32_t {
        const uint32_t index = uint32_t(m_nodes.size());
        TerrainVolumeNode node;
        node.first = first;
        node.count = count;
        node.bounds = m_volumes[first].bounds;
        node.lowestRoof = node.bounds.high.y;
        for (uint32_t i = first + 1; i < first + count; ++i) {
            const auto& box = m_volumes[i].bounds;
            node.lowestRoof = std::min(node.lowestRoof, box.high.y);
            node.bounds.low = {std::min(node.bounds.low.x,box.low.x),std::min(node.bounds.low.y,box.low.y),std::min(node.bounds.low.z,box.low.z)};
            node.bounds.high = {std::max(node.bounds.high.x,box.high.x),std::max(node.bounds.high.y,box.high.y),std::max(node.bounds.high.z,box.high.z)};
        }
        m_nodes.push_back(node);
        if (count > TERRAIN_VOLUME_LEAF_CAPACITY) {
            const bool splitX = node.bounds.high.x - node.bounds.low.x > node.bounds.high.z - node.bounds.low.z;
            const uint32_t half = count / 2;
            // 列を、箱の中心の X か Z の順に、半分ずつに分ける (完全に並べ替えず、真ん中だけが正しい位置に来るよう分ける)。
            std::nth_element(m_volumes.begin() + first,m_volumes.begin() + first + half,m_volumes.begin() + first + count,
                [=](const auto& a,const auto& b) {
                    const auto& left = a.bounds;
                    const auto& right = b.bounds;
                    return splitX ? left.low.x + left.high.x < right.low.x + right.high.x
                                  : left.low.z + left.high.z < right.low.z + right.high.z;
                });
            const auto left = self(self,first,half), right = self(self,first + half,count - half);
            m_nodes[index].left = left;
            m_nodes[index].right = right;
            m_nodes[index].count = 0;
            // 節が、XZ の範囲を隙間なく覆うか (fillsFootprint) を求める。遠くの起伏の小さい地形を 1 つの箱として使えるかの判定に使われる。
            if (m_nodes[left].fillsFootprint && m_nodes[right].fillsFootprint) {
                const std::array children{m_nodes[left].bounds, m_nodes[right].bounds};
                m_nodes[index].fillsFootprint = TerrainColumnsCoverFootprint(children, node.bounds);
            }
        } else {
            std::array<TerrainVolume, TERRAIN_VOLUME_LEAF_CAPACITY> boxes{};
            for (uint32_t i = 0; i < count; ++i) {
                boxes[i] = m_volumes[first + i].bounds;
            }
            m_nodes[index].fillsFootprint = TerrainColumnsCoverFootprint(std::span(boxes).first(count), node.bounds);
        }
        return index;
    };
    build(build,0,uint32_t(m_volumes.size()));
}

namespace {

/// @brief 地形がこのビューの描画レイヤーに含まれるかを返す。
/// @param[in] input 判定する地形。
/// @param[in] cullingMask ビューが描くレイヤーのビットマスク。
bool IsTerrainInView(const RenderTerrainInput& input, uint32_t cullingMask)
{
    // レイヤーは 0..31 のビット。範囲外のレイヤーや、マスクに含まれないレイヤーの地形は証明の対象にしない。
    return input.layer < 32 && (cullingMask & (1u << input.layer)) != 0;
}

/// @brief 1 パッチぶんの鍵 (頂点バッファ・格子・LOD ごとの索引・高さ範囲) を key の末尾へ足す。
/// @return 今のカメラで選ばれる LOD の GPU バッファと CPU 三角形が食い違うなら false。
bool AppendPatchKey(std::vector<uint64_t>& key, const ViewVisibility& visibility,
                    const RenderTerrainInput& input, const RenderTerrainPatch& patch)
{
    // パッチごとに、頂点バッファ・格子の位置と大きさ・LOD ごとのインデックスバッファの情報を、鍵へ入れる。
    key.push_back(patch.vertexBuffer.id);
    key.push_back(patch.vertexBuffer.gen);
    const auto& g = patch.gpuPatch;
    key.insert(key.end(), {g.originX,g.originZ,g.columns,g.rows,g.terrainColumns,g.terrainRows,std::bit_cast<uint32_t>(g.cellSize)});
    const int selectedLod = terrain_lod_detail::SelectTerrainLOD(input, patch, visibility.core.GetCamera().m_position);
    const auto& selectedIndices = patch.occlusion->indices[selectedLod];
    // 今のカメラで選ばれる LOD は、GPU のバッファと CPU の三角形が一致している必要がある。そうでない物を、鍵が同じだからと再利用しない。
    // GPU のバッファが生きていなければならないのは、選ばれた LOD だけ。CPU の列の証明は、すべての LOD を覆うので、そのまま使える。
    if (!HasTerrainBuffer(visibility.core.Resources(), patch.indexBufferLOD[selectedLod])
        || selectedIndices.empty() || selectedIndices.size() % 3 != 0
        || selectedIndices.size() != patch.indexCountLOD[selectedLod]) {
        return false;
    }
    for (size_t lod = 0; lod < input.LODCount(); ++lod) {
        key.push_back(patch.indexBufferLOD[lod].id);
        key.push_back(patch.indexBufferLOD[lod].gen);
        key.push_back(patch.indexCountLOD[lod]);
        key.push_back(patch.occlusion->indices[lod].size());
    }
    for (float v : {patch.aabbMin.y,patch.aabbMax.y}) {
        key.push_back(std::bit_cast<uint32_t>(v));
    }
    return true;
}

/// @brief ワールド行列が「平行移動だけ」(回転・拡縮・射影なし) かを確かめる。
bool IsTranslationOnly(const RenderTerrainInput& input)
{
    // 回転や拡縮があると、高さ場の格子と XZ が揃わず、継ぎ目の対応付けが成り立たない。平行移動の列 (c == 3) だけは何でもよい。
    const auto& world = input.constants.worldMatrix;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            if (c != 3 && world.m[r][c] != (r == c ? 1.0f : 0.0f)) {
                return false;
            }
        }
    }
    return world.m[3][3] == 1;
}

/// @brief 地形の原点 (ワールド XZ) をセル単位の整数格子へ直す。格子に揃っていなければ false。
bool ComputeTerrainRoot(const RenderTerrainInput& input, const TerrainGpuPatch& base, float cell,
                        double& rootX, double& rootZ)
{
    // 原点がセルの整数倍でないと、隣の地形やパッチと「同じ格子点」を共有できない。桁あふれしない範囲 (4,000,000 セル) にも制限する。
    const auto& world = input.constants.worldMatrix;
    rootX = world.m[0][3] / cell;
    rootZ = world.m[2][3] / cell;
    return std::isfinite(rootX) && std::isfinite(rootZ) && std::floor(rootX) == rootX && std::floor(rootZ) == rootZ
        && std::abs(rootX) + base.terrainColumns <= 4000000 && std::abs(rootZ) + base.terrainRows <= 4000000;
}

} // namespace

bool TerrainHeightFieldProof::BuildKey(const ViewVisibility& visibility, size_t& ownerCount, bool& sameOwners)
{
    // 鍵には、対象の地形と、すべての LOD の形状を含める。ビューだけで決まる選択 (カメラの位置など) は、鍵に含めず、作り直しにならないようにする。
    auto& key = m_currentKey;
    key.clear();
    const ResourceEpoch epoch = visibility.core.Resources().Lifetime().CurrentEpoch();
    key.push_back(epoch.GetInstanceId());
    key.push_back(epoch.GetGeneration());
    for (const auto& input : visibility.core.PassInputs().renderInputs->View().terrains) {
        if (!IsTerrainInView(input, visibility.core.CullingMask())) {
            continue;
        }
        key.push_back(input.patches.size());
        key.push_back(input.LODCount());
        for (const auto& row : input.constants.worldMatrix.m) {
            for (float value : row) {
                key.push_back(std::bit_cast<uint32_t>(value));
            }
        }
        for (const auto& patch : input.patches) {
            if (!patch.occlusion || patch.occlusion->columns.empty() || !HasTerrainBuffer(visibility.core.Resources(), patch.vertexBuffer)) {
                return false;
            }
            // 形状の持ち主 (CPU 側の形状) が前回と同じオブジェクトかを、並び順に確かめる。
            sameOwners = sameOwners && ownerCount < m_owners.size()
                && m_owners[ownerCount].get() == patch.occlusion.get();
            ++ownerCount;
            if (!AppendPatchKey(key, visibility, input, patch)) {
                return false;
            }
        }
    }
    return true;
}

void TerrainHeightFieldProof::PrepareRebuild(const ViewVisibility& visibility, size_t ownerCount)
{
    // 鍵が一致しなかったときだけ、新しい形状を保持し、成功でも失敗でも結果を覚える。比較している間、古い持ち主を保持して、アドレスの再利用による誤判定を防ぐ。
    if (m_key.empty() || m_key[0] != m_currentKey[0] || m_key[1] != m_currentKey[1]) {
        m_seamLayout.clear();
        m_nodes.clear();
    }
    m_key = m_currentKey;
    m_owners.clear();
    m_owners.reserve(ownerCount);
    m_topology.resize(ownerCount);
    for (const auto& input : visibility.core.PassInputs().renderInputs->View().terrains) {
        if (!IsTerrainInView(input, visibility.core.CullingMask())) {
            continue;
        }
        for (const auto& patch : input.patches) {
            m_owners.push_back(patch.occlusion);
        }
    }
    // 今回の証明結果の置き場を空にする (成功するまで m_valid は偽)。
    m_valid = false;
    m_currentVolumes.clear();
    m_currentLayout.clear();
    m_currentLayout.reserve(ownerCount);
    m_worldHeights.clear();
    m_worldHeights.reserve(ownerCount);
}

bool TerrainHeightFieldProof::BeginInput(const RenderTerrainInput& input, ProofState& state, InputScan& scan)
{
    // 地形 1 枚ぶんの前提を確かめ、パッチを順に調べるための走査状態 (scan) を作る。
    // 確かめるのは、ワールド行列が平行移動だけ、セルの大きさが共通の 2 のべき乗、位置が格子に揃っていること。
    if (input.patches.empty() || !IsTranslationOnly(input)) {
        return false;
    }
    const auto& world = input.constants.worldMatrix;
    const auto& base = input.patches.front().gpuPatch;
    if (base.terrainColumns < 2 || base.terrainRows < 2) {
        return false;
    }
    // frexp の仮数部が 0.5 ちょうどなら、セルの大きさは 2 のべき乗 (丸め誤差なく格子へ割り付けられる)。
    int exponent = 0;
    if (std::frexp(base.cellSize,&exponent) != 0.5f || (state.commonCell && state.commonCell != base.cellSize)) {
        return false;
    }
    state.commonCell = base.cellSize;
    double rootX = 0;
    double rootZ = 0;
    if (!ComputeTerrainRoot(input, base, state.commonCell, rootX, rootZ)) {
        return false;
    }
    scan = {};
    scan.base = &base;
    scan.worldX = world.m[0][3];
    scan.worldY = world.m[1][3];
    scan.worldZ = world.m[2][3];
    scan.rootX = rootX;
    scan.rootZ = rootZ;
    scan.tile = TerrainVolume{{scan.worldX,0,scan.worldZ},
        {scan.worldX + float(base.terrainColumns - 1) * state.commonCell,0,scan.worldZ + float(base.terrainRows - 1) * state.commonCell}};
    state.area += double(scan.tile.high.x - scan.tile.low.x) * (scan.tile.high.z - scan.tile.low.z);
    scan.lodCount = input.LODCount();
    scan.largestStep = static_cast<uint32_t>(TERRAIN_LOD_STEPS[scan.lodCount - 1]);
    return true;
}

bool TerrainHeightFieldProof::CheckPatchGrid(const RenderTerrainPatch& patch, const InputScan& scan, float commonCell)
{
    const auto& g = patch.gpuPatch;
    const auto& base = *scan.base;
    // 粗い LOD でも境界が隣のパッチと揃うよう、同じ地形格子を順に覆うことを確認する。
    if (g.columns < 2 || g.rows < 2) {
        return false;
    }
    // 粗い LOD でもパッチの境界が揃うよう、パッチの原点が最も粗い LOD の間隔の倍数で、順に並んでいることを確かめる。
    const bool alignedOrigin = g.originX == scan.nextX && g.originZ == scan.nextZ
        && g.originX % scan.largestStep == 0 && g.originZ % scan.largestStep == 0;
    if (!alignedOrigin) {
        return false;
    }
    const bool sameTerrainGrid = g.terrainColumns == base.terrainColumns
        && g.terrainRows == base.terrainRows && g.cellSize == commonCell;
    if (!sameTerrainGrid) {
        return false;
    }

    // 最も細かい LOD が全面を覆い、CPU 側の頂点の高さとインデックスが一致している場合だけ、つながっていると証明する。
    const bool completeFinestGrid = patch.indexCountLOD[0] == (g.columns - 1) * (g.rows - 1) * 6u
        && patch.occlusion->indices[0].size() == patch.indexCountLOD[0]
        && patch.occlusion->heights.size() == size_t(g.columns) * g.rows;
    if (!completeFinestGrid) {
        return false;
    }
    for (size_t lod = 0; lod < scan.lodCount; ++lod) {
        if (patch.occlusion->indices[lod].size() != patch.indexCountLOD[lod]) {
            return false;
        }
    }
    return true;
}

bool TerrainHeightFieldProof::AdvanceCursor(const TerrainGpuPatch& g, InputScan& scan)
{
    // パッチを左から右、上から下の順に並べる。各行のパッチは同じ高さ (rowHeight) であること、最後が地形の端に届くことを確かめる。
    if (!scan.nextX) {
        scan.rowHeight = g.rows - 1;
    }
    if (scan.rowHeight != g.rows - 1) {
        return false;
    }
    scan.nextX += g.columns - 1;
    if (scan.nextX == scan.base->terrainColumns - 1) {
        scan.nextX = 0;
        scan.nextZ += scan.rowHeight;
    }
    return scan.nextX < scan.base->terrainColumns && scan.nextZ < scan.base->terrainRows;
}

bool TerrainHeightFieldProof::RecordPatch(const RenderTerrainPatch& patch, const InputScan& scan,
                                          const ProofState& state, const TerrainPatchTopologyProof& topology)
{
    const auto& g = patch.gpuPatch;
    const float minimum = patch.aabbMin.y + scan.worldY, maximum = patch.aabbMax.y + scan.worldY;
    if (!std::isfinite(minimum) || !std::isfinite(maximum)) {
        return false;
    }
    // 最初のパッチで全体の箱を初期化し、以降は Y の範囲を広げていく。
    if (state.tiles.empty() && m_currentVolumes.empty()) {
        m_low = scan.tile.low;
        m_high = scan.tile.high;
        m_low.y = minimum;
        m_high.y = maximum;
    }
    m_low.y = std::min(m_low.y,minimum);
    m_high.y = std::max(m_high.y,maximum);
    // 共有する点は、整数の XZ 格子の位置で対応付ける。外周の最低・最高の高さが有限なら、ワールドの高さもすべて有限だと証明できる。
    if (!std::isfinite(topology.borderMin + scan.worldY)
        || !std::isfinite(topology.borderMax + scan.worldY)) {
        return false;
    }
    m_currentLayout.push_back({static_cast<int32_t>(int64_t(scan.rootX) + g.originX),
        static_cast<int32_t>(int64_t(scan.rootZ) + g.originZ), g.columns, g.rows});
    m_worldHeights.push_back(scan.worldY);
    // パッチが持つ列 (高さの柱) を、箱として記録する。箱の上面は、列内で最も低い高さから 0.01 [m] 下げた位置にする。
    for (const auto& column : patch.occlusion->columns) {
        const auto& r = column.rectangle;
        if (!std::isfinite(column.minimumHeight)) {
            return false;
        }
        const TerrainVolume bounds{{r.x + scan.worldX,0,r.y + scan.worldZ},
            {r.z + scan.worldX,column.minimumHeight + scan.worldY - 0.01f,r.w + scan.worldZ}};
        m_currentVolumes.push_back({bounds, static_cast<uint32_t>(m_currentVolumes.size())});
    }
    return true;
}

bool TerrainHeightFieldProof::ProvePatch(const RenderTerrainPatch& patch, InputScan& scan, ProofState& state)
{
    if (!CheckPatchGrid(patch, scan, state.commonCell)) {
        return false;
    }
    auto& topology = m_topology[state.patchIndex++];
    if (!ProveTerrainPatchTopology(patch, scan.lodCount, topology)) {
        return false;
    }
    if (!AdvanceCursor(patch.gpuPatch, scan)) {
        return false;
    }
    return RecordPatch(patch, scan, state, topology);
}

bool TerrainHeightFieldProof::ProveHeightField(const ViewVisibility& visibility)
{
    // ここからは、地形全体が 1 枚の連続した高さの場になっているかの検証。地形ごとに前提を確かめ、パッチが隙間なく順に並んでいることを確かめる。
    ProofState state;
    for (const auto& input : visibility.core.PassInputs().renderInputs->View().terrains) {
        if (!IsTerrainInView(input, visibility.core.CullingMask())) {
            continue;
        }
        InputScan scan;
        if (!BeginInput(input, state, scan)) {
            return false;
        }
        for (const auto& patch : input.patches) {
            if (!ProvePatch(patch, scan, state)) {
                return false;
            }
        }
        if (scan.nextX || scan.nextZ + 1 != scan.base->terrainRows) {
            return false;
        }
        state.tiles.push_back(scan.tile);
        m_low.x = std::min(m_low.x,scan.tile.low.x);
        m_low.z = std::min(m_low.z,scan.tile.low.z);
        m_high.x = std::max(m_high.x,scan.tile.high.x);
        m_high.z = std::max(m_high.z,scan.tile.high.z);
    }
    // 地形全体の XZ の範囲が、地形の面積の合計と一致する (隙間も重なりも無い) ことを確かめる。
    return !state.tiles.empty() && state.area == double(m_high.x - m_low.x) * (m_high.z - m_low.z)
        && TerrainTilesDisjoint(state.tiles);
}

bool TerrainHeightFieldProof::UpdateVolumeTree()
{
    // 継ぎ目の検証を済ませた後で、木構造を更新 (高さだけの変化なら組み替えずに更新) または作り直す。
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainVolumeTree");
    if (TryRefitVolumeTree()) {
        m_valid = true;
        return true;
    }
    if (m_currentVolumes.empty() || m_currentVolumes.size() > UINT32_MAX / 2) {
        return false;
    }
    RebuildVolumeTree();
    m_valid = true;
    return true;
}

bool TerrainHeightFieldProof::Build(const ViewVisibility& visibility)
{
    // 現在のビューの地形から、列の木構造と、「この地形は連続した高さの場として使える」という証明を作る。使えるなら真を返す。
    // 入力 (地形の形状・行列・LOD・バッファ) から鍵を作り、前回と同じなら前回の結果をそのまま返す。違うときだけ作り直す。
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainProof");
    size_t ownerCount = 0;
    bool sameOwners = true;
    if (!BuildKey(visibility, ownerCount, sameOwners)) {
        return false;
    }
    // 地形が無いビューが、同じフレームの別のビューの証明を消さないよう、地形が無いときは何も変えずに終わる。
    if (ownerCount == 0) {
        return false;
    }
    // 鍵も形状の持ち主も前回と同じなら、前回の証明結果 (成否) をそのまま返す。
    if (sameOwners && ownerCount == m_owners.size() && m_currentKey == m_key) {
        return m_valid;
    }
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainProofBuild");
    PrepareRebuild(visibility, ownerCount);
    if (!ProveHeightField(visibility) || !ValidateSeams()) {
        return false;
    }
    return UpdateVolumeTree();
}

} // namespace fbzz::renderer
