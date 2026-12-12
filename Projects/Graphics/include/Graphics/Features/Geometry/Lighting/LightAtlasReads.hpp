/// @file    LightAtlasReads.hpp
/// @brief   シェーディングが読む影のアトラスとライトクッキーのアトラスの読み取り宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Graphics/Frame/RenderGraph/PassBuilder.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
namespace fbzz::renderer {
/// @brief 光を当てるパスが読む 3 つのアトラス (太陽の影・点光源とスポットライトの影・ライトクッキー) の読み取りを宣言する。
/// @param[in,out] builder 申告の書き込み先。
/// @note 影のアトラスは深度だけの描画先なので、面を選ばずに読む (深度の面だけが切り替わる)。
/// @note ライトクッキーのアトラスは色の面だけを読む。深度の面は焼くとき (LightCookiePass) の描画先としてしか使わないので、読み取りへ切り替えない。
/// @note 束縛 (BindForwardShadingResources など) は描くものがあるかぎり 3 つとも渡すので、申告も条件を付けずに 3 つとも行う。
inline void DeclareLightAtlasReads(PassBuilder& builder)
{
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP);
    builder.Read(resname::LIGHT_COOKIE_ATLAS, PassBuilder::Purpose::COLOR_READ);
}
}
