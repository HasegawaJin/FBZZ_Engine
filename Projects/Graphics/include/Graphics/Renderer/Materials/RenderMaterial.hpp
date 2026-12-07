/// @file    RenderMaterial.hpp
/// @brief   描画で読み取る解決済み材質。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once
#include <Graphics/RenderData/RenderExtensionPayloads.hpp>
#include <Graphics/Renderer/Geometry/GeometryRoute.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Shaders/ShaderCapabilities.hpp>
#include <array>
#include <cstdint>
#include <cstring>

namespace fbzz::renderer {

/// @brief 抽出時に解決した、このビューの材質入力。
/// @note GPU ハンドルは非所有。材質の有効性は資源解放後の参照を保証しない。
struct RenderMaterial {
    ShaderCapabilities shaderCapabilities;
    GeometryMaterialInput capabilities;
    ResourceHandle<ShaderTag> shader;
    ResourceHandle<ConstantBufferTag> paramsBuffer;
    std::array<ResourceHandle<TextureTag>, 8> textures{};
    std::array<uint8_t, 96> gbufferParams{};
    /// @note paramsBuffer を同じ G-buffer 定数列として直接使える場合に true。
    bool directGBufferParams = false;
    bool valid = false;
    int32_t renderQueue = 2000;
    bool doubleSided = false;
    int32_t depthBias = 0;
    float depthBiasSlope = 0.0f;
    /// @note 拡張 (レイトレーシングなど) が抽出した材質入力。拡張を登録していなければ空。通常経路は読まない。
    RenderExtensionPayloads extensionPayloads;
    /// @note 拡張が材質を抽出したビューでだけ設定される。拡張が無いビューでは 0 のままで、切り抜きとして扱わない。
    float alphaCutoff = 0.0f; ///< アルファテストのしきい値。0 以下は切り抜きなし。gbufferParams の 64 バイト目と同じ値。
    /// @note 拡張が材質を抽出したビューでだけ設定される。閉じた影ボリュームは全面を覆う面しか遮蔽体にできない。
    bool partialCoverage = false; ///< 切り抜きまたは完全透明で、面が全面を覆わないか。
    /// @note 拡張が材質を抽出したビューでだけ設定される。G-buffer の定数 96 バイトのうち 84 バイト目だけが予約されている。
    float gbufferSurfaceMarker = 0.0f; ///< G-buffer の 84 バイト目へ書く表面種別の印。0 は不透明、それ以外は拡張が決めた種別。
};

/// @param[in] material G-buffer へ渡す材質。
/// @return material.gbufferParams の 84 バイト目へ gbufferSurfaceMarker を書いた G-buffer 材質定数。他のバイトは変えない。
[[nodiscard]] inline std::array<uint8_t, 96> MakeMarkedGBufferParams(const RenderMaterial& material)
{
    constexpr size_t SURFACE_MARKER_OFFSET = 84;
    auto params = material.gbufferParams;
    std::memcpy(params.data() + SURFACE_MARKER_OFFSET, &material.gbufferSurfaceMarker, sizeof(material.gbufferSurfaceMarker));
    return params;
}

} // namespace fbzz::renderer
