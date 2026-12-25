/// @file    TriangleMeshCollider.hpp
/// @brief   任意メッシュの静的コライダー (BVH 加速)。
/// @author  Hasegawa Jin
/// @date    2026-05-24

/// @note Physics は Engine に依存しないため、Mesh の代わりに生データを受け取る。
#pragma once
#include <Physics/Api.hpp>
#include <vector>
#include <cstdint>
#include <Physics/Collision/Shapes/Collider.hpp>
#include <Physics/Collision/BroadPhase/BVHNode.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::physics
{

    /// @brief 輪郭を表す稜線 1 本。BVH の三角形の角から次の角へ伸びる辺を指す。
    struct MeshOutlineEdge
    {
        uint32_t triangle = 0; ///< BVHTree::triangles の添字。
        uint32_t corner = 0; ///< 辺の始点になる角の番号 (0〜2)。終点は次の角。
    };

    /// @brief 静的な任意メッシュ用コライダー。動的メッシュは BVH 再構築コストが高いため想定外。
    class TriangleMeshCollider : public Collider
    {
    public:
        /// @brief 頂点位置リストとインデックスリスト (三角形ごとに 3 つ) から BVH を構築する。
        /// @param[in] positions ローカル空間の頂点位置。
        /// @param[in] indices   三角形インデックス。3 の倍数でない端数は捨てる。
        FBZZ_PHYSICS_API TriangleMeshCollider(const std::vector<math::Vector3>& positions,
                             const std::vector<uint32_t>&      indices);

        AABB         GetAABB() const override { return m_worldAABB; }
        ColliderType GetType() const override { return ColliderType::TRIANGLE_MESH; }

        /// @brief Static 前提: 初期化後は位置・回転が変わらないことを想定。
        /// @note 動的オブジェクトへの適用は将来拡張 (UpdateWithScale 等)。
        FBZZ_PHYSICS_API void Update(const math::Vector3& worldPosition,
                    const math::Quaternion& worldRotation) override;

        /// @brief スケールを含むワールド変換で再構築する (Static 初期化時に明示的に呼ぶ)。
        /// @note Transform が変わっていなければ内部で再構築をスキップする。
        /// @param[in] worldPosition ワールド位置 [m]。
        /// @param[in] worldRotation ワールド姿勢。
        /// @param[in] worldScale 軸別スケール。
        FBZZ_PHYSICS_API void UpdateWithScale(const math::Vector3&    worldPosition,
                             const math::Quaternion& worldRotation,
                             const math::Vector3&    worldScale);

        const BVHTree& GetBVH() const { return m_bvh; }

        /// @brief 形の輪郭になる稜線を求めておく。可視化のためのデータで、衝突の判定には使わない。
        /// @note 三角形の数に比例する計算と確保を伴う。BVH を組み直すまで結果を使い回す。
        FBZZ_PHYSICS_API void PrepareOutlineEdges();
        /// @return 輪郭の稜線。目立つ順に並ぶ。PrepareOutlineEdges を呼ぶまでは空。
        const std::vector<MeshOutlineEdge>& GetOutlineEdges() const { return m_outlineEdges; }

        /// @brief 形の版。形か姿勢が変わるたびに進む。可視化が、前に作った線をまだ使えるか調べるために読む。
        [[nodiscard]] uint64_t GetShapeRevision() const { return m_shapeRevision; }

    private:
        std::vector<math::Vector3> m_localPositions; ///< @note ローカル空間頂点 (スケール前)
        std::vector<uint32_t>      m_indices; ///< 局所頂点を 3 個ずつ参照する三角形の添字。

        BVHTree       m_bvh; ///< 三角形を問い合わせるワールド空間の BVH。
        std::vector<MeshOutlineEdge> m_outlineEdges; ///< 可視化に使う輪郭の稜線。m_bvh の三角形を指す。
        bool          m_outlinePrepared = false; ///< 今の m_bvh から m_outlineEdges を求め済みか。輪郭が 0 本の形もあるため別に持つ。
        uint64_t      m_shapeRevision = 0; ///< 三角形か輪郭を作り直すたびに進める番号。
        AABB          m_worldAABB; ///< 更新済み三角形メッシュ全体のワールド境界 [m]。

        math::Vector3    m_lastPos; ///< BVH に最後に反映したワールド位置 [m]。
        math::Quaternion m_lastRot; ///< BVH に最後に反映したワールド姿勢。
        math::Vector3    m_lastScale = {1.0f, 1.0f, 1.0f}; ///< BVH に最後に反映した軸別スケール。

        /// @brief 局所頂点を変換して BVH を一から構築し直す。
        /// @param[in] worldPosition ワールド位置 [m]。
        /// @param[in] worldRotation ワールド姿勢。
        /// @param[in] worldScale 軸別スケール。
        FBZZ_PHYSICS_API void RebuildBVH(const math::Vector3&    worldPosition,
                        const math::Quaternion& worldRotation,
                        const math::Vector3&    worldScale);

        /// @brief 木の構造はそのままに、現在のスケールと与えられた姿勢で三角形を置き直す。
        /// @pre スケールが変わっていないこと (= 剛体変換であること)。
        FBZZ_PHYSICS_API void RefitTransform(const math::Vector3& pos, const math::Quaternion& rot);
    };

} // namespace fbzz::physics
