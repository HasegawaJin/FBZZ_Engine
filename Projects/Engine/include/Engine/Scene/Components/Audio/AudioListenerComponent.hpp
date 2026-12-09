/// @file    AudioListenerComponent.hpp
/// @brief   3D 空間オーディオの受聴点とマスター音量を定義する。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#pragma once

#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::scene {

/// @note Transform の位置・向きを AudioSystem の受聴座標として使う。
/// @note Camera と分けるのは、リプレイカメラや観戦カメラでも音の基準を明示的に選べるようにするため。
struct AudioListenerComponent {
    bool enabled = true; ///< false なら受聴点の候補から外す。
    int priority = 0; ///< 有効な Listener が複数あるとき、最大の 1 つが受聴点になる。同値なら登録順。
    float volume = 1.0f; ///< 受聴点の全体音量 (0..1)。

    /// @note 前フレームのワールド座標と、それが有効かどうか。Doppler の相対速度に使う。
    /// @note AudioSystem が毎フレーム書き込む。
    math::Vector3 m_previousPosition{}; ///< 前フレームのワールド座標 [m]。
    bool          m_hasPreviousPosition = false; ///< m_previousPosition が有効か。

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Audio Listener"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("priority", priority);
        r.FloatRange("volume", volume, 0.0f, 1.0f);
    }
};

}
