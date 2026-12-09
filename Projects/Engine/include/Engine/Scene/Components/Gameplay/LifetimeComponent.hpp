/// @file    LifetimeComponent.hpp
/// @brief   GameObjectを自動破棄するまでの残り時間を保持する。
/// @author  Hasegawa Jin
/// @date    2026-06-10
#pragma once

#include <Engine/Reflection/Reflection.hpp>

namespace fbzz::scene {

/// @note LifetimeComponent — エフェクトなどの一時GameObjectへ秒単位の寿命を与える。
struct LifetimeComponent {
    float remaining = 5.0f; ///< 破棄されるまでの残り時間 [s]。
    bool  enabled   = true; ///< 寿命の計測を行うか。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Lifetime"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] reflector 項目を登録する Reflector。
    void Reflect(IReflector& reflector)
    {
        reflector.Field("enabled", enabled);
        reflector.FloatRange("remaining", remaining, 0.0f, 9999.0f);
    }
};

}
