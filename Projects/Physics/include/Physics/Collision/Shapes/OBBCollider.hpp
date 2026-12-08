/// @file    OBBCollider.hpp
/// @brief   Oriented bounding box collider.
/// @author  Hasegawa Jin
/// @date    2026-05-25
#pragma once
#include <Physics/Api.hpp>
#include <array>
#include <Physics/Collision/Shapes/Collider.hpp>

namespace fbzz::physics
{
    class OBBCollider : public Collider
    {
    public:
        /// @param[in] halfExtents ローカル各軸の半幅 [m]。
        FBZZ_PHYSICS_API explicit OBBCollider(const math::Vector3& halfExtents);

        FBZZ_PHYSICS_API AABB         GetAABB() const override;
        ColliderType GetType() const override { return ColliderType::OBB; }
        /// @brief 剛体の Transform から世界姿勢を取り込む。中心と正規化した姿勢を更新する。
        /// @param[in] worldPos 剛体のワールド位置 [m]。
        /// @param[in] worldRot 剛体のワールド姿勢。
        FBZZ_PHYSICS_API void Update(const math::Vector3& worldPos,
                    const math::Quaternion& worldRot) override;
        /// @brief 8 * hx * hy * hz。回転しても体積は変わらないため AABB 版と同じ式。
        [[nodiscard]] FBZZ_PHYSICS_API float ComputeVolume() const override;

        math::Vector3 GetCenter() const { return m_worldCenter; }
        math::Quaternion GetRotation() const { return m_worldRot; }
        /// @brief 箱のローカル軸をワールドへ回した単位ベクトルを返す。
        /// @param[in] index 0 = X (RIGHT)、1 = Y (UP)、それ以外 = Z (FORWARD)。
        FBZZ_PHYSICS_API math::Vector3 GetAxis(int index) const;
        /// @brief 8 頂点のワールド座標を返す。
        FBZZ_PHYSICS_API std::array<math::Vector3, 8> GetCorners() const;
        /// @brief GJK のサポート関数。方向 dir に最も遠い頂点を返す。
        /// @param[in] dir ワールド空間の探索方向。
        FBZZ_PHYSICS_API math::Vector3 SupportPoint(const math::Vector3& dir) const;

        math::Vector3 m_halfExtents; ///< 箱のローカル X、Y、Z 軸それぞれの半幅 [m]。

    private:
        math::Vector3 m_worldCenter; ///< ワールド空間に変換済みのコライダーの中心 [m]。
        math::Quaternion m_worldRot; ///< 箱の 3 本のローカル軸をワールドへ回す姿勢。
    };

} // namespace fbzz::physics
