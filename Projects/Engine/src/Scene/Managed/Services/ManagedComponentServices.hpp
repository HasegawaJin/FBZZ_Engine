/// @file    ManagedComponentServices.hpp
/// @brief   アニメーション・UI・経路・カメラ・音声・流速場の型付き実行境界。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
namespace fbzz::scene {
class Scene;
class Script;
class GameObject;
}
namespace fbzz::scene::managed_detail {
struct ManagedServiceCall;
struct ManagedServiceResult;
/// @pre 呼出元と exact row birth は Runtime が検証し、view は target に同期 bind する。
/// @note selector の番号・読み取りか・実行条件は契約の ManagedServiceSelectors.inl (属性表は ManagedServiceSelectors.hpp) が決める。
/// @param[in] call 1 回の呼び出しの入力 (scene・view・target・related・request・整数・数値・文字列)。
/// @param[out] result 成功したときだけ書き込む応答。
/// @return 不正 packet・scope・不在・宣言の無い selector では result と Component を変更しない。
FBZZ_ENGINE_API ManagedBridgeStatus RunComponentServices(const ManagedServiceCall& call, ManagedServiceResult& result);
} // namespace fbzz::scene::managed_detail
