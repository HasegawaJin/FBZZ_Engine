/// @file    RenderDecalInput.hpp
/// @brief   デカールの解決済み投影・材質入力。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Frame/Constants/DecalConstantsCB.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
namespace fbzz::renderer {
struct RenderDecalInput {
    uint32_t layer = 0;  ///< デカールの対象レイヤー。
    int sortOrder = 0;  ///< 描画順。小さいほど先に描く。
    DecalCB projection{};  ///< 投影の定数。
    DecalMaterialCB material{};  ///< 素材の定数。
    DrawCall binding{};  ///< 描画コールの束縛情報。
    bool customMaterial = false;  ///< カスタム素材を使うか。
    std::vector<uint8_t> materialParameters;  ///< カスタム素材のパラメーターのバイト列。
};
}
