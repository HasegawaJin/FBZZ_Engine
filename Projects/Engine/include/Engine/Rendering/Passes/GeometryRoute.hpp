/// @file    GeometryRoute.hpp
/// @brief   材質スロットから描画経路判定用の値を抽出する Engine 側の境界。
/// @author  Hasegawa Jin
/// @date    2026-09-20
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <string_view>

namespace fbzz::asset {
struct MaterialAssetAuthoring;
}

namespace fbzz::scene {

struct MaterialSlotAuthoring;

/// @param[in] shaderPath アセット参照またはパス。未宣言・未知・空欄は非対応。
/// @note .meta の能力契約と変種セットを要求する。GUID の解決は Engine 側で完結させる。
[[nodiscard]] FBZZ_ENGINE_API bool IsGBufferEquivalentShader(std::string_view shaderPath);

/// @brief 材質と、スロットの上書きから、描画経路の判定に使う値を作る。
/// @param[in] slot スロットの上書き。材質の値より優先する。
/// @param[in] material 解決済みの材質。nullptr は未解決で、GBuffer 非対応として扱う。
/// @param[in] shaderSupportsGBuffer 材質のシェーダーが GBuffer に対応するか (IsGBufferEquivalentShader)。
/// @note 渡された値だけから決め、アセットや資源にはアクセスしない。
[[nodiscard]] FBZZ_ENGINE_API renderer::GeometryMaterialInput ExtractGeometryMaterial(
    const MaterialSlotAuthoring& slot, const asset::MaterialAssetAuthoring* material, bool shaderSupportsGBuffer);

} // namespace fbzz::scene
