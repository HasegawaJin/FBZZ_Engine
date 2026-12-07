/// @file    ManagedComponentServices.hpp
/// @brief   アニメーション・UI・経路・カメラ・音声・流速場の型付き実行境界。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <span>
#include <string>
namespace fbzz::scene { class Scene; class Script; class GameObject; }
namespace fbzz::scene::managed_detail {
struct ManagedServiceResult;
/// @pre 呼出元と exact row birth は Runtime が検証し、view は target に同期 bind する。
/// @note selector の番号・読み取りか・実行条件は契約の ManagedServiceSelectors.inl (属性表は ManagedServiceSelectors.hpp) が決める。
/// @return 不正 packet・scope・不在・宣言の無い selector では result と Component を変更しない。
FBZZ_ENGINE_API ManagedBridgeStatus RunComponentServices(Scene& scene, Script& view, GameObject& target, GameObject* related,
    const ManagedBridgeRequest& request, int64_t integer, std::span<const float> values,
    std::span<const std::string> text, ManagedServiceResult& result, bool fixedUpdate);
} // namespace fbzz::scene::managed_detail
