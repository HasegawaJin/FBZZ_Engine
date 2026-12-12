/// @file    WaterOpticsReads.hpp
/// @brief   水の媒質のアトラスと水面の境界のマスクの読み取り宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Graphics/Frame/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/Frame/RenderGraph/PassBuilder.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
namespace fbzz::renderer {
/// @brief 水の媒質のアトラス (水中の色と濃さ) を読むと宣言する。アトラスが使えなくなった合図 (WATER_MEDIUM_INVALIDATED) も、書き手が居れば読む。
/// @param[in,out] builder 申告の書き込み先。
/// @note アトラスは色の面だけを読む。深度の面はアトラスを描くとき (WaterMediumAtlasPass) の描画先としてしか使わない。
inline void DeclareWaterMediumRead(PassBuilder& builder)
{
    builder.Read(resname::WATER_MEDIUM_ATLAS, PassBuilder::Purpose::COLOR_READ);
    builder.ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
}

/// @brief 水面の境界のマスクを読むと宣言する。マスクが使えなくなった合図 (WATER_INTERFACE_INVALIDATED) も、書き手が居れば読む。
/// @param[in,out] builder 申告の書き込み先。
/// @note マスクは色の面だけを読む。深度の面はマスクを描くとき (WaterInterfacePass) の描画先としてしか使わない。
inline void DeclareWaterInterfaceRead(PassBuilder& builder)
{
    builder.Read(resname::WATER_INTERFACE, PassBuilder::Purpose::COLOR_READ);
    builder.ReadBlackboardIfWritten(bbkey::WATER_INTERFACE_INVALIDATED);
}
}
