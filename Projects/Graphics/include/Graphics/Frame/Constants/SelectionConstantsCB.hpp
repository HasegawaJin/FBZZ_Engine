/// @file    SelectionConstantsCB.hpp
/// @brief   選択輪郭とオブジェクトマスクの定数バッファ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Math/LinearAlgebra/Vector4.hpp>


namespace fbzz::renderer {


struct OutlineCB {
    math::Vector4 color; ///< 描画する輪郭線の色。
    float         width; ///< 輪郭の幅を決める値。
    float         _pad[3]; ///< HLSL 側の定数配置に合わせて確保する予約領域。
};
static_assert(sizeof(OutlineCB) == 32, "OutlineCB must match OutlineConstants in SelectionOutline.hlsl (32 bytes)");

/// @note ObjectMaskConstants (b2) — Pipeline/Mask/ObjectMask*.hlsl と一致させること。
/// @note payload … そのままマスクへ書く RGBA (意味は書き手と読み手の取り決め)
/// @note flags.x … 1 = 手前に何かある画素を捨てる (visibleOnly)
struct ObjectMaskCB {
    math::Vector4 payload; ///< 輪郭マスクに書き込む色と強度等の 4 成分。
    math::Vector4 flags; ///< x が正のとき、可視面だけを輪郭マスクに含める。
};
static_assert(sizeof(ObjectMaskCB) == 32, "ObjectMaskCB size mismatch");

}
