/// @file    MaterialRaySurface.hpp
/// @brief   通常経路の Material と資源から、レイ追跡が読む表面入力 (SurfaceMaterialData) を作る変換。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 材質側 (Material) はレイ追跡の型を知らない。RT 側が材質・資源から必要な情報を引く。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/RayTracing/Scene/SurfaceMaterialData.hpp>
#include <array>
#include <cstdint>

namespace fbzz::renderer {

class Material;
class ResourceManager;

/// @brief ResolveRaySurface へ渡す、材質とその解決条件。
struct RaySurfaceRequest {
    const Material& material; ///< テクスチャ・シェーダー・誘電体設定を読む材質。
    const std::array<uint8_t, 96>& canonicalParams; ///< 正規化済みの 96 バイトの G-Buffer 材質パラメーター。
    bool standardPbr = false; ///< 標準 PBR シェーダーの材質かどうか。
    uint32_t declaredTextureMask = 0; ///< 材質が宣言するテクスチャスロットのビット集合。
    bool unresolvedTexture = false; ///< 抽出時点で解決できなかったテクスチャがあるかどうか。
    bool advancedLobes = false; ///< 標準 PBR 以外の追加ローブを使うかどうか。
};

/// @brief 材質の宣言済みテクスチャと誘電体設定を反映した、レイ追跡用の表面入力を解決する。
/// @note 宣言されたテクスチャが無い場合は未対応 (fail closed)。不変な型付きの版は返す表面の同一性に含まれる。
/// @note ラスターの高さマップ (視差) はレイ材質のテクスチャ検証に使わない。
/// @param[in] request 材質と解決条件。
/// @param[in] resources テクスチャの実体と bindless 添字を引く資源管理。
/// @return レイ追跡用の表面入力。対応できない場合は issue に理由を持つ。
[[nodiscard]] FBZZ_GRAPHICS_API SurfaceMaterialData ResolveRaySurface(const RaySurfaceRequest& request,
    ResourceManager& resources);

} // namespace fbzz::renderer
