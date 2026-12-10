/// @file    ManagedRenderService.hpp
/// @brief   Script の runtime RenderSettings 設定を型付き packet から処理する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
namespace fbzz::scene::managed_detail {
struct ManagedServiceCall;
struct ManagedServiceResult;
/// @param[in] call 1 回の呼び出しの入力 (scene・view・target・related・request・整数・数値・文字列)。
/// @param[out] result 成功したときだけ書き込む応答。
FBZZ_ENGINE_API ManagedBridgeStatus RunManagedRenderService(const ManagedServiceCall& call, ManagedServiceResult& result);
/// @param[in] call 1 回の呼び出しの入力 (scene・view・target・related・request・整数・数値・文字列)。
/// @param[out] result 成功したときだけ書き込む応答。
FBZZ_ENGINE_API ManagedBridgeStatus RunManagedDisplayService(const ManagedServiceCall& call, ManagedServiceResult& result);
} // namespace fbzz::scene::managed_detail
