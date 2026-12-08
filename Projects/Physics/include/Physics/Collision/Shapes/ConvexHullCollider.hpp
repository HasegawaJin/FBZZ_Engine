/// @file    ConvexHullCollider.hpp
/// @brief   点群から構築した凸包コライダー (GJK / EPA 使用)。
/// @author  Hasegawa Jin
/// @date    2026-05-24
#pragma once
#include <Physics/Api.hpp>
#include <array>
#include <cstdint>
#include <vector>
#include <Physics/Collision/Shapes/Collider.hpp>
#include <Physics/Collision/NarrowPhase/GJK.hpp>

namespace fbzz::physics
{

    /// @note 任意点群を凸形状として扱うためのコライダー。詳細判定は GJK/EPA に委譲する。
    class ConvexHullCollider : public Collider
    {
    public:
        /// @brief 点群から Quickhull で凸包を構築する (最大頂点数 MAX_HULL_VERTS)。
        /// @note 上限を設けることでサポート点探索の線形コストを抑える。
        FBZZ_PHYSICS_API explicit ConvexHullCollider(std::vector<math::Vector3> points);

        AABB         GetAABB() const override { return m_worldAABB; }
        ColliderType GetType() const override { return ColliderType::CONVEX_HULL; }
        /// @brief 現在のスケールのまま、ワールド位置と姿勢で頂点を変換し直す。
        /// @param[in] worldPosition 剛体のワールド位置 [m]。
        /// @param[in] worldRotation 剛体のワールド姿勢。
        FBZZ_PHYSICS_API void Update(const math::Vector3& worldPosition,
                    const math::Quaternion& worldRotation) override;
        /// @brief 軸別スケールを含めて頂点を変換し直す。
        /// @param[in] worldPosition 剛体のワールド位置 [m]。
        /// @param[in] worldRotation 剛体のワールド姿勢。
        /// @param[in] worldScale 局所頂点へ掛ける軸別スケール。
        FBZZ_PHYSICS_API void UpdateWithScale(const math::Vector3& worldPosition,
                             const math::Quaternion& worldRotation,
                             const math::Vector3& worldScale);

        /// @brief 方向 dir に最も遠いワールド空間の頂点を返す (GJK のサポート関数)。
        /// @note GJK サポート関数: 方向 dir で最遠のワールド空間頂点を返す
        /// @param[in] dir ワールド空間の探索方向。
        FBZZ_PHYSICS_API math::Vector3 SupportPoint(const math::Vector3& dir) const;
        const std::vector<math::Vector3>& GetWorldVertices() const { return m_worldVerts; }
        const std::vector<std::array<uint32_t, 3>>& GetFaces() const { return m_faces; }

        /// @brief PhysicsSolver から SupportFn として渡すための static ラッパー
        FBZZ_PHYSICS_API static math::Vector3 SupportFnImpl(const void* shape, const math::Vector3& dir);

        static constexpr int MAX_HULL_VERTS = 64; ///< @note Sandbox 検証用の凸形状を安定して処理する上限

    private:
        std::vector<math::Vector3> m_localVerts;  ///< @note ローカル空間の凸包頂点
        std::vector<math::Vector3> m_worldVerts;  ///< @note Update で変換済み
        std::vector<std::array<uint32_t, 3>> m_faces; ///< 凸包を構成する局所面の頂点添字と法線。

        math::Vector3    m_worldCenter; ///< ワールド空間に変換済みのコライダーの中心 [m]。
        math::Quaternion m_worldRot; ///< 凸包の局所頂点をワールドへ回す回転。
        math::Vector3    m_worldScale = { 1.0f, 1.0f, 1.0f }; ///< 凸包の局所頂点へ掛ける軸別スケール。
        AABB             m_worldAABB; ///< 更新済み凸包のワールド境界 [m]。

        /// @brief Quickhull で凸包を計算し m_localVerts に格納する
        FBZZ_PHYSICS_API void BuildHull(std::vector<math::Vector3> points);

        /// @brief 局所頂点をスケール、回転、平行移動の順に変換して m_worldVerts と境界を更新する。
        /// @param[in] worldPosition ワールド位置 [m]。
        /// @param[in] worldRotation ワールド姿勢。
        /// @param[in] worldScale 軸別スケール。
        FBZZ_PHYSICS_API void UpdateWorldVerts(const math::Vector3& worldPosition,
                              const math::Quaternion& worldRotation,
                              const math::Vector3& worldScale);
    };

} // namespace fbzz::physics
