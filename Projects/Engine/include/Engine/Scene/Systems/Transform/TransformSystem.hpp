/// @file    TransformSystem.hpp
/// @brief   親子階層からワールド Transform を再計算する System 群。
/// @author  Hasegawa Jin
/// @date    2026-05-21

#pragma once
#include <Engine/Api.hpp>
#include "Engine/Core/Scheduler/ISystem.hpp"
#include "Math/LinearAlgebra/Quaternion.hpp"
#include "Math/LinearAlgebra/Vector3.hpp"

namespace fbzz::scene {

/// @note Phase 別の派生クラスを登録する。
class TransformSystem : public ISystem {
public:
    /// @brief 読み書きするコンポーネントを宣言する。
    FBZZ_ENGINE_API ComponentAccess GetAccess() const override;
    /// @brief システムの更新を行う。
    /// @param[in,out] ctx 実行中の Scene と時間を持つ文脈。
    FBZZ_ENGINE_API void Update(SystemContext& ctx) override;
};

/// @note Editor 停止中は Physics の書き戻しが無いため、NavMeshBake より前に姿勢を確定する。
class TransformEditorPreview final : public TransformSystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "TransformSystem.EditorPreview"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::PreScript; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::EditorOnly; }
};

/// @brief 物理の前に階層からワールドの姿勢を更新するシステム。
class TransformPrePhysics final : public TransformSystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "TransformSystem.PrePhysics"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::PrePhysics; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::SimOnly; }
};

/// @brief 物理の後に階層からワールドの姿勢を更新するシステム。
class TransformPostPhysics final : public TransformSystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "TransformSystem.PostPhysics"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::PostPhysics; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::SimOnly; }
};

/// @note シミュレーション中は local と物理履歴から描画 world を一度の階層走査で確定する。
class TransformLateUpdate final : public TransformSystem {
public:
    /// @brief スケジューラーで使う名前を返す。
    std::string_view Name()       const override { return "TransformSystem.LateUpdate"; }
    /// @brief 実行するフェーズを返す。
    Phase            GetPhase()   const override { return Phase::LateUpdate; }
    /// @brief 実行モードを返す。
    RunMode          GetRunMode() const override { return RunMode::Always; }
};

/// @name 姿勢の同期

class Scene;
class GameObject;
struct Transform;

/// @brief 所有者へ触れず、ローカル値と親の確定姿勢からワールド値を計算する。
/// @note シーンへの同期と入力の有限性検証は呼び出し側が行う。
FBZZ_ENGINE_API void UpdateWorldTransform(Transform& transform, const Transform* parent);

/// @brief 所有者へ触れず、ワールド姿勢から親に対するローカル値を計算する。
/// @note ゼロスケール軸は GameObject 版と同じくローカルをゼロへ投影する。
FBZZ_ENGINE_API void SetWorldPose(Transform& transform, const Transform* parent,
                  const math::Vector3& worldPosition,
                  const math::Quaternion& worldRotation,
                  const math::Vector3& worldScale);

/// @brief シーン内の全オブジェクトのワールド姿勢をローカル値から即時再計算する。
FBZZ_ENGINE_API void FlushWorldTransforms(Scene& scene);

/// @brief 祖先のローカル値を解決してから、対象と全子孫のワールド姿勢を即時再計算する。
/// @note 非アクティブな子孫も含む。祖先の別の子孫と他のルートは更新しない。
/// @see Docs/design/script-transform-contract.md
FBZZ_ENGINE_API void FlushWorldTransforms(GameObject& root);

/// @brief ワールド姿勢を親から逆算したローカル値と対で書く。
/// @pre 親のワールド姿勢は呼び出し前に確定済みであること。
/// @note world は local の派生値。親のゼロスケール軸は local をゼロへ倒し、子孫の同期は呼び出し側で行う。
FBZZ_ENGINE_API void SetWorldPose(GameObject& go,
                  const math::Vector3& worldPosition,
                  const math::Quaternion& worldRotation,
                  const math::Vector3& worldScale);

} // namespace fbzz::scene
