/// @file    WaterPassHandles.hpp
/// @brief   水面・水中媒質・集光模様 (コースティクス) に使う資源のハンドルと、ビューが持つ作業 RT。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Resources/Textures/SizedRenderTarget.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief 水面・水中媒質・集光模様 (コースティクス) に使う資源のハンドルと、ビューが持つ作業 RT。
/// @note RenderPassHandles が 1 ビュー分に束ねる機能別資源の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct WaterPassHandles {
    renderer::ResourceHandle<renderer::ShaderTag> causticsShader; ///< 水面を通過する集光模様の描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag> causticsPSO; ///< 水面を通過する集光模様の描画に使うパイプライン状態のハンドル。

    /// @note 水面の屈折用コピー (ビュー単位)
    /// @note hdrRT を RTV として束縛したまま同じ色と深度を SRV で読めないので、水面を描く前に
    /// @note 別 RT へ写す。雲と同じ理由でビューが持つ (static だと 2 ビューで寸法を取り合う)。
    /// @note 水面が 1 つも見えないフレームでは確保しない。
    renderer::SizedRenderTarget* waterSceneColorRT = nullptr; ///< 水面の屈折で参照するシーン色の保持に使う描画ターゲットとその寸法への非所有参照。
    renderer::SizedRenderTarget* waterSceneDepthRT = nullptr; ///< 水面の下にあるシーン深度の保持に使う描画ターゲットとその寸法への非所有参照。
    /// @note 水中アトラスと最前面の可視水面は、各ビューが所有するグラフの描画先。
    renderer::SizedRenderTarget* waterMediumAtlasRT = nullptr; ///< 水中の媒体情報のアトラスへの記録に使う描画ターゲットとその寸法への非所有参照。
    renderer::SizedRenderTarget* waterInterfaceRT = nullptr; ///< 水面境界の記録に使う描画ターゲットとその寸法への非所有参照。
    /// @note 水中データを読むパスでは、この表をピクセルシェーダーの t14 に、水中アトラスを t15 に束縛する。
    renderer::ResourceHandle<renderer::StructuredBufferTag> waterMediumTable;
    uint32_t waterMediumBodyCount = 0;
    uint32_t waterMediumTileResolution = 0;
    /// @note 1 つの不変な RenderInputs スナップショット内で、表の行とアトラスタイルに同じ水域順を使う。
    struct WaterMediumViewBody {
        uint32_t waterInputIndex = 0;
        uint32_t tileX = 0;
        uint32_t tileY = 0;
        math::Vector4 worldBoundsXZ{};
    };
    std::vector<WaterMediumViewBody> waterMediumBodies;
    /// @note ビューの資源上限で省いた水域は、カラー、選択、水面境界の各パスでも描かない。
    std::vector<uint64_t> waterMediumDisabledOwnerKeys;
    /// @note 水域ごとの品質診断用に、縮小タイルを割り当てた水域を記録する。
    std::vector<uint64_t> waterMediumQualityLimitedOwnerKeys;
    renderer::SizedRenderTarget* causticsDepthRT      = nullptr; ///< 集光模様を受ける面の深度記録に使う描画ターゲットとその寸法への非所有参照。
};

}
