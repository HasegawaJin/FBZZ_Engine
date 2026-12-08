/// @file    ShaderCapabilities.hpp
/// @brief   シェーダーが明示する表面・頂点・被覆と補助パスの契約。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#pragma once
#include <cstdint>

namespace fbzz::renderer {

enum class ShaderVertexContract : uint8_t { UNKNOWN, STANDARD_SURFACE, STANDARD_SKINNED, WATER_SURFACE, FIBER_SHELL, FIBER_FIN, FIBER_BLADE };
enum class ShaderSurfaceContract : uint8_t { UNKNOWN, STANDARD_PBR, LAMBERT, UNLIT, WATER, TERRAIN };
enum class ShaderOpacityContract : uint8_t { UNKNOWN, OPAQUE_OUTPUT, ALPHA_CLIP };
enum class ShaderVariantSet : uint8_t { NONE, STANDARD_SURFACE, STANDARD_SKINNED, FIBER_BLADE_INSTANCED, RESIDENT_FORWARD };
enum class ShaderPreviewKind : uint8_t {
    UNKNOWN, SURFACE, SKINNED, WATER, TERRAIN, UI, PARTICLE, TRAIL, DECAL,
    POST_PROCESS, MESH_TRAIL, GPU_PARTICLE, FIBER_SHELL, FIBER_FIN, FIBER_BLADE
};

/// @note 宣言の無い独自シェーダーは Forward のみ。ファイル名・配置・GUID のヒントは能力の根拠にしない。
/// @see Docs/design/shader-capabilities.md
struct ShaderCapabilities {
    ShaderVertexContract vertex = ShaderVertexContract::UNKNOWN;  ///< 頂点入力の契約。
    ShaderSurfaceContract surface = ShaderSurfaceContract::UNKNOWN;  ///< サーフェスの契約。
    ShaderOpacityContract opacity = ShaderOpacityContract::UNKNOWN;  ///< 不透明度の契約。
    ShaderVariantSet variants = ShaderVariantSet::NONE;  ///< 持っているバリアント。
    ShaderPreviewKind preview = ShaderPreviewKind::UNKNOWN;  ///< プレビューの種類。

    /// @brief スキニング頂点の契約を満たすかを返す。
    [[nodiscard]] constexpr bool SupportsSkinning() const { return vertex == ShaderVertexContract::STANDARD_SKINNED; }
    /// @brief 標準 PBR のサーフェスかを返す。
    [[nodiscard]] constexpr bool IsStandardPbr() const { return surface == ShaderSurfaceContract::STANDARD_PBR; }
    /// @brief 不透明を出力する契約かを返す。
    [[nodiscard]] constexpr bool HasOpaqueOutput() const { return opacity == ShaderOpacityContract::OPAQUE_OUTPUT; }
    [[nodiscard]] constexpr bool HasStandardGeometry() const
    {
        return (vertex == ShaderVertexContract::STANDARD_SURFACE || vertex == ShaderVertexContract::STANDARD_SKINNED)
            && opacity != ShaderOpacityContract::UNKNOWN;
    }
    /// @note The shader uses the unmodified shared water vertex/patch ABI; appearance and b2 remain project-owned.
    [[nodiscard]] constexpr bool SupportsWaterGeometry() const
    {
        return vertex == ShaderVertexContract::WATER_SURFACE && surface == ShaderSurfaceContract::WATER;
    }
    /// @note Each family member must declare the matching shell/fin/blade ABI; arbitrary displacement is not implied.
    [[nodiscard]] constexpr bool SupportsFiberGeometry() const
    {
        return vertex == ShaderVertexContract::FIBER_SHELL || vertex == ShaderVertexContract::FIBER_FIN
            || vertex == ShaderVertexContract::FIBER_BLADE;
    }
    [[nodiscard]] constexpr bool SupportsInstancedFiberBlade() const
    {
        return vertex == ShaderVertexContract::FIBER_BLADE && variants == ShaderVariantSet::FIBER_BLADE_INSTANCED;
    }
    /// @note A companion shader reads the shared resident rows and evaluates the original forward material.
    [[nodiscard]] constexpr bool SupportsResidentForward() const
    {
        return vertex == ShaderVertexContract::STANDARD_SURFACE && opacity != ShaderOpacityContract::UNKNOWN
            && variants == ShaderVariantSet::RESIDENT_FORWARD;
    }
    /// @note 標準の変形・UV・alpha clip を共有する static / instanced / skinned GBuffer 変種の組を要求する。
    [[nodiscard]] constexpr bool HasStandardVariants() const
    {
        return (vertex == ShaderVertexContract::STANDARD_SURFACE && variants == ShaderVariantSet::STANDARD_SURFACE)
            || (vertex == ShaderVertexContract::STANDARD_SKINNED && variants == ShaderVariantSet::STANDARD_SKINNED);
    }
    [[nodiscard]] constexpr bool SupportsGBuffer() const
    {
        return IsStandardPbr() && opacity == ShaderOpacityContract::ALPHA_CLIP && HasStandardVariants();
    }
};

} // namespace fbzz::renderer
