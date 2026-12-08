/// @file    RagdollStandingControl.hpp
/// @brief   ラグドールの立位制限。アニメーションの根位置と骨長を保つ投影と、所有者の移動の運搬。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

#include <Engine/Scene/Ragdoll/RagdollRig.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <cstddef>
#include <vector>

namespace fbzz::scene {

/// @brief RagdollRig が所有する立位制限の状態。有効なあいだ、各 substep の後に剛体姿勢を
/// @brief アニメーション姿勢から離れすぎない範囲へ投影し、所有者の移動を剛体へ運ぶ。
/// @note 剛体・ソルバ・接触は RagdollRig の持ち物を借りる (友達クラス)。距離は m、角度は rad。
class RagdollStandingControl {
public:
    explicit RagdollStandingControl(RagdollRig& rig);

    /// @brief 立位制限の有効・無効と、アニメーション姿勢からの許容量を設定する。
    void SetGuard(bool enabled, float maxDistance, float maxRadians);
    [[nodiscard]] bool IsEnabled() const { return m_enabled; }
    /// @brief 目標姿勢・投影の作業領域・所有者姿勢の記憶を捨てる。
    void Clear();

    /// @brief 目標姿勢を丸ごと置き換える。履歴の作り直しや捕獲で使う。
    void ResetTargets(const std::vector<RagdollBonePose>& bones) { m_targets = bones; }
    /// @brief 目標姿勢の位置・回転・スケールを今の骨の姿勢へ更新する。ResetTargets 済みで同じ骨格であること。
    void ApplyTargetPose(const std::vector<RagdollBonePose>& bones);
    [[nodiscard]] const std::vector<RagdollBonePose>& Targets() const { return m_targets; }

    /// @brief 前回の所有者姿勢の記憶を捨てる。
    void ForgetOwnerPose() { m_hasPreviousOwnerPose = false; }
    /// @brief 今回の所有者姿勢を次回の運搬の基準として記憶する。nullptr なら記憶を捨てる。
    void RememberOwnerPose(const RagdollOwnerPose* ownerPose);

    /// @brief 所有者の移動を剛体と駆動目標の履歴へ運ぶ。立位制限が無効なときは何もしない。
    void TransportTargets(const std::vector<RagdollBonePose>& bones, const RagdollOwnerPose* ownerPose);
    /// @brief 剛体姿勢をアニメーション姿勢の許容範囲へ投影する。支持を壊さない割合までに留める。
    void Project();

private:
    RagdollRig& m_rig; ///< 剛体・ソルバ・接触を借りる所有者。この立位制限より長く生きる。

    bool m_enabled = false; ///< 立位制限が有効かどうか。
    RagdollOwnerPose m_previousOwnerPose; ///< 前回の所有者姿勢。運搬の基準。
    bool m_hasPreviousOwnerPose = false; ///< m_previousOwnerPose が有効かどうか。
    float m_maxDistance = 0.15f; ///< アニメーション姿勢から許す距離 [m]。
    float m_maxRadians = 0.25f; ///< アニメーション姿勢から許す角度 [rad]。
    std::vector<RagdollBonePose> m_targets; ///< 投影の基準にするアニメーションの目標姿勢。
    std::vector<math::Vector3> m_positions; ///< 投影後の剛体位置を骨ごとに並べた作業領域 [m]。
    std::vector<math::Quaternion> m_rotations; ///< 投影後の剛体回転を骨ごとに並べた作業領域。
    std::vector<math::Quaternion> m_localRotations; ///< 投影で使う親ローカル回転の作業領域。
};

} // namespace fbzz::scene
