/// @file    IKTargetReferences.hpp
/// @brief   IK の永続ターゲット参照の解決と設定。
/// @author  Hasegawa Jin
/// @date    2026-10-08
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Reflection/References/Entity.hpp>

namespace fbzz::scene {

class Scene;
struct IKChain;
struct IKSolverComponent;

/// @brief 正本の GUID だけから実行時 EntityID を更新する。
/// @pre 全 GO の GUID と親子関係の復元が完了していること。
/// @note 名前や旧 GUID へはフォールバックしない (旧形式は MigrateSceneDocument が GUID の参照へ直す)。
/// @note 名前ラベルを変更せず、欠損 GUID は保持する。
FBZZ_ENGINE_API void ResolveIKTargetReferences(Scene& scene, IKSolverComponent& solver);

/// @brief 目標 GO の GUID を設定し、GUID の写しと実行時 EntityID を同期する。
/// @return 対象が存在しなければ false で未変更。INVALID は明示解除として成功する。
/// @note Marker は不要。targetName の既存チェーン識別ラベルを保持する。
[[nodiscard]] FBZZ_ENGINE_API bool SetIKTargetReference(Scene& scene, IKChain& chain, EntityID target);

/// @brief Pole GO の GUID を設定し、GUID の写しと実行時 EntityID を同期する。
/// @return 対象が存在しなければ false で未変更。INVALID は明示解除として成功する。
[[nodiscard]] FBZZ_ENGINE_API bool SetIKPoleReference(Scene& scene, IKChain& chain, EntityID target);

/// @brief 目標接続を null にする。
/// @note SDK のチェーン識別に使う targetName は保持する。
FBZZ_ENGINE_API void ClearIKTargetReference(IKChain& chain);

/// @brief Pole 接続を null にする。
FBZZ_ENGINE_API void ClearIKPoleReference(IKChain& chain);

} // namespace fbzz::scene
