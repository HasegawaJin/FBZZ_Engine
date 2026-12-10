/// @file    ManagedWorldFamilyServices.hpp
/// @brief   Terrain/Water/VFX/Sequence 固定 packet selectors の native 接続。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
namespace fbzz::scene::managed_detail {
struct ManagedServiceCall;
struct ManagedServiceResult;
/// @brief Terrain/Water/VFX/Sequence の固定 packet を検証し、実 Component へ転送する。
/// @param[in] call 呼び出しの入力。
/// @param[out] result 正常時だけ確定する出力。
/// @pre Runtime/bridge が exact caller scope と target/related tokens を検証し、call.view は target に同期 bind されている。
/// @return packet/権限/不在は result 未変更。正常時のみ実 Component を変更する。
FBZZ_ENGINE_API ManagedBridgeStatus RunWorldFamilyServices(const ManagedServiceCall& call, ManagedServiceResult& result);
} // namespace fbzz::scene::managed_detail