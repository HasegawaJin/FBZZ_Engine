/// @file    WheelColliderComponent.hpp
/// @brief   車輪の寸法とレイキャスト式サスペンションのシーン設定。
/// @author  Hasegawa Jin
/// @date    2026-11-30
#pragma once

#include <Engine/Reflection/Reflection.hpp>
#include <cmath>

namespace fbzz::scene {

/// @brief ローカル X を車軸、ローカル -Y をサスペンションの伸びる方向とする。
/// @note 物理を有効にした場合、Transform の原点は最大圧縮時のハブ位置 [m]。
/// @note 寸法はメートル単位で指定し、Transform のスケールは掛けない。
/// @note 同じオブジェクトか最も近い親の動的剛体を支持する。駆動・制動・横摩擦は車両側で扱う。
struct WheelColliderComponent {
    bool enabled = true; ///< シーンの車輪表示と固定ステップの接地を有効にする。
    bool simulateSuspension = true; ///< 接地時に剛体を支持する。ゲーム独自の車両物理と併用する場合は false。
    float radius = 0.35f; ///< ハブ中心からトレッドまでの半径 [m]。
    float width = 0.25f; ///< 車軸方向のタイヤの全幅 [m]。Collider 表示に使う。
    float suspensionTravel = 0.2f; ///< 最大圧縮位置から最大伸長位置までの距離 [m]。
    float spring = 35000.0f; ///< サスペンションのばね定数 [N/m]。
    float damper = 4500.0f; ///< サスペンションの減衰係数 [N·s/m]。

    /// @brief 最大圧縮時のハブから最大伸長時のトレッドまでの距離 [m]。
    /// @note 呼び出し側で HasValidDimensions() を確認する。
    [[nodiscard]] float ContactDistance() const
    {
        return radius + suspensionTravel;
    }

    /// @brief 車輪とレイを定義できる有限な寸法かを返す。
    [[nodiscard]] bool HasValidDimensions() const
    {
        const bool validTyre = std::isfinite(radius) && radius > 0.0f
            && std::isfinite(width) && width > 0.0f;
        const bool validTravel = std::isfinite(suspensionTravel) && suspensionTravel >= 0.0f
            && std::isfinite(ContactDistance());
        return validTyre && validTravel;
    }

    /// @brief Inspector とシーン保存で共有する設定を列挙する。
    /// @param[in,out] reflector 設定の読み取りまたは書き込みを行う反射先。
    void Reflect(IReflector& reflector)
    {
        reflector.Field("enabled", enabled);
        reflector.Field("simulateSuspension", simulateSuspension);
        reflector.Field("radius", radius);
        reflector.Field("width", width);
        reflector.Field("suspensionTravel", suspensionTravel);
        reflector.Field("spring", spring);
        reflector.Field("damper", damper);
    }
};

} // namespace fbzz::scene
