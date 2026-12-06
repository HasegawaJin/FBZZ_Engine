/// @file    ScriptVFXProxy.hpp
/// @brief   Script から同じ GameObject の VFXComponent 再生状態を制御する
/// @author  Hasegawa Jin
/// @date    2026-08-26

/// @note パラメーター操作 (SetFloat/SetColor/SetAsset 等) は持たない。.vfx はプレハブになり、
/// @note 公開パラメーターはルートスクリプトの公開フィールドへ移った (名前渡しは型が効かず
/// @note 綴り違いが黙って通るため)。
/// @see Docs/design/vfx-prefab.md §6
#pragma once
#include <Engine/Api.hpp>

#include <string_view>

namespace fbzz::scene {

class Script;

struct ScriptVFXProxy {
    explicit ScriptVFXProxy(Script* owner) : script(owner) {}
    Script* script = nullptr; ///< VFX操作で実行スコープを照合する、非所有の Script 参照。

    FBZZ_ENGINE_API void Play(bool restart = true) const;
    FBZZ_ENGINE_API void SetSpeed(float speed) const;

};

} // namespace fbzz::scene
