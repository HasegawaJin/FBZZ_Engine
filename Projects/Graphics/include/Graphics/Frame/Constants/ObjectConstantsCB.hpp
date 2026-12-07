/// @file    ObjectConstantsCB.hpp
/// @brief   オブジェクト定数バッファ (b1) の PerObjectCB。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>


namespace fbzz::renderer {


struct PerObjectCB {
    math::Matrix4 world; ///< 頂点のローカル座標をワールド座標に変換する行列。
    math::Matrix4 worldInvTranspose; ///< 非一様スケールを含むワールド変換に合わせて法線を変換する逆転置行列。
    /// @note x = LOD ディザのしきい値。既定 0 は「遷移していない」= 全画素を描く。
    /// @note y = カードのワイヤー診断表示。0=無効、1=Lit、2=Unlit。
    /// @note LAYOUT: Constants.hlsli の ObjectConstants と一致させること。
    math::Vector4 objectParams;
};

}
