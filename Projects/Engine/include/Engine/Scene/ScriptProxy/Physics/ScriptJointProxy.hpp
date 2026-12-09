/// @file    ScriptJointProxy.hpp
/// @brief   Script から剛体の関節 (ロープ・鎖・ヒンジ等) の距離を読むプロキシ
/// @author  Hasegawa Jin
/// @date    2026-09-12

/// @note 制約の実体は physics::World が所有し、寿命は «毎フレーム申告» で決まる。
/// @note 関節は JointComponent として宣言する。このプロキシは張られた距離を読むだけで、組み替えはしない。
#pragma once
#include <Engine/Api.hpp>

#include <Math/LinearAlgebra/Vector3.hpp>
#include <vector>

namespace fbzz::scene {

class GameObject;
class Script;

/// @brief Script から剛体の関節 (ロープ・鎖・ヒンジ等) の距離を読むプロキシ。
struct ScriptJointProxy {
    Script* script = nullptr; ///< 物理ジョイント操作で実行スコープを照合する、非所有の Script 参照。

    /// @note 実際に張られている距離 [m] (自動で採った値を含む)。
    [[nodiscard]] FBZZ_ENGINE_API float GetDistance() const;
    /// @note 相手との今の間隔 [m]。相手が居なければ 0。
    [[nodiscard]] FBZZ_ENGINE_API float GetCurrentDistance() const;
};

} // namespace fbzz::scene
