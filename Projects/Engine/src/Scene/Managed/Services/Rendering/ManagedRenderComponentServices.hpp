/// @file    ManagedRenderComponentServices.hpp
/// @brief   型付き描画Componentサービスのnative検証境界。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
namespace fbzz::scene {
namespace managed_detail {
struct ManagedServiceCall;
struct ManagedServiceResult;
/// @param[in] call 1 回の呼び出しの入力 (scene・view・target・related・request・整数・数値・文字列)。
/// @param[out] result 成功したときだけ書き込む応答。
/// @return 入力・権限・rowの検証失敗は対象とresultを変更しない。
FBZZ_ENGINE_API ManagedBridgeStatus RunRenderComponentServices(const ManagedServiceCall& call, ManagedServiceResult& result);
}
}
