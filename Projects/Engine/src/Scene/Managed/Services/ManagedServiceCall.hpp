/// @file    ManagedServiceCall.hpp
/// @brief   C# から届いた 1 回のサービス呼び出しの入力をまとめる。
/// @author  Hasegawa Jin
/// @date    2026-12-10
#pragma once
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <cstdint>
#include <span>
#include <string>

namespace fbzz::scene {
class Scene;
class Script;
class GameObject;
}

namespace fbzz::scene::managed_detail {

/// @brief 1 回のサービス呼び出しの入力。すべて呼び出しの間だけ有効な非所有の参照で、出力は含まない。
struct ManagedServiceCall {
    Scene& scene;                        ///< 呼び出しの対象のシーン。
    Script& caller;                      ///< 呼び出した Script。
    Script& view;                        ///< target へ同期して束縛済みの Script 文脈。
    GameObject& target;                  ///< 対象のオブジェクト。
    GameObject* related;                 ///< 関連オブジェクト。無ければ nullptr。
    const ManagedBridgeRequest& request; ///< op・selector 番号・フラグを持つ要求。
    int64_t integer;                     ///< パケットの整数引数。
    std::span<const float> values;       ///< パケットの数値引数。すべて有限であること。
    std::span<const std::string> text;   ///< パケットの文字列引数。
    bool fixedUpdate;                    ///< 固定更新の中の呼び出しなら true。
};

} // namespace fbzz::scene::managed_detail
