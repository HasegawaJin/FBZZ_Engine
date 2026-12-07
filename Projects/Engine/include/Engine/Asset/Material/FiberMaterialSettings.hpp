/// @file    FiberMaterialSettings.hpp
/// @brief   Fiber の material 値を有限範囲へ解決する GPU 共通レイアウト。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/Frame/RenderData/Effects/FiberMaterialSettings.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>

namespace fbzz::asset {
struct MaterialAsset;
struct MaterialAssetAuthoring;

using renderer::FiberMaterialSettings;
/// @brief fiberMask を置く .mat の textures キー。シェーダーの tex5Index と対になり、Inspector には «tex5» の枠で出る。
inline constexpr const char* FIBER_MASK_TEXTURE_KEY = "tex5";

/// @return 欠損 / 非有限値は既定値、範囲外は clamp。asset が null なら既定の毛皮。
[[nodiscard]] FBZZ_ENGINE_API FiberMaterialSettings ResolveFiberMaterial(const MaterialAsset* asset);
/// @note 資源のコールバックをまたいで値を渡す間、呼び出し側が不変のスナップショットを所有する。
[[nodiscard]] FBZZ_ENGINE_API FiberMaterialSettings ResolveFiberMaterial(const MaterialAssetAuthoring& values);

} // namespace fbzz::asset
