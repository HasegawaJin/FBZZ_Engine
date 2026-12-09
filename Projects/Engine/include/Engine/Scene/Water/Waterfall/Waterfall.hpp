/// @file    Waterfall.hpp
/// @brief   河川断面の共有と滝の手続き生成。
/// @author  Hasegawa Jin
/// @date    2026-11-11
#pragma once
#include <Engine/Api.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <functional>

namespace fbzz::scene {
class MeshBuilder;
class Scene;
class GameObject;
struct WaterSplineSnapshot;

/// @brief 滝の流れに沿った断面 1 つ。
struct WaterfallSection {
    math::Vector3 left; ///< 断面の左端 (ワールド空間 [m])。
    math::Vector3 right; ///< 断面の右端 (ワールド空間 [m])。
    math::Vector3 insideLeft; ///< 断面の左端から内側へ入った点 (ワールド空間 [m])。
    math::Vector3 insideRight; ///< 断面の右端から内側へ入った点 (ワールド空間 [m])。
    math::Vector3 velocity; ///< 断面での流れの速度 (ワールド空間 [m/s])。
    float depth = 0.0f; ///< 断面の水深 [m]。
    /// @brief すべての値が同じなら等しい。
    bool operator==(const WaterfallSection&) const = default;
};

/// @brief 滝の形状。落ち口の断面と受け側の断面で表す。
struct WaterfallGeometry {
    WaterfallSection source; ///< 落ち口 (上流側) の断面。
    WaterfallSection receiver; ///< 受け側 (下流側) の断面。
    float breakup = 1.0f; ///< 流れの崩れ具合 (0..1)。
    bool rockAttached = false; ///< 受け側が岩に付いているか。
    /// @brief すべての値が同じなら等しい。
    bool operator==(const WaterfallGeometry&) const = default;
};

/// @brief 同じ Spline River の元の両岸端点と内側の帯をサンプリングする。
/// @note 接続方向を反転すると両岸の順も逆になる。
[[nodiscard]] FBZZ_ENGINE_API bool GetWaterfallRiverSection(const WaterSplineSnapshot& snapshot,
    bool atStart, bool incoming, WaterfallSection& out);

/// @brief 上限付きの滝幕、落水点の泡、任意のワールド空間エフェクト位置を生成する。
/// @param[in] ground 問い合わせた XZ の最も高い地形面。地形外は負の無限大。
/// @return 接続が無効か、サンプリングした滝幕を地形より上に保てない場合は false。
[[nodiscard]] FBZZ_ENGINE_API bool BuildWaterfallGeometry(const WaterfallGeometry& geometry,
    const std::function<float(const math::Vector3&)>& ground, MeshBuilder& out,
    math::Vector3* midFall = nullptr, std::uint32_t* farIndexStart = nullptr);

/// @brief 制作時の水面参照を現在のシーンに対して解決する。
[[nodiscard]] FBZZ_ENGINE_API bool ResolveWaterfallGeometry(Scene& scene, GameObject& owner, WaterfallGeometry& out);

}
