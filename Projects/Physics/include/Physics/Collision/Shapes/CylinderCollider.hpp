/// @file    CylinderCollider.hpp
/// @brief   ローカル Y 軸を中心線とする円柱コライダー
/// @author  Hasegawa Jin
/// @date    2026-08-23

/// @note カプセルは端が丸いため、平らな面の上に立てても接地面が 1 点に縮退して倒れる。樽・柱・車輪の
/// @note ように平らな天面と底面を持つものは、半球近似だと転がり方も積み上がり方も別物になるため、
/// @note 縁が鋭い形状として独立させる。
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Collision/Shapes/Collider.hpp>

namespace fbzz::physics
{
    /// @note 上下を円板で閉じた円柱。ローカル +Y が中心軸で、Update() でワールド軸へ回す。
    /// @note 円柱同士や箱との接触は側面・縁・円板の 3 種の特徴が組み合わさって場合分けが爆発するため、
    /// @note サポート関数 (5 行で厳密に書ける) を使い詳細判定は GJK / EPA に任せる。球だけは最近点が
    /// @note 閉じた式で出せるので PhysicsSolver 側で解析的に解く。
    class CylinderCollider : public Collider
    {
    public:
        /// @param[in] radius 円板の半径 [m]。
        /// @param[in] halfHeight 中心から円板までの距離 [m]。
        FBZZ_PHYSICS_API CylinderCollider(float radius, float halfHeight);

        FBZZ_PHYSICS_API AABB         GetAABB() const override;
        ColliderType GetType() const override { return ColliderType::CYLINDER; }
        /// @brief 剛体の Transform から世界姿勢を取り込む。中心を更新し、ローカル +Y を姿勢で回した単位軸を求める。
        /// @param[in] worldPos 剛体のワールド位置 [m]。
        /// @param[in] worldRot 剛体のワールド姿勢。
        FBZZ_PHYSICS_API void Update(const math::Vector3& worldPos,
                    const math::Quaternion& worldRot) override;
        /// @note π r² * 2h
        [[nodiscard]] FBZZ_PHYSICS_API float ComputeVolume() const override;

        math::Vector3 GetCenter() const { return m_worldCenter; }
        /// @brief 正規化済みのワールド中心軸 (ローカル +Y)
        math::Vector3 GetAxis() const { return m_worldAxis; }
        /// @brief -Y 側の円板中心
        math::Vector3 GetSegmentStart() const { return m_worldCenter - m_worldAxis * m_halfHeight; }
        /// @brief +Y 側の円板中心
        math::Vector3 GetSegmentEnd() const { return m_worldCenter + m_worldAxis * m_halfHeight; }

        /// @brief GJK サポート関数: dir 方向で最遠の表面点。円柱では必ず上下いずれかの円板上に乗る。
        /// @param[in] dir ワールド空間の探索方向。
        FBZZ_PHYSICS_API math::Vector3 SupportPoint(const math::Vector3& dir) const;
        /// @brief 円柱上の最近点。point が内部にあるときは point 自身を返す。
        /// @param[in] point ワールド空間の点。
        FBZZ_PHYSICS_API math::Vector3 ClosestPoint(const math::Vector3& point) const;
        /// @brief 点が円柱の内部（境界を含む）にあるかを返す。
        /// @param[in] point ワールド空間の点。
        FBZZ_PHYSICS_API bool Contains(const math::Vector3& point) const;

        /// @brief PhysicsSolver から SupportFn として渡すための static ラッパー
        FBZZ_PHYSICS_API static math::Vector3 SupportFnImpl(const void* shape, const math::Vector3& dir);

        float m_radius     = 0.5f; ///< 円柱の長軸から側面までの半径 [m]。
        float m_halfHeight = 1.0f; ///< @note 中心から円板までの距離

    private:
        math::Vector3 m_worldCenter; ///< ワールド空間に変換済みのコライダーの中心 [m]。
        math::Vector3 m_worldAxis = math::Vector3::UP; ///< 円柱の長さ方向を表すワールド単位軸。
    };

} // namespace fbzz::physics
