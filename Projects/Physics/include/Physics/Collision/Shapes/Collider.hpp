/// @file    Collider.hpp
/// @brief   コライダー形状の定義 (Sphere / AABB / OBB / Capsule / Cylinder / Mesh / ConvexHull / HeightField)。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Physics/Api.hpp>
#include <Physics/World/RegistrationLifetime.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>

namespace fbzz::physics 
{
    /// @note BroadPhase 用の軸整合境界。形状ごとの詳細判定より先に粗い重なりを調べる。
    struct AABB {
        math::Vector3 min; ///< 箱を構成する各軸の最小座標。交差対象と同じ座標系。
        math::Vector3 max; ///< 箱を構成する各軸の最大座標。交差対象と同じ座標系。

        /// @brief 2 つの AABB が重なっているかを返す。
        /// @param[in] other 判定する相手の AABB。
        /// @note レイや重なりの候補を絞るとき、BVH の節ごとに呼ばれる。FBZZPhysics は DLL なので、.cpp に置くと比較そのものより呼び出しの方が重い。
        constexpr bool Overlaps(const AABB& other) const
        {
            return (min.x <= other.max.x && max.x >= other.min.x) &&
                (min.y <= other.max.y && max.y >= other.min.y) &&
                (min.z <= other.max.z && max.z >= other.min.z);
        }
        /// @brief 両方を含む最小の AABB を返す。
        /// @param[in] other 結合する相手の AABB。
        FBZZ_PHYSICS_API AABB          Merge(const AABB& other)    const;
        /// @brief 箱の中心を返す。
        math::Vector3 Center()  const { return (min + max) * 0.5f; }
        /// @brief 中心から各面までの半幅を返す。
        math::Vector3 Extents() const { return (max - min) * 0.5f; }
    };

    enum class ColliderType { SPHERE, AABB, OBB, CAPSULE, CYLINDER, TRIANGLE_MESH, CONVEX_HULL, HEIGHT_FIELD };

    /// @note World は Collider を所有しない。呼び出し側が単独所有し、World は寿命証明とともに借用する。
    class Collider {
    public:
        virtual ~Collider() = default;
        /// @brief 非所有キャッシュ用の個体寿命。所有スレッドで観測する。コピー・移動後は別個体となる。
        [[nodiscard]] std::weak_ptr<const void> ObserveLifetime() const { return m_registrationLifetime.Observe(); }

        /// @brief 現在のワールド姿勢での境界ボックスを返す。
        virtual AABB         GetAABB() const = 0;
        /// @brief 形状の種別を返す。詳細判定の振り分けに使う。
        virtual ColliderType GetType() const = 0;

        /// @note 形状の体積。PhysicsMaterial::density から質量を求めるのに使う。
        /// @note 既定を AABB 体積にする理由: 三角メッシュや凸包の厳密な体積は符号付き四面体積分が要り
        /// @note 開いたメッシュでは破綻するため、外接箱で近似する。厳密さが要る基本形状だけが override し、
        /// @note 純粋仮想にしないのは形状追加のたびに体積計算を強制しないため。
        [[nodiscard]] FBZZ_PHYSICS_API virtual float ComputeVolume() const;

        /// @brief World::UpdateColliders() から毎フレーム呼ばれ、剛体の Transform を形状へ同期する。
        /// @param[in] worldPos 剛体のワールド位置 [m]。
        /// @param[in] worldRot 剛体のワールド姿勢。
        virtual void Update(const math::Vector3& worldPos,
                            const math::Quaternion& worldRot) = 0;

    private:
        friend class World;
        detail::RegistrationLifetime m_registrationLifetime; ///< World の非所有登録でコライダーの破棄を検知する寿命トークン。
    };

} // namespace fbzz::physics
