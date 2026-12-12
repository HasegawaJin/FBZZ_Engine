/// @file    ScreenSpaceOcclusionReads.hpp
/// @brief   画面空間の遮蔽結果の読み取り宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
namespace fbzz::renderer {
/// @brief 画面空間の遮蔽の結果 (SSAO・GTAO・接触影) のうち、このビューで作られるものの読み取りを宣言する。
/// @param[in,out] builder 申告の書き込み先。
/// @param[in] screenSpace ビューを組む側が決めた画面空間の計画 (aoProvider)。
/// @param[in] contactShadow 接触影の設定 (有効かどうか)。
inline void DeclareScreenSpaceOcclusionReads(PassBuilder& builder, const RenderScreenSpaceState& screenSpace,
    const ContactShadowSettings& contactShadow)
{
    if (screenSpace.aoProvider == AoProvider::SSAO) {
        builder.Read(resname::SSAO);
    }
    if (screenSpace.aoProvider == AoProvider::GTAO) {
        builder.Read(resname::GTAO_RESULT);
    }
    if (contactShadow.enabled) {
        builder.Read(resname::CONTACT_SHADOW_RESULT);
    }
}
}
