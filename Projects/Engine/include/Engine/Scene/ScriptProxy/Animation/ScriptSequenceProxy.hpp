/// @file    ScriptSequenceProxy.hpp
/// @brief   Script から .sequence のバインディングを操作する
/// @author  Hasegawa Jin
/// @date    2026-08-26
#pragma once
#include <Engine/Api.hpp>

#include <string_view>

namespace fbzz::scene {

class Script;
class GameObject;

/// @note 対象は同じ GameObject の SequencePlayerComponent。
struct ScriptSequenceProxy {
    /// @brief 所有する Script を結び付ける。
    /// @param[in] owner 所有する Script。
    explicit ScriptSequenceProxy(Script* owner) : script(owner) {}
    Script* script = nullptr; ///< シーケンス操作で実行スコープを照合する、非所有の Script 参照。

    /// @note binding キーへ実体を割り当てる。target が null ならキーを未解決へ戻す。
    /// @note タグ解決をエンジンでやらない理由: "Player" タグを引くのはゲームの知識で、
    /// @note エンジンが持つと .sequence がゲームの命名規約に依存してしまうため。
    FBZZ_ENGINE_API void Bind(std::string_view key, GameObject* target) const;
};

} // namespace fbzz::scene
