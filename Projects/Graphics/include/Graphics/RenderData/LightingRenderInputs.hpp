/// @file    LightingRenderInputs.hpp
/// @brief   ライト、環境光と直接光ライトマップの描画入力。
/// @author  Hasegawa Jin
/// @date    2026-12-04
#pragma once

#include <Graphics/Renderer/View/Lighting/RenderEnvironment.hpp>
#include <Graphics/Renderer/View/Lighting/RenderLightingInput.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @brief 静的受光メッシュの頂点 UV と直接光の照度アトラス。
struct RenderDirectLightmap {
    uint32_t objectIndex = 0; ///< 対象メッシュの MeshRenderInputs::Objects() 内の添字。
    uint32_t resolution = 0; ///< 照度アトラスのタイル一辺 [texel]。
    uint32_t columns = 0; ///< アトラス内の横方向のタイル数。
    uint32_t rows = 0; ///< アトラス内の縦方向のタイル数。
    ResourceHandle<StructuredBufferTag> uv2; ///< オブジェクトの頂点順のセカンダリ UV。
    std::vector<math::Vector4> lights; ///< ライト識別子、タイル原点とベイク時の光源強度。
    ResourceHandle<TextureTag> atlas; ///< 材質適用前の照度を格納する線形 HDR テクスチャ。
    std::shared_ptr<const void> owner; ///< 描画命令の記録まで GPU 入力を保つキャッシュの所有者。
};

/// @brief ビューへ渡すライト、影、空とベイク照度の値。
struct LightingRenderInputs {
    std::shared_ptr<const RenderLightingInput> lighting; ///< 描画コンテキストと共有する照明入力。
    RenderEnvironmentInput environment; ///< 空、大気、環境光の入力。
    std::vector<RenderDirectLightmap> directLightmaps; ///< 静的受光メッシュごとのベイク済み照度入力。
};

}
