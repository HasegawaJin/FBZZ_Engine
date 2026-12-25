/// @file    ClusterSimplifier.hpp
/// @brief   クラスター 1 つぶんの三角形を、外側の境界を保ったまま、およそ半分に減らす。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#pragma once
#include <Graphics/RHI/Geometry/Mesh.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace fbzz::renderer::cluster_detail {

/// 1 つのクラスターにまとめてから簡略化する三角形の上限。
constexpr size_t CLUSTER_MAX_PARENT_TRIANGLES = 768;

/// クラスターの中だけで通じる頂点番号 (局所番号) で表した三角形。
using LocalTriangle = std::array<uint16_t, 3>;
static_assert(CLUSTER_MAX_PARENT_TRIANGLES * 3 <= UINT16_MAX);

/// @brief クラスター 1 つぶんの形状。
struct ClusterMesh {
    std::vector<uint32_t> vertices;  ///< 局所番号から元の頂点番号を引く表。重複のない昇順。
    std::vector<LocalTriangle> triangles;  ///< 局所番号の三角形。
};

/// @brief 簡略化が読む、メッシュ全体で共通の入力。
struct ClusterSource {
    std::span<const math::Vector3> positions;  ///< 頂点の位置。
    std::span<const uint8_t> fixedVertices;  ///< 0 でなければ動かせない頂点 (継ぎ目など)。
    std::span<const uint32_t> skinGroups;  ///< 骨の影響が同じ頂点の組の番号。空なら骨を考えない。
    bool preserveXZ = false;  ///< 面の上下の向きを保つか (水面用)。
};

/// @brief クラスターを簡略化する。作業用の配列を持つので、スレッドごとに別の実体を使う。
class ClusterSimplifier {
public:
    explicit ClusterSimplifier(const ClusterSource& source) : m_source(source) {}

    /// @brief 三角形の数がおよそ半分になるまで、短い辺から順に縮める。
    /// @param[in,out] cluster 簡略化するクラスター。1 つも縮められなければ変えない。
    /// @return 位置の誤差の上限。1 つも縮められなければ 0。
    [[nodiscard]] float Simplify(ClusterMesh& cluster);

private:
    /// @brief 頂点から見た、三角形 1 枚ぶんの隅。
    struct Corner {
        uint16_t face;  ///< 三角形の番号。
        uint16_t next;  ///< 三角形の中で、この頂点の次にある頂点。
        uint16_t previous;  ///< 三角形の中で、この頂点の前にある頂点。
    };

    /// @brief 三角形の法線と、その長さの 2 乗。
    struct FaceNormal {
        math::Vector3 normal;  ///< 正規化していない法線。
        float lengthSquared;  ///< normal の長さの 2 乗。
    };

    void LoadVertices(std::span<const uint32_t> vertices);
    [[nodiscard]] float CollapseRound(size_t target);
    void MeasureFaces();
    void GatherCorners();
    void LockIrregularVertices();
    [[nodiscard]] bool HasClosedRing(uint16_t vertex);
    void GatherCandidates();
    [[nodiscard]] bool SharesTwoNeighbors(uint16_t first, uint16_t second);
    [[nodiscard]] bool CanCollapse(uint16_t from, uint16_t to) const;
    void ReserveNeighborhood(uint16_t vertex);
    void ApplyRemap();
    void StoreResult(ClusterMesh& cluster);

    /// @brief この頂点を使う三角形の隅の一覧。
    [[nodiscard]] std::span<const Corner> CornersOf(uint16_t vertex) const
    {
        return {m_corners.data() + m_cornerBegin[vertex], m_corners.data() + m_cornerBegin[vertex + 1u]};
    }

    ClusterSource m_source;  ///< メッシュ全体で共通の入力。
    std::vector<math::Vector3> m_positions;  ///< 局所番号ごとの位置。
    std::vector<uint8_t> m_fixed;  ///< 局所番号ごとの、最初から動かせない頂点の印。
    std::vector<uint32_t> m_skinGroups;  ///< 局所番号ごとの骨の組。骨を考えないなら空。
    std::vector<LocalTriangle> m_triangles;  ///< 作業中の三角形。
    std::vector<FaceNormal> m_normals;  ///< 三角形ごとの法線。
    std::vector<uint32_t> m_cornerBegin;  ///< 頂点ごとの、m_corners の開始位置。最後に全体の個数を置く。
    std::vector<Corner> m_corners;  ///< 頂点ごとにまとめた隅。頂点の中では三角形の番号順。
    std::vector<uint8_t> m_locked;  ///< このラウンドで動かせない頂点の印。
    std::vector<uint8_t> m_reserved;  ///< このラウンドで、もう縮めた辺の周りにある頂点の印。
    std::vector<uint32_t> m_marks;  ///< 頂点ごとの目印。m_mark と同じ値なら印が付いている。
    std::vector<uint16_t> m_ring;  ///< 周りの頂点を 1 周するときの、次の頂点。
    std::vector<uint64_t> m_candidates;  ///< 縮める候補の辺。上位に長さ、下位に 2 頂点を詰め、小さい順に試す。
    std::vector<uint16_t> m_remap;  ///< 頂点ごとの、まとめた先の頂点。
    std::array<uint16_t, 2> m_shared{};  ///< 今の辺の両端に共通する 2 つの頂点。
    uint32_t m_mark = 0;  ///< m_marks の現在の値。
};

} // namespace fbzz::renderer::cluster_detail
