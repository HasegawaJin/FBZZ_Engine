/// @file    Volume.hpp
/// @brief   空間効果 Volume の基底クラス。
/// @author  Hasegawa Jin
/// @date    2026-05-22
#pragma once
#include <Physics/Dynamics/RigidBody.hpp>

namespace fbzz::physics
{
    /// @brief 範囲内の剛体に継続効果を与える抽象基底。実際の形状判定は派生クラスが担う。
    class Volume
    {
    public:
        virtual ~Volume() = default;

        /// @brief 点がこの Volume の範囲に入っているか判定する。
        /// @param[in] position ワールド座標の点。
        /// @return 範囲内なら true。
        virtual bool Contains(const math::Vector3& position) const = 0;
        /// @brief 範囲内の剛体へ効果を与える。
        /// @param[in,out] body 効果を受ける剛体。
        /// @param[in] dt 剛体ごとの実効時間刻み [s]。
        virtual void Apply(RigidBody& body, float dt) = 0;

        /// @brief 以下の既定はどれも «その効果を持たない» ＝ 中立値。純粋仮想にはせず、
        ///        効果を 1 つだけ足す Volume が残りを書かずに済むようにしてある。実装し忘れても
        ///        «何も起きない» が正しい振る舞いになる点が、既定が黙って誤りになる
        ///        `XPBDConstraint::ResetLambda` との違い。
        /// @return 範囲内の剛体の時間刻みに掛ける倍率。既定は 1。
        virtual float GetTimeScale() const { return 1.0f; }
        /// @return true なら World の重力を適用せず、Volume が重力を与える。既定は false。
        virtual bool OverridesGravity() const { return false; }
        /// @return true なら World が次の更新で一覧から外す。既定は false。
        virtual bool IsExpired() const { return false; }
        /// @brief サブステップごとに 1 回呼ばれ、Volume 内部の時間を進める。
        /// @param[in] dt サブステップの時間刻み [s]。
        virtual void Tick(float /*dt*/) {}
    };
} // namespace fbzz::physics
