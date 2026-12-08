/// @file    CapsuleCollider.hpp
/// @brief   Y 軸向きカプセルコライダー。
/// @author  Hasegawa Jin
/// @date    2026-05-22
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Collision/Shapes/Collider.hpp>

namespace fbzz::physics
{
    /// @note ローカル Y 軸を中心線とするカプセル。回転は Update() でワールド線分へ反映する。
    class CapsuleCollider : public Collider
    {
    public:
        /// @param[in] radius 軸の線分からの半径 [m]。
        /// @param[in] halfHeight 中心から線分の端点までの距離 [m]。球の半径は含まない。
        FBZZ_PHYSICS_API CapsuleCollider(float radius, float halfHeight);

        FBZZ_PHYSICS_API AABB         GetAABB() const override;
        ColliderType GetType() const override { return ColliderType::CAPSULE; }
        /// @brief 剛体の Transform から世界姿勢を取り込む。中心を更新し、姿勢でローカル +Y を回して軸の両端点を求める。
        /// @param[in] worldPos 剛体のワールド位置 [m]。
        /// @param[in] worldRot 剛体のワールド姿勢。
        FBZZ_PHYSICS_API void Update(const math::Vector3& worldPos,
                    const math::Quaternion& worldRot) override;
        /// @note 円柱 (π r² * 2h) + 両端の半球 (= 球 1 個ぶん 4/3 π r³)
        [[nodiscard]] FBZZ_PHYSICS_API float ComputeVolume() const override;

        math::Vector3 GetSegmentStart() const { return m_worldStart; }
        math::Vector3 GetSegmentEnd() const { return m_worldEnd; }

        float m_radius = 0.5f;     ///< @note 半球部分を含む半径
        float m_halfHeight = 1.0f; ///< @note 中心から円柱端までの距離

    private:
        math::Vector3 m_worldCenter; ///< ワールド空間に変換済みのコライダーの中心 [m]。
        math::Vector3 m_worldStart; ///< ワールド空間に変換済みのカプセル軸線分の始点 [m]。
        math::Vector3 m_worldEnd; ///< ワールド空間に変換済みのカプセル軸線分の終点 [m]。
    };
} // namespace fbzz::physics
