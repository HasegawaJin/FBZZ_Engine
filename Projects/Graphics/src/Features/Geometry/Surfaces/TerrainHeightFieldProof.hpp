/// @file    TerrainHeightFieldProof.hpp
/// @brief   地形の全パッチが連続した 1 枚の高さ場であることの証明と、遮蔽に使える列の木。ビュー間で再利用する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderTerrainInput.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
#include "TerrainOcclusionProofMath.hpp"

namespace fbzz::renderer {


/// @brief 遮蔽列の木の節。葉 (count が 0 でない) は volumes の連続範囲を持ち、内部の節は 2 つの子を持つ。
struct TerrainVolumeNode {
    TerrainVolume bounds; ///< 配下の列を包む箱。
    uint32_t first = 0; ///< 葉が持つ列の、volumes 内の先頭添字。
    uint32_t count = 0; ///< 葉が持つ列の数。内部の節では 0。
    uint32_t left = 0; ///< 内部の節の左の子の、nodes 内の添字。
    uint32_t right = 0; ///< 内部の節の右の子の、nodes 内の添字。
    float lowestRoof = 0; ///< 配下の全列に共通して使える上面のワールド Y 座標 [m]。
    bool fillsFootprint = false; ///< 配下の列が節の XZ 矩形を隙間なく覆う場合だけ真。
};

/// @brief 遮蔽に使う 1 本の列。木の構築で並べ替えるため、元の並びの添字を持つ。
struct TerrainColumnVolume {
    TerrainVolume bounds; ///< 列の箱 (上面は列内の最低の高さ)。
    uint32_t sourceIndex = 0; ///< 並べ替え前の currentVolumes での添字。
};

/// @brief 1 パッチの索引と高さが、全 LOD で格子を一重に覆うことの証明結果。
struct TerrainPatchTopologyProof {
    std::shared_ptr<const TerrainOcclusionGeometry> owner; ///< 証明した CPU 形状。同じ形状なら証明を再利用する。
    std::array<ResourceHandle<BufferTag>, TERRAIN_LOD_STEPS.size()> indexBuffers{}; ///< 証明時の LOD ごとの索引バッファ。
    uint32_t columns = 0; ///< 証明時のパッチの X 方向サンプル数。
    uint32_t rows = 0; ///< 証明時のパッチの Z 方向サンプル数。
    size_t lodCount = 0; ///< 証明した LOD の数。
    float borderMin = 0; ///< パッチ外周の高さの最小値 (ローカル Y)。
    float borderMax = 0; ///< パッチ外周の高さの最大値 (ローカル Y)。
};

/// @brief 共有の整数格子上でのパッチの位置と大きさ。
struct TerrainPatchGridLocation {
    int32_t x = 0; ///< 格子上のパッチの X 添字。
    int32_t z = 0; ///< 格子上のパッチの Z 添字。
    uint32_t columns = 0; ///< パッチの X 方向サンプル数。
    uint32_t rows = 0; ///< パッチの Z 方向サンプル数。
    /// @brief 全項目が等しいかを比較する。
    bool operator==(const TerrainPatchGridLocation&) const = default;
};

/// @brief 隣のパッチと共有する外周頂点 1 組。
struct TerrainSeamNeighbor {
    size_t patch = 0; ///< 隣のパッチの添字。
    uint32_t vertex = 0; ///< 自分のパッチ内の頂点添字。
    uint32_t neighborVertex = 0; ///< 隣のパッチ内の、同じ位置の頂点添字。
};

/// @brief 1 パッチの継ぎ目の検査状態。
struct TerrainSeamPatch {
    std::vector<TerrainSeamNeighbor> neighbors; ///< このパッチと外周頂点を共有する隣の頂点組。
    std::shared_ptr<const TerrainOcclusionGeometry> validatedOwner; ///< 継ぎ目の高さが一致すると確かめた形状。
    uint32_t validatedWorldY = 0; ///< 確かめたときのワールド Y 平行移動のビット表現。
    bool changed = true; ///< 今回の構築で再検査が必要か。
};

/// @brief 地形のパッチ群が、穴・段差・T 字接続のない連続した高さ場であることを証明し、遮蔽列の木を持つ。
/// @note 証明はフィルター済みの地形入力と全 LOD の形状で決まり、ビューだけで変わる選択では作り直さない。
/// @note 描画スレッドが thread_local で 1 つ持ち、Build の鍵が変わらない限り前回の結果を再利用する。
class TerrainHeightFieldProof {
public:
    /// @brief ctx の地形について証明を作る (鍵が前回と同じなら再利用する)。
    /// @param[in,out] visibility 描画の文脈。renderInputs の地形と cullingMask、カメラの LOD 選択を使う。
    /// @return 証明できて木が使える場合だけ true。false のときは Low / High / Nodes / Volumes を使わない。
    [[nodiscard]] bool Build(const ViewVisibility& visibility);

    /// @brief 高さ場全体を包む箱の最小点 (ワールド)。
    [[nodiscard]] const math::Vector3& Low() const { return m_low; }
    /// @brief 高さ場全体を包む箱の最大点 (ワールド)。
    [[nodiscard]] const math::Vector3& High() const { return m_high; }
    /// @brief 遮蔽列の木の節。親は両方の子より前に並び、添字 0 が根。
    [[nodiscard]] const std::vector<TerrainVolumeNode>& Nodes() const { return m_nodes; }
    /// @brief 木の葉が参照する遮蔽列。
    [[nodiscard]] const std::vector<TerrainColumnVolume>& Volumes() const { return m_volumes; }

private:
    /// @brief 証明の途中経過 (地形をまたいで引き継ぐ値)。
    struct ProofState {
        float commonCell = 0; ///< 全地形で共通のセルの大きさ [m]。0 は未確定。
        double area = 0; ///< これまでの地形の XZ 面積の合計 [m^2]。
        size_t patchIndex = 0; ///< 次に証明するパッチの通し番号 (m_topology の添字)。
        std::vector<TerrainVolume> tiles; ///< 証明済みの地形ごとの XZ 矩形。
    };

    /// @brief 地形 1 枚の走査状態 (パッチを順に調べる間だけ使う)。
    struct InputScan {
        const TerrainGpuPatch* base = nullptr; ///< 先頭パッチの格子情報 (地形全体の大きさの出どころ)。
        float worldX = 0; ///< ワールド行列の X 平行移動 [m]。
        float worldY = 0; ///< ワールド行列の Y 平行移動 [m]。
        float worldZ = 0; ///< ワールド行列の Z 平行移動 [m]。
        double rootX = 0; ///< 地形原点のセル単位の X 格子位置。
        double rootZ = 0; ///< 地形原点のセル単位の Z 格子位置。
        TerrainVolume tile{}; ///< この地形の XZ 矩形 (Y は 0)。
        size_t lodCount = 0; ///< この地形の LOD 数。
        uint32_t largestStep = 1; ///< 最も粗い LOD のセル間隔。パッチ原点はこの倍数。
        uint32_t nextX = 0; ///< 次のパッチが始まるべき X 添字。
        uint32_t nextZ = 0; ///< 次のパッチが始まるべき Z 添字。
        uint32_t rowHeight = 0; ///< 現在の行のパッチの高さ (セル数)。
    };

    /// @brief 入力から鍵を作り m_currentKey に入れる。
    /// @param[in,out] ownerCount 数えたパッチ数を足す。
    /// @param[in,out] sameOwners 形状の持ち主が前回と一致する間だけ真を保つ。
    bool BuildKey(const ViewVisibility& visibility, size_t& ownerCount, bool& sameOwners);
    /// @brief 鍵が変わったときに、保持物と今回の結果の置き場を作り直す。
    void PrepareRebuild(const ViewVisibility& visibility, size_t ownerCount);
    /// @brief 地形全体が連続した 1 枚の高さ場かを検証し、列と箱を m_current* に集める。
    bool ProveHeightField(const ViewVisibility& visibility);
    /// @brief 地形 1 枚の前提を確かめ、走査状態を作る。
    static bool BeginInput(const RenderTerrainInput& input, ProofState& state, InputScan& scan);
    /// @brief パッチ 1 つを検証し、結果を記録する。
    bool ProvePatch(const RenderTerrainPatch& patch, InputScan& scan, ProofState& state);
    /// @brief パッチの格子が走査位置・共通セル・全 LOD の索引数と矛盾しないかを確かめる。
    static bool CheckPatchGrid(const RenderTerrainPatch& patch, const InputScan& scan, float commonCell);
    /// @brief 走査位置を次のパッチへ進める。並びが崩れたら false。
    static bool AdvanceCursor(const TerrainGpuPatch& g, InputScan& scan);
    /// @brief 証明済みのパッチの箱・配置・列を m_current* と m_low / m_high へ記録する。
    bool RecordPatch(const RenderTerrainPatch& patch, const InputScan& scan, const ProofState& state, const TerrainPatchTopologyProof& topology);
    /// @brief 継ぎ目検証の後で木を更新または作り直し、m_valid を決める。
    bool UpdateVolumeTree();

    /// @brief 継ぎ目を共有するパッチどうしの外周の高さが一致することを確かめる。
    bool ValidateSeams();
    /// @brief XZ が同じで高さだけ変わった場合に、木の構造を保ったまま Y の範囲を更新する。
    /// @return 更新できたなら true。XZ が変わった場合は false で、木を作り直す。
    bool TryRefitVolumeTree();
    /// @brief m_currentVolumes から遮蔽列の木を最初から作る。
    void RebuildVolumeTree();

    std::vector<uint64_t> m_key; ///< 前回の証明を作った入力の鍵。
    std::vector<uint64_t> m_currentKey; ///< 今回の入力から作った鍵。m_key と比べて再利用を決める。
    std::vector<std::shared_ptr<const TerrainOcclusionGeometry>> m_owners; ///< 証明が参照するパッチ形状。比較中にアドレスが再利用されないよう保持する。
    std::vector<TerrainPatchTopologyProof> m_topology; ///< パッチごとの形状の証明結果。
    std::vector<TerrainPatchGridLocation> m_seamLayout; ///< 継ぎ目の対応表を作ったときのパッチ配置。
    std::vector<TerrainPatchGridLocation> m_currentLayout; ///< 今回の入力のパッチ配置。
    std::vector<float> m_worldHeights; ///< パッチごとのワールド Y 平行移動。
    std::vector<TerrainSeamPatch> m_seamPatches; ///< パッチごとの継ぎ目の検査状態。
    std::vector<TerrainColumnVolume> m_volumes; ///< 木の葉が参照する遮蔽列。木の構築で並べ替える。
    std::vector<TerrainColumnVolume> m_currentVolumes; ///< 今回の入力から作った遮蔽列。元の並びのまま。
    std::vector<TerrainVolumeNode> m_nodes; ///< 遮蔽列の木。
    math::Vector3 m_low{}; ///< 高さ場全体を包む箱の最小点 (ワールド)。
    math::Vector3 m_high{}; ///< 高さ場全体を包む箱の最大点 (ワールド)。
    bool m_valid = false; ///< 前回の Build の結果。鍵が同じなら返す。
};

} // namespace fbzz::renderer
