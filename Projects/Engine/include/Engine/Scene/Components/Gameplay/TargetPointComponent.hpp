/// @file    TargetPointComponent.hpp
/// @brief   共通制御点の Editor 表示設定。
/// @author  Hasegawa Jin
/// @date    2026-10-08
#pragma once
#include <Engine/Api.hpp>

#include <Math/LinearAlgebra/Vector4.hpp>

namespace fbzz::scene {

struct IReflector;

/// @brief GameObject の Transform を著者向け制御点として表示する Marker。
/// @note 所有者、index、用途別属性を持たず、非表示でも利用側の参照解決を無効にしない。
struct TargetPointComponent {
    bool visible = true; ///< エディターで標識を表示するか。
    math::Vector4 color{0.25f, 0.85f, 1.0f, 1.0f}; ///< 標識の色 (RGBA)。
    float screenSize = 9.0f; ///< 標識の画面上の大きさ [pixel]。

    /// @brief 保存と Inspector に使う項目を反射する。
    /// @param[in,out] reflector 項目を登録する Reflector。
    FBZZ_ENGINE_API void Reflect(IReflector& reflector);
};

}
