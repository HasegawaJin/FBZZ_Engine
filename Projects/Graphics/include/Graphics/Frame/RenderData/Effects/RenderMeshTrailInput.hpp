/// @file    RenderMeshTrailInput.hpp
/// @brief   メッシュ残像の解決済み姿勢・骨・材質入力。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
namespace fbzz::renderer {
struct RenderMeshTrailInput {
    uint32_t layer = 0;  ///< 描画レイヤー。
    math::Vector3 boundsCenter{};  ///< 残像の変形境界の中心 (ワールド空間 [m])。
    /// @note 0 は残像の変形境界が未確定。現在の本体や bind pose の境界で代用しない。
    float boundsRadius = 0;
    PerObjectCB object{};  ///< オブジェクト定数。
    math::Vector4 color;  ///< 残像の色 (RGBA)。
    ResourceHandle<BufferTag> vertices, indices;  ///< 頂点バッファとインデックスバッファ。
    uint32_t indexCount = 0, vertexCount = 0;  ///< インデックス数と頂点数。
    ResourceHandle<ShaderTag> shader;  ///< 残像の描画シェーダー。
    ResourceHandle<ConstantBufferTag> material, colorBuffer, skin;  ///< 素材・色・スキン用の定数バッファ。
    ResourceHandle<TextureTag> texture;  ///< 素材のテクスチャ。
    bool doubleSided = false, skinned = false;  ///< 両面描画か・スキンメッシュか。
};
}
