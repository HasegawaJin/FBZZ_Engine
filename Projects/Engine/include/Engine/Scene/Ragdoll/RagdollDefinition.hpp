/// @file    RagdollDefinition.hpp
/// @brief   モデル別の剛体・関節・駆動設定 (.ragdoll) の保存契約。
/// @author  Hasegawa Jin
/// @date    2026-11-03
#pragma once
#include <Engine/Scene/Ragdoll/RagdollProfile.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::scene {
/// @brief モデルごとに保存するラグドールの定義。骨ごとの剛体・駆動・衝突除外を持つ。
struct RagdollDefinition {
    std::string name; ///< 定義の名前。
    std::string skeletonSource; ///< 定義の元になったスケルトンの参照。
    bool definitionsOnly = true; ///< true なら bodies に明示した骨だけを剛体にする。
    std::vector<RagdollBodyDefinition> bodies; ///< 骨ごとの明示的な剛体定義。
    std::vector<RagdollCollisionExclusion> collisionExclusions; ///< 互いに衝突させない剛体の組。
    std::uint64_t signature = 0; ///< 読み込んだ内容の署名。他アセットの再読込で同一の物理を組み直さないために使う。
};

/// @note version=1 の TOML。角度は degrees、寸法は m、質量は kg、慣性は kg·m²、駆動周波数は Hz。
/// @note 失敗時は out を変更しない。GUID 参照と相対パスの解決順は他アセットと共通。
[[nodiscard]] FBZZ_ENGINE_API bool LoadRagdollDefinition(
    const std::string& reference, RagdollDefinition& out, std::string* error = nullptr);
/// @brief 定義の内容が有効かを検証する。
/// @param[in] value 検証する定義。
/// @param[out] error null でなければ失敗の理由。
/// @return 有効なら true。
[[nodiscard]] FBZZ_ENGINE_API bool ValidateRagdollDefinition(
    const RagdollDefinition& value, std::string* error = nullptr);
/// @brief 定義の内容をプロファイルへ反映する。
/// @param[in] value 反映する定義。
/// @param[in,out] profile 反映先のプロファイル。
FBZZ_ENGINE_API void ApplyRagdollDefinition(const RagdollDefinition& value, RagdollProfile& profile);
}
