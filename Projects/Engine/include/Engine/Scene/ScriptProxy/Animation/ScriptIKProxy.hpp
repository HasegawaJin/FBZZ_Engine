/// @file    ScriptIKProxy.hpp
/// @brief   Script から IKSolverComponent のチェーンを操作するショートハンド。
/// @author  Hasegawa Jin
/// @date    2026-06-23
/// @note ターゲット名はチェーン識別ラベル。接続先の変更でも書き換えない。
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Reflection/References/Entity.hpp>
#include <string_view>

namespace fbzz::scene {

class Script;
class GameObject;

/// @brief Script から IKSolverComponent のチェーンを操作するショートハンド。
struct ScriptIKProxy {
    Script* script = nullptr; ///< 逆運動学操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief ターゲット名でチェーンを探して有効/無効を切り替える。
    FBZZ_ENGINE_API void SetChainEnabled(std::string_view targetName, bool enabled) const;
    /// @return 名前が一致するチェーンが無ければ false。
    FBZZ_ENGINE_API bool IsChainEnabled(std::string_view targetName) const;
    /// @brief 名前の IK 連鎖があるか返す。
    /// @param[in] targetName 連鎖の名前。
    FBZZ_ENGINE_API bool HasChain(std::string_view targetName) const;
    /// @brief 全チェーンの有効/無効をまとめて切り替える。
    FBZZ_ENGINE_API void SetAllEnabled(bool enabled) const;

    /// @brief ブレンドウェイトを設定する [0, 1]。0 で FK のみ、1 で完全 IK 適用。
    FBZZ_ENGINE_API void SetChainWeight(std::string_view targetName, float weight) const;
    /// @brief IK 連鎖の重みを返す。
    /// @param[in] targetName 連鎖の名前。
    FBZZ_ENGINE_API float GetChainWeight(std::string_view targetName) const;

    /// @brief IK ターゲット GameObject を動的に差し替える。
    FBZZ_ENGINE_API void SetChainTarget(std::string_view targetName, EntityID target) const;
    /// @brief IK ターゲットを GameObject で差し替える。
    /// @param[in] targetName 連鎖の名前。
    /// @param[in] target 新しいターゲット。
    FBZZ_ENGINE_API void SetChainTarget(std::string_view targetName, const GameObject& target) const;
    /// @brief Poleを同じSceneのGOへ接続する。INVALIDは明示解除。
    FBZZ_ENGINE_API void SetChainPole(std::string_view targetName, EntityID target) const;
    /// @brief Pole を GameObject で差し替える。
    /// @param[in] targetName 連鎖の名前。
    /// @param[in] target 新しい Pole。
    FBZZ_ENGINE_API void SetChainPole(std::string_view targetName, const GameObject& target) const;

    /// @brief IKSolverComponent 自体の有効/無効。
    FBZZ_ENGINE_API void SetEnabled(bool enabled) const;
};

} // namespace fbzz::scene
