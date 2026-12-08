/// @file    AABBCollider.hpp
/// @brief   軸整合バウンディングボックスコライダー。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Collision/Shapes/Collider.hpp>

namespace fbzz::physics 
{

    /// @note 回転しない箱形状。地面や壁のようにワールド軸へ固定したい衝突に使う。
    class AABBCollider : public Collider {
    public:
        /// @param[in] halfExtents 各軸の半幅 [m]。
        FBZZ_PHYSICS_API explicit AABBCollider(const math::Vector3& halfExtents);

        FBZZ_PHYSICS_API AABB         GetAABB() const override;
        ColliderType GetType() const override { return ColliderType::AABB; }
        /// @brief 剛体の Transform から世界姿勢を取り込む。回転は無視し、中心位置だけを更新する。
        /// @param[in] worldPos 剛体のワールド位置 [m]。
        /// @param[in] worldRot 剛体のワールド姿勢。
        FBZZ_PHYSICS_API void Update(const math::Vector3& worldPos,
                    const math::Quaternion& worldRot) override;
        /// @note 8 * hx * hy * hz
        [[nodiscard]] FBZZ_PHYSICS_API float ComputeVolume() const override;

        math::Vector3 m_halfExtents; ///< 中心から各面までの距離。Update() 後もローカル軸ではなくワールド軸基準で扱う。

    private:
        math::Vector3 m_worldCenter; ///< ワールド空間に変換済みのコライダーの中心 [m]。
    };

} // namespace fbzz::physics
