/// @file    SolidDielectricSettings.hpp
/// @brief   材質が持つ誘電体 (ガラスなど) の透過設定。.mat の [dielectric] テーブルの実行時表現。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 材質データなので通常経路の Material が持つ。RT はこの値を読んで表面入力を作る (Features/RayTracing/Scene/SurfaceMaterialData.hpp)。
#pragma once
#include <Graphics/Api.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::renderer {

/// @note alpha は被覆だけを表し、transmission と乗算しない。古い材質は transmission=0。
/// @note attenuationColor は線形 RGB の距離 attenuationDistance [m] に対する透過率。
/// @note Solid interfaces switch media using geometric normals; thin sheets do not invent a solid interior.
/// @see https://pbr-book.org/4ed/Volume_Scattering/Transmittance Beer の吸収。
struct SolidDielectricSettings {
    float transmission = 0; ///< アルファ被覆とは独立した誘電体の透過量。
    float ior = 1.5f; ///< 入射境界の Fresnel と屈折方向の計算に使う屈折率。
    math::Vector3 attenuationColor{1, 1, 1}; ///< 基準距離を通過した光のシーン線形 RGB 透過率。
    float attenuationDistance = 1; ///< `attenuationColor` の透過率になる媒質内の距離 [m]。
    bool thinWalled = false; ///< 内側の体積を持たない薄板として境界を評価するか。
    /// @brief 全項目が等しいかを比較する。
    [[nodiscard]] FBZZ_GRAPHICS_API bool operator==(const SolidDielectricSettings& other) const;
};

} // namespace fbzz::renderer
