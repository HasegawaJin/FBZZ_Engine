/// @file    SphereCollider.hpp
/// @brief   球形コライダー。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Collision/Shapes/Collider.hpp>

namespace fbzz::physics {

    /// @brief 回転の影響を受けない球形状。安価で CCD の代表形状としても使う。
    class SphereCollider : public Collider
    {
    public:
        /// @param[in] radius 球の半径 [m]。
        FBZZ_PHYSICS_API explicit SphereCollider(float radius);

        FBZZ_PHYSICS_API AABB         GetAABB() const override;
        ColliderType GetType() const override { return ColliderType::SPHERE; }
        /// @brief 剛体の Transform から世界姿勢を取り込む。回転は無視し、中心位置だけを更新する。
        /// @param[in] worldPos 剛体のワールド位置 [m]。
        /// @param[in] worldRot 剛体のワールド姿勢。
        FBZZ_PHYSICS_API void Update(const math::Vector3& worldPos,
                    const math::Quaternion& worldRot) override;
        /// @brief 4/3 π r³。
        [[nodiscard]] FBZZ_PHYSICS_API float ComputeVolume() const override;

        float m_radius; ///< 球中心から表面までの半径 [m]。

    private:
        math::Vector3 m_worldCenter; ///< ワールド空間に変換済みのコライダーの中心 [m]。
    };

} // namespace fbzz::physics
