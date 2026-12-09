/// @file    SceneEnvironment.hpp
/// @brief   シーン全体に一律で流れる環境流。GameObject 探索をやめたシーン設定。
/// @author  Hasegawa Jin
/// @date    2026-09-16

/// @note 重力が ProjectSettings にあるのと同じ位置づけ。«半径 0 の Uniform を環境風と読む»
/// @note という暗黙の規約は、GameObject の並び順で勝者が決まる沈黙のバグだった。
/// @see Docs/design/flow-field.md
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <vector>

namespace fbzz::scene {

struct AmbientWind;
struct ActiveFlowField;

/// @note 環境流。雲・水面・草・粒子がこの 1 本を読む。
struct SceneEnvironment {
    bool          enabled = false; ///< 環境流を使うか。false ならコンポーネント固有の設定 (雲の windDirection 等) へ戻る。
    math::Vector3 direction = { 0.7071f, 0.0f, 0.7071f }; ///< 流れの向き。正規化していなくてよい (読む側が正規化する)。
    float         speed = 0.0f; ///< 流速 [m/s]。
    float         turbulence = 0.0f; ///< 乱れの強さ [m/s]。カールノイズの振幅として効く。
    float         pulseFrequency = 1.0f; ///< 乱れの脈動の速さ [1/s]。カールノイズの時間スクロール速度。

    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    FBZZ_ENGINE_API void Reflect(IReflector& r);
};

/// @note 環境流を «方向 1 つと速さ 1 つ» の要約へ解決する。
/// @note direction は正規化済みで返る。長さ 0 の指定は +Y へ倒す。
[[nodiscard]] FBZZ_ENGINE_API AmbientWind ResolveAmbientWind(const SceneEnvironment& environment);

/// @note 環境流を «半径なしの Uniform (+ Curl)» としてフレームキャッシュへ足す。
/// @note 粒子は 1 点ごとに流速を積むので要約では受け取れない。雲や水面が読む AmbientWind と
/// @note 同じ値がここでも場の形になっていないと、«風は吹いているのに粒子が動かない» になる。
FBZZ_ENGINE_API void AppendEnvironmentFlow(const AmbientWind& wind, std::vector<ActiveFlowField>& out);

} // namespace fbzz::scene
